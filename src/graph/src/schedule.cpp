// The scheduler (T1.5). pq/graph/schedule.h describes what it produces and how a backend runs it; this file is the
// algorithm, in passes over flat arrays indexed by NodeIndex:
//   analyse   node classes (free source / alias / op / solve member / sink), poly, rate, width, the edge CSR
//   tarjan    SCCs (iterative), cyclic flags
//   cycles    per cyclic SCC: voice/global check, delay-free cycles (error, or z1 insertion + restart in visual mode)
//   solves    per solve block: body = reach(unknowns) ∩ coreach(equations) over same-sample edges, and its checks
//   stages    voice/global stage per SCC; control vs audio class; loop sub-block size
//   order     Kahn over the SCC DAG with priority (stage, class, sub-block, LIFO); inside cyclic SCCs, Kahn over the
//             SCC with solve bodies contracted
//   values    every node output channel → an Operand (virtual values for op outputs, aliases resolved)
//   emit      ops, regions, stages, broadcasts, fills, split writes, solve blocks; uses recorded per op position
//   buffers   liveness with loop extension, linear-scan interval reuse with in-place ops
//   state     layout keyed by stateKey/channel/arena with tags, stable against a previous layout
// Everything is O(nodes + wires) except the priority queues (log factor) and the per-solve reachability.

#include "pq/graph/schedule.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <optional>
#include <functional>
#include <queue>
#include <string>
#include <unordered_map>
#include <unordered_set>

#include "pq/dsp/svf_design.h"
#include "pq/graph/kernel_map.h"
#include "pq/graph/value_range.h"

namespace pq::graph {

namespace {

constexpr uint64_t mix64(uint64_t x) noexcept {  // splitmix64 finaliser
  x += 0x9E3779B97F4A7C15ull;
  x = (x ^ (x >> 30)) * 0xBF58476D1CE4E5B9ull;
  x = (x ^ (x >> 27)) * 0x94D049BB133111EBull;
  return x ^ (x >> 31);
}

enum EdgeFlag : uint8_t {
  kEdgeNormal,   // same-sample dependency
  kEdgeSplit,    // into z1.x / delay*.x: cut inside a feedback SCC (split kernels)
  kEdgeDelayed,  // into another delayed input (phasor.hz, sine_hz.hz, sample_read rate): no split kernel
  kEdgeSolve,    // implicit equation → unknown of one solve block
};

enum class NK : uint8_t {
  Free,      // no op, no inputs: const, param, engine-connected `in`, engine sources, sr
  Alias,     // no op: channel, pack, `in` with a default, a reducer of a global value
  Op,        // kernel atoms, voice reducers, send
  Unknown,   // solve block members
  Equation,
  Sink,      // `out`, `export`
};

struct Edge {
  NodeIndex to = kNone;
  uint16_t input = 0;
  uint8_t flag = kEdgeNormal;
};

struct SolveInfo {
  std::vector<NodeIndex> unknowns, equations, body;  // body: in emission order once ordered
};

// A virtual value: one channel of an op output (or an unknown, a reducer accumulator, a fill, a broadcast).
struct Val {
  bool pattern = false;
  uint8_t lanes = 1;
  uint8_t factor = 1;     // TMM.6: samples per frame (an oversample region's values hold n)
  Poly poly = Poly::Global;
  bool perGroup = false;
  uint32_t defStage = 0;
  uint32_t def = kNone;   // op position
  // Liveness end in half steps: 2·p = last read BY op p (op p may write its output over it in place, element-wise);
  // 2·p + 1 = last read AFTER op p and before op p + 1 (op p must not overwrite it; its buffer is free from op p + 1
  // on). Reads after an op: the solver's lhs/rhs/unknown reads after a solve body, the engine's voice-output reads
  // at the end of a voice stage, and the next iteration of a loop (voice group, Loop sub-block, Newton evaluation)
  // re-reading a value defined before the loop.
  uint32_t live = 0;
  uint32_t buffer = kNone;
  NodeIndex node = kNone; // the node whose op defines it (for dumps)
  bool ramp = false;      // TX.smooth-fix1: a param_ramp's output (its buffers come after every other value's)
  bool own = false;       // TX.vca-knob2: a memo candidate's value read across a mask boundary: a buffer of its own
};

// A kernel input of an op: which registry input of the node feeds kernel input k.
struct KIn {
  uint32_t reg;
  uint32_t k;
};

struct Use {
  uint32_t val;
  uint32_t pos;
  uint32_t region;
  uint32_t solve;  // kNone outside a solve body
  bool after;      // read after op `pos` has run (the solver's reads after a body), not by it
};

struct PendingState {
  uint64_t key;
  uint16_t channel;
  Poly arena;
  StateTag tag;
  uint32_t size;
  dsp::StateInit init;
  NodeIndex node;
};

bool isSplittable(dsp::Atom k) noexcept {
  return k == dsp::Atom::Z1 || k == dsp::Atom::DelayLinear || k == dsp::Atom::DelayCubic ||
         k == dsp::Atom::DelayAllpass || k == dsp::Atom::DelayWhole || k == dsp::Atom::DelayFade;
}

dsp::Atom readKernel(dsp::Atom k) noexcept {
  switch (k) {
    case dsp::Atom::Z1: return dsp::Atom::Z1Read;
    case dsp::Atom::DelayLinear: return dsp::Atom::DelayReadLinear;
    case dsp::Atom::DelayCubic: return dsp::Atom::DelayReadCubic;
    case dsp::Atom::DelayFade: return dsp::Atom::DelayReadFade;
    case dsp::Atom::DelayWhole: return dsp::Atom::DelayReadWhole;
    default: return dsp::Atom::DelayReadAllpass;
  }
}

dsp::Atom writeKernel(dsp::Atom k) noexcept { return k == dsp::Atom::Z1 ? dsp::Atom::Z1Write : dsp::Atom::DelayWrite; }

uint32_t roundUpStage(int64_t s, Poly p) noexcept {
  if (s < 0) s = 0;
  const int64_t parity = p == Poly::Voice ? 1 : 0;
  if ((s & 1) != parity) ++s;
  return static_cast<uint32_t>(s);
}

uint64_t operandKey(const Operand& o) noexcept { return (static_cast<uint64_t>(o.kind) << 32) | o.index; }

constexpr uint32_t kItemFree = 0, kItemControl = 1, kItemBlock = 2, kItemLoop = 3;
constexpr uint32_t kMaxSubBlock = 1u << 20;

class Scheduler {
public:
  Scheduler(const TypedPatch& tp, const ScheduleOptions& o) : opt_(o), tp_(&tp) {}
  // DQ.1a: per node of the patch, the voice cone its ops belong to (0: none; draftVoiceCones): the items of one cone
  // are ordered together and get regions of their own.
  void setConeHint(std::vector<uint32_t> hint) { coneHint_ = std::move(hint); }

  ScheduleResult run() {
    S().sampleRate = opt_.sampleRate;
    if (!(opt_.sampleRate > 0.0) || !std::isfinite(opt_.sampleRate)) {
      reportPlain(ErrorCode::InvalidArgument, "the sample rate must be positive");
      return std::move(res_);
    }
    if (tp_->types.size() != tp_->patch.portCount() || tp_->stateKey.size() != tp_->patch.nodeCount()) {
      reportPlain(ErrorCode::InvalidArgument, "the TypedPatch is incomplete (types/stateKey do not match the patch)");
      return std::move(res_);
    }
    // Delay-free cycles: each visual-mode pass inserts one z1 per offending SCC and starts over; every insertion
    // removes a cycle without creating a delay-free one, so this ends within the wire count.
    const uint32_t maxPasses = tp_->patch.wireCount() + 2;
    for (uint32_t pass = 0;; ++pass) {
      analyse();
      if (!res_.ok()) return std::move(res_);
      tarjan();
      std::vector<std::pair<NodeIndex, uint16_t>> inserts;
      checkCycles(inserts);
      if (!res_.ok()) return std::move(res_);
      if (inserts.empty()) break;
      if (pass >= maxPasses) {
        reportPlain(ErrorCode::Unknown, "scheduler: delay-free cycles remain after inserting delays");
        return std::move(res_);
      }
      applyInserts(inserts);
    }
    lintLevelResets();
    markSplits();
    checkSolves();
    if (!res_.ok()) return std::move(res_);
    assignStages();
    order();
    if (!res_.ok()) return std::move(res_);
    assignTables();
    assignValues();
    if (!res_.ok()) return std::move(res_);
    markLiveChannels();
    collectBroadcasts();
    emit();
    if (!res_.ok()) return std::move(res_);
    finishStructure();
    outputs();
    insertRamps();
    if (!res_.ok()) return std::move(res_);
    uniformBranches();
    watchTaps();
    allocateBuffers();
    loopBounds();
    layoutState();
    if (work_) S().rewritten = work_;
    return std::move(res_);
  }

private:
  Schedule& S() noexcept { return res_.schedule; }
  const Patch& P() const noexcept { return tp_->patch; }

  // ---- diagnostics ------------------------------------------------------------------------------------------
  Diagnostic makeDiag(NodeIndex n, ErrorCode code, std::string msg) const {
    msg = "patch '" + P().name() + "': " + msg;
    const SourceText& src = opt_.source;
    if (src.text.empty()) {
      Diagnostic d;
      d.message = std::move(msg);
      d.code = code;
      return d;
    }
    NodeIndex rn = n;
    if (n != kNone && n < tp_->origin.size()) {
      uint32_t inst = tp_->origin[n].instance;
      rn = tp_->origin[n].node;
      while (inst != 0 && inst < tp_->instances.size()) {
        rn = tp_->instances[inst].callNode;
        inst = tp_->instances[inst].parent;
      }
    }
    SourceSpan span;
    if (rn != kNone && rn < src.nodeSpans.size()) span = src.nodeSpans[rn];
    return makeDiagnostic(src.text, src.fileName, span, std::move(msg), code);
  }
  void report(NodeIndex n, ErrorCode code, std::string msg) {
    if (res_.diagnostics.size() >= kMaxDiagnostics) return;
    res_.diagnostics.push_back(makeDiag(n, code, std::move(msg)));
  }
  void reportPlain(ErrorCode code, std::string msg) { report(kNone, code, std::move(msg)); }

  // Short node label for messages and dumps: 'name', or atom#index.
  std::string label(NodeIndex n) const {
    const std::string& name = P().nodeName(n);
    if (!name.empty()) return "'" + name + "'";
    const Node& nd = P().node(n);
    if (nd.kind == NodeKind::Atom) return std::string(atomSignature(nd.atom).name) + "#" + std::to_string(n);
    return std::string(toText(nd.kind)) + "#" + std::to_string(n);
  }

  // ---- lint ---------------------------------------------------------------------------------------------------
  // Q14 / M1 review: phasor, sine_hz and sample_read resets are level-sensitive (held at the start while high). Fed
  // from voice.gate, that holds the oscillator or playhead at its start for the whole note, which is almost never
  // meant: warn and point at rise(). (Edge behaviour stays a subcircuit choice; the kernels are unchanged.) M4 review
  // L17: the gate is followed through what keeps it a level that is high while the note is held — a subcircuit's
  // input (inlined: the wire goes on), and stateless expressions whose output follows it (and / or / min / max / mul,
  // gate_to_real, a select's or mux's data inputs) — but not through anything stateful (rise(), a latch, a delay) or
  // that inverts it (not, a comparison).
  void lintLevelResets() {
    static const AtomId gateId = atomId("voice.gate");
    static const AtomId resettable[] = {atomId("phasor"), atomId("sine_hz"), atomId("sample_read_linear"),
                                        atomId("sample_read_cubic")};
    static const AtomId followAll[] = {atomId("and"), atomId("or"), atomId("min"), atomId("max"), atomId("mul"),
                                       atomId("gate_to_real")};
    static const AtomId selectId = atomId("select"), muxId = atomId("mux");
    const Patch& p = P();
    std::vector<NodeIndex> stack;
    // A node is seen in this walk when its stamp is the walk's (AU.1: not a whole-patch clear per walk, which made the
    // lint quadratic in patches with many oscillators).
    std::vector<uint32_t> seen(p.nodeCount(), 0);
    uint32_t walk = 0;
    // Whether `from` carries voice.gate as a level (iterative: any expression depth).
    auto followsGate = [&](NodeIndex from) {
      stack.assign(1, from);
      ++walk;
      while (!stack.empty()) {
        const NodeIndex n = stack.back();
        stack.pop_back();
        if (n == kNone || seen[n] == walk) continue;
        seen[n] = walk;
        const Node& nd = p.node(n);
        uint32_t first = 0;
        if (nd.kind == NodeKind::Atom) {
          if (nd.atom == gateId) return true;
          if (nd.atom == selectId || nd.atom == muxId) first = 1;  // not the condition / selector
          else if (std::find(std::begin(followAll), std::end(followAll), nd.atom) == std::end(followAll)) continue;
        } else if (nd.kind != NodeKind::Input && nd.kind != NodeKind::Output && nd.kind != NodeKind::Subcircuit) {
          continue;
        }
        for (uint32_t i = first; i < nd.numInputs; ++i) stack.push_back(driverNode(n, i));
      }
      return false;
    };
    for (NodeIndex n = 0; n < p.nodeCount(); ++n) {
      const Node& nd = p.node(n);
      if (nd.kind != NodeKind::Atom) continue;
      if (std::find(std::begin(resettable), std::end(resettable), nd.atom) == std::end(resettable)) continue;
      const std::optional<uint32_t> in = p.findInput(n, "reset");
      if (!in) continue;
      const NodeIndex src = driverNode(n, *in);
      if (src == kNone || !followsGate(src)) continue;
      const bool direct = p.node(src).kind == NodeKind::Atom && p.node(src).atom == gateId;
      S().warnings.push_back(makeDiag(
          n, ErrorCode::Type,
          "the reset of " + label(n) + " is level-sensitive: voice.gate" + (direct ? "" : " (through " + label(src) + ")") +
              " holds it at its start for the whole note; use rise(voice.gate) to restart it once per note"));
    }
  }

  // ---- analyse ----------------------------------------------------------------------------------------------
  uint8_t edgeFlag(NodeIndex v, uint32_t input) const noexcept {
    const Node& nd = P().node(v);
    if (nd.kind != NodeKind::Atom) return kEdgeNormal;
    const AtomSignature& sig = atomSignature(nd.atom);
    if (sig.inputs.empty() || !sig.inputs[specIndex(sig, input)].delayed) return kEdgeNormal;
    const KernelMapping& m = kernelMapping(nd.atom);
    if (m.lowering == Lowering::Kernel && isSplittable(m.kernel) && input == 0) return kEdgeSplit;
    return kEdgeDelayed;
  }

  NodeIndex driverNode(NodeIndex n, uint32_t i) const noexcept {
    const WireIndex w = adj_.driver[P().flatInput(n, i)];
    return w == kNone ? kNone : P().wire(w).from.node;
  }

  void analyse() {
    const Patch& p = P();
    const uint32_t N = p.nodeCount();
    adj_ = p.adjacency();
    nk_.assign(N, NK::Free);
    poly_.assign(N, Poly::Global);
    rate_.assign(N, Rate::Const);
    width_.assign(N, 1);
    reducer_.assign(N, 0);
    stateful_.assign(N, 0);
    factor_.assign(N, 1);
    conv_.assign(N, 0);
    solves_.assign(p.solveCount(), {});
    bool eventReported = false;
    for (const PortType& t : tp_->types) {
      if (t.rate == Rate::Event && !eventReported) {
        reportPlain(ErrorCode::Unsupported, "event-rate ports cannot be scheduled (v0 has no event values)");
        eventReported = true;
      }
    }
    bool secondsReported = false;
    for (NodeIndex n = 0; n < N; ++n) {
      const Node& nd = p.node(n);
      Rate r = Rate::Const;
      Poly py = Poly::Global;
      uint16_t w = 1;
      for (uint32_t o = 0; o < nd.numOutputs; ++o) {
        const PortType& t = tp_->outputType(n, o);
        r = std::max(r, t.rate);
        py = std::max(py, t.poly);
        w = std::max(w, t.width);
      }
      if (nd.numOutputs == 0) {
        for (uint32_t i = 0; i < nd.numInputs; ++i) {
          const PortType& t = tp_->inputType(n, i);
          r = std::max(r, t.rate);
          py = std::max(py, t.poly);
          w = std::max(w, t.width);
        }
      }
      NK k = NK::Free;
      // TMM.6: the oversample factor the node runs at (its region's), and whether it is a rate converter.
      if (n < tp_->origin.size()) factor_[n] = static_cast<uint16_t>(tp_->factorOf(tp_->origin[n].region));
      switch (nd.kind) {
        case NodeKind::Const:
        case NodeKind::Param: k = NK::Free; break;
        case NodeKind::Input: k = driverNode(n, 0) != kNone ? NK::Alias : NK::Free; break;
        case NodeKind::Output:
        case NodeKind::Export: k = NK::Sink; break;
        case NodeKind::Unknown:
        case NodeKind::Equation:
          k = nd.kind == NodeKind::Unknown ? NK::Unknown : NK::Equation;
          if (nd.payload < solves_.size()) {
            (k == NK::Unknown ? solves_[nd.payload].unknowns : solves_[nd.payload].equations).push_back(n);
          } else {
            report(n, ErrorCode::InvalidArgument, label(n) + " belongs to a nonexistent solve block");
          }
          break;
        case NodeKind::Subcircuit:
          report(n, ErrorCode::InvalidArgument, label(n) + " is a subcircuit: schedule the flattened patch (infer())");
          break;
        case NodeKind::Atom: {
          const AtomSignature& sig = atomSignature(nd.atom);
          const KernelMapping& m = kernelMapping(nd.atom);
          switch (m.lowering) {
            case Lowering::Kernel:
              k = NK::Op;
              stateful_[n] = dsp::kernelInfo(m.kernel).stateSize > 0 ? 1 : 0;
              if (sig.has(atom_flags::kInternal)) {
                conv_[n] = m.kernel == dsp::Atom::OversampleDown || m.kernel == dsp::Atom::OversampleAny ? kConvDown
                                                                                                         : kConvUp;
                // A converter of a value that is not audio rate (the optimiser normally removes it): the value
                // itself, which reads the same at every rate.
                if (nd.numInputs == 0 || tp_->inputType(n, 0).rate != Rate::Audio) {
                  k = NK::Alias;
                  stateful_[n] = 0;
                  conv_[n] = 0;
                }
              }
              if (!tp_->durationsInSamples && !secondsReported) {
                for (const ArgMap& a : m.args) {
                  if (a.use == ArgUse::InputSeconds) {
                    report(n, ErrorCode::InvalidArgument,
                           "durations are still in seconds: run optimise() before schedule() (" + label(n) + ")");
                    secondsReported = true;
                    break;
                  }
                }
              }
              break;
            case Lowering::Structural: k = NK::Alias; break;
            case Lowering::Constant: k = NK::Free; break;
            case Lowering::Engine:
              if (sig.name.starts_with("voice_")) {
                const bool voiceIn = nd.numInputs > 0 && tp_->inputType(n, 0).poly == Poly::Voice;
                k = voiceIn ? NK::Op : NK::Alias;
                reducer_[n] = voiceIn ? 1 : 0;
                if (voiceIn) {
                  py = Poly::Voice;  // placement: inside the voice stage of its input
                  r = tp_->inputType(n, 0).rate;
                }
              } else if (sig.has(atom_flags::kSideEffect)) {
                k = NK::Op;  // send
                r = Rate::Audio;
              } else {
                k = NK::Free;
              }
              break;
          }
          break;
        }
      }
      if (k == NK::Equation) {
        w = 1;
        for (uint32_t i = 0; i < nd.numInputs; ++i) w = std::max(w, tp_->inputType(n, i).width);
      }
      nk_[n] = k;
      poly_[n] = py;
      rate_[n] = r;
      width_[n] = w;
    }
    // Edge CSR (successors).
    const auto wires = p.wires();
    std::vector<uint32_t> count(N + 1, 0);
    for (const Wire& wr : wires)
      if (wr.from.node < N && wr.to.node < N) ++count[wr.from.node];
    for (const SolveInfo& s : solves_)
      for (NodeIndex e : s.equations) count[e] += static_cast<uint32_t>(s.unknowns.size());
    succBegin_.assign(N + 1, 0);
    for (NodeIndex n = 0; n < N; ++n) succBegin_[n + 1] = succBegin_[n] + count[n];
    succ_.assign(succBegin_[N], Edge{});
    std::vector<uint32_t> fill(succBegin_.begin(), succBegin_.end() - 1);
    for (const Wire& wr : wires) {
      if (wr.from.node >= N || wr.to.node >= N) continue;
      succ_[fill[wr.from.node]++] = Edge{wr.to.node, wr.to.port, edgeFlag(wr.to.node, wr.to.port)};
    }
    for (const SolveInfo& s : solves_)
      for (NodeIndex e : s.equations)
        for (NodeIndex u : s.unknowns) succ_[fill[e]++] = Edge{u, 0, kEdgeSolve};
  }

  // ---- tarjan (iterative) -----------------------------------------------------------------------------------
  void tarjan() {
    const uint32_t N = P().nodeCount();
    std::vector<uint32_t> index(N, kNone), low(N, 0);
    std::vector<uint8_t> onStack(N, 0);
    std::vector<NodeIndex> stack;
    struct Frame {
      NodeIndex n;
      uint32_t e;
    };
    std::vector<Frame> call;
    sccOf_.assign(N, kNone);
    sccBegin_.clear();
    sccNodes_.clear();
    sccBegin_.push_back(0);
    uint32_t next = 0;
    for (NodeIndex root = 0; root < N; ++root) {
      if (index[root] != kNone) continue;
      call.push_back({root, succBegin_[root]});
      index[root] = low[root] = next++;
      stack.push_back(root);
      onStack[root] = 1;
      while (!call.empty()) {
        Frame& f = call.back();
        if (f.e < succBegin_[f.n + 1]) {
          const NodeIndex v = succ_[f.e++].to;
          if (index[v] == kNone) {
            index[v] = low[v] = next++;
            stack.push_back(v);
            onStack[v] = 1;
            call.push_back({v, succBegin_[v]});
          } else if (onStack[v]) {
            low[f.n] = std::min(low[f.n], index[v]);
          }
          continue;
        }
        const NodeIndex n = f.n;
        call.pop_back();
        if (!call.empty()) low[call.back().n] = std::min(low[call.back().n], low[n]);
        if (low[n] == index[n]) {
          const auto c = static_cast<uint32_t>(sccBegin_.size() - 1);
          NodeIndex m;
          do {
            m = stack.back();
            stack.pop_back();
            onStack[m] = 0;
            sccOf_[m] = c;
            sccNodes_.push_back(m);
          } while (m != n);
          sccBegin_.push_back(static_cast<uint32_t>(sccNodes_.size()));
        }
      }
    }
    // Members in ascending node order (determinism), cyclic flags.
    const auto numScc = static_cast<uint32_t>(sccBegin_.size() - 1);
    cyclic_.assign(numScc, 0);
    for (uint32_t c = 0; c < numScc; ++c) {
      if (sccBegin_[c + 1] - sccBegin_[c] > 1) {
        std::sort(sccNodes_.begin() + sccBegin_[c], sccNodes_.begin() + sccBegin_[c + 1]);
        cyclic_[c] = 1;
      } else {
        const NodeIndex n = sccNodes_[sccBegin_[c]];
        for (uint32_t e = succBegin_[n]; e < succBegin_[n + 1]; ++e)
          if (succ_[e].to == n) cyclic_[c] = 1;
      }
    }
  }

  std::span<const NodeIndex> members(uint32_t c) const noexcept {
    return {sccNodes_.data() + sccBegin_[c], sccBegin_[c + 1] - sccBegin_[c]};
  }

  // ---- delay-free cycles --------------------------------------------------------------------------------------
  // A cycle inside SCC c over edges with flag ≤ maxFlag (kEdgeNormal: same-sample edges; kEdgeDelayed: also the
  // delayed inputs without split kernels). Returns the cycle's edges (from, to, input) in order, or empty.
  struct CycleEdge {
    NodeIndex from, to;
    uint16_t input;
  };
  std::vector<CycleEdge> findCycle(uint32_t c, bool withDelayed) {
    auto allowed = [&](const Edge& e) {
      if (sccOf_[e.to] != c) return false;
      return e.flag == kEdgeNormal || (withDelayed && e.flag == kEdgeDelayed);
    };
    for (NodeIndex m : members(c)) color_[m] = 0;
    std::vector<DfsFrame>& st = dfs_;
    st.clear();
    for (NodeIndex root : members(c)) {
      if (color_[root] != 0) continue;
      st.push_back({root, succBegin_[root]});
      color_[root] = 1;
      while (!st.empty()) {
        DfsFrame& f = st.back();
        if (f.e < succBegin_[f.n + 1]) {
          const Edge& e = succ_[f.e++];
          if (!allowed(e)) continue;
          if (color_[e.to] == 1) {
            // Back edge f.n → e.to: the cycle is the stack from e.to up to f.n, closed by this edge.
            std::vector<CycleEdge> cyc;
            size_t k = st.size();
            while (k > 0 && st[k - 1].n != e.to) --k;
            // Each frame's cursor is one past the edge that pushed the next frame.
            for (size_t j = k; j < st.size(); ++j)
              cyc.push_back({st[j - 1].n, st[j].n, succ_[st[j - 1].e - 1].input});
            cyc.push_back({f.n, e.to, e.input});
            // Start at the lowest node index (source order), so messages do not depend on the DFS root.
            const auto lowest = std::min_element(cyc.begin(), cyc.end(),
                                                 [](const CycleEdge& x, const CycleEdge& y) { return x.from < y.from; });
            std::rotate(cyc.begin(), lowest, cyc.end());
            for (NodeIndex m : members(c)) color_[m] = 0;
            return cyc;
          }
          if (color_[e.to] == 0) {
            color_[e.to] = 1;
            st.push_back({e.to, succBegin_[e.to]});
          }
          continue;
        }
        color_[f.n] = 2;
        st.pop_back();
      }
    }
    return {};
  }

  std::string cycleText(const std::vector<CycleEdge>& cyc) const {
    std::string s;
    const size_t shown = std::min<size_t>(cyc.size(), 8);
    for (size_t i = 0; i < shown; ++i) s += label(cyc[i].from) + " → ";
    if (shown < cyc.size()) s += "… → ";
    s += label(cyc.front().from);
    return s;
  }

  void checkCycles(std::vector<std::pair<NodeIndex, uint16_t>>& inserts) {
    const auto numScc = static_cast<uint32_t>(sccBegin_.size() - 1);
    color_.assign(P().nodeCount(), 0);
    for (uint32_t c = 0; c < numScc; ++c) {
      if (!cyclic_[c]) continue;
      // Voice/global: a loop through a reducer would need every voice group and the global part to alternate per
      // sample.
      bool cross = false;
      const NodeIndex first = members(c).front();
      for (NodeIndex m : members(c))
        if (reducer_[m] || poly_[m] != poly_[first]) cross = true;
      if (cross) {
        res_.refusedLoops.emplace_back(members(c).begin(), members(c).end());  // BR.A
        report(first, ErrorCode::Unsupported,
               "feedback loop through " + label(first) +
                   " crosses the voice/global boundary (a voice reducer inside a loop); reduce outside the loop");
        continue;
      }
      // TMM.6: a loop runs at one rate; one through a rate converter would alternate rates within a sample.
      bool rates = false;
      for (NodeIndex m : members(c))
        if (conv_[m] || (nk_[m] == NK::Op && factor_[m] != factor_[first])) rates = true;
      if (rates) {
        res_.refusedLoops.emplace_back(members(c).begin(), members(c).end());  // BR.A
        report(first, ErrorCode::Unsupported,
               "feedback loop through " + label(first) +
                   " crosses the boundary of an oversample region; keep the whole loop inside the region or outside it");
        continue;
      }
      std::vector<CycleEdge> cyc = findCycle(c, false);
      bool delayedOnly = false;
      if (cyc.empty()) {
        cyc = findCycle(c, true);
        delayedOnly = true;
      }
      if (cyc.empty()) continue;
      // Report at the first named node of the cycle (best source position), else where the cycle closes.
      NodeIndex at = cyc.back().to;
      for (const CycleEdge& e : cyc)
        if (!P().nodeName(e.from).empty()) {
          at = e.from;
          break;
        }
      std::string what;
      if (!delayedOnly) {
        what = "delay-free feedback loop " + cycleText(cyc);
      } else {
        std::string via;
        for (const CycleEdge& e : cyc)
          if (edgeFlag(e.to, e.input) == kEdgeDelayed) {
            via = "input '" + std::string(P().inputName(e.to, e.input)) + "' of " + label(e.to);
            break;
          }
        what = "feedback loop " + cycleText(cyc) + " whose only delay is " + via +
               ", which has no split kernel for per-sample scheduling";
      }
      if (opt_.visualMode) {
        const CycleEdge& e = cyc.back();
        inserts.emplace_back(e.to, e.input);
        res_.schedule.warnings.push_back(
            makeDiag(e.to, ErrorCode::Type,
                     what + ": inserted a one-sample delay (z1) before input '" +
                         std::string(P().inputName(e.to, e.input)) + "' of " + label(e.to)));
      } else {
        report(at, ErrorCode::Type,
               what + (delayedOnly ? "; put a z1(…) into the loop"
                                   : " (a loop needs a z1 or a delay line, or a solve block for an implicit equation)"));
      }
    }
  }

  // Visual mode: a z1 in front of each (consumer, input); then the rates downstream are raised to audio where the
  // z1 made them so (a param-rate cycle becomes an audio-rate loop).
  void applyInserts(const std::vector<std::pair<NodeIndex, uint16_t>>& inserts) {
    if (!work_) {
      work_ = std::make_shared<TypedPatch>(*tp_);
      tp_ = work_.get();
    }
    TypedPatch& t = *work_;
    Patch& p = t.patch;
    static const AtomId z1Id = atomId("z1");
    std::vector<NodeIndex> raised;
    for (const auto& [consumer, input] : inserts) {
      WireIndex w = kNone;
      for (WireIndex i = 0; i < p.wireCount(); ++i)
        if (p.wire(i).to == PortRef{consumer, input}) w = i;
      if (w == kNone) continue;
      const PortRef from = p.wire(w).from;
      const PortType driverType = t.types[p.flatOutput(from.node, from.port)];
      p.disconnect(w);
      const NodeIndex z = p.addAtom(z1Id);
      t.types.resize(p.portCount());
      PortType out = driverType;
      out.rate = Rate::Audio;
      t.types[p.flatInput(z, 0)] = driverType;
      t.types[p.flatInput(z, 1)] = portType(Kind::Real, Rate::Const, Poly::Global, kWidthMono);
      t.types[p.flatOutput(z, 0)] = out;
      p.connect(from, PortRef{z, 0});
      p.connect(PortRef{z, 0}, PortRef{consumer, input});
      t.types[p.flatInput(consumer, input)] = out;
      t.stateKey.push_back(mix64(t.stateKey[consumer] ^ mix64(0x7A31u + input)));
      NodeOrigin o = consumer < t.origin.size() ? t.origin[consumer] : NodeOrigin{};
      o.what = NodeOrigin::What::Rewrite;
      t.origin.push_back(o);
      res_.schedule.insertedDelays.push_back({z, consumer, input});
      if (driverType.rate != Rate::Audio) raised.push_back(consumer);
    }
    // Rate propagation: pure kernel/structural atoms take the max of their input rates.
    if (raised.empty()) return;
    const Adjacency adj = p.adjacency();
    while (!raised.empty()) {
      const NodeIndex n = raised.back();
      raised.pop_back();
      const Node& nd = p.node(n);
      if (nd.kind != NodeKind::Atom) continue;
      const KernelMapping& m = kernelMapping(nd.atom);
      const bool pure = (m.lowering == Lowering::Kernel && dsp::kernelInfo(m.kernel).stateSize == 0) ||
                        m.lowering == Lowering::Structural;
      if (!pure) continue;
      Rate r = Rate::Const;
      for (uint32_t i = 0; i < nd.numInputs; ++i) r = std::max(r, t.types[p.flatInput(n, i)].rate);
      for (uint32_t o = 0; o < nd.numOutputs; ++o) {
        PortType& ot = t.types[p.flatOutput(n, o)];
        if (ot.rate >= r) continue;
        ot.rate = r;
        for (WireIndex w : adj.outgoing(n)) {
          const Wire& wr = p.wire(w);
          if (wr.from.port != o) continue;
          t.types[p.flatInput(wr.to.node, wr.to.port)].rate = r;
          raised.push_back(wr.to.node);
        }
      }
    }
  }

  // ---- cuts (FD.1) ---------------------------------------------------------------------------------------------
  // Which z1 / delay-line nodes of each feedback SCC are split (read … write): the CUTS. Every cycle must pass through
  // a cut, and the loop's sub-block is the smallest guaranteed tap age among its cut delay lines (1 with a cut z1), so
  // the cuts are chosen to make that as large as the graph allows: with T the largest age such that cutting every
  // delay line of age ≥ T leaves the SCC acyclic, exactly those are cut. Shorter delay lines (a diffuser's stage delays
  // of a few samples beside the main taps of an FDN) and the z1s (T1b.3: an FIR of z1 taps inside a comb's feedback)
  // then run as ordinary fused kernels inside the loop, in dependency order, and the loop runs in sub-blocks of T.
  // When no set of delay lines alone breaks every cycle (a z1 on a cycle of its own, a one-pole in the feedback), or
  // with a solve block in the SCC, everything is cut and the loop runs per sample.
  bool isZ1(NodeIndex n) const noexcept {
    const Node& nd = P().node(n);
    return nd.kind == NodeKind::Atom && kernelMapping(nd.atom).lowering == Lowering::Kernel &&
           kernelMapping(nd.atom).kernel == dsp::Atom::Z1;
  }

  // The guaranteed age, in frames, of the newest tap a delay line reads (≥ 1): what a loop cut there can run as one
  // sub-block. From the range of its time input (pq/graph/value_range.h: float32, the runtime's operations, never
  // optimistic), per channel, the smallest; evaluated exactly as the read kernel does (pq/dsp kernels_memory.cpp
  // delayTap: d = min(max(time, minimum), max frames); linear newest tap = ⌊d⌋, cubic ⌊d⌋ − 1 from 2 samples and
  // ⌊d⌋ = 1 below (its linear read), whole ⌊d + 0.5⌋, allpass ⌊d⌋ − 1 when the fraction is below 0.5, else ⌊d⌋). delay_fade reads as
  // cubic, with every head between values its time took (a glide) or at one (a fade's old head): the same bound.
  // `upper` (FD.1b): instead, the age its newest tap can reach (the range's high end; the ring's size when unknown), the
  // largest over the channels: above the guaranteed age, a bound taken while the loop runs can be longer than it.
  // `only`: of that one channel.
  uint32_t tapAge(NodeIndex m, bool upper = false, uint32_t only = kNone) {
    const dsp::Atom k = kernelMapping(P().node(m).atom).kernel;
    const bool cubic = k == dsp::Atom::DelayCubic || k == dsp::Atom::DelayFade;
    const float minD = k == dsp::Atom::DelayAllpass ? 1.5f : 1.0f;
    const float maxD = static_cast<float>(maxDelayFramesOf(m, 0, false));
    uint32_t best = upper ? 1u : kMaxSubBlock;
    for (uint32_t ch = 0; ch < width_[m]; ++ch) {
      if (only != kNone && ch != only) continue;
      const ValueRange vr = ranges_->input(m, 1, ch);
      const float lb = upper ? (vr.hi < maxD ? vr.hi : maxD) : vr.lo;  // (a NaN or +inf high end: the ring's size)
      float d = std::isfinite(lb) ? std::max(lb, minD) : minD;
      d = std::min(d, maxD);
      const float fl = std::floor(d);
      const float age = k == dsp::Atom::DelayWhole    ? std::floor(d + 0.5f)  // its one tap (float, as the kernel)
                        : k == dsp::Atom::DelayLinear ? fl
                        : cubic                     ? (fl >= 2.0f ? fl - 1.0f : fl)
                                                    : (d - fl < 0.5f ? fl - 1.0f : fl);
      const uint32_t a = !(age >= 1.0f) ? 1u : age > static_cast<float>(kMaxSubBlock) ? kMaxSubBlock
                                                                                      : static_cast<uint32_t>(age);
      best = upper ? std::max(best, a) : std::min(best, a);
    }
    if (opt_.maxLoopSubBlock > 0) best = std::min(best, opt_.maxLoopSubBlock);
    return best;
  }

  // Whether SCC c is acyclic once the split inputs of its nodes with key ≥ threshold are removed.
  bool acyclicCutting(uint32_t c, uint32_t threshold, const std::vector<uint32_t>& key) {
    auto kept = [&](const Edge& e) {
      return sccOf_[e.to] == c && !(e.flag == kEdgeSplit && key[e.to] >= threshold);
    };
    for (NodeIndex m : members(c)) itemDeg_[m] = 0;
    for (NodeIndex m : members(c))
      for (uint32_t e = succBegin_[m]; e < succBegin_[m + 1]; ++e)
        if (kept(succ_[e])) ++itemDeg_[succ_[e].to];
    std::vector<NodeIndex>& ready = cutReady_;
    ready.clear();
    for (NodeIndex m : members(c))
      if (itemDeg_[m] == 0) ready.push_back(m);
    size_t done = 0;
    while (!ready.empty()) {
      const NodeIndex m = ready.back();
      ready.pop_back();
      ++done;
      for (uint32_t e = succBegin_[m]; e < succBegin_[m + 1]; ++e)
        if (kept(succ_[e]) && --itemDeg_[succ_[e].to] == 0) ready.push_back(succ_[e].to);
    }
    return done == members(c).size();
  }

  // FD.1b: whether delay line m of feedback SCC c can be bounded while the loop runs (dsp::findDelayAge): a global
  // delay line whose every input but the cut one (its time; delay_fade's fade and mode) comes from outside the SCC, so
  // those values are complete for the block before the loop starts and nothing the loop computes can move a tap.
  // And only where that can give more than the compile-time age (a literal time, a param pinned by its range: never).
  bool runtimeBoundable(NodeIndex m, uint32_t c) {
    if (isZ1(m) || poly_[m] != Poly::Global) return false;
    bool more = false;
    for (uint32_t ch = 0; ch < width_[m] && !more; ++ch) more = tapAge(m, true, ch) > tapAge(m, false, ch);
    if (!more) return false;
    const Node& nd = P().node(m);
    for (uint32_t i = 0; i < nd.numInputs; ++i) {
      if (edgeFlag(m, i) == kEdgeSplit) continue;
      const NodeIndex d = driverNode(m, i);
      if (d != kNone && sccOf_[d] == c) return false;
    }
    return true;
  }

  // The largest threshold (a value of `key` among cand) such that cutting every candidate with key ≥ it leaves SCC c
  // acyclic. Cutting more (a lower threshold) never closes a cycle; the lowest (every candidate) is acyclic:
  // checkCycles left no delay-free cycle.
  uint32_t cutThreshold(uint32_t c, const std::vector<NodeIndex>& cand, const std::vector<uint32_t>& key,
                        std::vector<uint32_t>& keys) {
    keys.clear();
    for (NodeIndex m : cand) keys.push_back(key[m]);
    std::sort(keys.begin(), keys.end(), std::greater<>());
    keys.erase(std::unique(keys.begin(), keys.end()), keys.end());
    size_t lo = 0, hi = keys.size() - 1;
    while (lo < hi) {
      const size_t mid = lo + (hi - lo) / 2;
      if (acyclicCutting(c, keys[mid], key)) hi = mid;
      else lo = mid + 1;
    }
    return keys[lo];
  }

  void markSplits() {
    const uint32_t N = P().nodeCount();
    split_.assign(N, 0);
    rtCut_.assign(N, 0);
    rtKey_.assign(N, 0);
    // cutKey_: a z1 is 0, a delay line its tap age (≥ 1), for the nodes with a split input inside their feedback SCC.
    cutKey_.assign(N, 0);
    itemDeg_.assign(N + solves_.size(), 0);
    ValueRangeOptions ro;
    ro.sampleRate = opt_.sampleRate;
    ro.trustParamRanges = opt_.trustParamRanges;
    ranges_.emplace(*tp_, adj_, ro);
    const auto numScc = static_cast<uint32_t>(sccBegin_.size() - 1);
    std::vector<NodeIndex> cand;
    std::vector<uint32_t> keys;
    for (uint32_t c = 0; c < numScc; ++c) {
      if (!cyclic_[c]) continue;
      cand.clear();
      bool solve = false;
      for (NodeIndex m : members(c)) {
        if (nk_[m] == NK::Unknown || nk_[m] == NK::Equation) solve = true;
        for (uint32_t e = succBegin_[m]; e < succBegin_[m + 1]; ++e) {
          const Edge& ed = succ_[e];
          if (ed.flag != kEdgeSplit || sccOf_[ed.to] != c || split_[ed.to]) continue;
          split_[ed.to] = 1;  // every candidate; the ones below the threshold are cleared again
          cand.push_back(ed.to);
        }
      }
      for (NodeIndex m : cand) cutKey_[m] = isZ1(m) ? 0u : tapAge(m);
      uint32_t threshold = 0;
      if (!solve && !cand.empty()) threshold = cutThreshold(c, cand, cutKey_, keys);
      // FD.1b: the compile-time sub-block (threshold; 1 with a cut z1) is short. The delay lines that can be bounded
      // while the loop runs are then cut FIRST (keyed above every compile-time age), the longest-reaching of them
      // before the others (by the age their range allows: what is known of them at compile time), the rest by their
      // compile-time age as before. An FDN of Delay Taps (0 … 5 s) with a diffuser's stage delays (a few ms on a live
      // knob, or literal) is cut at the taps alone. Taken when that needs no z1 cut and the compile-time lines it still
      // cuts allow more frames than the threshold did.
      if (opt_.runtimeLoopBounds && opt_.maxLoopSubBlock != 1 && !solve && !cand.empty() && threshold < kSufficientSubBlock) {
        bool any = false;
        for (NodeIndex m : cand) {
          const bool rt = runtimeBoundable(m, c);
          rtKey_[m] = rt ? kMaxSubBlock + 1 + tapAge(m, true) : cutKey_[m];
          any = any || rt;
        }
        if (any) {
          const uint32_t tb = cutThreshold(c, cand, rtKey_, keys);
          uint32_t cap = kMaxSubBlock + 1;  // the smallest compile-time age among the other lines it cuts
          for (NodeIndex m : cand)
            if (rtKey_[m] >= tb && rtKey_[m] <= kMaxSubBlock) cap = std::min(cap, rtKey_[m]);
          if (tb >= 1 && cap > std::max<uint32_t>(threshold, 1)) {
            for (NodeIndex m : cand) {
              split_[m] = rtKey_[m] >= tb ? 1 : 0;
              rtCut_[m] = split_[m] && rtKey_[m] > kMaxSubBlock ? 1 : 0;
            }
            continue;
          }
        }
      }
      for (NodeIndex m : cand)
        if (cutKey_[m] < threshold) split_[m] = 0;
    }
  }

  // ---- solve blocks ---------------------------------------------------------------------------------------
  void checkSolves() {
    const uint32_t N = P().nodeCount();
    bodyOf_.assign(N, kNone);
    std::vector<uint8_t> fwd(N), bwd(N);
    std::vector<NodeIndex> queue;
    for (uint32_t s = 0; s < solves_.size(); ++s) {
      SolveInfo& si = solves_[s];
      if (si.unknowns.empty() && si.equations.empty()) continue;
      if (si.unknowns.empty() || si.unknowns.size() != si.equations.size()) {
        report(si.unknowns.empty() ? si.equations.front() : si.unknowns.front(), ErrorCode::InvalidArgument,
               "solve block #" + std::to_string(s) + " has " + std::to_string(si.unknowns.size()) +
                   " unknowns but " + std::to_string(si.equations.size()) + " equations");
        continue;
      }
      std::fill(fwd.begin(), fwd.end(), uint8_t{0});
      std::fill(bwd.begin(), bwd.end(), uint8_t{0});
      queue.assign(si.unknowns.begin(), si.unknowns.end());
      for (NodeIndex u : si.unknowns) fwd[u] = 1;
      while (!queue.empty()) {
        const NodeIndex n = queue.back();
        queue.pop_back();
        for (uint32_t e = succBegin_[n]; e < succBegin_[n + 1]; ++e) {
          const Edge& ed = succ_[e];
          if (ed.flag != kEdgeNormal || fwd[ed.to]) continue;
          fwd[ed.to] = 1;
          queue.push_back(ed.to);
        }
      }
      queue.assign(si.equations.begin(), si.equations.end());
      for (NodeIndex q : si.equations) bwd[q] = 1;
      while (!queue.empty()) {
        const NodeIndex n = queue.back();
        queue.pop_back();
        for (uint32_t i = 0; i < P().node(n).numInputs; ++i) {
          const NodeIndex d = driverNode(n, i);
          if (d == kNone || bwd[d] || edgeFlag(n, i) != kEdgeNormal) continue;
          bwd[d] = 1;
          queue.push_back(d);
        }
      }
      bool bad = false;
      for (NodeIndex u : si.unknowns)
        if (!bwd[u]) {
          report(u, ErrorCode::InvalidArgument,
                 "unknown " + label(u) + " is not read by any equation of its solve block (within the same sample)");
          bad = true;
        }
      for (NodeIndex q : si.equations)
        if (!fwd[q]) {
          report(q, ErrorCode::InvalidArgument,
                 "an equation of solve block #" + std::to_string(s) + " does not depend on any of its unknowns");
          bad = true;
        }
      if (bad) continue;
      si.body.clear();
      for (NodeIndex n = 0; n < N; ++n) {
        if (!fwd[n] || !bwd[n]) continue;
        if (bodyOf_[n] != kNone && bodyOf_[n] != s) {
          report(n, ErrorCode::InvalidArgument,
                 label(n) + " is part of two solve blocks (#" + std::to_string(bodyOf_[n]) + " and #" +
                     std::to_string(s) + "): solve them as one block");
          bad = true;
          continue;
        }
        bodyOf_[n] = s;
        si.body.push_back(n);
        if (nk_[n] == NK::Op && stateful_[n] && !split_[n])
          report(n, ErrorCode::InvalidArgument,
                 "stateful " + label(n) + " is inside the equations of solve block #" + std::to_string(s) +
                     " (it would advance once per Newton iteration); move it out of the equations");
        if (nk_[n] == NK::Op && reducer_[n])
          report(n, ErrorCode::Unsupported, "voice reducer " + label(n) + " inside a solve block");
      }
      for (NodeIndex u : si.unknowns) {
        const NodeIndex d = driverNode(u, 0);
        if (d != kNone && fwd[d] && bwd[d])
          report(u, ErrorCode::InvalidArgument,
                 "the initial guess of unknown " + label(u) + " depends on its own solve block");
      }
    }
  }

  // ---- stages, classes, sub-blocks ----------------------------------------------------------------------------
  bool isOpish(NodeIndex n) const noexcept { return nk_[n] == NK::Op || nk_[n] == NK::Unknown || nk_[n] == NK::Equation; }
  bool pluginNode(NodeIndex n) const noexcept { return P().node(n).kind == NodeKind::Atom && P().node(n).atom == atomPlugin_; }

  void assignStages() {
    const uint32_t N = P().nodeCount();
    const auto numScc = static_cast<uint32_t>(sccBegin_.size() - 1);
    sccStage_.assign(numScc, -1);
    sccClass_.assign(numScc, kItemFree);
    sccSub_.assign(numScc, 0);
    sccRt_.assign(numScc, 0);
    outStage_.assign(N, -1);
    ctl_.assign(N, 0);
    sccFree_.assign(numScc, 0);
    sccCone_.assign(numScc, 0);
    // FD.6: the SCCs that read a signal source (below), directly or through any input (a delayed one too: to a fixpoint).
    std::vector<uint8_t> signal(numScc, 0);
    for (bool changed = true; changed;) {
      changed = false;
      for (uint32_t c = numScc; c-- > 0;) {
        if (signal[c]) continue;
        for (NodeIndex m : members(c)) {
          if (signalSource(m)) signal[c] = 1;
          for (uint32_t i = 0; i < P().node(m).numInputs && !signal[c]; ++i)
            if (const NodeIndex u = driverNode(m, i); u != kNone && signal[sccOf_[u]]) signal[c] = 1;
        }
        changed = changed || signal[c];
      }
    }
    // Tarjan emits SCCs in reverse topological order.
    for (uint32_t c = numScc; c-- > 0;) {
      const auto mem = members(c);
      bool anyOp = false, anyNonFree = false;
      Poly py = Poly::Global;
      for (NodeIndex m : mem) {
        if (isOpish(m)) anyOp = true;
        if (nk_[m] != NK::Free) {
          anyNonFree = true;
          py = poly_[m];
        }
      }
      // Control: param/const rate, not stateful, and everything it reads (outside the SCC) is control too.
      bool ctl = true;
      int64_t stage = py == Poly::Voice ? 1 : 0;
      for (NodeIndex m : mem) {
        if (rate_[m] > Rate::Param) ctl = false;
        if (nk_[m] == NK::Op && stateful_[m]) ctl = false;
        for (uint32_t i = 0; i < P().node(m).numInputs; ++i) {
          const NodeIndex u = driverNode(m, i);
          if (u == kNone || sccOf_[u] == c) continue;
          if (!ctl_[u]) ctl = false;
          if (nk_[u] == NK::Free) continue;
          stage = std::max<int64_t>(stage, roundUpStage(outStage_[u], py));
        }
      }
      for (NodeIndex m : mem) ctl_[m] = ctl ? 1 : 0;
      if (!anyNonFree) {
        sccStage_[c] = -1;
        sccClass_[c] = kItemFree;
        continue;
      }
      sccStage_[c] = static_cast<int32_t>(stage);
      // AQ.25: what a hosted plugin gives is read by the next global stage (and by the voices of the one between), so that
      // what follows it can sleep: a segment's sources are values of EARLIER stages, looked at before its stage runs (a
      // plugin goes silent by its own rule).
      for (NodeIndex m : mem) outStage_[m] = static_cast<int32_t>(stage + (reducer_[m] || pluginNode(m) ? 1 : 0));
      if (!anyOp) sccClass_[c] = kItemFree;
      else if (ctl) sccClass_[c] = kItemControl;
      else if (cyclic_[c]) sccClass_[c] = kItemLoop;
      else sccClass_[c] = kItemBlock;
      if (sccClass_[c] == kItemLoop) sccSub_[c] = subBlockOf(c);
    }
    markFreeRunning(signal);
    markCones();
  }

  // DQ.1a: an item of a voice stage's Block / Loop class whose every member carries one cone's hint is that cone's.
  void markCones() {
    if (coneHint_.empty()) return;
    const auto numScc = static_cast<uint32_t>(sccBegin_.size() - 1);
    for (uint32_t c = 0; c < numScc; ++c) {
      if ((sccClass_[c] != kItemBlock && sccClass_[c] != kItemLoop) || sccStage_[c] < 0 || (sccStage_[c] & 1) == 0) continue;
      uint32_t cone = kNone;
      for (NodeIndex m : members(c)) {
        const uint32_t h = m < coneHint_.size() ? coneHint_[m] : 0;
        if (cone == kNone) cone = h;
        else if (cone != h) cone = 0;
      }
      sccCone_[c] = cone == kNone ? 0 : cone;
    }
  }

  // FD.6 (schedule.h "Order", free-running items): whether node n is a SIGNAL SOURCE — what a sleep segment assumes
  // silent (schedule.h "Sleep plan": root inputs, the engine's audio inputs, voice reducers). Params, constants, `sr`
  // and the transport are not. A wrong answer only moves ops between two regions of a stage, never changes a result.
  bool signalSource(NodeIndex n) const noexcept {
    const Node& nd = P().node(n);
    if (nd.kind == NodeKind::Input) return driverNode(n, 0) == kNone;  // (an `in` with a driver is an alias of it)
    if (reducer_[n]) return true;
    if (nd.kind != NodeKind::Atom) return false;
    if (kernelMapping(nd.atom).lowering != Lowering::Engine) return false;
    return atomSignature(nd.atom).category != AtomCategory::Transport;
  }

  // The FREE-RUNNING items: Block / Loop items of a global stage that read no signal source — an LFO's phasor and what
  // is computed from it, a noise source. Their state moves in silence, so the region they are in never sleeps, and a
  // region that does not sleep takes everything else in it along (a reverb's input path next to its modulation LFO:
  // then its loop cannot sleep either, its input no longer being provably silent). So in a stage that has both a
  // stateful free-running item and items that read a signal, the free-running ones are ordered first and get a Block /
  // Loop region of their own (order(), emit()). Every driver of a free-running item is free-running, Control or of an
  // earlier stage, so they are ready before anything that reads a signal. A stage without that mix is ordered as before.
  void markFreeRunning(const std::vector<uint8_t>& signal) {
    const auto numScc = static_cast<uint32_t>(sccBegin_.size() - 1);
    std::unordered_map<int32_t, uint8_t> mix;  // stage → bit 0: a stateful free-running item, bit 1: a signal item
    auto blockish = [&](uint32_t c) { return (sccClass_[c] == kItemBlock || sccClass_[c] == kItemLoop) && sccStage_[c] >= 0 && (sccStage_[c] & 1) == 0; };
    for (uint32_t c = 0; c < numScc; ++c) {
      if (!blockish(c)) continue;
      if (signal[c]) {
        mix[sccStage_[c]] |= 2;
        continue;
      }
      for (NodeIndex m : members(c))
        if (nk_[m] == NK::Op && stateful_[m]) mix[sccStage_[c]] |= 1;
    }
    for (uint32_t c = 0; c < numScc; ++c)
      if (blockish(c) && !signal[c] && mix[sccStage_[c]] == 3) sccFree_[c] = 1;
  }

  // Frames per loop iteration: 1 with any split z1 or a solve; else the smallest guaranteed tap age of the split
  // delay lines (tapAge; markSplits chose the cuts so that this is as large as the graph allows).
  // FD.1b: with delay lines bounded while the loop runs (rtCut_; sccRt_ is set), the compile-time lines only cap it.
  uint32_t subBlockOf(uint32_t c) {
    uint32_t sub = kMaxSubBlock;
    bool rt = false;
    for (NodeIndex m : members(c)) {
      if (nk_[m] == NK::Unknown || nk_[m] == NK::Equation) return 1;
      if (!split_[m]) continue;
      if (rtCut_[m]) {
        rt = true;
        continue;
      }
      if (cutKey_[m] == 0) return 1;  // a z1
      sub = std::min(sub, cutKey_[m]);
    }
    if (rt) {
      sccRt_[c] = 1;
      return opt_.maxLoopSubBlock > 0 ? std::min(sub, opt_.maxLoopSubBlock) : sub;
    }
    return sub == kMaxSubBlock ? 1 : sub;
  }

  // ---- order --------------------------------------------------------------------------------------------------
  // Ready SCCs are taken by (stage, class) and then most recently readied first: depth-first, so a value is
  // consumed soon after it is produced and few buffers are live. Block and loop items are one class here: preferring
  // every ready block item over any loop would pull independent branches forward past the loops that consume them.
  struct Ready {
    int32_t stage;
    uint32_t cls;
    uint32_t cone;    // DQ.1a: a voice cone's items after the stage's others, each cone's together
    uint32_t factor;  // TMM.6: higher first, so an oversample region's ops stay together (one region, few boundaries)
    uint32_t seq;
    uint32_t scc;
  };
  struct ReadyLess {  // priority_queue keeps the "largest" on top: invert for (stage, cls) min, factor max, seq max
    bool operator()(const Ready& a, const Ready& b) const noexcept {
      if (a.stage != b.stage) return a.stage > b.stage;
      if (a.cls != b.cls) return a.cls > b.cls;
      if (a.cone != b.cone) return a.cone > b.cone;
      if (a.factor != b.factor) return a.factor < b.factor;
      return a.seq < b.seq;
    }
  };
  uint16_t sccFactor(uint32_t c) const noexcept {
    if (sccClass_[c] == kItemControl || sccClass_[c] == kItemFree) return 1;
    return factor_[members(c).front()];
  }

  // OP.5: how generated code runs an item's ops (dsp::inlineForm; pq/jit/codegen.h "Fused runs" and "Chains"): inline,
  // frame by frame (a per-sample loop; a Block item of an element-wise atom, of a simple stateful atom in a voice
  // stage, of a global gain whose target and time are patterns), or as a kernel call. Items without ops and Control
  // items have none. Only the order depends on it: a wrong answer costs a split run, never a wrong result.
  static constexpr uint8_t kFormNone = 0, kFormInline = 1, kFormCall = 2;
  uint8_t formOf(uint32_t c) const {
    if (sccClass_[c] == kItemFree || sccClass_[c] == kItemControl) return kFormNone;
    if (sccClass_[c] == kItemLoop) return sccSub_[c] <= 1 && !sccRt_[c] ? kFormInline : kFormCall;
    const NodeIndex n = members(c).front();
    if (nk_[n] != NK::Op) return kFormNone;
    const Node& nd = P().node(n);
    if (nd.kind != NodeKind::Atom) return kFormCall;
    const KernelMapping& m = kernelMapping(nd.atom);
    if (m.lowering != Lowering::Kernel) return kFormCall;
    switch (dsp::inlineForm(m.kernel)) {
      case dsp::InlineForm::Elementwise: return kFormInline;
      case dsp::InlineForm::Stateful: return poly_[n] == Poly::Voice ? kFormInline : kFormCall;
      default: break;
    }
    if (poly_[n] == Poly::Global && (m.kernel == dsp::Atom::Gain || m.kernel == dsp::Atom::GainAdd)) {
      // The JIT's inline gain: g and tau (the kernel inputs after x) are patterns.
      const uint32_t kG = m.kernel == dsp::Atom::GainAdd ? 2u : 1u;
      for (uint32_t i = 0; i < nd.numInputs && !m.args.empty(); ++i) {
        const uint32_t ai = std::min<uint32_t>(i, static_cast<uint32_t>(m.args.size()) - 1);
        if (m.args[ai].use != ArgUse::Input && m.args[ai].use != ArgUse::InputSeconds) continue;
        const uint32_t k = m.args[ai].kernelInput + (i - ai);
        if (k != kG && k != kG + 1) continue;
        const NodeIndex u = driverNode(n, i);
        if (u != kNone && rate_[u] > Rate::Param) return kFormCall;
      }
      return kFormInline;
    }
    return kFormCall;
  }

  void order() {
    const uint32_t N = P().nodeCount();
    const auto numScc = static_cast<uint32_t>(sccBegin_.size() - 1);
    std::vector<uint32_t> indeg(numScc, 0);
    for (NodeIndex u = 0; u < N; ++u)
      for (uint32_t e = succBegin_[u]; e < succBegin_[u + 1]; ++e)
        if (sccOf_[succ_[e].to] != sccOf_[u]) ++indeg[sccOf_[succ_[e].to]];
    // OP.5 (schedule.h "Order"): two queues, the items generated code runs inline and the kernel calls. Between two
    // ready items of one (stage, class, factor) the order stays with the form of the last op item taken, so a
    // stage's inline items come in as few groups as its dependencies allow.
    std::priority_queue<Ready, std::vector<Ready>, ReadyLess> ready[2];
    uint32_t seq = 0;
    std::vector<uint8_t> form(numScc, kFormNone);
    for (uint32_t c = 0; c < numScc; ++c) form[c] = formOf(c);
    auto push = [&](uint32_t c) {
      // (FD.6: a stage's free-running items between its Control and its other Block / Loop items.)
      ready[form[c] == kFormCall ? 1 : 0].push(
          {sccStage_[c], 2 * std::min(sccClass_[c], kItemBlock) - sccFree_[c], sccCone_[c], sccFactor(c), seq++, c});
    };
    for (uint32_t c = numScc; c-- > 0;)
      if (indeg[c] == 0) push(c);
    sccOrder_.clear();
    sccOrder_.reserve(numScc);
    uint8_t cur = kFormCall;
    int32_t curStage = -2;
    while (!ready[0].empty() || !ready[1].empty()) {
      uint32_t q = ready[0].empty() ? 1u : 0u;
      const int32_t stage = ready[0].empty()   ? ready[1].top().stage
                            : ready[1].empty() ? ready[0].top().stage
                                               : std::min(ready[0].top().stage, ready[1].top().stage);
      if (stage != curStage) {  // a stage starts with the calls that are ready: what they give, every inline item can read
        curStage = stage;
        cur = kFormCall;
      }
      if (!ready[0].empty() && !ready[1].empty()) {
        const Ready& a = ready[0].top();
        const Ready& b = ready[1].top();
        if (a.stage != b.stage || a.cls != b.cls || a.cone != b.cone || a.factor != b.factor) q = ReadyLess{}(a, b) ? 1u : 0u;
        else if (form[a.scc] == kFormNone) q = a.seq > b.seq ? 0u : 1u;  // as one queue would
        else q = cur == kFormCall ? 1u : 0u;
      }
      const uint32_t c = ready[q].top().scc;
      ready[q].pop();
      if (form[c] != kFormNone) cur = form[c];
      sccOrder_.push_back(c);
      for (NodeIndex u : members(c))
        for (uint32_t e = succBegin_[u]; e < succBegin_[u + 1]; ++e) {
          const uint32_t d = sccOf_[succ_[e].to];
          if (d != c && --indeg[d] == 0) push(d);
        }
    }
    // Steps: nodes in order; cyclic SCCs expanded by their internal order (solve bodies contiguous).
    steps_.clear();
    steps_.reserve(N);
    itemMark_.assign(N + solves_.size(), 0);
    itemDeg_.assign(N + solves_.size(), 0);
    for (uint32_t c : sccOrder_) {
      if (!cyclic_[c]) {
        steps_.push_back({members(c).front(), c});
        continue;
      }
      internalOrder(c);
    }
  }

  uint32_t itemOf(NodeIndex n) const noexcept {
    return bodyOf_[n] != kNone ? P().nodeCount() + bodyOf_[n] : n;
  }

  // Kahn over the members of cyclic SCC c on same-sample edges (split and solve edges removed; the input edge of an
  // unsplit z1 or delay line is an ordinary dependency), solve bodies
  // contracted to one item; then each body in its own Kahn order (its unknowns first). Min node index first.
  void internalOrder(uint32_t c) {
    const uint32_t N = P().nodeCount();
    std::vector<uint32_t>& items = items_;
    items.clear();
    for (NodeIndex m : members(c)) {
      const uint32_t it = itemOf(m);
      if (!itemMark_[it]) {
        itemMark_[it] = 1;
        items.push_back(it);
      }
    }
    for (uint32_t it : items) itemMark_[it] = 0;
    auto kahn = [&](bool withDelayed) {
      auto inLoop = [&](const Edge& e) {
        return sccOf_[e.to] == c && (e.flag == kEdgeNormal || (withDelayed && e.flag == kEdgeDelayed) ||
                                     (e.flag == kEdgeSplit && !split_[e.to]));  // an unsplit z1 / delay line (markSplits)
      };
      for (uint32_t it : items) itemDeg_[it] = 0;
      for (NodeIndex m : members(c))
        for (uint32_t e = succBegin_[m]; e < succBegin_[m + 1]; ++e) {
          const Edge& ed = succ_[e];
          if (!inLoop(ed)) continue;
          const uint32_t a = itemOf(m), b = itemOf(ed.to);
          if (a != b) ++itemDeg_[b];
        }
      // Min-heap of ready items on a reused vector.
      std::vector<uint32_t>& heap = heap_;
      heap.clear();
      auto pushReady = [&](uint32_t it) {
        heap.push_back(it);
        std::push_heap(heap.begin(), heap.end(), std::greater<>());
      };
      for (uint32_t it : items)
        if (itemDeg_[it] == 0) pushReady(it);
      std::vector<uint32_t>& seq = seq_;
      seq.clear();
      auto release = [&](NodeIndex m) {
        for (uint32_t e = succBegin_[m]; e < succBegin_[m + 1]; ++e) {
          const Edge& ed = succ_[e];
          if (!inLoop(ed)) continue;
          const uint32_t a = itemOf(m), b = itemOf(ed.to);
          if (a != b && --itemDeg_[b] == 0) pushReady(b);
        }
      };
      while (!heap.empty()) {
        std::pop_heap(heap.begin(), heap.end(), std::greater<>());
        const uint32_t it = heap.back();
        heap.pop_back();
        seq.push_back(it);
        if (it < N) release(it);
        else
          for (NodeIndex m : solves_[it - N].body) release(m);
      }
      return seq.size();
    };
    const size_t done = kahn(true);
    const std::vector<uint32_t>& seq = seq_;  // kahn(false) below only runs on the error path
    if (done != items.size()) {
      // A cycle through a contracted solve body. Without the delayed inputs that have no split kernel it would be
      // schedulable: the loop's only delay is such an input (like checkCycles' second case, but through a solve).
      uint32_t solveIt = kNone;
      for (uint32_t it : items)
        if (it >= N && std::find(seq.begin(), seq.end(), it) == seq.end()) solveIt = it;
      if (kahn(false) == items.size()) {
        std::string via;
        for (NodeIndex m : members(c))
          for (uint32_t e = succBegin_[m]; e < succBegin_[m + 1] && via.empty(); ++e)
            if (succ_[e].flag == kEdgeDelayed && sccOf_[succ_[e].to] == c)
              via = "input '" + std::string(P().inputName(succ_[e].to, succ_[e].input)) + "' of " + label(succ_[e].to);
        const NodeIndex at = solveIt != kNone ? solves_[solveIt - N].unknowns.front() : members(c).front();
        report(at, ErrorCode::Type,
               "feedback loop through solve block #" + std::to_string(solveIt != kNone ? solveIt - N : 0) +
                   " whose only delay is " + via + ", which has no split kernel for per-sample scheduling; put a "
                   "z1(…) into the loop");
        return;
      }
      if (solveIt != kNone) {
        report(solves_[solveIt - N].unknowns.front(), ErrorCode::InvalidArgument,
               "solve block #" + std::to_string(solveIt - N) +
                   " and another solve block depend on each other within one sample: write them as one block");
        return;
      }
      report(members(c).front(), ErrorCode::Unknown, "scheduler: no order for the loop at " + label(members(c).front()));
      return;
    }
    for (uint32_t it : seq) {
      if (it < N) {
        steps_.push_back({it, c});
        continue;
      }
      SolveInfo& si = solves_[it - N];
      orderBody(si);
      for (NodeIndex m : si.body) steps_.push_back({m, c});
    }
  }

  void orderBody(SolveInfo& si) {
    const uint32_t s = static_cast<uint32_t>(&si - solves_.data());
    auto inBody = [&](const Edge& e) {
      return bodyOf_[e.to] == s && (e.flag == kEdgeNormal || e.flag == kEdgeDelayed);
    };
    for (NodeIndex m : si.body) itemDeg_[m] = 0;
    for (NodeIndex m : si.body)
      for (uint32_t e = succBegin_[m]; e < succBegin_[m + 1]; ++e)
        if (inBody(succ_[e])) ++itemDeg_[succ_[e].to];
    std::priority_queue<NodeIndex, std::vector<NodeIndex>, std::greater<>> ready;
    for (NodeIndex m : si.body)
      if (itemDeg_[m] == 0) ready.push(m);
    std::vector<NodeIndex> out;
    out.reserve(si.body.size());
    while (!ready.empty()) {
      const NodeIndex m = ready.top();
      ready.pop();
      out.push_back(m);
      for (uint32_t e = succBegin_[m]; e < succBegin_[m + 1]; ++e)
        if (inBody(succ_[e]) && --itemDeg_[succ_[e].to] == 0) ready.push(succ_[e].to);
    }
    si.body = std::move(out);
  }

  // ---- tables: params, root inputs ------------------------------------------------------------------------
  void assignTables() {
    const uint32_t N = P().nodeCount();
    paramSlot_.assign(N, kNone);
    inputOrdinal_.assign(N, kNone);
    uint32_t inputs = 0;
    for (NodeIndex n = 0; n < N; ++n) {
      const Node& nd = P().node(n);
      if (nd.kind == NodeKind::Input) inputOrdinal_[n] = inputs++;
      if (nd.kind != NodeKind::Param) continue;
      const ParamDecl& d = P().paramDecl(n);
      ParamSlot ps;
      ps.node = n;
      ps.key = tp_->stateKey[n];
      ps.kind = d.kind;
      ps.defaultValue = static_cast<float>(d.defaultValue.value());
      ps.hasRange = d.hasRange;
      if (d.hasRange) {
        ps.rangeMin = static_cast<float>(d.rangeMin.value());
        ps.rangeMax = static_cast<float>(d.rangeMax.value());
      }
      paramSlot_[n] = static_cast<uint32_t>(S().params.size());
      S().params.push_back(ps);
    }
  }

  // ---- values ---------------------------------------------------------------------------------------------
  Operand constOperand(float v, Kind k) {
    const uint64_t key = (static_cast<uint64_t>(k) << 32) | std::bit_cast<uint32_t>(v);
    const auto [it, inserted] = constIndex_.try_emplace(key, static_cast<uint32_t>(S().constants.size()));
    if (inserted) S().constants.push_back({v, k});
    return {Operand::Kind::Const, it->second};
  }
  Operand constOperandOf(double v, Kind k) {
    if (k == Kind::Bool) return constOperand(dsp::boolMask(v != 0.0), Kind::Bool);
    return constOperand(static_cast<float>(v), Kind::Real);
  }

  Operand newVal(bool pattern, uint8_t lanes, Poly poly, uint16_t factor = 1) {
    Val v;
    v.pattern = pattern;
    v.lanes = pattern ? uint8_t{8} : lanes;
    v.factor = pattern ? uint8_t{1} : static_cast<uint8_t>(factor);
    v.poly = poly;
    vals_.push_back(v);
    return {Operand::Kind::Buffer, static_cast<uint32_t>(vals_.size() - 1)};
  }

  Operand external(External e) {
    S().externals.push_back(e);
    return {Operand::Kind::External, static_cast<uint32_t>(S().externals.size() - 1)};
  }

  Operand outOperand(NodeIndex n, uint32_t o, uint32_t ch) {
    const uint32_t fo = P().flatOutput(n, o);
    const uint32_t base = outBase_[fo];
    if (base == kNone) {
      report(n, ErrorCode::Unknown, "scheduler: " + label(n) + " is read before it is computed");
      return {};
    }
    const uint32_t w = std::max<uint32_t>(1, tp_->types[fo].width);
    return outOps_[base + std::min(ch, w - 1)];
  }

  Operand defaultOperand(NodeIndex n, uint32_t i) {
    const Node& nd = P().node(n);
    if (nd.kind == NodeKind::Atom) {
      const AtomSignature& sig = atomSignature(nd.atom);
      const PortSpec& spec = sig.inputs[specIndex(sig, i)];
      const Kind k = tp_->inputType(n, i).kind == Kind::Bool ? Kind::Bool : Kind::Real;
      return constOperandOf(spec.defaultValue, k);
    }
    return constOperand(0.0f, Kind::Real);
  }

  Operand inputOperand(NodeIndex n, uint32_t i, uint32_t ch) {
    const WireIndex w = adj_.driver[P().flatInput(n, i)];
    if (w == kNone) return defaultOperand(n, i);
    const PortRef from = P().wire(w).from;
    return outOperand(from.node, from.port, ch);
  }

  void setOut(NodeIndex n, uint32_t o, std::span<const Operand> ops) {
    outBase_[P().flatOutput(n, o)] = static_cast<uint32_t>(outOps_.size());
    outOps_.insert(outOps_.end(), ops.begin(), ops.end());
  }

  // A constant-valued input (state init, resources): a literal, a default, or `sr`; else an error.
  bool constInput(NodeIndex n, uint32_t i, double& v, Unit* unit = nullptr) {
    Unit u = Unit::None;
    const bool known = constInputQuiet(n, i, v, u);  // (AU.1: one lookup, constInputQuiet's)
    if (unit) *unit = u;
    if (known) return true;
    report(n, ErrorCode::Type,
           "input '" + std::string(P().inputName(n, i)) + "' of " + label(n) +
               " must be a constant after optimisation (it sizes or selects state/tables)");
    return false;
  }

  void assignValues() {
    const Patch& p = P();
    outBase_.assign(p.portCount(), kNone);
    outOps_.clear();
    vals_.clear();
    std::vector<Operand> tmp;
    for (const Step& st : steps_) {
      const NodeIndex n = st.node;
      const Node& nd = p.node(n);
      const uint16_t w = width_[n];
      switch (nk_[n]) {
        case NK::Sink:
        case NK::Equation: break;
        case NK::Unknown: {
          tmp.clear();
          for (uint32_t ch = 0; ch < w; ++ch)
            tmp.push_back(newVal(ctl_[n] != 0, poly_[n] == Poly::Voice ? 8 : 1, poly_[n], factor_[n]));
          setOut(n, 0, tmp);
          break;
        }
        case NK::Free: {
          for (uint32_t o = 0; o < nd.numOutputs; ++o) {
            tmp.clear();
            const PortType& t = tp_->outputType(n, o);
            for (uint32_t ch = 0; ch < std::max<uint16_t>(1, t.width); ++ch) {
              switch (nd.kind) {
                case NodeKind::Const: {
                  const Constant& c = p.constant(n);
                  tmp.push_back(constOperandOf(c.value(), c.kind));
                  break;
                }
                case NodeKind::Param: tmp.push_back({Operand::Kind::Param, paramSlot_[n]}); break;
                case NodeKind::Input: {
                  External e;
                  e.source = External::Source::RootInput;
                  e.index = inputOrdinal_[n];
                  e.channel = static_cast<uint16_t>(ch);
                  e.rate = t.rate;
                  e.poly = t.poly;
                  e.node = n;
                  tmp.push_back(external(e));
                  break;
                }
                default: {  // engine source or sr
                  if (kernelMapping(nd.atom).lowering == Lowering::Constant) {
                    tmp.push_back(constOperandOf(opt_.sampleRate * factor_[n], Kind::Real));  // TMM.6: n·sr inside
                    break;
                  }
                  External e;
                  e.source = External::Source::Engine;
                  e.atom = nd.atom;
                  e.channel = static_cast<uint16_t>(ch);
                  e.rate = t.rate;
                  e.poly = t.poly;
                  e.node = n;
                  // T5.4: which clip slot the engine plays here; RT.2: which input slot a trackInput reads.
                  if (const std::string_view an = atomSignature(nd.atom).name; an == "clipPlayer" || an == "trackInput") {
                    double slot = 0.0;
                    Unit su = Unit::None;
                    if (constInputQuiet(n, 0, slot, su) && slot >= 0.0 && slot < 4294967295.0)
                      e.clip = static_cast<uint32_t>(slot);
                  }
                  tmp.push_back(external(e));
                  break;
                }
              }
            }
            setOut(n, o, tmp);
          }
          break;
        }
        case NK::Alias: {
          tmp.clear();
          const uint16_t ow = std::max<uint16_t>(1, tp_->outputType(n, 0).width);
          {
            const std::string_view name = nd.kind == NodeKind::Atom ? atomSignature(nd.atom).name : std::string_view{};
            if (name == "channel") {
              double idx = 0;
              if (!constInput(n, 1, idx)) return;
              const uint32_t xw = std::max<uint32_t>(1, tp_->inputType(n, 0).width);
              const uint32_t c = xw == 1 ? 0 : static_cast<uint32_t>(std::clamp(idx, 0.0, xw - 1.0));
              tmp.push_back(inputOperand(n, 0, c));
            } else if (name == "pack") {
              for (uint32_t i = 0; i < nd.numInputs; ++i) {
                const uint32_t iw = std::max<uint32_t>(1, tp_->inputType(n, i).width);
                for (uint32_t c = 0; c < iw; ++c) tmp.push_back(inputOperand(n, i, c));
              }
              tmp.resize(ow, tmp.empty() ? constOperand(0.0f, Kind::Real) : tmp.back());
            } else {  // `in` with a default, a reducer of a global value: the input as is
              for (uint32_t c = 0; c < ow; ++c) tmp.push_back(inputOperand(n, 0, c));
            }
          }
          setOut(n, 0, tmp);
          break;
        }
        case NK::Op: {
          if (reducer_[n]) {
            tmp.clear();
            const uint16_t ow = std::max<uint16_t>(1, tp_->outputType(n, 0).width);
            for (uint32_t c = 0; c < ow; ++c) tmp.push_back(newVal(ctl_[n] != 0, 1, Poly::Global));
            setOut(n, 0, tmp);
            break;
          }
          for (uint32_t o = 0; o < nd.numOutputs; ++o) {
            tmp.clear();
            const uint16_t ow = std::max<uint16_t>(1, tp_->outputType(n, o).width);
            for (uint32_t c = 0; c < ow; ++c)
              tmp.push_back(newVal(ctl_[n] != 0, poly_[n] == Poly::Voice ? 8 : 1, poly_[n], outFactor(n)));
            setOut(n, o, tmp);
          }
          break;
        }
      }
      if (!res_.ok()) return;
    }
  }

  // TMM.6: samples per frame of node n's output values: its region's factor, but the base rate out of a down
  // converter (an up converter's output is its region's).
  uint16_t outFactor(NodeIndex n) const noexcept { return conv_[n] == kConvDown ? uint16_t{1} : factor_[n]; }
  uint16_t valFactor(const Operand& o) const noexcept {
    return o.kind == Operand::Kind::Buffer && !vals_[o.index].pattern ? vals_[o.index].factor : uint16_t{1};
  }

  // ---- live channels (FD.5; schedule.h "Live channels") ----------------------------------------------------
  // The operand op (n, ch) reads through input i (the channel inputOperand gives it), without reporting: kind None
  // when nothing computed drives it.
  Operand readOperand(NodeIndex n, uint32_t i, uint32_t ch) const {
    const WireIndex w = adj_.driver[P().flatInput(n, i)];
    if (w == kNone) return {};
    const PortRef from = P().wire(w).from;
    const uint32_t fo = P().flatOutput(from.node, from.port);
    const uint32_t base = outBase_[fo];
    if (base == kNone) return {};
    const uint32_t fw = std::max<uint32_t>(1, tp_->types[fo].width);
    return outOps_[base + std::min(ch, fw - 1)];
  }
  bool liveChannel(NodeIndex n, uint32_t ch) const noexcept { return (chLive_[n] >> (ch & 63u) & 1u) != 0; }

  // Which channels of every op node something reads. Op (n, ch) reads channel ch (or the one channel of a mono
  // value) of each input, and pack / channel are aliases, so channels are independent through element-wise code:
  // a channel nothing reads — no sink, send, tap, probe or solve block, directly or through other ops — is not
  // emitted (no op, no state). A node none of whose channels is read is left whole (optimise() removes such nodes;
  // an unoptimised patch is scheduled as before).
  void markLiveChannels() {
    const Patch& p = P();
    const uint32_t nn = p.nodeCount();
    chLive_.assign(nn, 0);
    std::vector<std::pair<NodeIndex, uint16_t>> owner(vals_.size(), {kNone, uint16_t{0}});
    bool wide = false;
    for (NodeIndex n = 0; n < nn; ++n) {
      if (nk_[n] != NK::Op) continue;
      wide = wide || width_[n] > 1;
      for (uint32_t o = 0; o < p.node(n).numOutputs; ++o) {
        const uint32_t fo = p.flatOutput(n, o);
        if (outBase_[fo] == kNone) continue;
        const uint32_t ow = std::max<uint32_t>(1, tp_->types[fo].width);
        for (uint32_t c = 0; c < ow; ++c)
          if (const Operand& v = outOps_[outBase_[fo] + c]; v.kind == Operand::Kind::Buffer)
            owner[v.index] = {n, static_cast<uint16_t>(std::min<uint32_t>(c, width_[n] ? width_[n] - 1u : 0u))};
      }
    }
    auto all = [&](NodeIndex n) { return width_[n] >= 64 ? ~uint64_t{0} : (uint64_t{1} << std::max<uint16_t>(1, width_[n])) - 1; };
    if (!wide) {  // nothing has a second channel: every op is its node
      for (NodeIndex n = 0; n < nn; ++n)
        if (nk_[n] == NK::Op) chLive_[n] = all(n);
      return;
    }
    std::vector<std::pair<NodeIndex, uint16_t>> todo;
    auto mark = [&](const Operand& v) {
      if (v.kind != Operand::Kind::Buffer) return;
      const auto [n, c] = owner[v.index];
      if (n == kNone || liveChannel(n, c)) return;
      chLive_[n] |= uint64_t{1} << c;
      todo.emplace_back(n, c);
    };
    auto markNode = [&](NodeIndex n) {
      for (uint32_t c = 0; c < std::max<uint16_t>(1, width_[n]); ++c)
        if (!liveChannel(n, c)) {
          chLive_[n] |= uint64_t{1} << c;
          todo.emplace_back(n, static_cast<uint16_t>(c));
        }
    };
    auto drain = [&] {
      while (!todo.empty()) {
        const auto [n, c] = todo.back();
        todo.pop_back();
        for (uint32_t i = 0; i < p.node(n).numInputs; ++i) mark(readOperand(n, i, c));
      }
    };
    for (NodeIndex n = 0; n < nn; ++n) {
      const Node& nd = p.node(n);
      switch (nk_[n]) {
        case NK::Sink:
        case NK::Equation:
        case NK::Unknown: {  // read by the engine / the solver: every channel of every input
          uint32_t w = std::max<uint16_t>(1, width_[n]);
          for (uint32_t i = 0; i < nd.numInputs; ++i) w = std::max<uint32_t>(w, tp_->inputType(n, i).width);
          for (uint32_t i = 0; i < nd.numInputs; ++i)
            for (uint32_t c = 0; c < w; ++c) mark(readOperand(n, i, c));
          break;
        }
        case NK::Op:
          if (bodyOf_[n] != kNone || nd.numOutputs == 0 || reducer_[n] ||
              (nd.kind == NodeKind::Atom && (atomSignature(nd.atom).has(atom_flags::kSideEffect) ||
                                             kernelMapping(nd.atom).lowering == Lowering::Engine)))
            markNode(n);
          break;
        default: break;
      }
    }
    for (const ProbePoint& pp : opt_.probes) {
      if (pp.node == kNone || pp.node >= nn || pp.output >= p.node(pp.node).numOutputs) continue;
      const uint32_t fo = p.flatOutput(pp.node, pp.output);
      if (outBase_[fo] == kNone) continue;
      const uint32_t fw = std::max<uint32_t>(1, tp_->types[fo].width);
      mark(outOps_[outBase_[fo] + std::min<uint32_t>(pp.channel, fw - 1)]);
    }
    drain();
    for (NodeIndex n = 0; n < nn; ++n)
      if (nk_[n] == NK::Op && chLive_[n] == 0) {
        markNode(n);
        drain();
      }
  }

  // ---- broadcasts (global audio → voice ops) -------------------------------------------------------------
  bool isPatternLike(const Operand& o) const noexcept {
    switch (o.kind) {
      case Operand::Kind::Param:
      case Operand::Kind::Const: return true;
      case Operand::Kind::External: return S_const().externals[o.index].rate <= Rate::Param;
      case Operand::Kind::Buffer: return vals_[o.index].pattern;
      default: return false;
    }
  }
  const Schedule& S_const() const noexcept { return res_.schedule; }

  bool isGlobalBlock(const Operand& o) const noexcept {
    if (o.kind == Operand::Kind::External) {
      const External& e = S_const().externals[o.index];
      return e.rate == Rate::Audio && e.poly == Poly::Global;
    }
    if (o.kind == Operand::Kind::Buffer) return !vals_[o.index].pattern && vals_[o.index].lanes == 1;
    return false;
  }

  void collectBroadcasts() {
    needs_.clear();
    auto need = [&](uint32_t stage, const Operand& o) {
      if (!isGlobalBlock(o)) return;
      auto& v = needs_[stage];
      if (std::find(v.begin(), v.end(), o) == v.end()) v.push_back(o);
    };
    for (const Step& st : steps_) {
      const NodeIndex n = st.node;
      const uint32_t cls = sccClass_[st.scc];
      if (cls < kItemBlock || poly_[n] != Poly::Voice) continue;
      const auto stage = static_cast<uint32_t>(sccStage_[st.scc]);
      const Node& nd = P().node(n);
      if (nk_[n] == NK::Op || nk_[n] == NK::Equation) {
        for (uint32_t i = 0; i < nd.numInputs; ++i)
          for (uint32_t ch = 0; ch < width_[n]; ++ch)
            if (nk_[n] != NK::Op || liveChannel(n, ch)) need(stage, inputOperand(n, i, ch));
      } else if (nk_[n] == NK::Unknown && driverNode(n, 0) != kNone) {
        for (uint32_t ch = 0; ch < width_[n]; ++ch) need(stage, inputOperand(n, 0, ch));
      }
    }
  }

  // ---- emission -----------------------------------------------------------------------------------------------
  // `runtime` (FD.1b): a loop with run-time bounds is a region of its own (its bounds read values that must be
  // complete before the region starts, and it runs at its own pace).
  void openRegion(uint32_t stage, RegionKind kind, uint32_t sub, uint16_t factor = 1, bool runtime = false) {
    Schedule& s = S();
    if (kind == RegionKind::Control) factor = 1;
    const bool alone = runtime || regionRt_ || closeRegion_;  // (FD.6: or emit() asked for a region boundary here)
    regionRt_ = runtime;
    closeRegion_ = false;
    if (!s.regions.empty() && !alone) {
      const Region& r = s.regions.back();
      if (r.stage == stage && r.kind == kind && r.subBlock == sub && r.factor == factor) return;
    }
    if (s.stages.empty() || s.stages.back().index != stage) {
      if ((stage & 1) && !broadcastDone_.count(stage)) {
        broadcastDone_.insert({stage, uint8_t{1}});
        emitBroadcasts(stage);
        if (!s.regions.empty() && !alone) {
          const Region& r = s.regions.back();
          if (r.stage == stage && r.kind == kind && r.subBlock == sub && r.factor == factor) return;
        }
      }
      if (s.stages.empty() || s.stages.back().index != stage) {
        Stage sg;
        sg.poly = (stage & 1) ? Poly::Voice : Poly::Global;
        sg.index = stage;
        sg.firstRegion = static_cast<uint32_t>(s.regions.size());
        sg.firstOp = static_cast<uint32_t>(s.ops.size());
        s.stages.push_back(sg);
      }
    }
    Region r;
    r.kind = kind;
    r.poly = (stage & 1) ? Poly::Voice : Poly::Global;
    r.stage = stage;
    r.firstOp = static_cast<uint32_t>(s.ops.size());
    r.subBlock = sub;
    r.factor = factor;
    r.firstSolve = static_cast<uint32_t>(s.solves.size());
    s.regions.push_back(r);
    regionStage_.push_back(static_cast<uint32_t>(s.stages.size() - 1));
  }

  void emitBroadcasts(uint32_t voiceStage) {
    auto it = needs_.find(voiceStage);
    if (it == needs_.end() || it->second.empty()) return;
    // One region per factor: a broadcast copies frames · factor samples (TMM.6: a global value of an oversample
    // region read by its voice ops).
    std::vector<uint16_t> factors;
    for (const Operand& o : it->second)
      if (std::find(factors.begin(), factors.end(), valFactor(o)) == factors.end()) factors.push_back(valFactor(o));
    for (const uint16_t f : factors) {
      openRegion(voiceStage - 1, RegionKind::Block, 0, f);
      for (const Operand& o : it->second) {
        if (valFactor(o) != f || broadcastOf_.count(operandKey(o))) continue;
        const Operand out = newVal(false, 8, Poly::Global, f);
        Op op;
        op.kind = OpKind::Broadcast;
        op.lanes = 8;
        op.node = o.kind == Operand::Kind::External ? S().externals[o.index].node
                  : o.kind == Operand::Kind::Buffer   ? vals_[o.index].node
                                                      : kNone;
        pushOp(op, {&o, 1}, {&out, 1});
        broadcastOf_[operandKey(o)] = out;
      }
    }
  }

  uint32_t curRegion() const noexcept { return static_cast<uint32_t>(S_const().regions.size() - 1); }

  void use(const Operand& o, uint32_t pos, bool after = false) {
    if (o.kind == Operand::Kind::Buffer) uses_.push_back({o.index, pos, curRegion(), curSolve_, after});
  }

  uint32_t pushOp(Op op, std::span<const Operand> ins, std::span<const Operand> outs) {
    Schedule& s = S();
    const auto pos = static_cast<uint32_t>(s.ops.size());
    op.firstOperand = static_cast<uint32_t>(s.operands.size());
    op.numIn = static_cast<uint16_t>(ins.size());
    op.numOut = static_cast<uint16_t>(outs.size());
    s.operands.insert(s.operands.end(), ins.begin(), ins.end());
    s.operands.insert(s.operands.end(), outs.begin(), outs.end());
    s.ops.push_back(op);
    for (const Operand& o : ins) use(o, pos);
    for (const Operand& o : outs)
      if (o.kind == Operand::Kind::Buffer && vals_[o.index].def == kNone) {
        vals_[o.index].def = pos;
        vals_[o.index].defStage = s.regions.back().stage;
        vals_[o.index].node = op.node;
      }
    return pos;
  }

  // An operand for an input of an op with `lanes` lanes in the current region: Spl (pattern) or Blk, with a fill
  // (pattern → block) when the kernel input cannot be Spl, or the broadcast copy of a global block for a voice op.
  Operand adapt(const Operand& o, uint8_t lanes, bool control, bool splOk, bool& spl, NodeIndex node) {
    spl = false;
    if (control) return o;
    if (isPatternLike(o)) {
      if (splOk) {
        spl = true;
        return o;
      }
      const Operand out = newVal(false, lanes, lanes == 8 ? Poly::Voice : Poly::Global, S().regions.back().factor);
      Op f;
      f.kind = OpKind::Kernel;
      f.kernel = dsp::Atom::Const;
      f.lanes = lanes;
      f.splMask = 1;
      f.node = node;
      pushOp(f, {&o, 1}, {&out, 1});
      return out;
    }
    if (lanes == 8 && isGlobalBlock(o)) {
      auto it = broadcastOf_.find(operandKey(o));
      if (it == broadcastOf_.end()) {
        report(node, ErrorCode::Unknown, "scheduler: missing broadcast for an input of " + label(node));
        return o;
      }
      return it->second;
    }
    return o;
  }

  uint32_t stateEntry(NodeIndex n, uint16_t ch, StateTag tag, uint32_t size, const dsp::StateInit& init, Poly arena) {
    PendingState ps{tp_->stateKey[n], ch, arena, tag, size, init, n};
    pending_.push_back(ps);
    return static_cast<uint32_t>(pending_.size() - 1);
  }

  // Kernel atom node n: one op per channel (a read now and a write queued for the loop's end when split).
  void emitKernel(NodeIndex n, bool control) {
    const Node& nd = P().node(n);
    const KernelMapping& m = kernelMapping(nd.atom);
    const dsp::KernelInfo& info = dsp::kernelInfo(m.kernel);
    const uint8_t lanes = control || poly_[n] == Poly::Voice ? 8 : 1;
    const bool isSplit = split_[n] != 0;
    // Registry inputs → kernel inputs (in kernel order) / init / resource.
    kins_.clear();
    double seed = 0, maxDelay = 0, z1Init = 0;
    double winTime = 0, winOp = 0;  // DY.1: window's consumed consts
    Unit winUnit = Unit::None;
    uint32_t resource = kNone;
    for (uint32_t i = 0; i < nd.numInputs; ++i) {
      if (m.args.empty()) break;
      const uint32_t ai = std::min<uint32_t>(i, static_cast<uint32_t>(m.args.size()) - 1);
      const ArgMap& a = m.args[ai];
      switch (a.use) {
        case ArgUse::Input:
        case ArgUse::InputSeconds: kins_.push_back({i, a.kernelInput + (i - ai)}); break;
        case ArgUse::Resource: {
          double v = 0;
          if (!constInput(n, i, v)) return;
          resource = v >= 0 && v < 4294967295.0 ? static_cast<uint32_t>(v) : 0;
          break;
        }
        case ArgUse::InitSeed:
          if (!constInput(n, i, seed)) return;
          break;
        case ArgUse::InitMaxDelaySeconds:
          if (!constInput(n, i, maxDelay)) return;  // reports a non-constant `max`
          break;
        case ArgUse::InitZ1:
          if (!constInput(n, i, z1Init)) return;
          break;
        case ArgUse::Consumed: {  // DY.1 (kernel_map.h): window time / op; latency time (folded by optimise())
          double v = 0;
          Unit u = Unit::None;
          if (!constInput(n, i, v, &u)) return;
          if (m.kernel == dsp::Atom::Window) {
            if (i == 1) {
              winTime = v;
              winUnit = u;
            } else {
              winOp = v;
            }
          } else if (v != 0.0) {
            report(n, ErrorCode::InvalidArgument,
                   "the time of " + label(n) +
                       " was not folded into its frames: optimise() needs the sample rate (OptimiseOptions::sampleRate)");
            return;
          }
          break;
        }
      }
    }
    std::sort(kins_.begin(), kins_.end(), [](const KIn& a, const KIn& b) { return a.k < b.k; });
    if (m.kernel == dsp::Atom::TraceTap && kins_.size() > dsp::kTraceTapMaxChannels) {  // MX.7a: its Spl mask's bits
      report(n, ErrorCode::Unsupported,
             label(n) + " takes at most " + std::to_string(dsp::kTraceTapMaxChannels) + " signals");
      return;
    }
    // A split read takes every kernel input but x (registry input 0). Built once per node: every channel's read
    // op needs the same list (M1 review H2: compacting kins_ in place inside the channel loop gave channel 1 and
    // up the inputs (time, time)).
    kreads_.clear();
    if (isSplit)
      for (const KIn& k : kins_)
        if (k.reg != 0) kreads_.push_back(k);
    for (uint32_t ch = 0; ch < width_[n]; ++ch) {
      if (!liveChannel(n, ch)) continue;  // FD.5: nothing reads this channel (markLiveChannels)
      uint32_t stateIdx = kNone;
      if (info.stateSize > 0) {
        dsp::StateInit init;
        init.sampleRate = opt_.sampleRate * factor_[n];  // TMM.6: an oversample region's rate
        init.lanes = lanes;
        if (m.kernel == dsp::Atom::DelayLinear || m.kernel == dsp::Atom::DelayCubic ||
            m.kernel == dsp::Atom::DelayAllpass || m.kernel == dsp::Atom::DelayWhole || m.kernel == dsp::Atom::DelayFade) {
          init.maxDelayFrames = maxDelayFramesOf(n, ch, m.kernel == dsp::Atom::DelayWhole);
          // A delay ring is at most dsp::kMaxDelayRingBytes (M1 review H3: a larger `max` overflowed the state
          // size and the kernel wrote out of bounds). Rejected here, never clamped silently.
          const uint32_t limit = dsp::maxDelayFramesLimit(lanes);
          if (init.maxDelayFrames == kNone || init.maxDelayFrames > limit) {
            char minutes[32];
            std::snprintf(minutes, sizeof minutes, "%.1f", static_cast<double>(limit) / opt_.sampleRate / 60.0);
            report(n, ErrorCode::InvalidArgument,
                   "the maximum delay of " + label(n) + " must be between 0 and " + std::to_string(limit) +
                       " samples (" + minutes + " min at " + std::to_string(static_cast<int64_t>(opt_.sampleRate)) +
                       " Hz) for a " + (lanes == 8 ? "voice" : "mono") + " delay line, whose ring is at most 1 GiB");
            return;
          }
        }
        if (m.kernel == dsp::Atom::Svf) init.svfSections = svfSectionsOf(n);  // EQ.1b: the state its consts need
        if (m.kernel == dsp::Atom::Window) {
          // DY.1: L = max(1, round(time · sr)) at the node's rate (an `smp` literal: that many frames); op 0 / 1 / 2.
          const double frames = winUnit == Unit::smp ? std::round(winTime) : std::round(winTime * init.sampleRate);
          const uint32_t limit = dsp::windowFramesLimit(lanes);
          if (!(frames <= static_cast<double>(limit))) {
            report(n, ErrorCode::InvalidArgument,
                   "the time of " + label(n) + " must be at most " + std::to_string(limit) + " samples for a " +
                       (lanes == 8 ? "voice" : "mono") + " window");
            return;
          }
          init.windowFrames = frames >= 1.0 ? static_cast<uint32_t>(frames) : 1u;
          init.windowOp = winOp == 1.0 ? 1u : winOp == 2.0 ? 2u : 0u;
        }
        if (m.kernel == dsp::Atom::Noise || m.kernel == dsp::Atom::NoiseStep)  // NZ.1: noise_step has no seed const
          init.seed = static_cast<uint32_t>(mix64(tp_->stateKey[n] ^ mix64(ch))) +
                      static_cast<uint32_t>(static_cast<int64_t>(seed));
        if (m.kernel == dsp::Atom::Z1)
          init.z1Init = tp_->outputType(n, 0).kind == Kind::Bool ? dsp::boolMask(z1Init != 0.0)
                                                                 : static_cast<float>(z1Init);
        StateTag tag;
        tag.kernel = static_cast<uint16_t>(m.kernel);
        tag.lanes = lanes;
        tag.factor = static_cast<uint8_t>(factor_[n]);
        tag.extra = m.kernel == dsp::Atom::Svf      ? init.svfSections
                    : m.kernel == dsp::Atom::Window ? init.windowFrames << 2 | init.windowOp  // DY.1: a new op is new state
                                                    : init.maxDelayFrames;
        // ≤ sizeof(DelayState) + kMaxDelayRingBytes after the check above, so it fits the uint32 entry size.
        stateIdx = stateEntry(n, static_cast<uint16_t>(ch), tag, static_cast<uint32_t>(dsp::stateBytes(m.kernel, init)), init,
                              lanes == 8 ? Poly::Voice : Poly::Global);
      }
      outs_.clear();
      for (uint32_t o = 0; o < nd.numOutputs; ++o) outs_.push_back(outOperand(n, o, ch));
      Op op;
      op.kind = OpKind::Kernel;
      op.atom = nd.atom;
      op.lanes = lanes;
      op.channel = static_cast<uint16_t>(ch);
      op.node = n;
      if (!isSplit) {
        op.kernel = m.kernel;
        op.state = stateIdx;
        op.resource = info.resource != dsp::Resource::None ? resource : kNone;
        pushKernelOp(op, kins_, outs_, control);
        continue;
      }
      // Split: read now (z1: no input; delay: its time input), write (input x) at the end of the loop body.
      op.kernel = readKernel(m.kernel);
      op.state = stateIdx;
      pushKernelOp(op, kreads_, outs_, control);
      op.kernel = writeKernel(m.kernel);
      writes_.push_back(op);
    }
  }

  // An op whose inputs are the given registry inputs of op.node (in kernel order): adapts each operand (Spl/Blk,
  // fill, broadcast), sets the Spl mask and checks that the kernel exists.
  void pushKernelOp(Op op, std::span<const KIn> which, std::span<const Operand> outs, bool control) {
    const dsp::KernelInfo& ki = dsp::kernelInfo(op.kernel);
    const size_t mark = insStack_.size();
    uint32_t mask = 0;
    for (uint32_t j = 0; j < which.size(); ++j) {
      const bool splOk = ki.variadicIn || (((ki.splSpecMask | ki.splRequired) >> j) & 1u) != 0;
      bool spl = false;
      const Operand o = adapt(inputOperand(op.node, which[j].reg, op.channel), op.lanes, control, splOk, spl, op.node);
      insStack_.push_back(o);
      if (spl) mask |= 1u << j;
    }
    op.splMask = mask;
    if (dsp::findKernel(op.kernel, op.lanes, mask) == nullptr)
      report(op.node, ErrorCode::Unsupported,
             "no " + std::string(ki.name) + " kernel for " + std::to_string(op.lanes) + " lanes with Spl mask " +
                 std::to_string(mask) + " (" + label(op.node) + ")");
    pushOp(op, std::span<const Operand>(insStack_.data() + mark, insStack_.size() - mark), outs);
    insStack_.resize(mark);
  }

  // The split writes of the loop just emitted (input: registry input 0, x).
  void emitWrites() {
    static constexpr KIn kX[] = {{0, 0}};
    for (const Op& w : writes_) pushKernelOp(w, kX, {}, false);
    writes_.clear();
  }

  // MX.15: a line whose `max` is 0 (unset) and whose time is ONE known value — a constant, every channel the same range
  // [t, t] (pq/graph/value_range.h, after optimise() folded `sr`: the Math module's delay of n samples, n / sr seconds) —
  // gets a ring of exactly that time: ⌈t⌉ frames (t in samples once durations are lowered; else t · sr). Anything else
  // with max 0 keeps the minimum ring (the kernel clamps the read to it).
  // BR22.I `perChannel` (delay_whole: a Matrix's stage delays): `channel`'s ring holds the longest time ITS time input can
  // take, where that is known and below `max`: a Matrix's lanes take 1, 1/2, 1/3 … 1/17 of the Smear, and every line of
  // a Reverb at 8x otherwise wrote its way through the ring of the longest (8 MB in 32 lines, out of the caches). The
  // kernel's clamp to `max` never acted on such a time, so the output is the same bits.
  uint32_t maxDelayFramesOf(NodeIndex n, uint32_t channel, bool perChannel) {
    double v = 0;
    Unit u = Unit::None;
    // T6.2: a `latency` node runs the delay line's kernel at time = frames (samples): its ring is ceil(frames); the
    // frames must be a constant (kNone: reported).
    static const AtomId latencyAtom = atomId("latency");
    if (P().node(n).atom == latencyAtom) {
      if (!constInputQuiet(n, 1, v, u)) return kNone;
      const double frames = std::ceil(std::max(v, 1.0));
      return frames >= 0 && frames <= static_cast<double>(1u << 30) ? static_cast<uint32_t>(frames) : kNone;
    }
    const uint32_t maxInput = 2;
    if (!constInputQuiet(n, maxInput, v, u)) return 0;
    if (!(v > 0.0) && ranges_) {
      double t = 0.0;
      for (uint32_t ch = 0; ch < std::max<uint32_t>(width_[n], 1u); ++ch) {
        const ValueRange r = ranges_->input(n, 1, ch);
        if (!(r.lo == r.hi) || !std::isfinite(r.hi) || !(r.hi > 0.0f)) return 0;
        t = std::max(t, static_cast<double>(r.hi));
      }
      const double frames = std::ceil(tp_->durationsInSamples ? t : t * opt_.sampleRate * factor_[n]);
      return frames > static_cast<double>(1u << 30) ? kNone : static_cast<uint32_t>(frames);
    }
    const double frames = u == Unit::smp ? std::ceil(v) : std::ceil(v * opt_.sampleRate * factor_[n]);
    if (!(frames >= 0) || frames > static_cast<double>(1u << 30)) return kNone;
    if (perChannel && ranges_) {
      const ValueRange r = ranges_->input(n, 1, channel);
      const double hi = r.lo < r.hi ? r.hi : std::numeric_limits<double>::infinity();  // (+inf: unknown, or one value)
      const double longest = std::ceil(tp_->durationsInSamples ? hi : hi * opt_.sampleRate * factor_[n]);
      if (longest < frames) {
        // Only where the ring gets smaller (its frames are a power of two): the size is in the state's tag, and a line
        // that keeps `max` keeps its contents when its range comes or goes (a lane or a cable on the Smear, its curve).
        dsp::StateInit all, own;
        all.lanes = own.lanes = 1;
        all.maxDelayFrames = static_cast<uint32_t>(frames);
        own.maxDelayFrames = static_cast<uint32_t>(std::max(longest, 1.0));
        if (dsp::stateBytes(dsp::Atom::DelayWhole, own) < dsp::stateBytes(dsp::Atom::DelayWhole, all)) return own.maxDelayFrames;
      }
    }
    return static_cast<uint32_t>(frames);
  }

  // EQ.1b: the sections an svf's state holds: svfSectionCount of its mode / stages consts (the kernel's rounding and
  // clamps, svfParamsFromInputs), or the most (64) when one is not a known constant.
  uint32_t svfSectionsOf(NodeIndex n) const {
    double mode = 0, stages = 0;
    Unit u = Unit::None;
    if (!constInputQuiet(n, 4, mode, u) || !constInputQuiet(n, 5, stages, u)) return dsp::kSvfMaxStages;
    const dsp::SvfParams p = dsp::svfParamsFromInputs(1000.0f, 1.0f, 1.0f, static_cast<float>(mode),
                                                      static_cast<float>(stages), 0.0f, opt_.sampleRate);
    return dsp::svfSectionCount(p.mode, p.stages);
  }

  bool constInputQuiet(NodeIndex n, uint32_t i, double& v, Unit& u) const {
    const WireIndex w = adj_.driver[P().flatInput(n, i)];
    u = Unit::None;
    if (w == kNone) {
      const AtomSignature& sig = atomSignature(P().node(n).atom);
      v = sig.inputs[specIndex(sig, i)].defaultValue;
      return true;
    }
    const NodeIndex d = P().wire(w).from.node;
    if (P().node(d).kind == NodeKind::Const) {
      v = P().constant(d).value();
      u = P().constant(d).unit;
      return true;
    }
    if (P().node(d).kind == NodeKind::Atom && kernelMapping(P().node(d).atom).lowering == Lowering::Constant) {
      v = opt_.sampleRate * factor_[d];
      return true;
    }
    return false;
  }

  void emitNode(NodeIndex n, bool control) {
    if (nk_[n] != NK::Op) return;
    const Node& nd = P().node(n);
    if (factor_[n] > 1 && !control && (reducer_[n] || kernelMapping(nd.atom).lowering == Lowering::Engine)) {
      report(n, ErrorCode::Unsupported, label(n) + " cannot run inside an oversample region (infer() keeps it outside)");
      return;
    }
    if (reducer_[n]) {
      for (uint32_t ch = 0; ch < width_[n]; ++ch) {
        // AQ.21 (audit jit-5): a per-voice pack may hold a track-level channel: its broadcast copy, as any voice op reads
        // it (the raw block was refused by both backends, and with it every later compile of the project).
        bool spl = false;
        const Operand in = adapt(inputOperand(n, 0, ch), 8, control, true, spl, n);
        const Operand out = outOperand(n, 0, ch);
        Op op;
        op.kind = OpKind::Reduce;
        op.atom = nd.atom;
        op.lanes = 8;
        op.channel = static_cast<uint16_t>(ch);
        op.splMask = isPatternLike(in) && !control ? 1u : 0u;
        op.node = n;
        op.valueKind = tp_->inputType(n, 0).kind == Kind::Bool ? Kind::Bool : Kind::Real;
        pushOp(op, {&in, 1}, {&out, 1});
        reduceVals_.push_back(out.index);
      }
      return;
    }
    if (kernelMapping(nd.atom).lowering == Lowering::Engine && nd.atom == atomPlugin_) {  // VP.4
      emitPlugin(n);
      return;
    }
    if (kernelMapping(nd.atom).lowering == Lowering::Engine) {  // send
      double bus = 0;
      if (nd.numInputs > 1 && !constInput(n, 1, bus)) return;
      for (uint32_t ch = 0; ch < width_[n]; ++ch) {
        bool spl = false;
        const Operand in = adapt(inputOperand(n, 0, ch), poly_[n] == Poly::Voice ? 8 : 1, control, true, spl, n);
        Op op;
        op.kind = OpKind::Send;
        op.atom = nd.atom;
        op.lanes = poly_[n] == Poly::Voice ? 8 : 1;
        op.channel = static_cast<uint16_t>(ch);
        op.splMask = isPatternLike(in) ? 1u : 0u;
        op.resource = bus >= 0 && bus < 4294967295.0 ? static_cast<uint32_t>(bus) : 0;
        op.node = n;
        pushOp(op, {&in, 1}, {});
      }
      return;
    }
    emitKernel(n, control);
  }

  // VP.4: one Plugin op for the whole node: operands = main in (2 channels) + sidechain (2) + the exposed params'
  // triples (id hi, id lo, value) → the output's channels. Global, outside loops: the plugin runs once per block.
  void emitPlugin(NodeIndex n) {
    const Node& nd = P().node(n);
    const Region& reg = S().regions.back();
    bool voiceIn = false;
    for (uint32_t i = 0; i < nd.numInputs; ++i) voiceIn = voiceIn || tp_->inputType(n, i).poly == Poly::Voice;
    if (voiceIn || poly_[n] == Poly::Voice || reg.poly == Poly::Voice) {
      report(n, ErrorCode::Unsupported, label(n) + ": a plugin cannot run per voice");
      return;
    }
    if (reg.kind == RegionKind::Loop || bodyOf_[n] != kNone) {
      report(n, ErrorCode::Unsupported, label(n) + ": a plugin cannot run inside a delay-free feedback loop");
      return;
    }
    double slot = 0;
    if (!constInput(n, 0, slot)) return;
    for (uint32_t i = 4; i < nd.numInputs; i += 3) {
      double hi = 0, lo = 0;
      if (i + 2 >= nd.numInputs || !constInput(n, i, hi) || !constInput(n, i + 1, lo)) {
        report(n, ErrorCode::InvalidArgument, label(n) + ": plugin params come as (id hi, id lo, value) with const ids");
        return;
      }
    }
    std::vector<Operand> ins, outs;
    for (uint32_t ch = 0; ch < 2; ++ch) ins.push_back(inputOperand(n, 2, ch));
    for (uint32_t ch = 0; ch < 2; ++ch) ins.push_back(inputOperand(n, 3, ch));
    for (uint32_t i = 4; i < nd.numInputs; ++i) ins.push_back(inputOperand(n, i, 0));
    const uint32_t w = std::max<uint32_t>(1, width_[n]);
    for (uint32_t ch = 0; ch < w; ++ch) outs.push_back(outOperand(n, 0, ch));
    Op op;
    op.kind = OpKind::Plugin;
    op.atom = nd.atom;
    op.lanes = 1;
    for (uint32_t k = 0; k < ins.size() && k < 32; ++k)
      if (isPatternLike(ins[k])) op.splMask |= 1u << k;
    op.resource = slot >= 0 && slot < 4294967295.0 ? static_cast<uint32_t>(slot) : kNone;
    op.node = n;
    pushOp(op, ins, outs);
  }

  void emitSolve(uint32_t s, bool control) {
    Schedule& sch = S();
    SolveInfo& si = solves_[s];
    SolveBlock sb;
    sb.solve = s;
    sb.iterations = P().solves()[s].iterations;
    sb.region = curRegion();
    sb.firstOp = static_cast<uint32_t>(sch.ops.size());
    sb.firstUnknown = static_cast<uint32_t>(sch.unknowns.size());
    sb.firstEquation = static_cast<uint32_t>(sch.equations.size());
    const auto solveIdx = static_cast<uint32_t>(sch.solves.size());
    sch.solves.push_back(sb);
    ++sch.regions.back().numSolves;
    curSolve_ = solveIdx;
    for (NodeIndex u : si.unknowns) {
      for (uint32_t ch = 0; ch < width_[u]; ++ch) {
        SolveUnknown su;
        su.node = u;
        su.channel = static_cast<uint16_t>(ch);
        su.value = outOperand(u, 0, ch);
        if (su.value.kind == Operand::Kind::Buffer) {
          vals_[su.value.index].def = sb.firstOp;
          vals_[su.value.index].defStage = sch.regions.back().stage;
        }
        if (driverNode(u, 0) != kNone) {
          bool spl = false;
          su.init = adapt(inputOperand(u, 0, ch), poly_[u] == Poly::Voice ? 8 : 1, control, true, spl, u);
          use(su.init, sb.firstOp);
        } else {
          StateTag tag;
          tag.kernel = StateTag::kSolveGuess;
          tag.lanes = poly_[u] == Poly::Voice ? 8 : 1;
          dsp::StateInit init;
          init.sampleRate = opt_.sampleRate * factor_[u];
          init.lanes = tag.lanes;
          su.state = stateEntry(u, static_cast<uint16_t>(ch), tag, dsp::kStateAlign, init,
                                tag.lanes == 8 ? Poly::Voice : Poly::Global);
        }
        sch.unknowns.push_back(su);
      }
    }
    // Body ops (unknowns and equations have none). Split reads in a body only read state; writes go to the loop end.
    for (NodeIndex m : si.body)
      if (nk_[m] == NK::Op) emitNode(m, control);
    SolveBlock& b = sch.solves[solveIdx];
    b.numOps = static_cast<uint32_t>(sch.ops.size()) - b.firstOp;
    const uint32_t end = b.numOps ? b.firstOp + b.numOps - 1 : b.firstOp;
    for (NodeIndex q : si.equations) {
      for (uint32_t ch = 0; ch < width_[q]; ++ch) {
        SolveEquation se;
        se.node = q;
        se.channel = static_cast<uint16_t>(ch);
        bool spl = false;
        const uint8_t lanes = poly_[q] == Poly::Voice ? 8 : 1;
        se.lhs = adapt(inputOperand(q, 0, ch), lanes, control, true, spl, q);
        se.rhs = adapt(inputOperand(q, 1, ch), lanes, control, true, spl, q);
        // The solver reads both sides after the body has run (residuals), not inside it.
        use(se.lhs, end, true);
        use(se.rhs, end, true);
        sch.equations.push_back(se);
      }
    }
    // The unknowns are written by the solver before every body evaluation and read back after it (the next
    // evaluation's guess, the perturbed Jacobian columns): no body op may overwrite one, even at its last read.
    for (uint32_t k = b.firstUnknown; k < sch.unknowns.size(); ++k) use(sch.unknowns[k].value, end, true);
    b.numUnknowns = static_cast<uint32_t>(sch.unknowns.size()) - b.firstUnknown;
    b.numEquations = static_cast<uint32_t>(sch.equations.size()) - b.firstEquation;
    curSolve_ = kNone;
  }

  void emit() {
    Schedule& sch = S();
    sch.ops.reserve(steps_.size() + steps_.size() / 4);
    sch.operands.reserve(steps_.size() * 3);
    uses_.reserve(steps_.size() * 2);
    pending_.reserve(steps_.size() / 2);
    size_t i = 0;
    while (i < steps_.size()) {
      const uint32_t c = steps_[i].scc;
      size_t j = i;
      while (j < steps_.size() && steps_[j].scc == c) ++j;
      const uint32_t cls = sccClass_[c];
      if (cls == kItemFree) {
        i = j;
        continue;
      }
      const auto stage = static_cast<uint32_t>(sccStage_[c]);
      const RegionKind kind = cls == kItemControl ? RegionKind::Control
                              : cls == kItemLoop  ? RegionKind::Loop
                                                  : RegionKind::Block;
      // FD.6: free-running items and the rest of the stage never share a region (markFreeRunning).
      if (sccFree_[c] != regionFree_ && !S().regions.empty() && S().regions.back().stage == stage) closeRegion_ = true;
      regionFree_ = sccFree_[c];
      // DQ.1a: a voice cone's items and the rest of the stage never share a region.
      if (sccCone_[c] != regionCone_ && !S().regions.empty() && S().regions.back().stage == stage) closeRegion_ = true;
      regionCone_ = sccCone_[c];
      // AQ.25: a hosted plugin's op is a region of its own: its region never sleeps, what is before it does.
      const bool plugin = pluginNode(steps_[i].node);
      if ((plugin || regionPlugin_) && !S().regions.empty() && S().regions.back().stage == stage) closeRegion_ = true;
      regionPlugin_ = plugin;
      openRegion(stage, kind, kind == RegionKind::Loop ? sccSub_[c] : 0, sccFactor(c), kind == RegionKind::Loop && sccRt_[c]);
      if (kind == RegionKind::Loop && sccRt_[c]) S().regions.back().numBounds = 1;  // marked; filled by loopBounds()
      const bool control = kind == RegionKind::Control;
      for (size_t k = i; k < j; ++k) {
        const NodeIndex n = steps_[k].node;
        if (bodyOf_[n] != kNone) {
          // The whole body is emitted at its first node; skip the rest of it.
          const uint32_t s = bodyOf_[n];
          emitSolve(s, control);
          k += solves_[s].body.size() - 1;
          continue;
        }
        emitNode(n, control);
        if (!res_.ok()) return;
      }
      emitWrites();
      if (!res_.ok()) return;
      i = j;
    }
  }

  // FD.1b: the read ops a run-time bounded region asks for their tap age (after the ramps renumbered the ops and the
  // buffers are physical). A bound reads its op's inputs for the whole block before the region runs, so none of them
  // may be written inside it (true by construction: runtimeBoundable, a region of its own; checked on the buffers).
  // A region that fails the check, or has no such read op left (dead channels), runs per sample.
  void loopBounds() {
    Schedule& s = S();
    for (Region& reg : s.regions) {
      if (reg.numBounds == 0) continue;
      reg.firstBound = static_cast<uint32_t>(s.loopBounds.size());
      reg.numBounds = 0;
      bool ok = reg.kind == RegionKind::Loop && reg.poly == Poly::Global && reg.numSolves == 0;
      std::unordered_set<uint32_t> written;
      for (uint32_t i = reg.firstOp; i < reg.firstOp + reg.numOps; ++i)
        for (const Operand& o : s.outputsOf(s.ops[i]))
          if (o.kind == Operand::Kind::Buffer) written.insert(o.index);
      for (uint32_t i = reg.firstOp; i < reg.firstOp + reg.numOps && ok; ++i) {
        const Op& op = s.ops[i];
        if (op.kind != OpKind::Kernel || op.node == kNone || !rtCut_[op.node] || dsp::findDelayAge(op.kernel) == nullptr) continue;
        if (op.lanes != 1 || op.state == kNone) ok = false;
        for (uint32_t j = 0; j < op.numIn && ok; ++j) {
          const Operand& o = s.operands[op.firstOperand + j];
          if (o.kind == Operand::Kind::Buffer && written.count(o.index)) ok = false;
          const uint32_t r = s.rampOf.empty() ? kNone : s.rampOf[op.firstOperand + j];
          if (r != kNone && s.ramps[r].out.kind == Operand::Kind::Buffer && written.count(s.ramps[r].out.index)) ok = false;
        }
        s.loopBounds.push_back({i, 0});
      }
      reg.numBounds = static_cast<uint32_t>(s.loopBounds.size()) - reg.firstBound;
      if (!ok || reg.numBounds == 0) {
        s.loopBounds.resize(reg.firstBound);
        reg.firstBound = reg.numBounds = 0;
        reg.subBlock = 1;
      }
    }
  }

  void finishStructure() {
    Schedule& s = S();
    const auto numOps = static_cast<uint32_t>(s.ops.size());
    for (size_t r = 0; r < s.regions.size(); ++r) {
      const uint32_t end = r + 1 < s.regions.size() ? s.regions[r + 1].firstOp : numOps;
      s.regions[r].numOps = end - s.regions[r].firstOp;
    }
    for (size_t g = 0; g < s.stages.size(); ++g) {
      const uint32_t endR = g + 1 < s.stages.size() ? s.stages[g + 1].firstRegion : static_cast<uint32_t>(s.regions.size());
      s.stages[g].numRegions = endR - s.stages[g].firstRegion;
      const uint32_t endO = g + 1 < s.stages.size() ? s.stages[g + 1].firstOp : numOps;
      s.stages[g].numOps = endO - s.stages[g].firstOp;
    }
    // Reducer accumulators are initialised before their stage's group loop.
    for (uint32_t v : reduceVals_) {
      const uint32_t st = vals_[v].def;
      // Find the stage containing the reduce op.
      for (const Stage& sg : s.stages)
        if (st >= sg.firstOp && st < sg.firstOp + sg.numOps) {
          vals_[v].def = sg.firstOp;
          break;
        }
    }
  }

  void outputs() {
    Schedule& s = S();
    for (NodeIndex n = 0; n < P().nodeCount(); ++n) {
      if (nk_[n] != NK::Sink) continue;
      const Node& nd = P().node(n);
      if (nd.numInputs == 0 || adj_.driver[P().flatInput(n, 0)] == kNone) continue;
      const uint16_t w = std::max<uint16_t>(1, tp_->inputType(n, 0).width);
      for (uint32_t ch = 0; ch < w; ++ch) {
        OutputRef o;
        o.node = n;
        o.isExport = nd.kind == NodeKind::Export;
        o.channel = static_cast<uint16_t>(ch);
        o.value = inputOperand(n, 0, ch);
        if (valFactor(o.value) != 1) report(n, ErrorCode::Unknown, "scheduler: " + label(n) + " reads an oversampled value");
        o.poly = tp_->inputType(n, 0).poly;
        if (o.poly == Poly::Voice) {
          if (o.value.kind == Operand::Kind::Buffer && (vals_[o.value.index].defStage & 1)) {
            o.stage = vals_[o.value.index].defStage;
          } else {
            o.stage = lastVoiceStage();
          }
        }
        s.outputs.push_back(o);
      }
    }
    probes();
  }

  // T4.5: the operand of each probed value (pq/graph/inspect.h). Liveness is extended in allocateBuffers.
  void probes() {
    Schedule& s = S();
    for (const ProbePoint& pp : opt_.probes) {
      if (pp.node == kNone || pp.node >= P().nodeCount() || pp.output >= P().node(pp.node).numOutputs) continue;
      const uint32_t fo = P().flatOutput(pp.node, pp.output);
      if (outBase_[fo] == kNone) continue;  // never computed (a sink has no outputs; dead code is gone)
      ProbeRef r;
      r.id = pp.id;
      r.voiceSum = pp.voiceSum;
      r.kind = tp_->types[fo].kind == Kind::Bool ? Kind::Bool : Kind::Real;
      r.value = outOperand(pp.node, pp.output, pp.channel);
      if (valFactor(r.value) != 1) continue;  // TMM.6: a value inside an oversample region is not probed
      switch (r.value.kind) {
        case Operand::Kind::Buffer: {
          const Val& v = vals_[r.value.index];
          r.poly = v.poly;
          if (v.def != kNone)
            for (uint32_t ri = 0; ri < s.regions.size(); ++ri)
              if (v.def >= s.regions[ri].firstOp && v.def < s.regions[ri].firstOp + s.regions[ri].numOps) {
                r.region = ri;
                break;
              }
          if (r.poly == Poly::Voice) {
            for (uint32_t k = 0; k < s.stages.size(); ++k)
              if (s.stages[k].index == v.defStage) r.stage = k;
          }
          break;
        }
        case Operand::Kind::External: r.poly = s.externals[r.value.index].poly; break;
        case Operand::Kind::Param:
        case Operand::Kind::Const: r.poly = Poly::Global; break;
        default: continue;
      }
      if (r.poly == Poly::Voice && r.stage == kNone) {
        // An engine voice source (voice.hz …): read at the last voice stage there is (none: no voice runs, no probe).
        for (uint32_t k = static_cast<uint32_t>(s.stages.size()); k-- > 0;)
          if (s.stages[k].poly == Poly::Voice) {
            r.stage = k;
            break;
          }
        if (r.stage == kNone) continue;
      }
      s.probes.push_back(r);
    }
  }

  uint32_t lastVoiceStage() {
    Schedule& s = S();
    for (size_t g = s.stages.size(); g-- > 0;)
      if (s.stages[g].poly == Poly::Voice) return s.stages[g].index;
    // No voice stage: add an empty one at the end (the engine reads voice externals there).
    Stage sg;
    sg.poly = Poly::Voice;
    sg.index = s.stages.empty() ? 1 : s.stages.back().index + 1;  // the last stage is global (even) here
    sg.firstRegion = static_cast<uint32_t>(s.regions.size());
    sg.firstOp = static_cast<uint32_t>(s.ops.size());
    s.stages.push_back(sg);
    return sg.index;
  }

  // ---- uniform branches (TX.uniform-branch; schedule.h "Uniform branches") ---------------------------------------
  // One pass over the ops in reverse order (every reader of a value comes after its writer): an op's guard is the
  // innermost guard that covers all its readers (a branch's select reading it through input 1 / 2 counts as that
  // side), kNone when one of them is outside its region, not an op (outputs, probes, ramps, solves) or when the op
  // itself must run (state, a resource, no outputs, not in a Block region). Selects of uniform conditions become
  // branches as they are met, so an outer branch (later in op order) gets the lower index. Branches that guard
  // nothing are dropped. Values are still virtual here (vals_ indices); nothing else of the schedule changes.
  void uniformBranches() {
    Schedule& s = S();
    s.branches.clear();
    s.guardOf.clear();
    if (!opt_.uniformBranches) return;
    const auto numOps = static_cast<uint32_t>(s.ops.size());
    std::vector<uint32_t> regionOfOp(numOps, kNone);
    for (uint32_t r = 0; r < s.regions.size(); ++r)
      for (uint32_t i = s.regions[r].firstOp; i < s.regions[r].firstOp + s.regions[r].numOps && i < numOps; ++i)
        regionOfOp[i] = r;
    auto inBlock = [&](uint32_t i) {
      const uint32_t r = regionOfOp[i];
      return r != kNone && s.regions[r].kind == RegionKind::Block && s.regions[r].numSolves == 0;
    };
    // A select of a block-uniform condition: a pattern defined before its region, not ramped.
    auto uniformSelect = [&](uint32_t i) {
      const Op& op = s.ops[i];
      if (op.kind != OpKind::Kernel || op.kernel != dsp::Atom::Select || op.numIn != 3 || op.numOut != 1) return false;
      if (!inBlock(i) || (op.splMask & 1u) == 0) return false;
      if (!s.rampOf.empty() && s.rampOf[op.firstOperand] != kNone) return false;
      const Operand& c = s.operands[op.firstOperand];
      if (!isPatternLike(c)) return false;
      if (c.kind == Operand::Kind::Buffer &&
          (vals_[c.index].def == kNone || vals_[c.index].def >= s.regions[regionOfOp[i]].firstOp))
        return false;
      // Both sides patterns: nothing of this region to skip.
      return (op.splMask & 6u) != 6u;
    };
    // Readers of each value (op, input) and the values something other than an op reads.
    std::vector<uint32_t> firstReader(vals_.size() + 1, 0);
    for (uint32_t i = 0; i < numOps; ++i)
      for (const Operand& o : s.inputs(s.ops[i]))
        if (o.kind == Operand::Kind::Buffer) ++firstReader[o.index + 1];
    for (size_t v = 0; v < vals_.size(); ++v) firstReader[v + 1] += firstReader[v];
    std::vector<std::pair<uint32_t, uint32_t>> readers(firstReader.back());
    {
      std::vector<uint32_t> fill(firstReader.begin(), firstReader.end() - 1);
      for (uint32_t i = 0; i < numOps; ++i) {
        const Op& op = s.ops[i];
        for (uint32_t j = 0; j < op.numIn; ++j) {
          const Operand& o = s.operands[op.firstOperand + j];
          if (o.kind == Operand::Kind::Buffer) readers[fill[o.index]++] = {i, j};
        }
      }
    }
    std::vector<uint8_t> pinned(vals_.size(), 0);
    auto pin = [&](const Operand& o) {
      if (o.kind == Operand::Kind::Buffer && o.index < pinned.size()) pinned[o.index] = 1;
    };
    for (const OutputRef& o : s.outputs) pin(o.value);
    for (const ProbeRef& p : s.probes) pin(p.value);
    for (const Ramp& r : s.ramps) pin(r.source);
    for (const SolveUnknown& u : s.unknowns) pin(u.value), pin(u.init);
    for (const SolveEquation& e : s.equations) pin(e.lhs), pin(e.rhs);
    for (const Use& u : uses_)
      if (u.after || u.solve != kNone) pinned[u.val] = 1;
    for (uint32_t v : reduceVals_) pinned[v] = 1;
    // Guards: 2·b + side; parent and depth per branch.
    std::vector<uint32_t> guard(numOps, kNone), branchOfOp(numOps, kNone), depth;  // depth per branch (of its sides)
    std::vector<Branch> br;
    auto parentOf = [&](uint32_t g) { return br[g >> 1].parent; };
    auto depthOf = [&](uint32_t g) { return g == kNone ? 0u : depth[g >> 1]; };
    auto lca = [&](uint32_t a, uint32_t b) {
      uint32_t da = depthOf(a), db = depthOf(b);
      while (da > db) a = parentOf(a), --da;
      while (db > da) b = parentOf(b), --db;
      while (a != b) a = parentOf(a), b = parentOf(b);
      return a;
    };
    for (uint32_t i = numOps; i-- > 0;) {
      const Op& op = s.ops[i];
      const bool eligible = op.kind == OpKind::Kernel && op.state == kNone && op.resource == kNone && op.numOut > 0 &&
                            inBlock(i);
      if (eligible) {
        uint32_t g = kNone;
        bool any = false, root = false;
        for (const Operand& o : s.outputsOf(op)) {
          if (o.kind != Operand::Kind::Buffer || pinned[o.index]) {
            root = true;
            break;
          }
          for (uint32_t k = firstReader[o.index]; k < firstReader[o.index + 1] && !root; ++k) {
            const auto [r, j] = readers[k];
            if (r <= i || regionOfOp[r] != regionOfOp[i]) {
              root = true;
              break;
            }
            const uint32_t eff = branchOfOp[r] != kNone && j != 0 ? 2 * branchOfOp[r] + (j == 1 ? 0u : 1u) : guard[r];
            if (eff == kNone) {
              root = true;
              break;
            }
            g = any ? lca(g, eff) : eff;
            any = true;
            if (g == kNone) root = true;
          }
          if (root) break;
        }
        guard[i] = root || !any ? kNone : g;
      }
      if (uniformSelect(i)) {
        branchOfOp[i] = static_cast<uint32_t>(br.size());
        br.push_back(Branch{i, regionOfOp[i], guard[i]});
        depth.push_back(depthOf(guard[i]) + 1);
      }
    }
    // Keep the branches that guard something; renumber (order kept: parents stay before their children).
    std::vector<uint8_t> used(br.size(), 0);
    for (uint32_t i = 0; i < numOps; ++i)
      if (guard[i] != kNone) used[guard[i] >> 1] = 1;
    std::vector<uint32_t> newIndex(br.size(), kNone);
    for (uint32_t b = 0; b < br.size(); ++b) {
      if (!used[b]) continue;
      newIndex[b] = static_cast<uint32_t>(s.branches.size());
      Branch x = br[b];
      if (x.parent != kNone) x.parent = 2 * newIndex[x.parent >> 1] + (x.parent & 1u);  // a parent guards its child
      s.branches.push_back(x);
    }
    if (s.branches.empty()) return;
    s.guardOf.assign(numOps, kNone);
    for (uint32_t i = 0; i < numOps; ++i)
      if (guard[i] != kNone) s.guardOf[i] = 2 * newIndex[guard[i] >> 1] + (guard[i] & 1u);
  }

  // JF.1 (schedule.h "Watched taps"): the ops that only feed one display tap run only while it is watched.
  void watchTaps() {
    Schedule& s = S();
    s.watches.clear();
    s.watchOf.clear();
    const auto numOps = static_cast<uint32_t>(s.ops.size());
    std::vector<uint32_t> regionOfOp(numOps, kNone);
    for (uint32_t r = 0; r < s.regions.size(); ++r)
      for (uint32_t i = s.regions[r].firstOp; i < s.regions[r].firstOp + s.regions[r].numOps && i < numOps; ++i)
        regionOfOp[i] = r;
    auto inBlock = [&](uint32_t i) {
      const uint32_t r = regionOfOp[i];
      return r != kNone && s.regions[r].kind == RegionKind::Block && s.regions[r].numSolves == 0;
    };
    std::vector<uint64_t> watch(numOps, 0);
    for (uint32_t i = 0; i < numOps; ++i) {
      const Op& op = s.ops[i];
      if (op.kind == OpKind::Kernel && (op.kernel == dsp::Atom::SignalTap || op.kernel == dsp::Atom::TraceTap) &&
          op.resource != kNone && inBlock(i)) {
        watch[i] = uint64_t{1} << (s.watches.size() % kMaxWatches);
        s.watches.push_back(i);
      }
    }
    if (s.watches.empty()) return;
    // Readers of each value (ops) and the values something other than an op of a Block region reads.
    std::vector<uint32_t> firstReader(vals_.size() + 1, 0);
    for (uint32_t i = 0; i < numOps; ++i)
      for (const Operand& o : s.inputs(s.ops[i]))
        if (o.kind == Operand::Kind::Buffer && o.index < vals_.size()) ++firstReader[o.index + 1];
    for (size_t v = 0; v < vals_.size(); ++v) firstReader[v + 1] += firstReader[v];
    std::vector<uint32_t> readers(firstReader.back());
    {
      std::vector<uint32_t> fill(firstReader.begin(), firstReader.end() - 1);
      for (uint32_t i = 0; i < numOps; ++i)
        for (const Operand& o : s.inputs(s.ops[i]))
          if (o.kind == Operand::Kind::Buffer && o.index < vals_.size()) readers[fill[o.index]++] = i;
    }
    std::vector<uint8_t> pinned(vals_.size(), 0);
    auto pin = [&](const Operand& o) {
      if (o.kind == Operand::Kind::Buffer && o.index < pinned.size()) pinned[o.index] = 1;
    };
    for (const OutputRef& o : s.outputs) pin(o.value);
    for (const ProbeRef& p : s.probes) pin(p.value);
    for (const Ramp& r : s.ramps) pin(r.source);
    for (const SolveUnknown& u : s.unknowns) pin(u.value), pin(u.init);
    for (const SolveEquation& e : s.equations) pin(e.lhs), pin(e.rhs);
    for (const Use& u : uses_)
      if (u.after || u.solve != kNone) pinned[u.val] = 1;
    for (uint32_t i = numOps; i-- > 0;) {
      const Op& op = s.ops[i];
      if (watch[i] != 0 || !inBlock(i) || op.numOut == 0) continue;
      // LF.2: a stateful kernel too (an LFO's phasor, its smoothers): what only a display reads PAUSES while nobody
      // watches it — its state resumes where it stopped when the face opens again (a display's history, nothing heard).
      const bool pure = op.kind == OpKind::Reduce ||
                        (op.kind == OpKind::Kernel && op.resource == kNone &&
                         (op.atom == 0xFFFF || (atomSignature(op.atom).flags & atom_flags::kSideEffect) == 0));
      if (!pure) continue;
      uint64_t w = 0;
      bool ok = true;
      for (const Operand& o : s.outputsOf(op)) {
        if (o.kind != Operand::Kind::Buffer || o.index >= vals_.size() || pinned[o.index]) {
          ok = false;
          break;
        }
        for (uint32_t k = firstReader[o.index]; k < firstReader[o.index + 1] && ok; ++k) {
          const uint32_t r = readers[k];
          ok = r > i && watch[r] != 0;
          w |= watch[r];
        }
        if (!ok) break;
      }
      if (ok && w != 0) watch[i] = w;
    }
    s.watchOf = std::move(watch);  // (AQ.8: also when nothing feeds a tap alone: the sleep plan asks which ops are displays')
  }

  // CX.3 (schedule.h "Pass-through outputs"): the pass ops; their outputs get buffers of their own, live to the end.
  void passThroughs(uint32_t kForever) {
    Schedule& s = S();
    s.passOps.clear();
    const auto numOps = static_cast<uint32_t>(s.ops.size());
    std::vector<uint32_t> regionOfOp(numOps, kNone);
    for (uint32_t r = 0; r < s.regions.size(); ++r)
      for (uint32_t i = s.regions[r].firstOp; i < s.regions[r].firstOp + s.regions[r].numOps && i < numOps; ++i)
        regionOfOp[i] = r;
    std::vector<uint8_t> candidate(vals_.size(), 0);
    std::vector<uint32_t> cands;
    for (uint32_t i = 0; i < numOps; ++i) {
      const Op& op = s.ops[i];
      if (op.kind != OpKind::Kernel || op.lanes != 8 || dsp::findPassThrough(op.kernel, 8) == nullptr) continue;
      const uint32_t r = regionOfOp[i];
      if (r == kNone || s.regions[r].kind != RegionKind::Block || s.regions[r].poly != Poly::Voice || s.regions[r].numSolves)
        continue;
      bool ok = op.numOut > 0;
      for (uint32_t k = 0; k < op.numOut && ok; ++k) {
        const int32_t j = dsp::passThroughInput(op.kernel, k);
        const Operand out = s.operands[op.firstOperand + op.numIn + k];
        ok = j >= 0 && static_cast<uint32_t>(j) < op.numIn && out.kind == Operand::Kind::Buffer && out.index < vals_.size();
        if (!ok) break;
        const Operand in = s.operands[op.firstOperand + static_cast<uint32_t>(j)];
        ok = in.kind == Operand::Kind::External && ((op.splMask >> j) & 1u) == 0 &&
             s.externals[in.index].poly == Poly::Voice && !vals_[out.index].perGroup && !vals_[out.index].pattern;
      }
      if (!ok) continue;
      cands.push_back(i);
      for (uint32_t k = 0; k < op.numOut; ++k) candidate[s.operands[op.firstOperand + op.numIn + k].index] = 1;
    }
    if (cands.empty()) return;
    // Readers: ops of the same stage after the op only; nothing else reads the value.
    std::vector<uint8_t> bad(vals_.size(), 0);
    auto pin = [&](const Operand& o) {
      if (o.kind == Operand::Kind::Buffer && o.index < bad.size()) bad[o.index] = 1;
    };
    for (const OutputRef& o : s.outputs) pin(o.value);
    for (const ProbeRef& p : s.probes) pin(p.value);
    for (const Ramp& r : s.ramps) pin(r.source);
    for (const SolveUnknown& u : s.unknowns) pin(u.value), pin(u.init);
    for (const SolveEquation& e : s.equations) pin(e.lhs), pin(e.rhs);
    for (const Use& u : uses_)
      if (u.after || u.solve != kNone || u.region >= s.regions.size() || s.regions[u.region].kind == RegionKind::Control)
        bad[u.val] = 1;
    for (uint32_t v : reduceVals_) bad[v] = 1;
    for (const Use& u : uses_) {
      if (!candidate[u.val]) continue;
      const Val& v = vals_[u.val];
      if (u.pos <= v.def || s.regions[u.region].stage != v.defStage) bad[u.val] = 1;
    }
    for (const uint32_t i : cands) {
      const Op& op = s.ops[i];
      bool ok = true;
      for (uint32_t k = 0; k < op.numOut; ++k) ok = ok && !bad[s.operands[op.firstOperand + op.numIn + k].index];
      if (!ok) continue;
      s.passOps.push_back(i);
      for (uint32_t k = 0; k < op.numOut; ++k) {
        Val& v = vals_[s.operands[op.firstOperand + op.numIn + k].index];
        v.own = true;
        v.live = kForever;
      }
    }
  }

  // ---- buffers ------------------------------------------------------------------------------------------------
  // TX.vca-knob2 (schedule.h "5. Buffers", Schedule::memoMask): the memo candidates' op masks, and the values read
  // across a mask boundary (by an op of another mask, outside the region, as an output or a probe), which get buffers
  // of their own (`own`, live to the end). Values read only by ops of their own mask share buffers as before: those
  // ops run or are skipped together.
  void memoMasks(uint32_t kForever) {
    Schedule& s = S();
    const auto numOps = static_cast<uint32_t>(s.ops.size());
    s.memoMask.clear();
    std::vector<uint32_t> regionOfOp(numOps, kNone);
    bool any = false;
    for (uint32_t r = 0; r < s.regions.size(); ++r) {
      const Region& reg = s.regions[r];
      if (reg.kind != RegionKind::Control || reg.poly != Poly::Global || reg.numSolves != 0 || reg.numOps < 2) continue;
      bool ok = true;
      for (uint32_t i = reg.firstOp; i < reg.firstOp + reg.numOps && ok; ++i) {
        const Op& op = s.ops[i];
        ok = memoOp(op);
        for (const Operand& o : s.inputs(op)) {
          if (!ok) break;
          if (o.kind == Operand::Kind::Param || o.kind == Operand::Kind::Const) continue;
          if (o.kind == Operand::Kind::External && memoExternal(s.externals[o.index])) continue;  // (in no mask: schedule.h)
          ok = o.kind == Operand::Kind::Buffer && vals_[o.index].def >= reg.firstOp && vals_[o.index].def < i;
        }
        for (const Operand& o : s.outputsOf(op)) ok = ok && o.kind == Operand::Kind::Buffer;
      }
      if (!ok) continue;
      any = true;
      for (uint32_t i = reg.firstOp; i < reg.firstOp + reg.numOps; ++i) regionOfOp[i] = r;
    }
    if (!any) return;
    s.memoMask.assign(numOps, 0);
    std::vector<uint64_t> valMask(vals_.size(), 0);
    for (uint32_t i = 0; i < numOps; ++i) {
      if (regionOfOp[i] == kNone) continue;
      const Op& op = s.ops[i];
      uint64_t m = 0;
      for (const Operand& o : s.inputs(op)) {
        if (o.kind == Operand::Kind::Param) m |= uint64_t{1} << (o.index & 63u);
        else if (o.kind == Operand::Kind::Buffer) m |= valMask[o.index];
      }
      s.memoMask[i] = m;
      for (const Operand& o : s.outputsOf(op)) valMask[o.index] = m;
    }
    auto inCandidate = [&](uint32_t val) {
      const uint32_t d = vals_[val].def;
      return d < numOps && regionOfOp[d] != kNone;
    };
    auto own = [&](uint32_t val) {
      vals_[val].own = true;
      vals_[val].live = kForever;
    };
    for (const Use& u : uses_) {
      if (!inCandidate(u.val)) continue;
      const uint32_t r = regionOfOp[vals_[u.val].def];
      if (u.region != r || u.after || u.pos >= numOps || s.memoMask[u.pos] != valMask[u.val]) own(u.val);
    }
    for (const OutputRef& o : s.outputs)
      if (o.value.kind == Operand::Kind::Buffer && inCandidate(o.value.index)) own(o.value.index);
    for (const ProbeRef& p : s.probes)
      if (p.value.kind == Operand::Kind::Buffer && inCandidate(p.value.index)) own(p.value.index);
    for (const Ramp& rp : s.ramps)
      if (rp.source.kind == Operand::Kind::Buffer && inCandidate(rp.source.index)) own(rp.source.index);
  }

  void allocateBuffers() {
    Schedule& s = S();
    const auto numOps = static_cast<uint32_t>(s.ops.size());
    // Half-step positions (Val::live): 2·p is "read by op p", 2·p + 1 "read after op p". kForever: after every op.
    const uint32_t kForever = 2 * (numOps + 1);
    for (Val& v : vals_) {
      if (v.def == kNone) v.def = 0;  // never written (cannot happen for emitted values); keep it harmless
      v.live = 2 * v.def;
    }
    auto stageOfIndex = [&](uint32_t stageIdx) -> const Stage* {
      for (const Stage& sg : s.stages)
        if (sg.index == stageIdx) return &sg;
      return nullptr;
    };
    // After the last op of [first, first + n): the value survives the whole range (a loop's next iteration, or a
    // reader at its end, sees it). An empty range is read before its first op, i.e. after op first − 1.
    auto afterRange = [](uint32_t first, uint32_t n) -> uint32_t {
      return n ? 2 * (first + n - 1) + 1 : (first ? 2 * first - 1 : 0);
    };
    for (const Use& u : uses_) {
      Val& v = vals_[u.val];
      uint32_t q = 2 * u.pos + (u.after ? 1u : 0u);
      const Region& r = s.regions[u.region];
      const Stage& sg = s.stages[regionStage_[u.region]];
      // A value defined before a loop and read inside it is read again by the loop's next iteration: it lives past
      // the loop's last op (so that op cannot take it in place either).
      if (sg.poly == Poly::Voice && v.def < sg.firstOp && sg.numOps) q = std::max(q, afterRange(sg.firstOp, sg.numOps));
      if (r.kind == RegionKind::Loop && v.def < r.firstOp && r.numOps) q = std::max(q, afterRange(r.firstOp, r.numOps));
      if (u.solve != kNone) {
        const SolveBlock& b = s.solves[u.solve];
        if (v.def < b.firstOp && b.numOps) q = std::max(q, afterRange(b.firstOp, b.numOps));
      }
      if (v.poly == Poly::Voice && r.stage != v.defStage) v.perGroup = true;
      v.live = std::max(v.live, q);
    }
    // Reducer accumulators: initialised before their stage's group loop and combined into by every group, so live
    // over the whole stage even when nothing reads the result.
    for (uint32_t vi : reduceVals_) {
      Val& v = vals_[vi];
      for (const Stage& sg : s.stages)
        if (sg.numOps && v.def >= sg.firstOp && v.def < sg.firstOp + sg.numOps)
          v.live = std::max(v.live, afterRange(sg.firstOp, sg.numOps));
    }
    // Outputs: the engine reads a voice output at the end of its stage, per group (after the stage's last op), and a
    // global one after the last stage.
    for (const OutputRef& o : s.outputs) {
      if (o.value.kind != Operand::Kind::Buffer) continue;
      Val& v = vals_[o.value.index];
      if (o.poly == Poly::Voice) {
        if (v.poly == Poly::Voice && o.stage != v.defStage) v.perGroup = true;
        const Stage* sg = stageOfIndex(o.stage);
        v.live = std::max(v.live, sg ? afterRange(sg->firstOp, sg->numOps) : kForever);
      } else {
        v.live = kForever;
      }
    }
    // Probes (T4.5): read like outputs — a voice value after each group of its stage, a global one after the last
    // stage. Only liveness changes (the value's buffer is not reused or overwritten in place before that).
    for (const ProbeRef& pr : s.probes) {
      if (pr.value.kind != Operand::Kind::Buffer) continue;
      Val& v = vals_[pr.value.index];
      if (pr.poly == Poly::Voice && pr.stage < s.stages.size()) {
        const Stage& sg = s.stages[pr.stage];
        v.live = std::max(v.live, afterRange(sg.firstOp, sg.numOps));
      } else {
        v.live = kForever;
      }
    }
    memoMasks(kForever);
    passThroughs(kForever);
    // Linear scan over op positions 0 … numOps (values may be defined at numOps: an empty solve body at the end).
    // A value whose live end is 2·p or 2·p + 1 dies at p: its buffer is free for values defined at p + 1 and later.
    const auto numVals = static_cast<uint32_t>(vals_.size());
    auto deathOf = [&](const Val& v) { return std::min(v.live / 2, numOps + 1); };
    std::vector<uint32_t> defBegin(numOps + 3, 0), lastBegin(numOps + 3, 0);
    for (const Val& v : vals_) {
      ++defBegin[std::min(v.def, numOps + 1) + 1];
      ++lastBegin[deathOf(v) + 1];
    }
    for (uint32_t p = 0; p + 1 < defBegin.size(); ++p) {
      defBegin[p + 1] += defBegin[p];
      lastBegin[p + 1] += lastBegin[p];
    }
    std::vector<uint32_t> byDef(numVals), byLast(numVals);
    {
      std::vector<uint32_t> fd(defBegin.begin(), defBegin.end() - 1), fl(lastBegin.begin(), lastBegin.end() - 1);
      for (uint32_t v = 0; v < numVals; ++v) {
        byDef[fd[std::min(vals_[v].def, numOps + 1)]++] = v;
        byLast[fl[deathOf(vals_[v])]++] = v;
      }
    }
    // Classes: pattern; block × 1 lane; block × 8 lanes; and both again per oversample factor (TMM.6).
    std::vector<uint32_t> freeList[11];
    std::vector<uint8_t> handed(numVals, 0);
    auto cls = [](const Val& v) {
      if (v.pattern) return 0;
      const int f = v.factor >= 16 ? 4 : v.factor >= 8 ? 3 : v.factor >= 4 ? 2 : v.factor >= 2 ? 1 : 0;
      return 1 + (v.lanes == 8 ? 1 : 0) + 2 * f;
    };
    // SW.J6: buffers are shared within a stage only (a buffer freed in one stage is not taken by a value of another),
    // so a stage's buffers are its own, numbered in its op order: an edit of one stage leaves every other stage's
    // buffers as they were, shifted together (the JIT then keeps their machine code, jit/codegen.cpp "Relocation
    // record"). Stages run one after another, so this costs memory only where two stages each had dead buffers of one
    // class, not cache traffic within a stage. PQ_STAGE_BUFFERS=0: shared across stages, as before (an A/B switch).
    // Op position → its stage (in Schedule::stages); the positions after the last op: the last stage.
    std::vector<uint32_t> stageAt(numOps + 2, s.stages.empty() ? 0u : static_cast<uint32_t>(s.stages.size() - 1));
    if (const char* e = std::getenv("PQ_STAGE_BUFFERS"); e == nullptr || *e != '0')
      for (uint32_t k = 0; k < s.stages.size(); ++k)
        for (uint32_t q = s.stages[k].firstOp; q < s.stages[k].firstOp + s.stages[k].numOps && q < numOps; ++q) stageAt[q] = k;
    else
      std::fill(stageAt.begin(), stageAt.end(), 0u);
    std::vector<uint32_t> bufStage;  // per buffer: the stage that allocated it
    uint32_t curStage = 0;
    auto fresh = [&](const Val& v) {
      Buffer b;
      b.cls = v.pattern ? Buffer::Class::Pattern : Buffer::Class::Block;
      b.lanes = v.lanes;
      b.perGroup = v.perGroup;
      b.factor = v.pattern ? uint8_t{1} : v.factor;
      s.buffers.push_back(b);
      bufStage.push_back(curStage);
      return static_cast<uint32_t>(s.buffers.size() - 1);
    };
    // TX.smooth-fix1: two passes. The first allocates every value but the param ramps' outputs, so those buffers are
    // the ones the same patch gets without ramps (same indices, same sharing, same offsets: at rest the engine runs
    // the ramp-free program on the ramp-free memory); the second gives the ramp outputs buffers of their own after
    // them (shared among themselves), which only a block in which a ramp moves touches.
    for (int pass = 0; pass < 2; ++pass) {
    for (auto& fl : freeList) fl.clear();
    const bool rampPass = pass == 1;
    curStage = 0;
    for (uint32_t p = 0; p <= numOps + 1; ++p) {
      if (stageAt[p] != curStage) {  // SW.J6: a new stage starts with no free buffers
        curStage = stageAt[p];
        for (auto& fl : freeList) fl.clear();
      }
      // In place: output 0 of an element-wise kernel takes the buffer of an input that dies here.
      if (p < numOps && !rampPass) {
        const Op& op = s.ops[p];
        if (op.kind == OpKind::Kernel && op.numOut > 0 && dsp::kernelInfo(op.kernel).inPlaceOk) {
          const Operand out0 = s.operands[op.firstOperand + op.numIn];
          if (opt_.shareBuffers && out0.kind == Operand::Kind::Buffer && !vals_[out0.index].perGroup &&
              !vals_[out0.index].own && vals_[out0.index].buffer == kNone) {
            Val& o = vals_[out0.index];
            for (uint32_t j = 0; j < op.numIn; ++j) {
              const Operand in = s.operands[op.firstOperand + j];
              if (in.kind != Operand::Kind::Buffer || in.index == out0.index) continue;
              Val& iv = vals_[in.index];
              // Only an input whose last read is BY this op (live = 2·p). One read after it (live = 2·p + 1: a
              // loop's next iteration, the solver after a body, the engine after a voice stage) keeps its buffer
              // (T1.7: a broadcast at a voice stage's end; M1 review C1/C2: solve operands and voice outputs).
              if (iv.live != 2 * p || iv.perGroup || iv.buffer == kNone || handed[in.index] || cls(iv) != cls(o) ||
                  bufStage[iv.buffer] != curStage)
                continue;
              o.buffer = iv.buffer;
              handed[in.index] = 1;
              break;
            }
          }
        }
      }
      for (uint32_t k = defBegin[p]; k < defBegin[p + 1]; ++k) {
        Val& v = vals_[byDef[k]];
        if (v.buffer != kNone || v.ramp != rampPass) continue;
        if (v.perGroup || v.own) {
          v.buffer = fresh(v);
          continue;
        }
        auto& fl = freeList[cls(v)];
        if (opt_.shareBuffers && !fl.empty()) {
          v.buffer = fl.back();
          fl.pop_back();
        } else {
          v.buffer = fresh(v);
        }
      }
      for (uint32_t k = lastBegin[p]; k < lastBegin[p + 1]; ++k) {
        const uint32_t vi = byLast[k];
        Val& v = vals_[vi];
        if (v.perGroup || v.own || handed[vi] || v.buffer == kNone || v.ramp != rampPass || bufStage[v.buffer] != curStage)
          continue;
        freeList[cls(v)].push_back(v.buffer);
      }
    }
    }
    auto fix = [&](Operand& o) {
      if (o.kind == Operand::Kind::Buffer) o.index = vals_[o.index].buffer;
    };
    for (Operand& o : s.operands) fix(o);
    for (SolveUnknown& u : s.unknowns) {
      fix(u.value);
      fix(u.init);
    }
    for (SolveEquation& e : s.equations) {
      fix(e.lhs);
      fix(e.rhs);
    }
    for (OutputRef& o : s.outputs) fix(o.value);
    for (ProbeRef& p : s.probes) fix(p.value);
    for (Ramp& r : s.ramps) {
      fix(r.source);
      fix(r.out);
    }
  }

  // ---- param ramps (TX.smooth; schedule.h "Param ramps") --------------------------------------------------------
  // Whether a pattern operand holds a real value (bools are lane masks: never interpolated). Unknown: false.
  bool patternIsReal(const Operand& o) const {
    const Schedule& s = S_const();
    const auto nodes = tp_->patch.nodeCount();
    switch (o.kind) {
      case Operand::Kind::Param: return s.params[o.index].kind == Kind::Real;
      case Operand::Kind::External: {
        const External& e = s.externals[o.index];
        if (e.rate == Rate::Audio || e.node == kNone || e.node >= nodes || tp_->patch.node(e.node).numOutputs == 0)
          return false;
        return tp_->outputType(e.node, 0).kind == Kind::Real;
      }
      case Operand::Kind::Buffer: {
        const Val& v = vals_[o.index];
        if (!v.pattern || v.def == kNone || v.def >= s.ops.size()) return false;
        const Op& op = s.ops[v.def];
        for (uint32_t k = 0; k < op.numOut; ++k) {
          const Operand& out = s.operands[op.firstOperand + op.numIn + k];
          if (out.kind != Operand::Kind::Buffer || out.index != o.index) continue;
          if (op.kind == OpKind::Reduce) return op.valueKind == Kind::Real;
          if (op.kind != OpKind::Kernel || op.node == kNone || op.node >= nodes || k >= tp_->patch.node(op.node).numOutputs)
            return false;
          if (((dsp::kernelInfo(op.kernel).boolOut >> k) & 1u) != 0) return false;
          return tp_->outputType(op.node, k).kind == Kind::Real;
        }
        return false;
      }
      default: return false;
    }
  }

  // A stable identity of a ramp's source (with the arena and factor: its param_ramp's state key): a structural hash
  // of the param-rate expression (params by key, constants by value, engine sources by atom and channel, kernels by
  // atom, channel and output), so reordering the text or another choice of CSE representative keeps the key.
  uint64_t rampSourceKey(const Operand& o, std::unordered_map<uint32_t, uint64_t>& memo, uint32_t depth = 0) const {
    const Schedule& s = S_const();
    switch (o.kind) {
      case Operand::Kind::Param: return mix64(s.params[o.index].key ^ 0x50u);
      case Operand::Kind::Const: return mix64(std::bit_cast<uint32_t>(s.constants[o.index].value) ^ 0xC0000000ull);
      case Operand::Kind::External: {
        const External& e = s.externals[o.index];
        if (e.source == External::Source::RootInput && e.node != kNone && e.node < tp_->stateKey.size())
          return mix64(tp_->stateKey[e.node] ^ (uint64_t{e.channel} << 16) ^ 0x49u);
        return mix64((uint64_t{e.atom} << 32) ^ (uint64_t{e.channel} << 16) ^ 0x45u);
      }
      case Operand::Kind::Buffer: {
        if (auto it = memo.find(o.index); it != memo.end()) return it->second;
        const Val& v = vals_[o.index];
        uint64_t h = mix64(0x42000000ull + o.index);
        if (v.def != kNone && v.def < s.ops.size() && depth < 64) {
          const Op& op = s.ops[v.def];
          uint32_t k = 0;
          while (k < op.numOut && s.operands[op.firstOperand + op.numIn + k].index != o.index) ++k;
          if (op.kind == OpKind::Kernel && op.state == kNone) {
            h = mix64((static_cast<uint64_t>(op.kernel) << 40) ^ (uint64_t{op.channel} << 20) ^ k ^ 0x4Bu);
            for (uint32_t j = 0; j < op.numIn; ++j)
              h = mix64(h ^ rampSourceKey(s.operands[op.firstOperand + j], memo, depth + 1) * (j + 1));
          } else if (op.node != kNone && op.node < tp_->stateKey.size()) {
            h = mix64(tp_->stateKey[op.node] ^ mix64((uint64_t{op.channel} << 16) | k));
          }
        }
        memo.emplace(o.index, h);
        return h;
      }
      default: return mix64(o.index);
    }
  }

  // Whether a ramp source changes only with the params or at a voice's note-on (Ramp::staticSource).
  bool staticRampSource(const Operand& o, std::unordered_map<uint32_t, uint8_t>& memo, uint32_t depth = 0) const {
    const Schedule& s = S_const();
    switch (o.kind) {
      case Operand::Kind::Param:
      case Operand::Kind::Const: return true;
      case Operand::Kind::External: {
        const External& e = s.externals[o.index];
        // TX.smooth-fix1: a global param-rate source (transport.bpm, a param-rate root input) is one value per block
        // that the host compares with the previous block's itself (RampStage::firstExt), like a param.
        if (e.poly == Poly::Global && e.rate != Rate::Audio) return true;
        if (e.source != External::Source::Engine) return false;
        const std::string_view n = atomSignature(e.atom).name;
        return n == "voice.velocity" || n == "voice.noteHz" || n == "voice.noteDegree" || n == "voice.key" || n == "voice.index" ||
               n == "voice.unisonCount";
      }
      case Operand::Kind::Buffer: {
        if (auto it = memo.find(o.index); it != memo.end()) return it->second != 0;
        bool ok = false;
        const Val& v = vals_[o.index];
        if (v.pattern && v.def != kNone && v.def < s.ops.size() && depth < 64) {
          const Op& op = s.ops[v.def];
          ok = op.kind == OpKind::Kernel && op.state == kNone;
          for (uint32_t j = 0; ok && j < op.numIn; ++j) ok = staticRampSource(s.operands[op.firstOperand + j], memo, depth + 1);
        }
        memo.emplace(o.index, ok ? 1 : 0);
        return ok;
      }
      default: return false;
    }
  }

  // TX.smooth-fix1: the params and global param-rate externals a ramp source is computed from (through the ops
  // defining its pattern values; a value's inputs once). For a static source (Ramp::staticSource) these are all that
  // can move it while no note starts.
  void rampSourceInputs(const Operand& o, std::vector<uint32_t>& params, std::vector<uint32_t>& exts,
                        std::unordered_set<uint32_t>& seen, uint32_t depth = 0) const {
    const Schedule& s = S_const();
    if (o.kind == Operand::Kind::Param) {
      params.push_back(o.index);
      return;
    }
    if (o.kind == Operand::Kind::External) {
      const External& e = s.externals[o.index];
      if (e.poly == Poly::Global && e.rate != Rate::Audio) exts.push_back(o.index);
      return;
    }
    if (o.kind != Operand::Kind::Buffer || depth >= 64 || !seen.insert(o.index).second) return;
    const Val& v = vals_[o.index];
    if (!v.pattern || v.def == kNone || v.def >= s.ops.size()) return;
    const Op& op = s.ops[v.def];
    for (uint32_t j = 0; j < op.numIn; ++j) rampSourceInputs(s.operands[op.firstOperand + j], params, exts, seen, depth + 1);
  }

  // After outputs() (values are still virtual; positions are op indices): finds the reads that get a ramp, puts one
  // param_ramp op per (stage, factor, source) into a Block region right after its stage's Control region, renumbers
  // everything that holds op or region positions, and records each ramp's output as read by its readers (so
  // allocateBuffers keeps a ramp's buffer alive until its last reader, through loops as for any value).
  void insertRamps() {
    Schedule& s = S();
    if (!opt_.paramRamps) return;
    const auto numOps = static_cast<uint32_t>(s.ops.size());
    std::vector<uint8_t> inBody(numOps, 0);
    for (const SolveBlock& b : s.solves)
      for (uint32_t i = b.firstOp; i < b.firstOp + b.numOps && i < numOps; ++i) inBody[i] = 1;
    struct Want {
      uint32_t stage;   // Schedule::stages position
      uint16_t factor;
      Operand src;
      std::vector<std::pair<uint32_t, uint32_t>> readers;  // (operand index, op)
      uint64_t key = 0;  // its source's structural key (before positions change)
      bool staticSource = false;
      std::vector<uint32_t> params, exts;  // TX.smooth-fix1: the params / global param-rate externals it follows
    };
    std::unordered_map<uint32_t, uint8_t> staticMemo;
    std::unordered_map<uint32_t, uint64_t> keyMemo;
    std::vector<Want> wants;
    std::unordered_map<uint64_t, uint32_t> wantOf;
    std::vector<uint32_t> regionOfOp(numOps, kNone);
    for (uint32_t r = 0; r < s.regions.size(); ++r)
      for (uint32_t i = s.regions[r].firstOp; i < s.regions[r].firstOp + s.regions[r].numOps && i < numOps; ++i)
        regionOfOp[i] = r;
    for (uint32_t k = 0; k < s.stages.size(); ++k) {
      const Stage& st = s.stages[k];
      for (uint32_t r = st.firstRegion; r < st.firstRegion + st.numRegions; ++r) {
        const Region& reg = s.regions[r];
        if (reg.kind == RegionKind::Control) continue;
        for (uint32_t i = reg.firstOp; i < reg.firstOp + reg.numOps; ++i) {
          const Op& op = s.ops[i];
          if (op.kind != OpKind::Kernel || inBody[i]) continue;
          const uint32_t mask = dsp::rampableInputs(op.kernel, op.numIn) & op.splMask;
          if (mask == 0) continue;
          uint32_t take = 0;
          for (uint32_t j = 0; j < op.numIn && j < 32; ++j) {
            if (((mask >> j) & 1u) == 0) continue;
            const Operand& o = s.operands[op.firstOperand + j];
            if (o.kind == Operand::Kind::Const || o.kind == Operand::Kind::None || !isPatternLike(o)) continue;
            if (!patternIsReal(o)) continue;
            take |= 1u << j;
          }
          if (take == 0 || dsp::findKernel(op.kernel, op.lanes, op.splMask & ~take) == nullptr) continue;
          for (uint32_t j = 0; j < op.numIn && j < 32; ++j) {
            if (((take >> j) & 1u) == 0) continue;
            const Operand& o = s.operands[op.firstOperand + j];
            const uint64_t key = (uint64_t{k} << 48) | (uint64_t{reg.factor} << 40) |
                                 (static_cast<uint64_t>(o.kind) << 32) | o.index;
            auto [it, fresh] = wantOf.try_emplace(key, static_cast<uint32_t>(wants.size()));
            if (fresh) {
              wants.push_back({k, reg.factor, o, {}, rampSourceKey(o, keyMemo), staticRampSource(o, staticMemo), {}});
              std::unordered_set<uint32_t> seen;
              rampSourceInputs(o, wants.back().params, wants.back().exts, seen);
            }
            wants[it->second].readers.push_back({op.firstOperand + j, i});
          }
        }
      }
    }
    if (wants.empty()) return;
    // The new op and region order.
    std::vector<Op> ops;
    std::vector<Region> regions;
    std::vector<uint32_t> regStage;
    ops.reserve(numOps + wants.size());
    regions.reserve(s.regions.size() + wants.size());
    std::vector<uint32_t> opMap(numOps + 2, 0), regMap(s.regions.size(), kNone);
    std::vector<uint32_t> rampPos(wants.size(), kNone), rampRegion(wants.size(), kNone);
    uint32_t solvesSoFar = 0;
    auto copyRegion = [&](uint32_t r, uint32_t k) {
      Region reg = s.regions[r];
      regMap[r] = static_cast<uint32_t>(regions.size());
      const auto first = static_cast<uint32_t>(ops.size());
      for (uint32_t i = reg.firstOp; i < reg.firstOp + reg.numOps; ++i) {
        opMap[i] = static_cast<uint32_t>(ops.size());
        ops.push_back(s.ops[i]);
      }
      reg.firstOp = first;
      solvesSoFar = std::max(solvesSoFar, reg.firstSolve + reg.numSolves);
      regions.push_back(reg);
      regStage.push_back(k);
    };
    for (uint32_t k = 0; k < s.stages.size(); ++k) {
      Stage& st = s.stages[k];
      const auto newFirstRegion = static_cast<uint32_t>(regions.size());
      const auto newFirstOp = static_cast<uint32_t>(ops.size());
      uint32_t r = st.firstRegion;
      const uint32_t end = st.firstRegion + st.numRegions;
      if (r < end && s.regions[r].kind == RegionKind::Control) copyRegion(r++, k);
      std::vector<uint16_t> factors;
      for (const Want& w : wants)
        if (w.stage == k && std::find(factors.begin(), factors.end(), w.factor) == factors.end()) factors.push_back(w.factor);
      std::sort(factors.begin(), factors.end());
      for (const uint16_t f : factors) {
        Region rr;
        rr.kind = RegionKind::Block;
        rr.poly = st.poly;
        rr.stage = st.index;
        rr.factor = f;
        rr.firstOp = static_cast<uint32_t>(ops.size());
        rr.firstSolve = solvesSoFar;
        const auto ri = static_cast<uint32_t>(regions.size());
        for (uint32_t w = 0; w < wants.size(); ++w) {
          if (wants[w].stage != k || wants[w].factor != f) continue;
          rampPos[w] = static_cast<uint32_t>(ops.size());
          rampRegion[w] = ri;
          Op op;
          op.kind = OpKind::Kernel;
          op.kernel = dsp::Atom::ParamRamp;
          op.lanes = st.poly == Poly::Voice ? 8 : 1;
          ops.push_back(op);  // operands, state and node below
        }
        rr.numOps = static_cast<uint32_t>(ops.size()) - rr.firstOp;
        regions.push_back(rr);
        regStage.push_back(k);
      }
      for (; r < end; ++r) copyRegion(r, k);
      st.firstRegion = newFirstRegion;
      st.numRegions = static_cast<uint32_t>(regions.size()) - newFirstRegion;
      st.firstOp = newFirstOp;
      st.numOps = static_cast<uint32_t>(ops.size()) - newFirstOp;
    }
    if (ops.size() != numOps + wants.size()) {
      reportPlain(ErrorCode::Unknown, "scheduler: an op outside every region (param ramps)");
      return;
    }
    // Positions at or past the end (an empty solve body there; a value defined at numOps).
    opMap[numOps] = static_cast<uint32_t>(ops.size());
    opMap[numOps + 1] = static_cast<uint32_t>(ops.size()) + 1;
    auto mapPos = [&](uint32_t p) { return p == kNone ? kNone : opMap[std::min(p, numOps + 1)]; };
    for (SolveBlock& b : s.solves) {
      b.firstOp = mapPos(b.firstOp);
      if (b.region < regMap.size()) b.region = regMap[b.region];
    }
    for (Val& v : vals_) v.def = mapPos(v.def);
    for (Use& u : uses_) {
      u.pos = mapPos(u.pos);
      if (u.region < regMap.size()) u.region = regMap[u.region];
    }
    for (ProbeRef& p : s.probes)
      if (p.region != kNone && p.region < regMap.size()) p.region = regMap[p.region];
    // The ramp ops: operands (source, frames, out), state, and the out buffer read by the ramp's readers.
    s.ramps.resize(wants.size());
    for (uint32_t w = 0; w < wants.size(); ++w) {
      const Want& want = wants[w];
      const Stage& st = s.stages[want.stage];
      Op& op = ops[rampPos[w]];
      const bool voice = st.poly == Poly::Voice;
      const double frames = std::max(1.0, std::round(dsp::kParamRampSeconds * opt_.sampleRate * want.factor));
      const Operand fr = constOperand(static_cast<float>(std::min(frames, 16777216.0)), Kind::Real);
      const Operand out = newVal(false, op.lanes, voice ? Poly::Voice : Poly::Global, want.factor);
      Val& ov = vals_[out.index];
      ov.def = rampPos[w];
      ov.defStage = st.index;
      ov.ramp = true;
      if (want.src.kind == Operand::Kind::Buffer) ov.node = vals_[want.src.index].node;
      else if (want.src.kind == Operand::Kind::Param) ov.node = s.params[want.src.index].node;
      else if (want.src.kind == Operand::Kind::External) ov.node = s.externals[want.src.index].node;
      op.node = ov.node;
      op.firstOperand = static_cast<uint32_t>(s.operands.size());
      op.numIn = 2;
      op.numOut = 1;
      op.splMask = 3;
      s.operands.push_back(want.src);
      s.operands.push_back(fr);
      s.operands.push_back(out);
      if (want.src.kind == Operand::Kind::Buffer) uses_.push_back({want.src.index, rampPos[w], rampRegion[w], kNone, false});
      for (const auto& rd : want.readers)
        uses_.push_back({out.index, opMap[rd.second], regMap[regionOfOp[rd.second]], kNone, false});
      dsp::StateInit init;
      init.sampleRate = opt_.sampleRate * want.factor;
      init.lanes = op.lanes;
      StateTag tag;
      tag.kernel = static_cast<uint16_t>(dsp::Atom::ParamRamp);
      tag.lanes = op.lanes;
      tag.factor = static_cast<uint8_t>(want.factor);
      // Not the stage: a track's state keys must not depend on its unit (the arena and factor are in the tag/slot).
      const uint64_t key = mix64(want.key ^ mix64(0x52A0000ull | (uint64_t{voice} << 8) | want.factor));
      pending_.push_back(PendingState{key, 0, voice ? Poly::Voice : Poly::Global, tag,
                                      static_cast<uint32_t>(dsp::stateBytes(dsp::Atom::ParamRamp, init)), init, op.node});
      op.state = static_cast<uint32_t>(pending_.size() - 1);
      s.ramps[w] = Ramp{rampPos[w], want.src, out, want.staticSource};
    }
    s.ops = std::move(ops);
    s.regions = std::move(regions);
    regionStage_ = std::move(regStage);
    // TX.smooth-fix1: per stage, the params its static ramps follow (the host's per-block test) and whether it has
    // ramps the host cannot foresee (Schedule::rampStages).
    s.rampStages.assign(s.stages.size(), RampStage{});
    for (uint32_t k = 0; k < s.stages.size(); ++k) {
      RampStage& rs = s.rampStages[k];
      std::vector<uint32_t> ps, xs;
      for (uint32_t w = 0; w < wants.size(); ++w) {
        const Want& want = wants[w];
        if (want.stage != k) continue;
        rs.ramps = true;
        if (!want.staticSource) rs.checked = true;
        ps.insert(ps.end(), want.params.begin(), want.params.end());
        xs.insert(xs.end(), want.exts.begin(), want.exts.end());
        // Its length in frames of the base rate (the kernel's `frames` is in samples of its region's factor).
        const float len = s.constants[s.operands[s.ops[rampPos[w]].firstOperand + 1].index].value;
        rs.frames = std::max(rs.frames, static_cast<uint32_t>(std::ceil(static_cast<double>(len) / want.factor)));
      }
      if (!rs.ramps) continue;
      std::sort(ps.begin(), ps.end());
      ps.erase(std::unique(ps.begin(), ps.end()), ps.end());
      rs.firstParam = static_cast<uint32_t>(s.rampParams.size());
      rs.numParams = static_cast<uint32_t>(ps.size());
      s.rampParams.insert(s.rampParams.end(), ps.begin(), ps.end());
      std::sort(xs.begin(), xs.end());
      xs.erase(std::unique(xs.begin(), xs.end()), xs.end());
      rs.firstExt = static_cast<uint32_t>(s.rampExternals.size());
      rs.numExts = static_cast<uint32_t>(xs.size());
      s.rampExternals.insert(s.rampExternals.end(), xs.begin(), xs.end());
    }
    s.rampOf.assign(s.operands.size(), kNone);
    for (uint32_t w = 0; w < wants.size(); ++w)
      for (const auto& rd : wants[w].readers) s.rampOf[rd.first] = w;
  }

  // ---- state layout -------------------------------------------------------------------------------------------
  static uint64_t slotId(uint64_t key, uint16_t ch, Poly arena) noexcept {
    return mix64(key ^ mix64((static_cast<uint64_t>(ch) << 1) | (arena == Poly::Voice ? 1u : 0u)));
  }

  void layoutState() {
    StateLayout& L = S().state;
    L.entries.clear();
    L.entries.reserve(pending_.size());
    for (const PendingState& ps : pending_) {
      StateEntry e;
      e.key = ps.key;
      e.channel = ps.channel;
      e.arena = ps.arena;
      e.tag = ps.tag;
      e.size = (ps.size + dsp::kStateAlign - 1) / dsp::kStateAlign * dsp::kStateAlign;
      e.init = ps.init;
      e.node = ps.node;
      // TX.smooth-fix1: param_ramp states live in the ramp side table (schedule.h "Param ramps"), not the arenas.
      e.side = ps.tag.kernel == static_cast<uint16_t>(dsp::Atom::ParamRamp);
      L.entries.push_back(e);  // in pending order: Op::state indexes them 1:1
    }
    // Each arena's total must fit its uint32 offsets with room for the stable layout's holes: reject (naming the
    // node whose state crosses the cap) rather than let an offset wrap and two states overlap.
    uint64_t total[4] = {0, 0, 0, 0};
    for (const StateEntry& e : L.entries) {
      uint64_t& t = total[arenaIndex(e)];
      t += e.size;
      if (t > kMaxArenaBytes) {
        report(e.node, ErrorCode::Overflow,
               "the patch's " + std::string(e.arena == Poly::Voice ? "per-voice-group" : "global") +
                   " state exceeds 2 GiB at " + label(e.node) + " (delay-line `max` values too large)");
        return;
      }
    }
    // Unique (key, channel, arena): a repeated key (a hash collision, or a hand-built patch) is re-keyed
    // deterministically (the later entry in op order) so lookups and transfers stay unambiguous.
    std::vector<std::pair<uint64_t, uint32_t>> ids(L.entries.size());
    for (uint32_t round = 1; round < 64; ++round) {
      for (uint32_t i = 0; i < L.entries.size(); ++i) {
        const StateEntry& e = L.entries[i];
        ids[i] = {slotId(e.key, e.channel, e.arena), i};
      }
      std::sort(ids.begin(), ids.end());
      bool dup = false;
      for (size_t i = 1; i < ids.size(); ++i)
        if (ids[i].first == ids[i - 1].first) {
          StateEntry& e = L.entries[std::max(ids[i].second, ids[i - 1].second)];
          e.key = mix64(e.key + round);
          dup = true;
        }
      if (!dup) break;
    }
    bool laid = false;
    if (opt_.previous && !opt_.previous->entries.empty()) laid = layoutStable(L, *opt_.previous);
    if (!laid) layoutFresh(L);
  }

  // Per-arena state cap (2 GiB: one maximal delay ring is 1 GiB). The fresh layout's offsets then fit uint32; the
  // stable layout computes in uint64 and falls back to a fresh layout if its end would pass the cap.
  static constexpr uint64_t kMaxArenaBytes = uint64_t{1} << 31;

  static uint32_t round64(uint32_t x) noexcept { return (x + 63u) & ~63u; }

  void layoutFresh(StateLayout& L) {
    uint32_t off[4] = {0, 0, 0, 0};
    for (StateEntry& e : L.entries) {
      uint32_t& o = off[arenaIndex(e)];
      e.offset = o;
      o += e.size;
    }
    L.globalBytes = round64(off[0]);
    L.voiceBytes = round64(off[1]);
    L.sideGlobalBytes = round64(off[2]);
    L.sideVoiceBytes = round64(off[3]);
  }
  // 0 global, 1 voice, 2 / 3 the same in the ramp side table.
  static int arenaIndex(const StateEntry& e) noexcept { return (e.arena == Poly::Voice ? 1 : 0) + (e.side ? 2 : 0); }

  // Keep the offsets of unchanged entries; place the rest first-fit into the holes between them, then at the end.
  bool layoutStable(StateLayout& L, const StateLayout& prev) {
    std::vector<std::pair<uint64_t, uint32_t>> byKey;  // sorted (slot id, previous entry)
    byKey.reserve(prev.entries.size());
    for (uint32_t i = 0; i < prev.entries.size(); ++i) {
      const StateEntry& e = prev.entries[i];
      byKey.emplace_back(slotId(e.key, e.channel, e.arena), i);
    }
    std::sort(byKey.begin(), byKey.end());
    struct Range {
      uint64_t begin, end;
    };
    std::vector<Range> used[4];
    std::vector<uint8_t> kept(L.entries.size(), 0);
    uint64_t live[4] = {0, 0, 0, 0};
    for (size_t i = 0; i < L.entries.size(); ++i) {
      StateEntry& e = L.entries[i];
      const int a = arenaIndex(e);
      live[a] += e.size;
      const uint64_t id = slotId(e.key, e.channel, e.arena);
      const auto it = std::lower_bound(byKey.begin(), byKey.end(), std::pair<uint64_t, uint32_t>{id, 0});
      if (it == byKey.end() || it->first != id) continue;
      const StateEntry& pe = prev.entries[it->second];
      if (!(pe.tag == e.tag) || pe.size != e.size || pe.arena != e.arena) continue;
      e.offset = pe.offset;
      kept[i] = 1;
      used[a].push_back({e.offset, uint64_t{e.offset} + e.size});
    }
    uint64_t end[4] = {0, 0, 0, 0};
    std::vector<Range> holes[4];
    for (int a = 0; a < 4; ++a) {
      auto& u = used[a];
      std::sort(u.begin(), u.end(), [](const Range& x, const Range& y) { return x.begin < y.begin; });
      uint64_t at = 0;
      for (const Range& r : u) {
        if (r.begin > at) holes[a].push_back({at, r.begin});
        at = std::max(at, r.end);
      }
      end[a] = at;
    }
    for (size_t i = 0; i < L.entries.size(); ++i) {
      if (kept[i]) continue;
      StateEntry& e = L.entries[i];
      const int a = arenaIndex(e);
      bool placed = false;
      for (Range& h : holes[a]) {
        if (h.end - h.begin < e.size) continue;
        e.offset = static_cast<uint32_t>(h.begin);  // a hole lies below a kept entry: < 2^32
        h.begin += e.size;
        placed = true;
        break;
      }
      if (!placed) {
        if (end[a] + e.size > kMaxArenaBytes) {  // would pass the cap: lay out afresh (≤ live ≤ the cap)
          L.compacted = true;
          return false;
        }
        e.offset = static_cast<uint32_t>(end[a]);
        end[a] += e.size;
      }
    }
    // Compact when holes dominate.
    for (int a = 0; a < 4; ++a)
      if (end[a] > 2 * live[a] + 4096) {
        L.compacted = true;
        return false;
      }
    L.globalBytes = round64(static_cast<uint32_t>(end[0]));
    L.voiceBytes = round64(static_cast<uint32_t>(end[1]));
    L.sideGlobalBytes = round64(static_cast<uint32_t>(end[2]));
    L.sideVoiceBytes = round64(static_cast<uint32_t>(end[3]));
    return true;
  }

  // ---- state ----------------------------------------------------------------------------------------------
  struct Step {
    NodeIndex node;
    uint32_t scc;
  };
  struct DfsFrame {
    NodeIndex n;
    uint32_t e;
  };

  const ScheduleOptions& opt_;
  const TypedPatch* tp_;
  std::shared_ptr<TypedPatch> work_;
  ScheduleResult res_;

  Adjacency adj_;
  const AtomId atomPlugin_ = atomId("plugin");  // VP.4
  std::vector<NK> nk_;
  std::vector<Poly> poly_;
  std::vector<Rate> rate_;
  std::vector<uint16_t> width_;
  std::vector<uint8_t> reducer_, stateful_, split_, color_, ctl_;
  std::optional<ValueRanges> ranges_;  // FD.1: of the final patch (markSplits)
  std::vector<uint32_t> cutKey_;       // FD.1 (markSplits): per cut candidate, 0 (a z1) or its delay line's tap age
  std::vector<NodeIndex> cutReady_;
  // TMM.6: per node the oversample factor it runs at, and whether it is a rate converter (kConvUp: oversample_up /
  // _phase / _hold, output at its region's rate; kConvDown: oversample_down / _any, output at the base rate).
  std::vector<uint16_t> factor_;
  std::vector<uint8_t> conv_;
  static constexpr uint8_t kConvUp = 1, kConvDown = 2;
  std::vector<uint32_t> succBegin_;
  std::vector<Edge> succ_;
  std::vector<uint32_t> sccOf_, sccBegin_, sccNodes_;
  std::vector<uint8_t> cyclic_;
  std::vector<SolveInfo> solves_;
  std::vector<uint32_t> bodyOf_;
  std::vector<int32_t> sccStage_, outStage_;
  std::vector<uint32_t> sccClass_, sccSub_;
  // FD.1b: per node, a delay line cut for a run-time bound (markSplits; rtKey_ its scratch); per SCC, a loop with such
  // cuts (subBlockOf); while emitting, whether the open region is one (it takes no other loop).
  std::vector<uint8_t> rtCut_, sccRt_;
  std::vector<uint32_t> rtKey_;
  bool regionRt_ = false;
  std::vector<uint8_t> sccFree_;  // FD.6: a free-running item (markFreeRunning)
  std::vector<uint32_t> coneHint_;  // DQ.1a: per node (setConeHint)
  std::vector<uint32_t> sccCone_;   // DQ.1a: per item, its voice cone + 1 (0: none)
  uint32_t regionCone_ = 0;         // … of the region emit() is filling
  uint8_t regionFree_ = 0;        // … of the region emit() is filling
  bool regionPlugin_ = false;     // AQ.25: … whether that is a hosted plugin's
  bool closeRegion_ = false;      // the next openRegion starts a new region
  std::vector<uint32_t> sccOrder_;
  std::vector<Step> steps_;
  std::vector<uint8_t> itemMark_;
  std::vector<uint32_t> itemDeg_;
  std::vector<uint32_t> paramSlot_, inputOrdinal_;
  std::unordered_map<uint64_t, uint32_t> constIndex_;
  std::vector<uint32_t> outBase_;
  std::vector<Operand> outOps_;
  std::vector<uint64_t> chLive_;  // FD.5: per op node, the channels something reads (markLiveChannels)
  std::vector<Val> vals_;
  std::unordered_map<uint32_t, std::vector<Operand>> needs_;
  std::unordered_map<uint32_t, uint8_t> broadcastDone_;
  std::unordered_map<uint64_t, Operand> broadcastOf_;
  std::vector<uint32_t> regionStage_;
  std::vector<Use> uses_;
  uint32_t curSolve_ = kNone;
  std::vector<Op> writes_;
  std::vector<DfsFrame> dfs_;
  std::vector<uint32_t> items_, heap_, seq_;
  std::vector<KIn> kins_, kreads_;
  std::vector<Operand> outs_, insStack_;
  std::vector<uint32_t> reduceVals_;
  std::vector<PendingState> pending_;
};

}  // namespace

const StateEntry* StateLayout::find(uint64_t key, uint16_t channel, Poly arena) const noexcept {
  for (const StateEntry& e : entries)
    if (e.key == key && e.channel == channel && e.arena == arena) return &e;
  return nullptr;
}

uint32_t Schedule::blockBuffers() const noexcept {
  uint32_t n = 0;
  for (const Buffer& b : buffers) n += b.cls == Buffer::Class::Block;
  return n;
}

uint32_t Schedule::patternBuffers() const noexcept {
  uint32_t n = 0;
  for (const Buffer& b : buffers) n += b.cls == Buffer::Class::Pattern;
  return n;
}

bool memoOp(const Op& op) noexcept {
  return op.kind == OpKind::Kernel && op.state == kNone &&
         (op.resource == kNone || dsp::kernelInfo(op.kernel).resource == dsp::Resource::Curve);
}

bool memoExternal(const External& x) noexcept {
  if (x.source != External::Source::Engine || x.poly != Poly::Global || x.rate == Rate::Audio) return false;
  const std::string_view n = atomSignature(x.atom).name;
  return n == "transport.bpm" || n == "transport.playing";
}

ScheduleResult scheduleDetailed(const TypedPatch& patch, const ScheduleOptions& options) {
  ScheduleResult r = Scheduler(patch, options).run();
  // DQ.1a: voice cones — found on this schedule, then the patch scheduled again with each cone's items together.
  if (r.ok() && options.sleep && options.voiceCones) {
    std::vector<VoiceConeCondition> conditions;
    std::vector<uint32_t> hint = draftVoiceCones(r.schedule, &conditions);
    if (!conditions.empty()) {
      Scheduler again(patch, options);
      again.setConeHint(std::move(hint));
      ScheduleResult r2 = again.run();
      if (r2.ok()) {
        planVoiceCones(r2.schedule, conditions);
        r = std::move(r2);
      }
    }
  }
  if (r.ok()) {
    planSleep(r.schedule);
    if (!options.sleep) {  // nothing sleeps; the voice tail stays (voice end does not depend on the switch)
      const uint32_t tail = r.schedule.sleep.voiceTailFrames;
      r.schedule.sleep = SleepPlan{};
      r.schedule.sleep.voiceTailFrames = tail;
    }
  }
  return r;
}

Result<Schedule> schedule(const TypedPatch& patch, const ScheduleOptions& options) {
  ScheduleResult r = scheduleDetailed(patch, options);
  if (r.ok()) return std::move(r.schedule);
  Error e;
  e.code = r.diagnostics.front().code;
  e.location = r.diagnostics.front().location;
  for (size_t i = 0; i < r.diagnostics.size(); ++i) {
    if (i) e.message += '\n';
    e.message += options.source.text.empty() ? r.diagnostics[i].message
                                             : formatDiagnostic(options.source.text, r.diagnostics[i]);
  }
  return e;
}

}  // namespace pq::graph
