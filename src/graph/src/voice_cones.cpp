// DQ.1a: the voice cones of a schedule (pq/graph/schedule.h "Voice cones"). A cone is the per-voice work a
// block-constant condition keeps exactly silent; this file finds it (draftVoiceCones, on a first schedule, so the
// scheduler can order each cone's items together) and builds the plan the backends run (planVoiceCones, on the final
// schedule).
//
// Values are op outputs (a value id per output of every op), found by replaying the buffer writes in op order (as the
// sleep plan does), so physical buffer reuse never confuses two values. Under H_c ("the condition c is ±0 in every
// occupied lane; the cone's states are quiescent") each value of the condition's voice stage is ZERO (exactly ±0),
// KNOWN (an exact 8-lane pattern: literals and what stateless kernels make of them and of zeros, evaluated by the
// kernels themselves) or unknown. A greatest fixpoint over the values the condition reaches (feedback through z1s:
// an envelope's level that is 0 and stays 0). Then the skip set: the ops whose every output is zero or read only by
// skipped ops, stateful ones only when H keeps their state.
#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <numeric>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "pq/dsp/atoms.h"
#include "pq/dsp/kernel.h"
#include "pq/graph/atoms.h"
#include "pq/graph/schedule.h"

namespace pq::graph {

namespace {

using dsp::Atom;
using dsp::SilenceRule;

bool isZero(float v) noexcept { return (std::bit_cast<uint32_t>(v) & 0x7FFFFFFFu) == 0; }

// A cone's smallest worth: fewer skipped ops than this cost about what the check does.
constexpr uint32_t kMinConeOps = 4;

enum class InKind : uint8_t { Other, Value, Const };
struct In {
  InKind kind = InKind::Other;
  uint32_t index = kNone;  // Value: value id; Const: Schedule::constants index
  uint32_t ramp = kNone;   // Schedule::rampOf: the op reads this ramp instead while it moves (pq/graph/schedule.h)
};

// A per-lane state whose quiescence is one word check per occupied lane: the memory atoms with one [8] history
// (z1 and its split halves, the edge detectors). Not delay lines, not decaying filters (their check is elsewhere).
bool memoryCheckable(Atom a) noexcept {
  switch (a) {
    case Atom::Z1: case Atom::Z1Read: case Atom::Z1Write: case Atom::Rise: case Atom::Fall: case Atom::Change: return true;
    default: return false;
  }
}
bool isSampleRead(Atom a) noexcept { return a == Atom::SampleReadCubic || a == Atom::SampleReadLinear; }

enum : uint8_t { kUnknown = 0, kZero = 1, kKnown = 2 };

class Cones {
public:
  explicit Cones(const Schedule& s) : s_(s), n_(static_cast<uint32_t>(s.ops.size())) { index(); }

  // The skip set of the cone of condition value `cond` (an output of a Control op of voice stage `stage`): per op 1 =
  // skipped; `claimed` ops (other cones) are never skipped. Returns the skipped op count; `states` the state entries
  // whose quiescence H assumes (and their kinds).
  uint32_t analyse(uint32_t stage, uint32_t cond, const std::vector<uint8_t>& claimed, std::vector<uint8_t>& skip,
                   std::vector<SleepState>& states, const std::vector<uint8_t>* allowed = nullptr) {
    classify(stage, cond);
    skip.assign(n_, 0);
    for (uint32_t i : reach_) skip[i] = (skippable(i) && !claimed[i] && (allowed == nullptr || (*allowed)[i])) ? 1 : 0;
    close(skip);
    states.clear();
    std::vector<uint8_t> seen(s_.state.entries.size(), 0);
    // The ramps whose rest H assumes: every ramped input of a reached op whose source is ZERO.
    for (uint32_t i : reach_) {
      for (uint32_t k = 0; k < s_.ops[i].numIn; ++k) {
        const In& x = in(i, k);
        if (x.ramp == kNone || x.ramp >= s_.ramps.size() || stateOfBase(x) != kZero) continue;
        const uint32_t rop = s_.ramps[x.ramp].op;
        const uint32_t e = rop < n_ ? s_.ops[rop].state : kNone;
        if (e == kNone || e >= seen.size() || seen[e]) continue;
        seen[e] = 1;
        states.push_back({e, SleepStateKind::Ramp, 0});
      }
    }
    for (uint32_t i : reach_) {
      const Op& op = s_.ops[i];
      if (op.kind != OpKind::Kernel || op.state == kNone || op.state >= seen.size() || seen[op.state]) continue;
      SleepStateKind k{};
      if (!reliedState(i, k)) continue;
      seen[op.state] = 1;
      states.push_back({op.state, k, 0});
    }
    uint32_t count = 0;
    for (uint32_t i = 0; i < n_; ++i) count += skip[i];
    return count;
  }
  // The classification under the cone of `cond` alone (what fillsOf and close read): analyse does it too.
  void prepare(uint32_t stage, uint32_t cond) { classify(stage, cond); }
  // Drops from `skip` every op whose non-zero output something that runs reads, until stable.
  void close(std::vector<uint8_t>& skip) const {
    for (bool changed = true; changed;) {
      changed = false;
      for (uint32_t i = 0; i < n_; ++i) {
        if (!skip[i]) continue;
        const Op& op = s_.ops[i];
        if (op.kind == OpKind::Reduce) continue;  // (skipped, it adds nothing to its accumulator)
        bool ok = true;
        for (uint32_t o = 0; o < op.numOut && ok; ++o) {
          const uint32_t v = valBase_[i] + o;
          if (val_[v] == kZero) continue;
          if (outside_[v]) ok = false;
          for (uint32_t q : readers_[v])
            if (!skip[q]) ok = false;
        }
        if (!ok) {
          skip[i] = 0;
          changed = true;
        }
      }
    }
  }
  // Values that skipped ops make and something that runs reads (they are all zero under H): the buffers to fill.
  bool fillsOf(const std::vector<uint8_t>& skip, uint32_t region, std::vector<uint32_t>& out) const {
    const Region& reg = s_.regions[region];
    for (uint32_t i = reg.firstOp; i < reg.firstOp + reg.numOps; ++i) {
      const Op& op = s_.ops[i];
      if (op.kind == OpKind::Reduce) continue;  // its accumulator is the group loop's, not this region's value
      for (uint32_t o = 0; o < op.numOut; ++o) {
        const uint32_t v = valBase_[i] + o;
        bool read = outside_[v] != 0;
        for (uint32_t q : readers_[v]) read = read || !skip[q];
        if (!read) continue;
        if (val_[v] != kZero) return false;  // (close() keeps none)
        const Operand& w = s_.operands[op.firstOperand + op.numIn + o];
        if (w.kind != Operand::Kind::Buffer || w.index >= s_.buffers.size() || s_.buffers[w.index].perGroup || passBuf_[w.index])
          return false;
        if (std::find(out.begin(), out.end(), w.index) == out.end()) out.push_back(w.index);
      }
    }
    return true;
  }
  uint32_t stageOf(uint32_t op) const noexcept { return stageOf_[op]; }
  uint32_t regionOf(uint32_t op) const noexcept { return regionOf_[op]; }
  uint32_t valueOf(uint32_t op, uint32_t out) const noexcept { return valBase_[op] + out; }
  // The voice stages' bool Control ops that something of their stage reads (the candidates).
  std::vector<uint32_t> candidates() const {
    std::vector<uint32_t> out;
    for (uint32_t i = 0; i < n_; ++i) {
      if (!voiceStage(i) || regionKind(i) != RegionKind::Control) continue;
      const Op& op = s_.ops[i];
      if (op.kind != OpKind::Kernel || op.numOut == 0 || !(dsp::kernelInfo(op.kernel).boolOut & 1u)) continue;
      if (!readers_[valBase_[i]].empty()) out.push_back(i);
    }
    return out;
  }
  bool voiceStage(uint32_t op) const noexcept {
    return stageOf_[op] != kNone && s_.stages[stageOf_[op]].poly == Poly::Voice;
  }
  RegionKind regionKind(uint32_t op) const noexcept { return s_.regions[regionOf_[op]].kind; }

private:
  // ---- indexing ---------------------------------------------------------------------------------------------------
  void index() {
    regionOf_.assign(n_, kNone);
    stageOf_.assign(n_, kNone);
    for (uint32_t k = 0; k < s_.stages.size(); ++k) {
      const Stage& st = s_.stages[k];
      for (uint32_t r = st.firstRegion; r < st.firstRegion + st.numRegions && r < s_.regions.size(); ++r) {
        const Region& reg = s_.regions[r];
        for (uint32_t i = reg.firstOp; i < reg.firstOp + reg.numOps && i < n_; ++i) {
          regionOf_[i] = r;
          stageOf_[i] = k;
        }
      }
    }
    valBase_.assign(n_ + 1, 0);
    for (uint32_t i = 0; i < n_; ++i) valBase_[i + 1] = valBase_[i] + s_.ops[i].numOut;
    const uint32_t nv = valBase_[n_];
    valOp_.assign(nv, 0);
    for (uint32_t i = 0; i < n_; ++i)
      for (uint32_t o = 0; o < s_.ops[i].numOut; ++o) valOp_[valBase_[i] + o] = i;
    readers_.assign(nv, {});
    outside_.assign(nv, 0);
    inBase_.assign(n_ + 1, 0);
    ins_.clear();
    std::vector<uint32_t> lastWriter(s_.buffers.size(), kNone);
    auto mark = [&](const Operand& o) {  // read outside every op (solver, outputs, probes)
      if (o.kind == Operand::Kind::Buffer && o.index < lastWriter.size() && lastWriter[o.index] != kNone)
        outside_[lastWriter[o.index]] = 1;
    };
    for (uint32_t i = 0; i < n_; ++i) {
      const Op& op = s_.ops[i];
      inBase_[i] = static_cast<uint32_t>(ins_.size());
      for (uint32_t k = 0; k < op.numIn; ++k) {
        const Operand& o = s_.operands[op.firstOperand + k];
        In in;
        if (o.kind == Operand::Kind::Const) {
          in.kind = InKind::Const;
          in.index = o.index;
        } else if (o.kind == Operand::Kind::Buffer && o.index < lastWriter.size() && lastWriter[o.index] != kNone) {
          const uint32_t w = lastWriter[o.index];
          if (stageOf_[valOp_[w]] == stageOf_[i]) {
            in.kind = InKind::Value;
            in.index = w;
            readers_[w].push_back(i);
          } else {
            outside_[w] = 1;  // a later stage reads it
          }
        }
        if (!s_.rampOf.empty() && op.firstOperand + k < s_.rampOf.size()) in.ramp = s_.rampOf[op.firstOperand + k];
        ins_.push_back(in);
      }
      for (uint32_t k = 0; k < op.numOut; ++k) {
        const Operand& o = s_.operands[op.firstOperand + op.numIn + k];
        if (o.kind == Operand::Kind::Buffer && o.index < lastWriter.size()) lastWriter[o.index] = valBase_[i] + k;
      }
      // A voice value is read after its stage, per group, when it is an output or a probe; perGroup buffers are read
      // by later stages (handled above). Mark them once the stage's last op has written.
      if (i + 1 == n_ || stageOf_[i + 1] != stageOf_[i]) {
        for (const OutputRef& out : s_.outputs)  // (OutputRef::stage: the stage's number; ProbeRef::stage its position)
          if (out.poly == Poly::Voice && stageOf_[i] != kNone && out.stage == s_.stages[stageOf_[i]].index) mark(out.value);
        for (const ProbeRef& pr : s_.probes)
          if (pr.poly == Poly::Voice && pr.stage == stageOf_[i]) mark(pr.value);
      }
    }
    inBase_[n_] = static_cast<uint32_t>(ins_.size());
    for (const OutputRef& out : s_.outputs)
      if (out.poly == Poly::Global) mark(out.value);
    for (const SolveBlock& sb : s_.solves)
      for (uint32_t i = sb.firstOp; i < sb.firstOp + sb.numOps && i < n_; ++i)
        for (uint32_t o = 0; o < s_.ops[i].numOut; ++o) outside_[valBase_[i] + o] = 1;
    // Memory halves: a split read's history is its write half's input.
    writerOf_.assign(s_.state.entries.size(), kNone);
    for (uint32_t i = 0; i < n_; ++i) {
      const Op& op = s_.ops[i];
      if (op.kind == OpKind::Kernel && op.state != kNone && op.state < writerOf_.size() && op.kernel == Atom::Z1Write)
        writerOf_[op.state] = i;
    }
    readersOfState_.assign(s_.state.entries.size(), {});
    for (uint32_t i = 0; i < n_; ++i) {
      const Op& op = s_.ops[i];
      if (op.kind == OpKind::Kernel && op.state != kNone && op.state < readersOfState_.size() && op.kernel == Atom::Z1Read)
        readersOfState_[op.state].push_back(i);
    }
    pass_.assign(n_, 0);
    passBuf_.assign(s_.buffers.size(), 0);
    for (uint32_t i : s_.passOps)
      if (i < n_) {
        pass_[i] = 1;
        for (const Operand& o : s_.outputsOf(s_.ops[i]))  // (read through a pointer slot a skipped op does not reset)
          if (o.kind == Operand::Kind::Buffer && o.index < passBuf_.size()) passBuf_[o.index] = 1;
      }
  }
  const In& in(uint32_t op, uint32_t k) const noexcept { return ins_[inBase_[op] + k]; }

  // ---- classification under H -----------------------------------------------------------------------------------
  uint8_t stateOf(const In& x) const noexcept {
    // A ramped input reads the ramp while it moves: exactly its source only once the ramp rests on it, so ZERO when
    // the source is (and H holds the ramp at rest on 0: a relied state), else unknown.
    if (x.ramp != kNone) return stateOfBase(x) == kZero ? kZero : kUnknown;
    return stateOfBase(x);
  }
  uint8_t stateOfBase(const In& x) const noexcept {
    switch (x.kind) {
      case InKind::Const: return isZero(s_.constants[x.index].value) ? kZero : kKnown;
      case InKind::Value: return val_[x.index];
      default: return kUnknown;
    }
  }
  const float* patternOf(const In& x, float* tmp) const noexcept {
    if (x.kind == InKind::Const) {
      std::fill(tmp, tmp + 8, s_.constants[x.index].value);
      return tmp;
    }
    if (val_[x.index] == kZero) {
      std::fill(tmp, tmp + 8, 0.0f);
      return tmp;
    }
    return known_.data() + static_cast<size_t>(x.index) * 8;
  }
  // The ops the condition's value reaches inside its stage (through readers, and from a z1's write half to its reads).
  void reachFrom(uint32_t stage, uint32_t cond) {
    reach_.clear();
    std::vector<uint8_t> in(n_, 0);
    std::vector<uint32_t> work{valOp_[cond]};
    in[valOp_[cond]] = 1;
    while (!work.empty()) {
      const uint32_t i = work.back();
      work.pop_back();
      auto add = [&](uint32_t q) {
        if (q < n_ && !in[q] && stageOf_[q] == stage) {
          in[q] = 1;
          work.push_back(q);
        }
      };
      const Op& op = s_.ops[i];
      for (uint32_t o = 0; o < op.numOut; ++o)
        for (uint32_t q : readers_[valBase_[i] + o]) add(q);
      if (op.kind == OpKind::Kernel && op.kernel == Atom::Z1Write && op.state < readersOfState_.size())
        for (uint32_t q : readersOfState_[op.state]) add(q);
    }
    for (uint32_t i = 0; i < n_; ++i)
      if (in[i] && i != valOp_[cond]) reach_.push_back(i);
  }
  void classify(uint32_t stage, uint32_t cond) {
    const uint32_t nv = valBase_[n_];
    val_.assign(nv, kUnknown);
    known_.assign(static_cast<size_t>(nv) * 8, 0.0f);
    reachFrom(stage, cond);
    val_[cond] = kZero;
    for (uint32_t i : reach_)
      for (uint32_t o = 0; o < s_.ops[i].numOut; ++o) val_[valBase_[i] + o] = kZero;  // optimistic
    for (bool changed = true; changed;) {
      changed = false;
      for (uint32_t i : reach_) {
        const Op& op = s_.ops[i];
        for (uint32_t o = 0; o < op.numOut; ++o) {
          const uint32_t v = valBase_[i] + o;
          const uint8_t was = val_[v];
          uint8_t now = rule(i, o);
          if (was != kZero && now == kZero) now = was;  // removal only: the greatest fixpoint
          if (now != was) {
            val_[v] = now;
            if (was == kZero) changed = true;
          }
        }
      }
    }
  }
  // Output o of op i under H (given the current classification of its inputs).
  uint8_t rule(uint32_t i, uint32_t o) {
    const Op& op = s_.ops[i];
    if (op.kind != OpKind::Kernel) return kUnknown;
    const dsp::KernelInfo& info = dsp::kernelInfo(op.kernel);
    if (info.stateSize != 0) {
      if (isSampleRead(op.kernel)) return o <= 2 && op.numIn > 1 && stateOf(in(i, 1)) == kZero ? kZero : kUnknown;  // (reset: input 1; the slot is no operand)
      if (!memoryCheckable(op.kernel) || o != 0) return kUnknown;
      if (op.kernel == Atom::Z1Read) {
        const uint32_t w = op.state < writerOf_.size() ? writerOf_[op.state] : kNone;
        return w != kNone && s_.ops[w].numIn >= 1 && stateOf(in(w, 0)) == kZero ? kZero : kUnknown;
      }
      return op.numIn >= 1 && stateOf(in(i, 0)) == kZero ? kZero : kUnknown;
    }
    if (info.resource != dsp::Resource::None) return kUnknown;
    // Every input known: the kernel's own value (bit for bit what it computes on these patterns).
    bool all = op.numIn > 0 && op.numIn <= 16;
    for (uint32_t k = 0; k < op.numIn && all; ++k) all = stateOf(in(i, k)) != kUnknown;
    if (all) return evaluate(i, o);
    if (op.kernel == Atom::Select && op.numIn == 3) {
      const uint8_t c = stateOf(in(i, 0));
      if (c == kZero) return stateOf(in(i, 2)) == kZero ? kZero : kUnknown;
    }
    const dsp::SilenceInfo si = dsp::silenceInfo(op.kernel);
    const uint32_t mask = op.numIn >= 32 ? si.inputs : si.inputs & ((1u << op.numIn) - 1u);
    switch (si.rule) {
      case SilenceRule::Any:
        for (uint32_t k = 0; k < op.numIn && k < 32; ++k)
          if (((mask >> k) & 1u) && stateOf(in(i, k)) == kZero) return kZero;
        return kUnknown;
      case SilenceRule::All: {
        if (mask == 0) return kUnknown;
        for (uint32_t k = 0; k < op.numIn && k < 32; ++k)
          if (((mask >> k) & 1u) && stateOf(in(i, k)) != kZero) return kUnknown;
        return kZero;
      }
      case SilenceRule::Clip: {
        if (op.numIn < 3 || stateOf(in(i, 0)) != kZero) return kUnknown;
        const In &lo = in(i, 1), &hi = in(i, 2);
        if (lo.kind != InKind::Const || hi.kind != InKind::Const) return kUnknown;
        return s_.constants[lo.index].value <= 0.0f && s_.constants[hi.index].value >= 0.0f ? kZero : kUnknown;
      }
      case SilenceRule::MulAdd:
        return op.numIn >= 3 && (stateOf(in(i, 0)) == kZero || stateOf(in(i, 1)) == kZero) && stateOf(in(i, 2)) == kZero
                   ? kZero
                   : kUnknown;
      default: return kUnknown;
    }
  }
  // Runs op i's kernel once on its known input patterns (one frame, 8 lanes, every input a pattern): output o's
  // pattern (kept in known_), or zero.
  uint8_t evaluate(uint32_t i, uint32_t o) {
    const Op& op = s_.ops[i];
    const uint32_t mask = op.numIn >= 32 ? ~0u : (1u << op.numIn) - 1u;
    const dsp::KernelFn fn = dsp::findKernel(op.kernel, 8, mask);
    if (fn == nullptr || op.numOut > 8) return kUnknown;
    alignas(32) float tmp[16][8];
    const float* ins[16];
    for (uint32_t k = 0; k < op.numIn; ++k) ins[k] = patternOf(in(i, k), tmp[k]);
    alignas(32) float outs[8][16];
    float* outp[8];
    for (uint32_t k = 0; k < op.numOut; ++k) {
      std::fill(outs[k], outs[k] + 16, 0.0f);
      outp[k] = outs[k];
    }
    dsp::KernelArgs a;
    a.in = ins;
    a.out = outp;
    a.frames = 1;
    a.numIn = op.numIn;
    a.numOut = op.numOut;
    a.splMask = mask;
    fn(a);
    bool zero = true;
    for (uint32_t l = 0; l < 8; ++l) zero = zero && isZero(outs[o][l]);
    if (zero) return kZero;
    std::memcpy(known_.data() + static_cast<size_t>(valBase_[i] + o) * 8, outs[o], sizeof(float) * 8);
    return kKnown;
  }

  // ---- the skip set ---------------------------------------------------------------------------------------------
  // Whether op i may be skipped at all (before what reads its outputs is considered).
  bool skippable(uint32_t i) const noexcept {
    const Region& reg = s_.regions[regionOf_[i]];
    if (reg.kind == RegionKind::Control || reg.numSolves > 0 || reg.factor > 1 || pass_[i]) return false;
    const Op& op = s_.ops[i];
    if (op.kind == OpKind::Reduce)  // a sum of ±0 adds nothing
      return op.numIn >= 1 && atomSignature(op.atom).name == "voice_sum" && stateOf(in(i, 0)) == kZero;
    if (op.kind != OpKind::Kernel) return false;
    const dsp::KernelInfo& info = dsp::kernelInfo(op.kernel);
    if (op.kernel == Atom::ParamRamp) return false;
    if (op.kernel == Atom::VoiceTap) return true;  // a display sink: records nothing while skipped
    if (info.stateSize == 0) return true;
    SleepStateKind k{};
    return reliedState(i, k);
  }
  // A stateful op whose state H assumes quiescent (its zero outputs rest on it), and how the host checks it.
  bool reliedState(uint32_t i, SleepStateKind& kind) const noexcept {
    const Op& op = s_.ops[i];
    if (op.kind != OpKind::Kernel || op.numOut == 0) {
      if (op.kind == OpKind::Kernel && op.kernel == Atom::Z1Write && op.numIn >= 1 && stateOf(in(i, 0)) == kZero) {
        kind = SleepStateKind::Memory;
        return true;
      }
      return false;
    }
    if (val_[valBase_[i]] != kZero) return false;
    if (isSampleRead(op.kernel)) {
      kind = SleepStateKind::SampleRead;
      return true;
    }
    if (memoryCheckable(op.kernel)) {
      kind = SleepStateKind::Memory;
      return true;
    }
    return false;
  }

  const Schedule& s_;
  uint32_t n_;
  std::vector<uint32_t> regionOf_, stageOf_, valBase_, valOp_, inBase_, writerOf_;
  std::vector<In> ins_;
  std::vector<std::vector<uint32_t>> readers_, readersOfState_;
  std::vector<uint8_t> outside_, pass_, passBuf_, val_;
  std::vector<float> known_;
  std::vector<uint32_t> reach_;
};

// The cones of `s` from the conditions (Control ops); per cone its skip set (disjoint), states and condition value.
struct Found {
  uint32_t op = kNone;    // the condition's op
  uint32_t stage = 0;
  std::vector<uint8_t> skip;
  std::vector<SleepState> states;
  uint32_t count = 0;
};

std::vector<Found> findCones(Cones& c, const Schedule& s, std::vector<uint32_t> conds) {
  const auto n = static_cast<uint32_t>(s.ops.size());
  std::vector<Found> all;
  std::vector<uint8_t> none(n, 0);
  for (const uint32_t op : conds) {
    Found f;
    f.op = op;
    f.stage = c.stageOf(op);
    f.count = c.analyse(f.stage, c.valueOf(op, 0), none, f.skip, f.states);
    if (f.count >= kMinConeOps) all.push_back(std::move(f));
  }
  // The largest first; each later one without what an earlier one took.
  std::stable_sort(all.begin(), all.end(), [](const Found& a, const Found& b) { return a.count > b.count; });
  std::vector<uint8_t> claimed(n, 0);
  std::vector<Found> out;
  for (Found& f : all) {
    f.count = c.analyse(f.stage, c.valueOf(f.op, 0), claimed, f.skip, f.states);
    if (f.count < kMinConeOps) continue;
    for (uint32_t i = 0; i < n; ++i) claimed[i] = claimed[i] || f.skip[i];
    out.push_back(std::move(f));
  }
  return out;
}

}  // namespace

std::vector<uint32_t> draftVoiceCones(const Schedule& s, std::vector<VoiceConeCondition>* conditions) {
  std::vector<uint32_t> hint;
  if (conditions != nullptr) conditions->clear();
  bool anyVoice = false;
  for (const Stage& st : s.stages) anyVoice = anyVoice || st.poly == Poly::Voice;
  if (!anyVoice || s.rewritten) return hint;
  Cones c(s);
  const std::vector<Found> found = findCones(c, s, c.candidates());
  if (found.empty()) return hint;
  NodeIndex maxNode = 0;
  for (const Op& op : s.ops)
    if (op.node != kNone) maxNode = std::max(maxNode, op.node);
  hint.assign(static_cast<size_t>(maxNode) + 1, 0);
  // A node is hinted when every op of it is skipped by the same cone.
  std::vector<uint32_t> state(hint.size(), 0);  // 0 unseen, k + 1 cone k, kNone mixed
  for (uint32_t k = 0; k < found.size(); ++k)
    for (uint32_t i = 0; i < s.ops.size(); ++i) {
      if (!found[k].skip[i]) continue;
      const NodeIndex nd = s.ops[i].node;
      if (nd == kNone) continue;
      state[nd] = state[nd] == 0 || state[nd] == k + 1 ? k + 1 : kNone;
    }
  for (uint32_t i = 0; i < s.ops.size(); ++i) {  // an op of a hinted node that no cone skips mixes it
    const NodeIndex nd = s.ops[i].node;
    if (nd == kNone || state[nd] == 0 || state[nd] == kNone) continue;
    if (!found[state[nd] - 1].skip[i]) state[nd] = kNone;
  }
  for (size_t nd = 0; nd < hint.size(); ++nd) hint[nd] = state[nd] != kNone ? state[nd] : 0;
  if (conditions != nullptr)
    for (const Found& f : found) conditions->push_back({s.ops[f.op].node, s.ops[f.op].kernel});
  return hint;
}

void planVoiceCones(Schedule& s, std::span<const VoiceConeCondition> conditions) {
  s.cones = VoiceConePlan{};
  if (conditions.empty() || s.rewritten) return;
  Cones c(s);
  const auto n = static_cast<uint32_t>(s.ops.size());
  // The condition ops of this schedule: the first schedule's, by node and kernel among the candidates (channel 0, a bool
  // output read in a voice stage's Control region). BR.AG: by node alone it took the node's first Control op, another
  // op than the condition when the node lowers to several; a condition that names none or several plans no cone.
  const std::vector<uint32_t> cands = c.candidates();
  std::vector<uint32_t> conds;
  for (const VoiceConeCondition& cond : conditions) {
    uint32_t best = kNone, matches = 0;
    for (const uint32_t i : cands)
      if (s.ops[i].node == cond.node && s.ops[i].kernel == cond.kernel && s.ops[i].channel == 0) {
        best = i;
        ++matches;
      }
    if (matches == 1) conds.push_back(best);
  }
  std::vector<Found> found = findCones(c, s, conds);
  if (found.empty()) return;
  // Whole regions only: a region with an op its cone does not skip runs, and what it reads stops being skippable.
  std::vector<uint8_t> claimed(n, 0);
  for (Found& f : found) {
    for (bool changed = true; changed;) {
      changed = false;
      std::vector<uint8_t> allowed(n, 0);
      for (uint32_t r = 0; r < s.regions.size(); ++r) {
        const Region& reg = s.regions[r];
        if (reg.numOps == 0 || reg.stage != s.stages[f.stage].index) continue;
        bool pure = true;
        for (uint32_t i = reg.firstOp; i < reg.firstOp + reg.numOps && pure; ++i) pure = f.skip[i] != 0;
        if (pure)
          for (uint32_t i = reg.firstOp; i < reg.firstOp + reg.numOps; ++i) allowed[i] = 1;
      }
      const uint32_t before = f.count;
      f.count = c.analyse(f.stage, c.valueOf(f.op, 0), claimed, f.skip, f.states, &allowed);
      // Fills must be plain buffers: a region whose live-out is not one runs.
      for (uint32_t r = 0; r < s.regions.size(); ++r) {
        const Region& reg = s.regions[r];
        if (reg.numOps == 0 || !f.skip[reg.firstOp]) continue;
        std::vector<uint32_t> fills;
        if (!c.fillsOf(f.skip, r, fills)) {
          for (uint32_t i = reg.firstOp; i < reg.firstOp + reg.numOps; ++i) f.skip[i] = 0;
          c.close(f.skip);
          changed = true;
        }
      }
      f.count = 0;
      for (uint32_t i = 0; i < n; ++i) f.count += f.skip[i];
      changed = changed || f.count != before;
      if (f.count < kMinConeOps) break;
    }
    for (uint32_t i = 0; i < n; ++i) claimed[i] = claimed[i] || f.skip[i];
  }
  VoiceConePlan& plan = s.cones;
  plan.regions.assign(s.regions.size(), VoiceConeRegion{});
  for (const Found& f : found) {
    if (f.count < kMinConeOps) continue;
    VoiceCone cone;
    cone.stage = f.stage;
    cone.cond = s.operands[s.ops[f.op].firstOperand + s.ops[f.op].numIn];
    if (cone.cond.kind != Operand::Kind::Buffer) continue;
    const auto id = static_cast<uint32_t>(plan.cones.size());
    // Every skipped op in a whole region of the cone, each region's fills plain buffers (the loop above converged on
    // that; checked again under this cone's own classification): else the cone is dropped, never half-planned (an op
    // counted as skipped that runs would read what a skipped region did not fill).
    c.prepare(f.stage, c.valueOf(f.op, 0));
    std::vector<std::pair<uint32_t, std::vector<uint32_t>>> regs;
    std::vector<uint8_t> covered(n, 0);
    bool ok = true;
    for (uint32_t r = 0; r < s.regions.size() && ok; ++r) {
      const Region& reg = s.regions[r];
      if (reg.numOps == 0 || !f.skip[reg.firstOp]) continue;
      bool pure = true;
      for (uint32_t i = reg.firstOp; i < reg.firstOp + reg.numOps && pure; ++i) pure = f.skip[i] != 0;
      if (!pure) continue;
      std::vector<uint32_t> fills;
      ok = c.fillsOf(f.skip, r, fills);
      for (uint32_t i = reg.firstOp; i < reg.firstOp + reg.numOps; ++i) covered[i] = 1;
      regs.emplace_back(r, std::move(fills));
    }
    for (uint32_t i = 0; i < n && ok; ++i) ok = !f.skip[i] || covered[i];
    if (!ok || regs.empty()) continue;
    for (auto& [r, fills] : regs) {
      VoiceConeRegion& cr = plan.regions[r];
      cr.cone = id;
      cr.firstFill = static_cast<uint32_t>(plan.fills.size());
      cr.numFills = static_cast<uint32_t>(fills.size());
      plan.fills.insert(plan.fills.end(), fills.begin(), fills.end());
    }
    cone.firstState = static_cast<uint32_t>(plan.states.size());
    cone.numStates = static_cast<uint32_t>(f.states.size());
    plan.states.insert(plan.states.end(), f.states.begin(), f.states.end());
    plan.cones.push_back(cone);
  }
  if (plan.cones.empty()) plan = VoiceConePlan{};
}

}  // namespace pq::graph
