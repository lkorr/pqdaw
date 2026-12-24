// Schedule → LLVM IR (codegen.h says what is generated; pq/graph/schedule.h says how a Schedule must run).

#include "codegen.h"

#include <llvm/ADT/FloatingPointMode.h>
#include <cstdlib>
#include <llvm/IR/Attributes.h>
#include <llvm/IR/BasicBlock.h>
#include <llvm/IR/Constants.h>
#include <llvm/IR/DerivedTypes.h>
#include <llvm/IR/Function.h>
#include <llvm/IR/IRBuilder.h>
#include <llvm/IR/Instructions.h>
#include <llvm/IR/MDBuilder.h>
#include <llvm/IR/Verifier.h>
#include <llvm/Support/ModRef.h>
#include <llvm/Support/raw_ostream.h>

#include <algorithm>
#include <bit>
#include <cstddef>
#include <iterator>
#include <limits>
#include <map>
#include <numbers>
#include <set>
#include <tuple>
#include <unordered_map>

#include "ir_ops.h"
#include "pq/core/fast_math.h"
#include "pq/dsp/atom_state.h"
#include "pq/dsp/atoms.h"
#include "pq/dsp/curve.h"
#include "pq/dsp/frame_table.h"
#include "pq/dsp/frame_table_slot.h"
#include "pq/dsp/wave_live.h"
#include "pq/dsp/wave_live_ir.h"
#include "pq/dsp/wave_warp.h"
#include "pq/engine/newton.h"
#include "runtime.h"

namespace pq::jit::detail {

namespace {

namespace g = pq::graph;
namespace newton = pq::engine::newton;
using dsp::Atom;
using llvm::Value;

// The kernels' constants (src/dsp/src/kernels_math.cpp, kernels_gen.cpp), as the same float literals.
constexpr float kLn2 = 0.693147180559945309f;
constexpr float kLog2e = 1.44269504088896341f;
constexpr float kBelowOne = 0.99999994f;
constexpr float k2pm31 = 4.656612873077392578125e-10f;  // 2^-31
constexpr float k2pm24 = 5.9604644775390625e-08f;

// Code-size caps for fused runs (opCost units ≈ instructions per chunk; T1b.1-fix1, measured in bench/RESULTS.md).
constexpr uint32_t kMaxRunCost = 1024;         // a fused run is split before it grows past this
constexpr uint32_t kInterleaveBudget = 2048;   // chunks interleaved per iteration × run cost
constexpr size_t kMaxRunInvariants = 16;       // distinct pattern operands (params, constants) per fused run
constexpr uint32_t kMaxRunGains = 8;           // inline smoothed gains per fused run (two loop registers each: as many as above)
// T4.12: a voice stage with a chain above this cost gets no pair function. Twice a big chain's live values and staged
// state overflowed the 4 KiB frame that needs no stack probes (Operator with every section on: chains of 372–740,
// pair frames of 4.4 KiB; the corpus's chains are ≤ 232); such a stage runs group by group.
constexpr uint32_t kMaxPairChainCost = 320;
// TX.smooth: ... and a lower bound for a stage that runs param_ramp calls: a stage with calls holds the call scratch
// and the pointers its calls and ramp dispatch reuse (measured: the Operator's "full sines" pair frame went from 3.7 to
// 4.2 KiB with its 11 ramps at a chain cost inside (256, 320]; the corpus's chains, ≤ 232, keep their pairs).
constexpr uint32_t kMaxPairChainCostWithRamps = 256;
// T1b.x-perf (Q122): a Block region of a GLOBAL stage joins a chain only up to this cost. In a chain its ops run one
// frame at a time (scalar) instead of 8 frames per vector, which is free while they fill the recursions' idle issue
// slots and a loss once they outweigh them (measured: bench_devices, Saturator / EQ Eight).
constexpr uint32_t kMaxGlobalChainBlockCost = 96;
// TX.uniform-branch: a branch (graph::Schedule::branches) is taken in a Block region when the ops one of its sides
// guards cost at least this (opCost units): below it, the stores and loads where the guarded ops leave the fused run
// cost about what skipping them saves.
constexpr uint32_t kMinBranchCost = 8;
// FD.1b: a run-time bounded loop runs as slices from this many frames per sub-block, frame by frame below. Such a loop
// holds its delay lines' read and write calls, paid once per slice instead of once per frame, so slices win from two
// frames on (measured, bench/RESULTS.md FD.1b: the Delay Tap's echo at a 2-frame sub-block 19 against 27 ns/sample
// frame by frame, an 8-lane FDN at 6 frames 75 against 217).
constexpr uint32_t kMinBoundSlice = 2;
// ... and a global chain holds at most this many loop-invariant operands (params, constants, patterns: loaded once
// before the loop) plus state words (carried from frame to frame). Past the register file they spill, and a spilled
// state puts a store→load round trip on its recursion (measured: EQ Eight's 14 sections in one chain ran 2.3× slower
// than one loop per section).
constexpr size_t kMaxGlobalChainLive = 20;

static_assert(offsetof(dsp::KernelArgs, in) == 0 && offsetof(dsp::KernelArgs, out) == 8 &&
              offsetof(dsp::KernelArgs, state) == 16 && offsetof(dsp::KernelArgs, resource) == 24 &&
              offsetof(dsp::KernelArgs, frames) == 32 && offsetof(dsp::KernelArgs, numIn) == 36 &&
              offsetof(dsp::KernelArgs, numOut) == 38 && offsetof(dsp::KernelArgs, splMask) == 40 &&
              offsetof(dsp::KernelArgs, laneMask) == 44 && sizeof(dsp::KernelArgs) == 48,
              "the IR's KernelArgs struct type mirrors this layout");
static_assert(offsetof(engine::host::RunCtx, laneMask) == 0, "SM.14: the generated code loads the run record's first word");
static_assert(offsetof(dsp::PhasorState, incScale) == 32 && offsetof(dsp::PhasorState, halfSr) == 40);
static_assert(offsetof(dsp::FlipFlopState, prevClk) == 32 && offsetof(dsp::SampleHoldState, prevTrig) == 32);
static_assert(offsetof(dsp::CounterState, prevUp) == 32 && offsetof(dsp::CounterState, prevDown) == 64);
static_assert(offsetof(dsp::ClockDivState, prevClk) == 32 && offsetof(dsp::TimerState, prevTrig) == 32);

// dsp::inlineForm (pq/dsp/atoms.h) says which atoms are generated inline; the scheduler orders by the same list.
bool isElementwise(Atom a) noexcept {
  return dsp::inlineForm(a) == dsp::InlineForm::Elementwise || dsp::inlineForm(a) == dsp::InlineForm::Exact;
}

// Stateful atoms generated inline in per-frame contexts (one frame per evaluation; state in registers).
bool isSimpleStateful(Atom a) noexcept { return dsp::inlineForm(a) == dsp::InlineForm::Stateful; }

int exactOf(Atom a) noexcept {
  switch (a) {
    case Atom::Sin: return static_cast<int>(rt::Exact::Sin);
    case Atom::Tan: return static_cast<int>(rt::Exact::Tan);
    case Atom::Tanh: return static_cast<int>(rt::Exact::Tanh);
    case Atom::Exp: return static_cast<int>(rt::Exact::Exp);
    case Atom::Log: return static_cast<int>(rt::Exact::Log);
    case Atom::Pow: return static_cast<int>(rt::Exact::Pow);
    case Atom::CentsToHz: return static_cast<int>(rt::Exact::CentsToHz);
    case Atom::HzToCents: return static_cast<int>(rt::Exact::HzToCents);
    case Atom::DbToGain: return static_cast<int>(rt::Exact::DbToGain);
    case Atom::GainToDb: return static_cast<int>(rt::Exact::GainToDb);
    default: return -1;
  }
}

using Map = std::unordered_map<uint32_t, Value*>;  // buffer index → its value at the current frame (this width)
constexpr uint32_t kExternalKey = 0x80000000u;      // | external index: an engine block's loaded frame (read())

struct Frame {
  Value* t = nullptr;   // i64 frame index of the first frame this evaluation covers
  unsigned w = 1;       // 1: scalar, 8: <8 x float>, 16: <16 x float> (a voice pair)
  Map* map = nullptr;   // values computed earlier in this evaluation
  bool hoist = false;   // pattern loads may go to the region preheader
  Value* mask = nullptr;  // <8 x i1>: only these frames exist (a 1-lane slice's last, partial 8 frames)
};

class Gen {
public:
  Gen(const g::Schedule& s, const HostLayout& L, PtrTable& tab, llvm::Module& m, const GenOptions& o)
      : s_(s), L_(L), tab_(tab), M_(m), C_(m.getContext()), B_(C_), o_(o) {
    f32_ = llvm::Type::getFloatTy(C_);
    f64_ = llvm::Type::getDoubleTy(C_);
    i16_ = llvm::Type::getInt16Ty(C_);
    i32_ = llvm::Type::getInt32Ty(C_);
    i64_ = llvm::Type::getInt64Ty(C_);
    ptr_ = llvm::PointerType::getUnqual(C_);
    void_ = llvm::Type::getVoidTy(C_);
    kargsTy_ = llvm::StructType::get(C_, {ptr_, ptr_, ptr_, ptr_, i32_, i16_, i16_, i32_, i32_});
    if (o.contract) {
      fmf_.setAllowContract(true);
      fmf_.setApproxFunc(true);
    }
    // PX.7: the ramp buffers (TX.smooth-fix1: allocated after every other buffer) as a zone of their own, when they are
    // exactly the last buffers.
    const auto nb = static_cast<uint32_t>(s.buffers.size());
    rampZone_ = nb;
    std::vector<uint8_t> isRamp(nb, 0);
    for (const g::Ramp& r : s.ramps)
      if (r.out.kind == g::Operand::Kind::Buffer && r.out.index < nb) {
        isRamp[r.out.index] = 1;
        rampZone_ = std::min(rampZone_, r.out.index);
      }
    for (uint32_t b = rampZone_; b < nb; ++b)
      if (!isRamp[b] || s.buffers[b].perGroup || b >= L.bufOff.size()) rampZone_ = nb;
  }

  // T4.5: per region, the first region of the unit generated code times it in (a chain is one loop: one unit).
  std::vector<uint32_t> units() {
    analyse();
    std::vector<uint32_t> u(s_.regions.size());
    for (uint32_t r = 0; r < u.size(); ++r) u[r] = r;
    for (uint32_t r = 0; r < u.size(); ++r)
      if (chainEnd_[r] >= 0)
        for (uint32_t q = r + 1; q <= static_cast<uint32_t>(chainEnd_[r]) && q < u.size(); ++q) u[q] = r;
    return u;
  }

  Result<GenResult> run() {
    // The scheduler orders by dsp::inlineForm; its exact transcendentals must be the ones generated through rt::Exact.
    static const bool formsAgree = [] {
      for (uint32_t a = 0; a < dsp::kAtomCount; ++a)
        if ((exactOf(static_cast<Atom>(a)) >= 0) != (dsp::inlineForm(static_cast<Atom>(a)) == dsp::InlineForm::Exact)) return false;
      return true;
    }();
    if (!formsAgree) return Error{ErrorCode::Unknown, "jit: dsp::inlineForm and the exact transcendentals disagree", {}};
    analyse();
    if (const std::string why = chainCrossesSleep(); !why.empty()) return Error{ErrorCode::Unknown, why, {}};
    if (o_.scalarLanes)
      for (const g::Stage& st : s_.stages) {
        if (st.poly != g::Poly::Voice) continue;
        for (uint32_t r = st.firstRegion; r < st.firstRegion + st.numRegions; ++r)
          for (uint32_t i = s_.regions[r].firstOp; i < s_.regions[r].firstOp + s_.regions[r].numOps; ++i)
            if (!inline_[i])
              return Error{ErrorCode::Unsupported,
                           "jit: the scalar-lane baseline needs every voice op inline; op " + std::to_string(i) + " (" +
                               (s_.ops[i].kind == g::OpKind::Kernel ? dsp::kernelInfo(s_.ops[i].kernel).name : "special op") +
                               ") is a call",
                           {}};
      }
    res_.pairFunctions.assign(s_.stages.size(), {});
    // SW.J6: which buffers one stage's ops use alone (stageLocal).
    bufOwner_.assign(s_.buffers.size(), g::kNone);
    {
      constexpr uint32_t kMany = g::kNone - 1;
      auto mark = [&](const g::Operand& o, uint32_t k) {
        if (o.kind != g::Operand::Kind::Buffer || o.index >= bufOwner_.size()) return;
        uint32_t& w = bufOwner_[o.index];
        w = w == g::kNone || w == k ? k : kMany;
      };
      for (uint32_t k = 0; k < s_.stages.size(); ++k) {
        const g::Stage& st = s_.stages[k];
        for (uint32_t i = st.firstOp; i < st.firstOp + st.numOps && i < s_.ops.size(); ++i) {
          for (const g::Operand& o : s_.inputs(s_.ops[i])) mark(o, k);
          for (const g::Operand& o : s_.outputsOf(s_.ops[i])) mark(o, k);
        }
        for (uint32_t r = st.firstRegion; r < st.firstRegion + st.numRegions; ++r)
          for (uint32_t q = s_.regions[r].firstSolve; q < s_.regions[r].firstSolve + s_.regions[r].numSolves; ++q) {
            const g::SolveBlock& sb = s_.solves[q];
            for (uint32_t u = sb.firstUnknown; u < sb.firstUnknown + sb.numUnknowns; ++u) {
              mark(s_.unknowns[u].value, k);
              mark(s_.unknowns[u].init, k);
            }
            for (uint32_t e = sb.firstEquation; e < sb.firstEquation + sb.numEquations; ++e) {
              mark(s_.equations[e].lhs, k);
              mark(s_.equations[e].rhs, k);
            }
          }
      }
    }
    for (uint32_t k = 0; k < s_.stages.size(); ++k) {
      const g::Stage& st = s_.stages[k];
      const bool voice = st.poly == g::Poly::Voice;
      const std::string name = o_.prefix + "_stage" + std::to_string(k);
      stageFunction(name, k, voice ? (o_.scalarLanes ? 1u : 8u) : 0u);
      res_.stageFunctions.push_back(name);
      if (wantsPair(k)) {
        stageFunction(name + "_pair", k, 16);
        res_.pairFunctions[k] = name + "_pair";
      }
    }
    // SW.J6: the records, one after another in the order the functions were generated (a callee's after its caller's).
    std::unordered_map<std::string, uint32_t> recAt;
    for (const FnRec& r : recs_) {
      const auto at = static_cast<uint32_t>(res_.records.size());
      recAt.emplace(r.name, at);
      for (uint32_t f = 0; f < kRelFields; ++f) res_.records.push_back(static_cast<uint32_t>(r.base[f]));
      for (const auto& [v, callee] : r.dyn) res_.records.push_back(static_cast<uint32_t>(v));
    }
    for (const FnRec& r : recs_) {
      const uint32_t at = recAt.at(r.name);
      for (size_t q = 0; q < r.dyn.size(); ++q) {
        if (r.dyn[q].second.empty()) continue;
        const auto it = recAt.find(r.dyn[q].second);
        if (it == recAt.end()) return Error{ErrorCode::Unknown, "jit: a called function was never generated: " + r.dyn[q].second, {}};
        res_.records[at + kRelFields + q] = static_cast<uint32_t>(static_cast<int32_t>(it->second) - static_cast<int32_t>(at));
      }
    }
    res_.stageRecords.assign(s_.stages.size(), 0);
    res_.pairRecords.assign(s_.stages.size(), 0);
    for (uint32_t k = 0; k < s_.stages.size(); ++k) {
      res_.stageRecords[k] = recAt.at(res_.stageFunctions[k]);
      if (!res_.pairFunctions[k].empty()) res_.pairRecords[k] = recAt.at(res_.pairFunctions[k]);
    }
    for (uint32_t i = 0; i < s_.ops.size(); ++i) (inline_[i] || voiceGainInlineOp(i) ? res_.inlinedOps : res_.calledOps) += 1;
    for (uint32_t r = 0; r < s_.regions.size(); ++r)
      if (chainEnd_[r] >= 0) forChainOps(r, static_cast<uint32_t>(chainEnd_[r]), [&](uint32_t) { ++res_.chainedOps; });
    std::string err;
    llvm::raw_string_ostream os(err);
    if (llvm::verifyModule(M_, &os)) return Error{ErrorCode::Unknown, "jit: generated IR does not verify: " + err, {}};
    return res_;
  }

  // BR.AG: a chain runs (or sleeps) as one: every region it holds and the ones it took edge ops from belong to its voice
  // cone (voice stages) or sleep segment (global stages), or all to none. Empty, else what crosses. O(regions).
  std::string chainCrossesSleep() const {
    for (const g::Stage& st : s_.stages) {
      const bool voice = st.poly == g::Poly::Voice;
      auto segmentOf = [&](uint32_t r) {
        if (voice) return r < s_.cones.regions.size() ? s_.cones.regions[r].cone : g::kNone;
        return r < s_.sleep.regions.size() ? s_.sleep.regions[r].segment : g::kNone;
      };
      for (uint32_t r = st.firstRegion; r < st.firstRegion + st.numRegions; ++r) {
        if (chainEnd_[r] < 0) continue;
        const uint32_t last = static_cast<uint32_t>(chainEnd_[r]), seg = segmentOf(r);
        bool same = (!chainHead_[r] || segmentOf(r - 1) == seg) && (!chainTail_[r] || segmentOf(last + 1) == seg);
        for (uint32_t q = r; q <= last; ++q) same = same && segmentOf(q) == seg;
        if (!same)
          return "jit: the chain of regions " + std::to_string(r) + ".." + std::to_string(last) + " crosses a " +
                 (voice ? "voice cone" : "sleep segment");
        r = last;
      }
    }
    return {};
  }

  // T1b.x-perf (Q111 C): which stages run() gives a pair function, without generating any code.
  std::vector<uint8_t> pairPlan() {
    analyse();
    std::vector<uint8_t> plan(s_.stages.size(), 0);
    for (uint32_t k = 0; k < s_.stages.size(); ++k) plan[k] = wantsPair(k) ? 1 : 0;
    return plan;
  }

private:
  // A voice stage the host lets pair, without per-frame calls and without a chain too big for a pair's frame (after
  // analyse()).
  bool wantsPair(uint32_t k) const { return pairsBut(k) && chainCost_[k] <= pairChainCap(s_.stages[k]); }
  // ... but for its chains' cost (after inline_ is known: analyse() cuts such a stage's chains at pairChainCap).
  bool pairsBut(uint32_t k) const {
    const g::Stage& st = s_.stages[k];
    return st.poly == g::Poly::Voice && !o_.scalarLanes && o_.pairs && k < L_.pairable.size() && L_.pairable[k] &&
           !frameCalls(st);
  }
  uint32_t pairChainCap(const g::Stage& st) const noexcept {
    const uint32_t cap = stageChecksRamps(st) && !pairCanBail(st) ? kMaxPairChainCostWithRamps : kMaxPairChainCost;
    // SW.J6: relocated, a pair function holds one base more in its loops (its second-group copies move apart from its
    // buffers): a tenth less per chain keeps its frame within 4 KiB (the OP.5 chain test: 4088 → 4168 bytes at 320).
    return relocOn_ ? cap - cap / 10 : cap;
  }
  // TX.smooth: a pair function of a stage with checked ramps (TX.smooth-fix1: non-static sources) hands a block in
  // which one moves back to the host (which then runs the two groups one by one) when everything before its ramp check
  // may run twice: a Control region of stateless kernels only. Its code at rest is then the pre-ramp pair code plus
  // the checks. A stage whose ramps are all static has no checks: its pair function is the ramp-free pair code.
  bool pairCanBail(const g::Stage& st) const noexcept {
    for (uint32_t r = st.firstRegion; r < st.firstRegion + st.numRegions; ++r) {
      const g::Region& reg = s_.regions[r];
      if (reg.kind != g::RegionKind::Control) break;
      if (reg.numSolves != 0) return false;
      for (uint32_t i = reg.firstOp; i < reg.firstOp + reg.numOps; ++i)
        if (s_.ops[i].kind != g::OpKind::Kernel || s_.ops[i].state != g::kNone) return false;
    }
    return true;
  }
  // TX.smooth-fix1: the stage has a ramp of a non-static source (its code checks it per block).
  bool stageChecksRamps(const g::Stage& st) const noexcept {
    if (st.numRegions == 0 || st.firstRegion + st.numRegions > s_.regions.size()) return false;
    const uint32_t a = s_.regions[st.firstRegion].firstOp;
    const g::Region& last = s_.regions[st.firstRegion + st.numRegions - 1];
    const uint32_t b = last.firstOp + last.numOps;
    for (const g::Ramp& rp : s_.ramps)
      if (rp.op >= a && rp.op < b && !rp.staticSource) return true;
    return false;
  }

  // ================================================================================================================
  // Analysis: how each op is emitted, and which op outputs must reach memory.
  // ================================================================================================================
  // Whether a stage calls a function once per frame (a kernel call in a per-sample loop, an exact transcendental
  // there, Newton's n > 1 update; not a wavetable_pos computed inline after its block's first frame, whose call is
  // off the frame path). Such a stage gets no pair function: a call clobbers every vector register, so the
  // loop spills and reloads all its live values around it, and twice the values per pair overflow the 4 KiB frame
  // (stack probes; tests/jit stateful_loops.pqp) for no gain, since the calls dominate.
  bool frameCalls(const g::Stage& st) const {
    for (uint32_t r = st.firstRegion; r < st.firstRegion + st.numRegions; ++r) {
      const g::Region& reg = s_.regions[r];
      if (!perFrame(reg) || reg.kind == g::RegionKind::Control) continue;
      if (slicePlan(r) != nullptr) return true;  // (each group in slices of frames: wide already, a pair gains nothing)
      // SW.J5: nor a driven control's curve or a live Wavetable generated inline (curveInline, waveLiveInline): their
      // calls are the rare slow path (a curve form or a frame the inline code does not handle), and a pair runs the
      // two groups' latency-bound recursions side by side (the ticket 12-17_23-52-58 loop: 9–16 voices cost two
      // groups one after the other).
      for (uint32_t i = reg.firstOp; i < reg.firstOp + reg.numOps; ++i)
        if ((!inline_[i] && !sineInline(i, true, 16) && !voiceGainInlineOp(i) &&
             !(pairFramesOn_ && (curveInlineOp(i, true) || waveLiveInlineOp(i, true)))) ||
            exactOf(s_.ops[i].kernel) >= 0)
          return true;
      for (uint32_t k = reg.firstSolve; k < reg.firstSolve + reg.numSolves; ++k)
        if (s_.solves[k].numUnknowns > 1) return true;
    }
    return false;
  }
  // T4.x-fix-dsp: a global smoothed gain with a param (Spl) target is generated inline: per frame its frame-by-frame
  // definition (kernels_gain.cpp; per-sample loops, chains, a run's moving path), in a vectorised run its settled
  // form (emitFused branches on it once per block), after the call's prologue (dsp::gainPrologue). The device mixes
  // (EQ Eight's sections between their SVF loops, the Saturator's oversampled samples) then stay in one chain / run
  // instead of splitting it around a call. A voice gain is inline in per-sample loops only (voiceGainInlineOp); elsewhere
  // it and audio-rate targets stay kernel calls.
  bool inlineGain(uint32_t i) const {
    const g::Op& op = s_.ops[i];
    if (op.kind != g::OpKind::Kernel || (op.kernel != Atom::Gain && op.kernel != Atom::GainAdd) || op.lanes != 1) return false;
    if (op.state == g::kNone || (i < body_.size() && body_[i])) return false;
    const uint32_t kA = op.kernel == Atom::GainAdd ? 1u : 0u;
    return ((op.splMask >> (kA + 1)) & 1u) != 0 && ((op.splMask >> (kA + 2)) & 1u) != 0 && op.numIn >= kA + 3;
  }
  // Input k of op i is read only by an inline gain's prologue (its target, time and start: not in the frame loop). What the loop
  // does hold per gain (the settled form: the target and its is-zero mask; the moving one: target, residual, decay) is
  // counted per gain, kMaxRunGains.
  bool prologueOnly(uint32_t i, uint32_t k) const {
    if (i >= inline_.size() || !inline_[i] || (s_.ops[i].kernel != Atom::Gain && s_.ops[i].kernel != Atom::GainAdd)) return false;
    return k >= (s_.ops[i].kernel == Atom::GainAdd ? 2u : 1u);
  }
  // While emitting a frame loop's settled copy (emitGainBranch): inline gains take their settled form.
  bool gainsSettled_ = false;
  std::unordered_map<uint32_t, Value*> gainTarget_;  // op → its target, loaded after its prologue (before the loops)
  // FD.1b: a run-time bounded loop (bounded()) is analysed as slices; analyse() also keeps its per-frame analysis
  // (boundedPerFrame_ while that one is computed), for the frames it has to run one at a time.
  bool perFrame(const g::Region& r) const noexcept {
    if (bounded(r)) return boundedPerFrame_;
    return r.kind == g::RegionKind::Control || (r.kind == g::RegionKind::Loop && (r.subBlock <= 1 || r.numSolves > 0));
  }
  static bool bounded(const g::Region& r) noexcept { return r.kind == g::RegionKind::Loop && r.numBounds != 0; }

  // TX.uniform-branch (graph::Schedule::branches): which branches the slices take (taken_), and per op the guard it runs
  // under among those (guardEff_: its nearest taken guard, kNone: unconditional). A branch is taken when its select is
  // in a Block region (Loop regions hold none) and one of its sides guards at least kMinBranchCost; chained regions
  // (emitChain) run every op, as without branches.
  void analyseBranches() {
    const auto n = static_cast<uint32_t>(s_.ops.size());
    guardEff_.assign(n, g::kNone);
    branchOf_.assign(n, g::kNone);
    taken_.assign(s_.branches.size(), 0);
    if (s_.branches.empty() || s_.guardOf.size() != n) return;
    std::vector<uint32_t> cost(2 * s_.branches.size(), 0);
    for (uint32_t i = 0; i < n; ++i)
      for (uint32_t gd = s_.guardOf[i]; gd != g::kNone && (gd >> 1) < s_.branches.size(); gd = s_.branches[gd >> 1].parent)
        cost[gd] += opCost(i);
    for (uint32_t b = 0; b < s_.branches.size(); ++b) {
      const g::Branch& br = s_.branches[b];
      if (br.op >= n || br.region >= s_.regions.size() || s_.regions[br.region].kind != g::RegionKind::Block) continue;
      const g::Op& op = s_.ops[br.op];
      if (op.kind != g::OpKind::Kernel || op.kernel != Atom::Select || op.numIn != 3 || (op.splMask & 1u) == 0) continue;
      if (br.parent != g::kNone && (br.parent >> 1) >= b) continue;  // malformed: parents come first
      taken_[b] = std::max(cost[2 * b], cost[2 * b + 1]) >= kMinBranchCost ? 1 : 0;
      if (taken_[b]) branchOf_[br.op] = b;
    }
    for (uint32_t i = 0; i < n; ++i)
      guardEff_[i] = takenGuard(branchOf_[i] != g::kNone ? s_.branches[branchOf_[i]].parent : s_.guardOf[i]);
  }
  uint32_t takenGuard(uint32_t gd) const {
    while (gd != g::kNone && (gd >> 1) < taken_.size() && !taken_[gd >> 1]) gd = s_.branches[gd >> 1].parent;
    return gd != g::kNone && (gd >> 1) < taken_.size() ? gd : g::kNone;
  }
  bool branchSelect(uint32_t i) const noexcept { return i < branchOf_.size() && branchOf_[i] != g::kNone; }

  // FD.1b: a run-time bounded loop has two forms (emitBoundedLoop): slices, and frame by frame. Each form has its own
  // answers for the region's ops (which are inline, which values reach memory): the per-frame ones are computed first
  // and kept aside (pfInline_ / pfGrp_ / pfStore_, swapped in while that form is emitted). Everything else is the
  // same in both passes: such a region joins no chain, and a value that crosses its edge is stored either way.
  void analyse() {
    bool any = false;
    for (const g::Region& r : s_.regions) any = any || bounded(r);
    if (any) {
      boundedPerFrame_ = true;
      analyseOnce();
      boundedPerFrame_ = false;
      pfInline_ = inline_;
      pfGrp_ = grp_;
      pfStore_ = store_;
    }
    analyseOnce();
  }
  void swapBoundedForm() {
    inline_.swap(pfInline_);
    grp_.swap(pfGrp_);
    store_.swap(pfStore_);
  }

  void analyseOnce() {
    const auto n = static_cast<uint32_t>(s_.ops.size());
    inline_.assign(n, false);
    grp_.assign(n, -1);
    body_.assign(n, false);
    opRegion_.assign(n, 0);
    for (uint32_t r = 0; r < s_.regions.size(); ++r)
      for (uint32_t i = s_.regions[r].firstOp; i < s_.regions[r].firstOp + s_.regions[r].numOps && i < n; ++i) opRegion_[i] = r;
    for (const g::SolveBlock& sb : s_.solves)
      for (uint32_t i = sb.firstOp; i < sb.firstOp + sb.numOps && i < n; ++i) body_[i] = true;
    analyseBranches();
    slicePlans_.clear();
    int32_t next = 0;
    for (const g::Region& r : s_.regions) {
      const bool pf = perFrame(r);
      const int32_t regionGroup = next++;
      int32_t run = -1;
      uint32_t runLanes = 0, runSize = 0, runGains = 0;
      uint32_t runGuard = g::kNone;  // TX.uniform-branch: a run holds ops of one guard; a branch's select is alone
      std::set<std::pair<int, uint32_t>> runInv;  // the run's distinct pattern operands (hoisted loads)
      for (uint32_t i = r.firstOp; i < r.firstOp + r.numOps; ++i) {
        const g::Op& op = s_.ops[i];
        const bool kernel = op.kind == g::OpKind::Kernel;
        // In slices, exact transcendentals stay block-wise kernel calls: the CRT/SVML call is the cost, and a call
        // inside a fused loop would spill every live vector register around it.
        // A mux/demux wider than kStackCallOperands is a kernel call: inline, its select chain is one basic block
        // of thousands of instructions per chunk (the M1 review's 1200-input mux), the kernel runs it as a loop.
        // T1b.2: in voice slices the simple stateful atoms are inline too (one frame of the group's voices per
        // chunk: the state is one vector carried from frame to frame, as in a per-sample loop), and in the
        // scalar-lane baseline so are the exact transcendentals (one scalar call per lane and frame).
        const bool voiceSlice = !pf && r.poly == g::Poly::Voice && op.lanes == 8;
        inline_[i] = kernel && !wideCall(op) &&
                     ((isElementwise(op.kernel) && (pf || exactOf(op.kernel) < 0 || (voiceSlice && o_.scalarLanes))) ||
                      ((pf || voiceSlice) && isSimpleStateful(op.kernel)) || (r.poly == g::Poly::Global && inlineGain(i)) ||
                     // MO.2b: a global z1 in a slice is a lane shift of its input with the state carried (Atom::Z1 in
                     // emitInline), not a kernel call per block
                     (!pf && r.poly == g::Poly::Global && op.lanes == 1 && op.kernel == Atom::Z1) ||
                     // MO.2c: a global delay line's write and whole-sample reads of a block-constant time
                     (!pf && !bounded(r) && r.poly == g::Poly::Global && ringInline(i)) ||
                     // CP.3: a global delay line's split write and reads in a per-frame loop (pfRingInline)
                     (pf && r.kind == g::RegionKind::Loop && r.poly == g::Poly::Global && !body_[i] && pfRingInline(i)));
        if (pf) {
          grp_[i] = inline_[i] && !body_[i] ? regionGroup : -1;
          continue;
        }
        if (!inline_[i]) {
          run = -1;
          continue;
        }
        // A run ends at kMaxRunCost: past that, values kept in registers across the run (store elimination) only
        // turn into spills, and instruction selection / register allocation of one huge block is superlinear (the
        // M1 review's 1200-input mux after 1200 products took 1.3–3 s to compile as one run).
        // It also ends before it reads more than kMaxRunInvariants distinct params / constants / patterns: they are
        // loaded once before the loop, so each is a register for the whole loop (or, past the register file, a
        // spill: with one constant per op, the review's mux probe spilled 15 KB and needed stack probes).
        // And before more than kMaxRunGains smoothed gains: each holds its target and mask as such registers and, while it
        // moves, ~20 instructions in the loop's one basic block (a return's 258 sends: 5637 instructions in one block, 223
        // masks on the stack, and instruction selection, about quadratic in the block, was half of the unit's compile). The
        // accumulator crosses the cut through its buffer: the same bits.
        const uint32_t c = opCost(i);
        const bool gain = op.kernel == Atom::Gain || op.kernel == Atom::GainAdd;  // (in slices only inlineGain's are inline)
        uint32_t newInv = 0;
        const auto opIns = s_.inputs(op);
        for (uint32_t k = 0; k < opIns.size(); ++k) {
          const g::Operand& o = opIns[k];
          if (isPattern(o) && o.kind != g::Operand::Kind::None && !prologueOnly(i, k) &&
              !runInv.count({static_cast<int>(o.kind), o.index}))
            ++newInv;
        }
        const bool sel = branchSelect(i);
        if (run < 0 || runLanes != op.lanes || (runSize > 0 && runSize + c > kMaxRunCost) ||
            (runSize > 0 && runInv.size() + newInv > kMaxRunInvariants) || (gain && runGains >= kMaxRunGains) ||
            guardEff_[i] != runGuard || sel ||
            (i > r.firstOp && branchSelect(i - 1))) {
          run = next++;
          runLanes = op.lanes;
          runSize = 0;
          runGains = 0;
          runInv.clear();
          runGuard = guardEff_[i];
        }
        runSize += c;
        runGains += gain ? 1u : 0u;
        for (uint32_t k = 0; k < opIns.size(); ++k)
          if (isPattern(opIns[k]) && opIns[k].kind != g::Operand::Kind::None && !prologueOnly(i, k))
            runInv.insert({static_cast<int>(opIns[k].kind), opIns[k].index});
        grp_[i] = run;
      }
    }
    // Chains (T1b.2, codegen.h): consecutive regions of a voice stage that run frame by frame with every op inline
    // (Block regions of inline ops, per-sample Loop regions) become one loop over frames, when one of them is a
    // per-sample loop (whose dependency chain the other regions' independent work overlaps) and the whole body
    // stays below kMaxRunCost (a bigger body would not fit the out-of-order window either). One group: values
    // cross the regions in registers.
    // T1b.x-perf (Q122): global stages too, where each feedback SCC is its own per-sample loop (an EQ's bands, a
    // crossover, half-band allpasses: one latency-bound loop after another). A global chain runs from its first to
    // its last per-sample loop (at least two; the Block regions before and after them stay vectorised over time),
    // its Block regions are cheap (kMaxGlobalChainBlockCost: they turn scalar), and its regions share one sleep
    // segment (or none), so one flag decides the whole chain. Independent recursions then overlap (L/R, M/S) and a
    // cascade pipelines across frames: per frame the cost tends to the longest recursion, not the sum.
    memo_.assign(s_.regions.size(), 0);
    for (uint32_t r = 0; r < s_.regions.size(); ++r) memo_[r] = memoizable(s_.regions[r]) ? 1 : 0;
    // TX.vca-knob2 (graph::Schedule::memoMask): a memo region whose ops read different params runs, in a block whose
    // params changed, only the runs of ops (consecutive, one mask) that read a changed one. Each run is its own group:
    // a value it hands to another run is stored (the scheduler gave it a buffer of its own).
    masked_.assign(s_.regions.size(), 0);
    for (uint32_t r = 0; r < s_.regions.size(); ++r) {
      const g::Region& reg = s_.regions[r];
      if (!memo_[r] || s_.memoMask.size() != n || reg.numOps < 2) continue;
      bool mixed = false;
      for (uint32_t i = reg.firstOp + 1; i < reg.firstOp + reg.numOps && !mixed; ++i)
        mixed = s_.memoMask[i] != s_.memoMask[reg.firstOp];
      if (!mixed) continue;
      masked_[r] = 1;
      int32_t run = -1;
      for (uint32_t i = reg.firstOp; i < reg.firstOp + reg.numOps; ++i) {
        if (i == reg.firstOp || s_.memoMask[i] != s_.memoMask[i - 1]) run = next++;
        if (grp_[i] >= 0) grp_[i] = run;
      }
    }
    chainEnd_.assign(s_.regions.size(), -1);
    chainHead_.assign(s_.regions.size(), 0);
    chainTail_.assign(s_.regions.size(), 0);
    skipHead_.assign(s_.regions.size(), 0);
    skipTail_.assign(s_.regions.size(), 0);
    chainCost_.assign(s_.stages.size(), 0);
    for (uint32_t sk = 0; sk < s_.stages.size(); ++sk) {
      const g::Stage& st = s_.stages[sk];
      const bool voice = st.poly == g::Poly::Voice;
      auto segmentOf = [&](uint32_t r) {
        if (voice) return r < s_.cones.regions.size() ? s_.cones.regions[r].cone : g::kNone;  // DQ.1a
        return r < s_.sleep.regions.size() ? s_.sleep.regions[r].segment : g::kNone;
      };
      auto chainable = [&](uint32_t r) {
        const g::Region& reg = s_.regions[r];
        if (reg.kind == g::RegionKind::Control || bounded(reg)) return false;
        if (perFrame(reg)) return slicePlan(r) == nullptr;  // (a sliced loop runs by itself)
        if (reg.kind != g::RegionKind::Block) return false;
        for (uint32_t i = reg.firstOp; i < reg.firstOp + reg.numOps; ++i)
          if (!inline_[i] || ringInline(i)) return false;  // (MO.2c: ring ops address frames from a fused run's start)
        return voice || runCost(reg.firstOp, reg.firstOp + reg.numOps) <= kMaxGlobalChainBlockCost;
      };
      auto isLoop = [&](uint32_t q) { return s_.regions[q].kind == g::RegionKind::Loop; };
      const uint32_t end = st.firstRegion + st.numRegions;
      auto form = [&](uint32_t cap) {
        std::vector<Chain> out;
        uint32_t r = st.firstRegion;
        while (r < end) {
          if (!chainable(r) || (!voice && !isLoop(r))) {
            ++r;
            continue;
          }
          uint32_t last = r, cost = 0, loops = 0, lastLoop = r;
          bool cut = false;
          std::set<std::pair<int, uint32_t>> live;  // global chains: values held across the loop (kMaxGlobalChainLive)
          // TMM.6: a chain runs one frame count (an oversample region's regions chain only with each other).
          for (uint32_t q = r; q < end && chainable(q) && segmentOf(q) == segmentOf(r) &&
                               s_.regions[q].factor == s_.regions[r].factor;
               ++q) {
            const g::Region& reg = s_.regions[q];
            const uint32_t c = runCost(reg.firstOp, reg.firstOp + reg.numOps);
            if (q > r && cost + c > cap) {
              cut = true;
              break;
            }
            if (!voice) {
              std::set<std::pair<int, uint32_t>> more = live;
              for (uint32_t i = reg.firstOp; i < reg.firstOp + reg.numOps; ++i) {
                const auto opIns = s_.inputs(s_.ops[i]);
                for (uint32_t k = 0; k < opIns.size(); ++k)
                  if (opIns[k].kind != g::Operand::Kind::None && isPattern(opIns[k]) && !prologueOnly(i, k))
                    more.insert({static_cast<int>(opIns[k].kind), opIns[k].index});
                if (s_.ops[i].state != g::kNone) more.insert({-1, s_.ops[i].state});
              }
              if (q > r && more.size() > kMaxGlobalChainLive) break;
              live = std::move(more);
            }
            cost += c;
            if (isLoop(q)) {
              ++loops;
              lastLoop = q;
            }
            last = q;
          }
          // A global chain ends with its last loop (trailing Block regions stay vectorised over time); so does a
          // voice chain cut by its cap (OP.5: they lead into the next chain's loop).
          if ((!voice || cut) && loops > 0) last = lastLoop;
          if (last > r && loops >= (voice ? 1u : 2u)) out.push_back({r, last, cost});
          r = last + 1;
        }
        return out;
      };
      std::vector<Chain> chains = form(kMaxRunCost);
      uint32_t chainCap = kMaxRunCost;
      // OP.5: a stage that could run voice pairs but for a chain above the pair cap (T4.12) is cut into chains below
      // it, when its regions allow (a single region above the cap leaves the stage as it is: group by group). With
      // the scheduler grouping a stage's inline regions, the chains are otherwise as long as the stage.
      if (voice && pairsBut(sk)) {
        const uint32_t cap = pairChainCap(st);
        bool above = false, cuttable = true;
        for (const Chain& ch : chains) {
          above = above || ch.cost > cap;
          for (uint32_t q = ch.first; q <= ch.last; ++q)
            cuttable = cuttable && runCost(s_.regions[q].firstOp, s_.regions[q].firstOp + s_.regions[q].numOps) <= cap;
        }
        if (above && cuttable) {
          chains = form(cap);
          chainCap = cap;
        }
      }
      if (voice) joinEdges(st, chains, pairsBut(sk) ? std::min(chainCap, pairChainCap(st)) : chainCap, chainable, segmentOf);
      for (const Chain& ch : chains) {
        if (voice) chainCost_[sk] = std::max(chainCost_[sk], ch.cost);
        chainEnd_[ch.first] = static_cast<int32_t>(ch.last);
        const int32_t id = next++;
        forChainOps(ch.first, ch.last, [&](uint32_t i) {
          if (grp_[i] >= 0) grp_[i] = id;
        });
      }
    }
    // Store elimination. Accesses per buffer in op order (an op's reads before its writes).
    // `always`: the solver reads and writes it in memory at any point. `host`: the host reads it after the stage
    // (outputs; T4.5: probes), so what a group leaves in it is stored, but not a value the same group overwrites
    // before anything else reads it (OP.5: the scheduler reuses buffers, and an output's buffer held the transients
    // of a whole fused chain, stored every frame).
    std::vector<bool> always(s_.buffers.size(), false), host(s_.buffers.size(), false);
    auto mark = [&](const g::Operand& o) {
      if (o.kind == g::Operand::Kind::Buffer && o.index < always.size()) always[o.index] = true;
    };
    auto markHost = [&](const g::Operand& o) {
      if (o.kind == g::Operand::Kind::Buffer && o.index < host.size()) host[o.index] = true;
    };
    for (const g::OutputRef& o : s_.outputs) markHost(o.value);
    for (const g::ProbeRef& p : s_.probes) markHost(p.value);
    for (const g::SolveUnknown& u : s_.unknowns) {
      mark(u.value);
      mark(u.init);
    }
    for (const g::SolveEquation& e : s_.equations) {
      mark(e.lhs);
      mark(e.rhs);
    }
    struct Access {
      uint32_t op;
      uint32_t operand;  // index into Schedule::operands
      bool write;
    };
    std::vector<std::vector<Access>> acc(s_.buffers.size());
    for (uint32_t i = 0; i < n; ++i) {
      const g::Op& op = s_.ops[i];
      for (uint32_t k = 0; k < op.numIn; ++k) {
        const g::Operand& o = s_.operands[op.firstOperand + k];
        if (o.kind == g::Operand::Kind::Buffer) acc[o.index].push_back({i, op.firstOperand + k, false});
      }
      for (uint32_t k = 0; k < op.numOut; ++k) {
        const g::Operand& o = s_.operands[op.firstOperand + op.numIn + k];
        if (o.kind == g::Operand::Kind::Buffer) acc[o.index].push_back({i, op.firstOperand + op.numIn + k, true});
      }
    }
    store_.assign(s_.operands.size(), true);
    for (uint32_t b = 0; b < acc.size(); ++b) {
      if (always[b]) continue;
      const auto& list = acc[b];
      for (size_t p = 0; p < list.size(); ++p) {
        if (!list[p].write) continue;
        const int32_t grp = grp_[list[p].op];
        if (grp < 0) continue;
        bool needed = host[b];  // read by the host unless this group writes it again first
        for (size_t q = p + 1; q < list.size(); ++q) {
          if (list[q].write) {
            if (grp_[list[q].op] == grp) needed = false;
            break;
          }
          if (grp_[list[q].op] != grp) {
            needed = true;
            break;
          }
        }
        store_[list[p].operand] = needed;
      }
    }
  }

  struct Chain {
    uint32_t first, last, cost;
  };
  // OP.5: a voice chain also takes the inline ops at the end of the Block region before it and at the start of the
  // one after it (regions that hold kernel calls, so not chain members): the ops that lead into a per-sample loop
  // and the ones that read it run in its loop over frames, where their work overlaps the loop's recurrence (an
  // envelope's loop and the oscillator's phase after it; before, the phase was a loop of its own). A per-sample
  // loop with no chainable neighbour becomes a chain of its own for them. Ops under a taken branch stay where
  // their guard is decided. Within the chain's cap, like its regions.
  // BR.AG: and only from a region of the chain's own voice cone (or of none, with a chain of none), as form() chains
  // regions: a sleeping cone skips its chain (emitConeAsleep), and the borrowed ops of another pad or of shared code
  // went with it, while a running chain rewrote a sleeping cone's buffers.
  template <class Chainable, class SegmentOf>
  void joinEdges(const g::Stage& st, std::vector<Chain>& chains, uint32_t cap, Chainable&& chainable, SegmentOf&& segmentOf) {
    const uint32_t end = st.firstRegion + st.numRegions;
    std::vector<uint8_t> member(s_.regions.size(), 0);
    for (const Chain& ch : chains)
      for (uint32_t q = ch.first; q <= ch.last; ++q) member[q] = 1;
    for (uint32_t r = st.firstRegion; r < end; ++r) {
      const g::Region& reg = s_.regions[r];
      if (!member[r] && reg.kind == g::RegionKind::Loop && chainable(r))
        chains.push_back({r, r, runCost(reg.firstOp, reg.firstOp + reg.numOps)});
    }
    std::sort(chains.begin(), chains.end(), [](const Chain& a, const Chain& b) { return a.first < b.first; });
    auto joins = [&](uint32_t i) { return inline_[i] && guardEff_[i] == g::kNone && !branchSelect(i); };
    auto edge = [&](uint32_t q, const Chain& ch) {  // a Block region of the chain's rate and cone with a call in it
      if (q < st.firstRegion || q >= end || member[q]) return false;
      const g::Region& reg = s_.regions[q];
      return reg.kind == g::RegionKind::Block && reg.factor == s_.regions[ch.first].factor && reg.numOps > 0 &&
             !chainable(q) && segmentOf(q) == segmentOf(ch.first);
    };
    for (Chain& ch : chains) {
      if (ch.first > st.firstRegion && edge(ch.first - 1, ch)) {
        const g::Region& reg = s_.regions[ch.first - 1];
        uint32_t k = 0, c = 0;  // as many of them as the cap allows, from the loop outwards
        while (k < reg.numOps && joins(reg.firstOp + reg.numOps - 1 - k) &&
               ch.cost + c + opCost(reg.firstOp + reg.numOps - 1 - k) <= cap)
          c += opCost(reg.firstOp + reg.numOps - 1 - k++);
        chainHead_[ch.first] = k;
        skipTail_[ch.first - 1] = k;
        ch.cost += c;
      }
      if (edge(ch.last + 1, ch)) {
        const g::Region& reg = s_.regions[ch.last + 1];
        uint32_t k = 0, c = 0;
        while (k < reg.numOps && joins(reg.firstOp + k) && ch.cost + c + opCost(reg.firstOp + k) <= cap)
          c += opCost(reg.firstOp + k++);
        chainTail_[ch.first] = k;
        skipHead_[ch.last + 1] = k;
        ch.cost += c;
      }
    }
    std::erase_if(chains, [&](const Chain& ch) { return ch.last == ch.first && !chainHead_[ch.first] && !chainTail_[ch.first]; });
  }
  // The ops of the chain that starts at region r0 and ends with r1, in order.
  template <class Fn>
  void forChainOps(uint32_t r0, uint32_t r1, Fn&& fn) const {
    if (const uint32_t k = chainHead_[r0]) {
      const g::Region& reg = s_.regions[r0 - 1];
      for (uint32_t i = reg.firstOp + reg.numOps - k; i < reg.firstOp + reg.numOps; ++i) fn(i);
    }
    for (uint32_t q = r0; q <= r1; ++q)
      for (uint32_t i = s_.regions[q].firstOp; i < s_.regions[q].firstOp + s_.regions[q].numOps; ++i) fn(i);
    if (const uint32_t k = chainTail_[r0]) {
      const g::Region& reg = s_.regions[r1 + 1];
      for (uint32_t i = reg.firstOp; i < reg.firstOp + k; ++i) fn(i);
    }
  }
  // The ops region r runs itself (a chain next to it may have taken its first or last inline ops).
  std::pair<uint32_t, uint32_t> ownOps(uint32_t r) const noexcept {
    const g::Region& reg = s_.regions[r];
    return {reg.firstOp + skipHead_[r], reg.firstOp + reg.numOps - skipTail_[r]};
  }

  // ================================================================================================================
  // Function scaffolding and cached base values (all emitted in the entry block).
  // ================================================================================================================
  // One function per stage, all regions in it. (Splitting a stage into one function per region was measured: it
  // makes compiles slower, since every function repeats its base-pointer setup; bench/RESULTS.md. PX.7: a big global
  // stage's units go into parts of ≈ GenOptions::partCost instead, planParts.)
  // vw: the voice width of a voice stage's function (1 scalar lanes, 8 a group, 16 a pair); 0 for a global stage.
  void stageFunction(const std::string& name, uint32_t k, unsigned vw) {
    const g::Stage& st = s_.stages[k];
    curStage_ = k;
    // The kernel-call pointer arrays are sized for this stage's calls only (an inline op never uses them): the
    // M1 review's 1200-input mux sized them at 2 × 9.6 KB for every stage, a frame that needs __chkstk probes.
    uint32_t maxOperands = 1;
    for (uint32_t r = st.firstRegion; r < st.firstRegion + st.numRegions; ++r)
      for (uint32_t i = s_.regions[r].firstOp; i < s_.regions[r].firstOp + s_.regions[r].numOps; ++i)
        if ((!inline_[i] || s_.ops[i].kernel == Atom::DelayReadFade) && !wideCall(s_.ops[i]))  // (CP.3: its call at a move)
          maxOperands = std::max<uint32_t>(maxOperands, std::max<uint32_t>(s_.ops[i].numIn, s_.ops[i].numOut));
    voice_ = vw != 0;
    vw_ = voice_ ? vw : 8u;
    gainTarget_.clear();
    local_ = vw == 16 ? stageLocalBuffers(s_, k) : std::vector<uint8_t>(s_.buffers.size(), 0);
    staged_.assign(s_.state.entries.size(), 0);
    if (vw == 16) {
      auto stage = [&](uint32_t e) {
        if (e != g::kNone && voiceArena(e)) staged_[e] = 1;
      };
      for (uint32_t r = st.firstRegion; r < st.firstRegion + st.numRegions; ++r) {
        const g::Region& reg = s_.regions[r];
        for (uint32_t i = reg.firstOp; i < reg.firstOp + reg.numOps; ++i)
          if (inline_[i]) stage(s_.ops[i].state);
        for (uint32_t q = reg.firstSolve; q < reg.firstSolve + reg.numSolves; ++q)
          for (uint32_t u = s_.solves[q].firstUnknown; u < s_.solves[q].firstUnknown + s_.solves[q].numUnknowns; ++u)
            stage(s_.unknowns[u].state);
      }
    }
    const uint32_t end = st.firstRegion + st.numRegions;
    // TX.smooth-fix1 / PF.3 (pq/graph/schedule.h "Param ramps"): one entry function per stage, called with the host's
    // `ramp` argument (ImageHost::run: a block in which a static ramp of the stage may move; one group or global, never
    // a pair). Ramp off, it runs the stage's ramp-free code (the schedule without its param_ramp regions, every ramped
    // input its pattern, no ramp state touched) plus one predictable branch per span of units that read ramps. Ramps
    // whose source is not static (Ramp::staticSource: it can move with no param changing) are the exception: after the
    // Control region the function checks those (at rest: `active` cleared, as their kernel would) and enters ramp mode
    // itself if one moves (a pair function hands the block back instead when its Control region may run twice,
    // emitRampBail). Ramp mode: `<name>_ramp0` runs the param_ramp regions and the unit holds, then every span of
    // units that read a ramp runs its ramp-mode copy (`<name>_ramp<k>`); units that read none are emitted once and run
    // the same code in both modes (emitUnits).
    uint32_t ctrlEnd = st.firstRegion;
    while (ctrlEnd < end && s_.regions[ctrlEnd].kind == g::RegionKind::Control) ++ctrlEnd;
    uint32_t split = ctrlEnd;
    while (split < end && isRampRegion(split)) ++split;
    std::vector<uint32_t> stageRamps, checked;  // every ramp whose op is in this stage; those of non-static sources
    if (split > ctrlEnd) {
      const uint32_t a = s_.regions[ctrlEnd].firstOp, b = s_.regions[split - 1].firstOp + s_.regions[split - 1].numOps;
      for (uint32_t q = 0; q < s_.ramps.size(); ++q)
        if (s_.ramps[q].op >= a && s_.ramps[q].op < b) {
          stageRamps.push_back(q);
          if (!s_.ramps[q].staticSource) checked.push_back(q);
        }
    }
    const std::vector<uint32_t> ramps = split < end ? unitRamps(split, end - 1) : std::vector<uint32_t>{};
    // JF.2: the ramps a span's ramp-mode copy holds before it runs: in a pair function every one its inline code or
    // its loop calls read (both halves' blocks); otherwise only those read by calls in a loop (per frame / sub-block:
    // no hold of their own) — inline code reads the others' patterns while they rest.
    std::vector<uint32_t> heldRamps = vw == 16 ? ramps : loopCallRamps(split, end);
    // A pair function stages its voice state after the ramp check when the Control region touches none of it.
    bool lateStage = vw == 16 && !checked.empty();
    for (uint32_t r = st.firstRegion; r < split && lateStage; ++r) {
      const g::Region& reg = s_.regions[r];
      for (uint32_t i = reg.firstOp; i < reg.firstOp + reg.numOps; ++i)
        if (inline_[i] && s_.ops[i].state != g::kNone && staged_[s_.ops[i].state]) lateStage = false;
      for (uint32_t q = reg.firstSolve; q < reg.firstSolve + reg.numSolves; ++q)
        for (uint32_t u = s_.solves[q].firstUnknown; u < s_.solves[q].firstUnknown + s_.solves[q].numUnknowns; ++u)
          if (s_.unknowns[u].state != g::kNone && staged_[s_.unknowns[u].state]) lateStage = false;
    }
    const bool hostRampMode = vw != 16 && !stageRamps.empty();
    const bool bail = vw == 16 && !checked.empty() && pairCanBail(st);
    const bool dispatch = !bail && !checked.empty();
    beginFunction(name, llvm::Function::ExternalLinkage, maxOperands);
    // CX.3: every pass output's slot points at its own buffer until its op hands on its input (emitCallHalfBody).
    // SW.J6: the pass outputs of this stage's ops (another stage's pass op sets its own slot whenever it runs; this
    // stage's code then depends on its own ops only).
    if (voice_)
      for (const uint32_t i : s_.passOps) {
        if (i < st.firstOp || i >= st.firstOp + st.numOps) continue;
        for (const g::Operand& o : s_.outputsOf(s_.ops[i]))
          if (o.kind == g::Operand::Kind::Buffer && aliased(o.index))
            for (unsigned h = 0; h < (vw == 16 ? 2u : 1u); ++h)
              B_.CreateAlignedStore(bufHalfPtr(o.index, h, B_), aliasSlotPtr(o.index, h), llvm::Align(8));
      }
    if (vw == 16 && !lateStage) stagePairState(true);
    emitRegions(st.firstRegion, ctrlEnd);
    // DQ.1a: the stage's voice cones, decided by the host for this group once its Control region has run.
    coneOn_ = voice_ && vw == 8 && k < L_.coneSlot.size() && L_.coneSlot[k] != g::kNone;
    if (coneOn_) {
      llvm::FunctionType* ty = llvm::FunctionType::get(void_, {ptr_}, false);
      llvm::CallInst* c = callPtr(ty, tabLoad(reinterpret_cast<const void*>(&engine::host::ImageHost::decideConesCall)),
                                  {tabSlot(L_.coneSlot[k])});
      c->setDoesNotThrow();
    }
    Value* rampOn = nullptr;  // i1: this block runs in ramp mode (null: never)
    if (bail) emitRampBail(checked);
    else if (dispatch) rampOn = emitRampsMoving(checked);
    if (hostRampMode) {
      Value* host = B_.CreateICmpNE(rampArg_, c32(0));
      rampOn = rampOn ? B_.CreateOr(host, rampOn) : host;
    }
    if (lateStage) stagePairState(true);
    rampSpans_.clear();
    if (rampOn) emitRampCall(name + "_ramp0", rampOn);  // the prologue: param_ramp ops, holds
    // PX.7: a big global stage's units run in part functions (planParts), called in order with the block's ramp mode as
    // their `ramp` argument (SW.J6: and their relocation records, through this function's: emitFnCall).
    const std::vector<std::pair<uint32_t, uint32_t>> parts = vw == 0 ? planParts(split, end) : std::vector<std::pair<uint32_t, uint32_t>>{};
    steady_ = !stageRamps.empty();  // the units' code for blocks in which no ramp moves: no ramp handling
    if (parts.empty()) {
      emitUnits(name, split, end, rampOn);
    } else {
      Value* rampMode = rampOn ? B_.CreateZExt(rampOn, i32_) : static_cast<Value*>(c32(0));
      for (size_t q = 0; q < parts.size(); ++q) emitFnCall(name + "_part" + std::to_string(q), rampMode);
    }
    steady_ = false;
    if (vw == 16) stagePairState(false);
    B_.CreateRetVoid();
    // The ramp-mode functions this one calls: the prologue (the param_ramp ops), then each span of units that read
    // ramps, in ramp mode — JF.2: only a span one of whose own ramps moved this block, its holds first (below).
    if (rampOn) {
      beginFunction(name + "_ramp0", llvm::Function::InternalLinkage, maxOperands);
      gainTarget_.clear();
      emitRegions(ctrlEnd, split);
      B_.CreateRetVoid();
    }
    unitHeld_.assign(s_.ramps.size(), 0);
    for (const uint32_t r : heldRamps) unitHeld_[r] = 1;
    // The ramp-mode copies of the spans recorded since `from` (the stage function's, or one part's).
    auto rampFunctions = [&](size_t from) {
      const std::vector<std::pair<uint32_t, uint32_t>> spans = rampSpans_;
      for (size_t q = from; q < spans.size(); ++q) {
        beginFunction(name + "_ramp" + std::to_string(q + 1), llvm::Function::InternalLinkage, maxOperands);
        gainTarget_.clear();
        // JF.2: the holds of this span's ramps that the unit holds (unitHeld_: those read by calls in a loop, and in a
        // pair every one); the rest read their pattern while they rest (read()) or hold for themselves (a block-wise
        // call, emitCallHalf). A moving ramp wrote its own block in the prologue.
        for (const uint32_t r : spanRamps(spans[q].first, spans[q].second))
          if (unitHeld_[r])
            for (unsigned h = 0; h < (vw == 16 ? 2u : 1u); ++h) emitRampHold(r, h);
        if (vw == 16) stagePairState(true);
        rampMode_ = true;
        emitRegions(spans[q].first, spans[q].second);
        rampMode_ = false;
        if (vw == 16) stagePairState(false);
        B_.CreateRetVoid();
      }
    };
    rampFunctions(0);
    // PX.7 parts: each with its ramp-mode copies right after it (relocated addressing even when PQ_JIT_RELOCATE=0).
    for (size_t q = 0; q < parts.size(); ++q) {
      const size_t spans0 = rampSpans_.size();
      part_ = true;
      const std::string part = name + "_part" + std::to_string(q);
      beginFunction(part, llvm::Function::InternalLinkage, maxOperands);
      gainTarget_.clear();
      Value* partRampOn = rampOn ? B_.CreateICmpNE(rampArg_, c32(0)) : nullptr;
      steady_ = !stageRamps.empty();
      unitHeld_.assign(s_.ramps.size(), 0);  // (read in ramp mode only)
      emitUnits(name, parts[q].first, parts[q].second, partRampOn);
      steady_ = false;
      B_.CreateRetVoid();
      for (const uint32_t r : heldRamps) unitHeld_[r] = 1;
      rampFunctions(spans0);
      part_ = false;
      res_.partFunctions.push_back(part);
    }
    unitHeld_.assign(s_.ramps.size(), 0);
    coneOn_ = false;
    voice_ = false;
    vw_ = 8;
  }

  // PF.3: in a block in which `rampOn` holds (never taken at rest: a cold branch), a call of the ramp-mode function
  // `fn` (declared here, defined by stageFunction after this one, noinline) with this function's arguments.
  void emitRampCall(const std::string& fn, Value* rampOn) {
    llvm::BasicBlock* call = llvm::BasicBlock::Create(C_, "ramp_call", F_);
    llvm::BasicBlock* done = llvm::BasicBlock::Create(C_, "ramp_done", F_);
    llvm::MDBuilder md(C_);
    B_.CreateCondBr(rampOn, call, done, md.createBranchWeights(1, 2000));
    B_.SetInsertPoint(call);
    emitRampFnCall(fn);
    B_.CreateBr(done);
    B_.SetInsertPoint(done);
  }

  // PF.3: regions [from, to) of the current stage, unit by unit (a memo region, a chain or a region, as emitRegions
  // groups them). A unit that reads no ramp (no op with a ramped input) computes the same in both modes (it reads only
  // buffers and patterns) and is emitted once. A maximal span of units that read ramps is emitted as scheduled
  // (steady_) behind one cold branch per block on `rampOn` to its ramp-mode copy (rampMode_: ramped inputs read from
  // their ramps' blocks, calls choosing by their own ramps), a function of its own (`<name>_ramp<k>`, rampSpans_):
  // one big function with both copies took longer in machine code than the two apart (register allocation and
  // scheduling grow faster than linearly with a function's size). `rampOn` null: every unit as scheduled.
  void emitUnits(const std::string& name, uint32_t from, uint32_t to, Value* rampOn) {
    for (uint32_t a = from; a < to;) {
      const bool reads = rampOn && unitReadsRamps(a);
      uint32_t b = a;
      while (b < to && (rampOn && unitReadsRamps(b)) == reads) b = unitLast(b) + 1;
      if (reads) {
        rampSpans_.emplace_back(a, b);
        llvm::BasicBlock* ramp = llvm::BasicBlock::Create(C_, "ramp_units", F_);
        llvm::BasicBlock* steady = llvm::BasicBlock::Create(C_, "steady_units", F_);
        llvm::BasicBlock* done = llvm::BasicBlock::Create(C_, "units_done", F_);
        llvm::MDBuilder md(C_);
        // JF.2: the ramp-mode copy only when one of the span's OWN ramps moves this block (ParamRampState::active,
        // written by the prologue's param_ramp ops / the checks). A span whose ramps all rest reads exactly their
        // values as patterns: its ramp-free code is the same output, without the holds and the block reads (a knob of
        // one module moving no longer sends every oscillator and envelope of the voice into ramp mode).
        Value* moving = nullptr;
        for (const uint32_t r : spanRamps(a, b))
          for (unsigned h = 0; h < (voice_ && vw_ == 16 ? 2u : 1u); ++h) {
            Value* act = rampActive(r, h);
            moving = moving ? B_.CreateOr(moving, act) : act;
          }
        Value* take = moving ? B_.CreateAnd(rampOn, moving) : rampOn;
        B_.CreateCondBr(take, ramp, steady, md.createBranchWeights(1, 2000));
        B_.SetInsertPoint(ramp);
        if (voice_ && vw_ == 16) stagePairState(false);
        emitRampFnCall(name + "_ramp" + std::to_string(rampSpans_.size()));
        if (voice_ && vw_ == 16) stagePairState(true);
        B_.CreateBr(done);
        B_.SetInsertPoint(steady);
        gainTarget_.clear();
        emitRegions(a, b);
        B_.CreateBr(done);
        B_.SetInsertPoint(done);
      } else {
        emitRegions(a, b);
      }
      a = b;
    }
  }
  // A call of ramp-mode function `fn` (declared here) with this function's arguments. Its pointer parameters are
  // captures(none) (it keeps no copy past its return: only kernel argument blocks on its stack): a call that captured
  // the stage's noalias arguments would weaken alias analysis in the whole stage function, ramp-free path included
  // (measured: fm_osc x8's loop spilled more and ran 25 % slower).
  void emitRampFnCall(const std::string& fn) { emitFnCall(fn, nullptr); }
  // PX.7: ... or of a part function `fn`, with `ramp` (i32) as its ramp argument. SW.J6: the callee's relocation record
  // is found through this function's (a field holding the distance between the two, filled in by run()).
  void emitFnCall(const std::string& fn, Value* ramp) {
    llvm::Function* f = llvm::Function::Create(F_->getFunctionType(), llvm::Function::ExternalLinkage, fn, M_);
    std::vector<Value*> args;
    for (llvm::Argument& a : F_->args()) args.push_back(&a);
    if (ramp) args[11] = ramp;
    {
      std::vector<std::pair<uint64_t, std::string>>& dyn = recs_[curRec_].dyn;
      const auto q = static_cast<uint32_t>(dyn.size());
      dyn.emplace_back(0, fn);
      Value* d = B_.CreateAlignedLoad(i32_, B_.CreateConstInBoundsGEP1_64(i32_, rec_, kRelFields + q), llvm::Align(4));
      llvm::cast<llvm::LoadInst>(d)->setMetadata(llvm::LLVMContext::MD_invariant_load, llvm::MDNode::get(C_, {}));
      args[kRecArg] = B_.CreateInBoundsGEP(i32_, rec_, B_.CreateSExt(d, i64_));
    }
    llvm::CallInst* c = B_.CreateCall(f, args);
    c->setDoesNotThrow();
    for (unsigned a : {0u, 1u, 2u, 3u, 4u, 5u, 6u, kRecArg}) {
      f->addParamAttr(a, llvm::Attribute::getWithCaptureInfo(C_, llvm::CaptureInfo::none()));
      c->addParamAttr(a, llvm::Attribute::getWithCaptureInfo(C_, llvm::CaptureInfo::none()));
    }
  }
  // The last region of the unit that starts at region r (as emitRegions groups them).
  uint32_t unitLast(uint32_t r) const noexcept {
    if (!voice_ && memo_[r]) return r;
    return chainEnd_[r] >= 0 ? static_cast<uint32_t>(chainEnd_[r]) : r;
  }
  // JF.2: the ramps that calls (not inline ops) of Loop regions in [a, b) read.
  std::vector<uint32_t> loopCallRamps(uint32_t a, uint32_t b) const {
    std::vector<uint32_t> out;
    if (s_.rampOf.empty()) return out;
    for (uint32_t r = a; r < b; ++r) {
      if (s_.regions[r].kind != g::RegionKind::Loop) continue;
      for (uint32_t i = s_.regions[r].firstOp; i < s_.regions[r].firstOp + s_.regions[r].numOps; ++i) {
        if (inline_[i]) continue;
        const g::Op& op = s_.ops[i];
        for (uint32_t j = 0; j < op.numIn; ++j) {
          const uint32_t k = s_.rampOf[op.firstOperand + j];
          if (k != g::kNone && std::find(out.begin(), out.end(), k) == out.end()) out.push_back(k);
        }
      }
    }
    return out;
  }
  // JF.2: every ramp an op of the units of regions [a, b) reads (inline or called; a chain's joined edge ops
  // included, as unitReadsRamps counts them).
  std::vector<uint32_t> spanRamps(uint32_t a, uint32_t b) const {
    std::vector<uint32_t> out;
    if (s_.rampOf.empty()) return out;
    auto take = [&](uint32_t i) {
      const g::Op& op = s_.ops[i];
      for (uint32_t j = 0; j < op.numIn; ++j) {
        const uint32_t k = s_.rampOf[op.firstOperand + j];
        if (k != g::kNone && std::find(out.begin(), out.end(), k) == out.end()) out.push_back(k);
      }
    };
    for (uint32_t r = a; r < b; r = unitLast(r) + 1) {
      if ((voice_ || !memo_[r]) && chainEnd_[r] >= 0) {
        forChainOps(r, static_cast<uint32_t>(chainEnd_[r]), take);
        continue;
      }
      const auto [x, y] = ownOps(r);
      for (uint32_t i = x; i < y; ++i) take(i);
    }
    return out;
  }
  bool unitReadsRamps(uint32_t r) const noexcept {
    bool reads = false;
    if ((voice_ || !memo_[r]) && chainEnd_[r] >= 0) {
      forChainOps(r, static_cast<uint32_t>(chainEnd_[r]), [&](uint32_t i) { reads = reads || opReadsRamps(i); });
      return reads;
    }
    const auto [a, b] = ownOps(r);
    for (uint32_t i = a; i < b; ++i)
      if (opReadsRamps(i)) return true;
    return false;
  }

  // PX.7 parts. A global stage's units [from, to) (after its Control regions, ramp check and ramp prologue) are cut into
  // runs of units of at least GenOptions::partCost (unitCost, ≈ IR instructions before the passes), the last run joined
  // to the one before it when below half of that; none (the stage stays one function) when that gives one run. Cuts are
  // made from the start with a fixed threshold, so a change past a part (a device added at the end of the chain) leaves
  // the parts before it as they were. Each part is a function of its own (stage function signature; `ramp` the block's
  // ramp mode; its relocation record `rec`), called in order by the stage function: units hand values on through
  // memory only (store elimination stores what a later unit reads), so a cut between two units changes no value.
  std::vector<std::pair<uint32_t, uint32_t>> planParts(uint32_t from, uint32_t to) const {
    std::vector<std::pair<uint32_t, uint32_t>> parts;
    if (o_.partCost == 0) return parts;
    uint32_t start = from, cost = 0;
    for (uint32_t a = from; a < to;) {
      const uint32_t b = std::min(unitLast(a) + 1, to);
      cost += unitCost(a);
      a = b;
      if (cost >= o_.partCost && a < to) {
        parts.emplace_back(start, a);
        start = a;
        cost = 0;
      }
    }
    if (start < to) {
      if (!parts.empty() && cost < o_.partCost / 2) parts.back().second = to;
      else parts.emplace_back(start, to);
    }
    if (parts.size() < 2) parts.clear();
    return parts;
  }
  // ≈ the IR instructions of the unit starting at region r: inline ops by opCost (per chunk or frame), calls by their
  // argument blocks.
  uint32_t unitCost(uint32_t r) const {
    uint32_t c = 0;
    auto add = [&](uint32_t i) {
      const g::Op& op = s_.ops[i];
      c += inline_[i] ? 3 * opCost(i) : 24 + 4 * (op.numIn + op.numOut);
    };
    if ((voice_ || !memo_[r]) && chainEnd_[r] >= 0) {
      forChainOps(r, static_cast<uint32_t>(chainEnd_[r]), add);
      return c;
    }
    const auto [a, b] = ownOps(r);
    for (uint32_t i = a; i < b; ++i) add(i);
    return c;
  }

  // Relocation record (PX.7 parts; SW.J6 every function): what a function addresses relative to a base its record holds
  // (StageFn `rec`, the image's per function), so its IR does not change when the layout moves around it: an edit
  // elsewhere in the unit (a device switched off, a param or buffer fewer before this stage) leaves the function's code
  // as it was, and the compiler shares it (compiler.cpp, by IR key). Per kind of address one field; its base is the
  // first address of that kind the function uses (relDelta), every other one an offset from it in the IR. So a shift of
  // all of a function's addresses of one kind (the usual edit: everything after the edited device moves by its size)
  // keeps the IR; addresses of one kind moving apart change it (a recompile: never wrong). The kinds: the sleep flags,
  // the cone flags, the meter flag and words, the solve / call / memo scratch, the alias slots, the stage's own buffers
  // (graph schedule.cpp shares a buffer within one stage only), the ramp buffers (allocated after every other buffer), a
  // pair's second-group copies, external blocks, and the function's own pointer-table slots (a range of its own,
  // numbered from 0; host slots as kHostSlotTag entries, resolved per image). A constant's pattern is one of those slots
  // (an aux pointer, kAuxSlotTag). Fields after kRelFields (dynOff, first-use order): a param, or a buffer another stage
  // uses too, with a field of its own (they move apart from the rest when a device between them goes), and per function
  // it calls the distance (uint32s, signed) from this record to the callee's. State is addressed absolutely: unchanged
  // nodes keep their state offsets (graph/schedule.h "State layout"). PQ_JIT_RELOCATE=0 (A/B): absolute addresses
  // except in parts (as before SW.J6).
  static constexpr uint32_t kRelSleep = 0, kRelMeterFlag = 1, kRelMeter = 2, kRelSolve = 3, kRelCall = 4, kRelMemo = 5,
                            kRelRampBuf = 6, kRelSlots = 7, kRelBuf = 8, kRelAlt = 9, kRelAlias = 10, kRelCone = 11,
                            kRelExt = 12, kRelFields = 13;
  static constexpr unsigned kRecArg = 12;  // StageFn `rec`
  // One function's record while it is generated: its fields' bases (relDelta) and the functions it calls.
  struct FnRec {
    std::string name;
    uint64_t base[kRelFields] = {};
    // Fields after kRelFields, in first-use order: an address of its own (a param, a buffer another stage also uses),
    // or (a name) the distance to a callee's record.
    std::vector<std::pair<uint64_t, std::string>> dyn;
  };
  // i64: a field after kRelFields that holds the address `abs` itself (`key`: what it addresses; loaded here, so LICM
  // hoists it with what reads through it), for addresses that do not move together with others of their kind: a param
  // (a device's params are removed with it, so the params of the devices around it move apart) and a buffer other
  // stages use too (the stages' buffers move apart when one stage changes, graph schedule.cpp "SW.J6").
  Value* dynOff(uint64_t key, uint64_t abs, llvm::IRBuilderBase& b) {
    std::vector<std::pair<uint64_t, std::string>>& dyn = recs_[curRec_].dyn;
    const auto [it, fresh] = dynAt_.try_emplace(key, kRelFields + static_cast<uint32_t>(dyn.size()));
    if (fresh) dyn.emplace_back(abs, std::string());
    auto* v = b.CreateAlignedLoad(i32_, b.CreateConstInBoundsGEP1_64(i32_, rec_, it->second), llvm::Align(4));
    v->setMetadata(llvm::LLVMContext::MD_invariant_load, llvm::MDNode::get(C_, {}));
    return b.CreateZExt(v, i64_);
  }
  static constexpr uint64_t kDynParam = uint64_t{1} << 40, kDynBuf = uint64_t{2} << 40;
  // Buffer b is used by ops of the current stage only (its address moves with the stage's other buffers).
  bool stageLocal(uint32_t b) const noexcept { return b < bufOwner_.size() && bufOwner_[b] == curStage_; }
  // abs − field f's base (set by the function's first use of f).
  int64_t relDelta(uint32_t f, uint64_t abs) {
    if (!relSet_[f]) {
      relSet_[f] = true;
      recs_[curRec_].base[f] = abs;
    }
    return static_cast<int64_t>(abs) - static_cast<int64_t>(recs_[curRec_].base[f]);
  }
  // i64: field f of the relocation record, loaded at `b`'s insert point (invariant: CSE joins the loads and LICM hoists
  // them with what they address; loaded once in the entry block, every field used was a value live across the whole
  // function, spilled: the OP.5 chain test's pair frame went past 4 KiB). kRelSlots: once, in the entry block (the
  // table loads it feeds are there).
  Value* relOff(uint32_t f, llvm::IRBuilderBase& b) {
    if (f == kRelSlots) {
      if (relVal_[f]) return relVal_[f];
      llvm::IRBuilder<> eb(entryTerm_);
      return relVal_[f] = loadField(f, eb);
    }
    return loadField(f, b);
  }
  Value* loadField(uint32_t f, llvm::IRBuilderBase& b) {
    auto* v = b.CreateAlignedLoad(i32_, b.CreateConstInBoundsGEP1_64(i32_, rec_, f), llvm::Align(4));
    v->setMetadata(llvm::LLVMContext::MD_invariant_load, llvm::MDNode::get(C_, {}));
    return b.CreateZExt(v, i64_);
  }
  // `root` (buf, aux, ext) + the address `abs` (elements of `elem`), of kind f.
  Value* relGep(llvm::Type* elem, Value* root, uint32_t f, uint64_t abs, llvm::IRBuilderBase& b) {
    if (!rel_) return b.CreateConstInBoundsGEP1_64(elem, root, abs);
    const int64_t d = relDelta(f, abs);
    return b.CreateInBoundsGEP(elem, b.CreateInBoundsGEP(elem, root, relOff(f, b)), llvm::ConstantInt::getSigned(i64_, d));
  }
  Value* relPtr(Value* root, uint32_t f, uint64_t abs, llvm::IRBuilderBase& b) { return relGep(f32_, root, f, abs, b); }
  // idx + delta (an offset from a relocated base may be negative: no unsigned-wrap promise then).
  Value* addOff(Value* idx, int64_t d, llvm::IRBuilderBase& b) {
    return b.CreateAdd(idx, llvm::ConstantInt::getSigned(i64_, d), "", d >= 0, true);
  }
  // PX.7: a constant's pattern (aux) through a pointer-table slot (kAuxSlotTag), loaded where it is used: the constants'
  // indices follow the patch's node order (graph schedule constOperand), so a constant added anywhere moves the later
  // ones, and an index in the code would change every function that passes one to a kernel. A slot's number follows the
  // order code generation first uses it in (a part: from its own range).
  Value* constPtr(uint32_t c, llvm::IRBuilderBase& b) {
    const void* p = reinterpret_cast<const void*>(kAuxSlotTag | (L_.constOff + uint64_t{c} * 8));
    Value* base = tabArg_;
    uint32_t slot;
    if (rel_) {
      slot = ownSlot(p);
      base = b.CreateInBoundsGEP(ptr_, tabArg_, relOff(kRelSlots, b));
    } else {
      slot = tab_.slot(p);
    }
    auto* ld = b.CreateAlignedLoad(ptr_, b.CreateConstInBoundsGEP1_64(ptr_, base, slot), llvm::Align(8));
    ld->setMetadata(llvm::LLVMContext::MD_invariant_load, llvm::MDNode::get(C_, {}));
    return ld;
  }
  // A buffer that is not per group (its half h: a pair's second-group copy, HostLayout::altOff): where its address counts
  // from (buf, or relocated: the buffers', ramp buffers' or second copies' base) and its offset from there.
  std::pair<Value*, int64_t> bufRoot(uint32_t b, unsigned h, llvm::IRBuilderBase& bld) {
    const uint64_t off = bufOffset(b, h);
    if (!rel_) return {buf_, static_cast<int64_t>(off)};
    if (!stageLocal(b))
      return {bld.CreateInBoundsGEP(f32_, buf_, dynOff(kDynBuf | uint64_t{b} << 1 | h, off, bld)), 0};
    const uint32_t f = off != L_.bufOff[b] ? kRelAlt : b >= rampZone_ ? kRelRampBuf : kRelBuf;
    const int64_t d = relDelta(f, off);
    return {bld.CreateInBoundsGEP(f32_, buf_, relOff(f, bld)), d};
  }
  // Its address (frame 0).
  Value* bufHalfPtr(uint32_t b, unsigned h, llvm::IRBuilderBase& bld) {
    const auto [root, d] = bufRoot(b, h, bld);
    return bld.CreateInBoundsGEP(f32_, root, llvm::ConstantInt::getSigned(i64_, d));
  }
  // A pointer-table slot of this function's own range (relocated: kRelSlots), its number in the range.
  uint32_t ownSlot(const void* p) {
    const auto [it, fresh] = fnSlots_.try_emplace(p, static_cast<uint32_t>(tab_.ptrs().size()) - fnSlotBase_);
    if (fresh) tab_.ptrs().push_back(p);
    if (!relSet_[kRelSlots]) {
      relSet_[kRelSlots] = true;
      recs_[curRec_].base[kRelSlots] = fnSlotBase_;
    }
    return it->second;
  }

  // Regions [from, to) of the current stage: memo regions, chains, sleeping segments, the cost meter.
  void emitRegions(uint32_t from, uint32_t to) {
    for (uint32_t r = from; r < to; ++r) {
      Value* t0 = meterStart();  // T4.5: the region's (or chain's) time while a cost meter is shown
      const uint32_t first = r;
      if (!voice_ && memo_[r]) {
        emitMemo(r);
        meterStop(first, t0);
        continue;
      }
      const uint32_t last = chainEnd_[r] >= 0 ? static_cast<uint32_t>(chainEnd_[r]) : r;
      auto body = [&] {
        if (chainEnd_[r] >= 0) emitChain(r, last);
        else emitRegion(r);
      };
      if (!voice_ && r < s_.sleep.regions.size() && s_.sleep.regions[r].segment != g::kNone) emitSleeping(r, last, body);
      else if (coneOn_ && r < s_.cones.regions.size() && s_.cones.regions[r].cone != g::kNone) emitConeAsleep(r, last, body);
      else body();
      r = last;
      meterStop(first, t0);
    }
  }
  bool isRampRegion(uint32_t r) const noexcept {
    const g::Region& reg = s_.regions[r];
    return reg.numOps > 0 && s_.ops[reg.firstOp].kernel == Atom::ParamRamp;
  }

  llvm::Function* beginFunction(const std::string& name, llvm::Function::LinkageTypes linkage, uint32_t maxOperands) {
    llvm::FunctionType* ty = llvm::FunctionType::get(
        void_, {ptr_, ptr_, ptr_, ptr_, ptr_, ptr_, ptr_, i32_, i32_, i32_, i32_, i32_, ptr_}, false);
    F_ = M_.getFunction(name);  // declared by a call (emitUnits, emitRampCall), or new
    if (F_ && F_->isDeclaration()) {
      F_->setLinkage(linkage);
      F_->addFnAttr(llvm::Attribute::NoInline);  // ramp-mode code: kept out of the function that calls it
    } else {
      F_ = llvm::Function::Create(ty, linkage, name, M_);
    }
    for (unsigned a : {0u, 1u, 2u, 3u, 4u, 5u, 6u, kRecArg}) F_->addParamAttr(a, llvm::Attribute::NoAlias);
    for (unsigned a : {1u, 5u, 6u, kRecArg}) F_->addParamAttr(a, llvm::Attribute::ReadOnly);
    F_->addFnAttr(llvm::Attribute::NoUnwind);
    F_->addFnAttr("no-builtins");  // no memset/memcpy calls the JIT would have to resolve
    if (part_) F_->addFnAttr("pq-no-lsr");  // PX.7: a part of a long global stage (compiler.cpp SmallFunctionLsr)
    // SW.J6: its relocation record and pointer-table range (relocated addressing: every function unless switched off).
    rel_ = part_ || relocOn_;
    curRec_ = static_cast<uint32_t>(recs_.size());
    recs_.push_back(FnRec{name, {}, {}});
    std::fill(std::begin(relSet_), std::end(relSet_), false);
    dynAt_.clear();
    fnSlots_.clear();
    fnSlotBase_ = static_cast<uint32_t>(tab_.ptrs().size());
    if (!o_.cpu.empty()) F_->addFnAttr("target-cpu", o_.cpu);
    if (!o_.features.empty()) F_->addFnAttr("target-features", o_.features);
    Vx::kMasks() = o_.features.find("+avx512vl") != std::string::npos;  // comparisons as k-register predicates
    if (vw_ == 16 && o_.pairsZmm) {  // a pair's <16 x float> on one zmm register (LLVM prefers 256-bit vectors)
      F_->addFnAttr("prefer-vector-width", "512");
      F_->addFnAttr("min-legal-vector-width", "512");
    } else {
      // Every other function stays on 256-bit registers (AVX-512VL instructions, 32 registers and k-masks remain):
      // without this attribute LLVM legalises the phasor's <8 x double> onto zmm, and one 512-bit instruction in a
      // loop turns off the core's port-1 vector ALU for the whole loop (measured T1b.2: voice groups 12–15 % faster
      // with it; the same as with AVX-512 switched off in these functions, Q111).
      F_->addFnAttr("prefer-vector-width", "256");
      F_->addFnAttr("min-legal-vector-width", "256");
    }
    {
      llvm::AttrBuilder ab(C_);
      ab.addDenormalFPEnvAttr(llvm::DenormalFPEnv(llvm::DenormalMode::getPreserveSign()));  // FTZ/DAZ on audio threads
      F_->addFnAttrs(ab);
    }
    auto arg = F_->arg_begin();
    buf_ = &*arg++;
    aux_ = &*arg++;
    gstate_ = &*arg++;
    vstate_ = &*arg++;
    vstate1_ = &*arg++;
    ext_ = &*arg++;
    tabArg_ = &*arg++;
    Value* frames32 = &*arg++;
    group32_ = &*arg++;
    Value* group1_32 = &*arg++;
    Value* lane32 = &*arg++;
    rampArg_ = &*arg++;
    rec_ = &*arg;
    llvm::BasicBlock* entry = llvm::BasicBlock::Create(C_, "entry", F_);
    llvm::BasicBlock* start = llvm::BasicBlock::Create(C_, "start", F_);
    B_.SetInsertPoint(entry);
    entryTerm_ = B_.CreateBr(start);
    B_.SetInsertPoint(start);
    B_.setFastMathFlags(fmf_);
    bufBase_.clear();
    std::fill(std::begin(relVal_), std::end(relVal_), nullptr);
    framesF_.clear();
    extPtr_.clear();
    tabLoad_.clear();
    statePtr_.clear();
    sideBase_[0] = sideBase_[1] = sideBase_[2] = nullptr;
    rampAct_.clear();
    stageSlot_.clear();
    inv_.clear();
    fadeRest_.clear();  // (CP.3: its tests live in the same preheader)
    hoistIP_ = nullptr;
    {
      llvm::IRBuilder<> eb(entryTerm_);
      frames64_ = eb.CreateZExt(frames32, i64_);
      group64_ = eb.CreateZExt(group32_, i64_);
      group1_64_ = eb.CreateZExt(group1_32, i64_);
      lane64_ = eb.CreateZExt(lane32, i64_);
      meterOn_ = eb.CreateICmpNE(eb.CreateAlignedLoad(i32_, relPtr(aux_, kRelMeterFlag, L_.meterFlagOff, eb),
                                                      llvm::Align(4)),
                                 c32(0));
      kargs_ = eb.CreateAlloca(kargsTy_);
      chainArgs_ = chainIn_ = chainOut_ = chainList_ = nullptr;  // (emitSvfChain: on first use)
      inArr_ = eb.CreateAlloca(llvm::ArrayType::get(ptr_, maxOperands));
      outArr_ = eb.CreateAlloca(llvm::ArrayType::get(ptr_, maxOperands));
      slot_ = eb.CreateAlloca(llvm::ArrayType::get(f32_, 16));
      slot_->setAlignment(llvm::Align(32));
      evBuf_ = nullptr;  // (evBuf: on first use)
    }
    return F_;
  }

  // T4.5 cost meter (image_host.h): behind the flag the host raises for a metered block (loaded once per call), the TSC
  // before a region and its cycles added to the region's uint64 counter in buf after it. Unmetered: one branch each.
  Value* meterStart() {
    llvm::BasicBlock* from = B_.GetInsertBlock();
    llvm::BasicBlock* on = llvm::BasicBlock::Create(C_, "meter.start", F_);
    llvm::BasicBlock* cont = llvm::BasicBlock::Create(C_, "meter.started", F_);
    B_.CreateCondBr(meterOn_, on, cont);
    B_.SetInsertPoint(on);
    Value* t = B_.CreateIntrinsic(i64_, llvm::Intrinsic::readcyclecounter, llvm::ArrayRef<Value*>{});
    B_.CreateBr(cont);
    B_.SetInsertPoint(cont);
    llvm::PHINode* phi = B_.CreatePHI(i64_, 2);
    phi->addIncoming(c64(0), from);
    phi->addIncoming(t, on);
    return phi;
  }
  void meterStop(uint32_t region, Value* t0) {
    llvm::BasicBlock* on = llvm::BasicBlock::Create(C_, "meter.stop", F_);
    llvm::BasicBlock* cont = llvm::BasicBlock::Create(C_, "meter.stopped", F_);
    B_.CreateCondBr(meterOn_, on, cont);
    B_.SetInsertPoint(on);
    Value* t1 = B_.CreateIntrinsic(i64_, llvm::Intrinsic::readcyclecounter, llvm::ArrayRef<Value*>{});
    Value* p = relPtr(buf_, kRelMeter, L_.meterOff + 4 * uint64_t{region}, B_);  // (two uint64 per region)
    Value* old = B_.CreateAlignedLoad(i64_, p, llvm::Align(8));
    B_.CreateAlignedStore(B_.CreateAdd(old, B_.CreateSub(t1, t0)), p, llvm::Align(8));
    Value* q = B_.CreateConstInBoundsGEP1_64(i64_, p, 1);  // how often it was timed (the meter subtracts the TSC reads)
    B_.CreateAlignedStore(B_.CreateAdd(B_.CreateAlignedLoad(i64_, q, llvm::Align(8)), c64(1)), q, llvm::Align(8));
    B_.CreateBr(cont);
    B_.SetInsertPoint(cont);
  }

  llvm::Constant* c64(uint64_t v) const { return llvm::ConstantInt::get(i64_, v); }
  llvm::Constant* c32(uint32_t v) const { return llvm::ConstantInt::get(i32_, v); }

  // A buffer's base: buf + a constant, emitted where it is used (`at`, default the current insert point), so it folds
  // into the instruction's addressing mode. (Computed once in the entry block, every buffer's base was a value live
  // across the whole function: with ~1200 buffers they were spilled, the frame needed stack probes and register
  // allocation took seconds.) A per-group buffer's base needs the group index: computed once, in the entry block.
  // h: the half of a pair (0: the function's group, 1: its second group; codegen.h). A stage-local voice value's
  // second half lives in its HostLayout::altOff copy.
  Value* bufBase(uint32_t b, llvm::IRBuilderBase* at = nullptr, unsigned h = 0) {
    if (!s_.buffers[b].perGroup) {
      llvm::IRBuilderBase& bld = at ? *at : B_;
      if (aliased(b)) return aliasBase(b, h, bld);
      return bufHalfPtr(b, h, bld);
    }
    auto it = bufBase_.find(b * 2 + h);
    if (it != bufBase_.end()) return it->second;
    llvm::IRBuilder<> eb(entryTerm_);
    Value* p = !rel_ || stageLocal(b) ? relPtr(buf_, kRelBuf, L_.bufOff[b], eb)
                                      : eb.CreateInBoundsGEP(f32_, buf_, dynOff(kDynBuf | uint64_t{b} << 1, L_.bufOff[b], eb));
    p = eb.CreateInBoundsGEP(f32_, p, eb.CreateMul(h ? group1_64_ : group64_, c64(L_.bufSize[b])));
    bufBase_.emplace(b * 2 + h, p);
    return p;
  }
  // Float offset of a buffer that is not per-group, for half h.
  uint64_t bufOffset(uint32_t b, unsigned h) const noexcept {
    return h == 1 && local_[b] && L_.altOff[b] != g::kNone ? L_.altOff[b] : L_.bufOff[b];
  }
  // CX.3 (graph/schedule.h "Pass-through outputs"): a pass op's output is read through a pointer slot (half h): its
  // own buffer, or in a block in which the op only copied an input, that input's block.
  bool aliased(uint32_t b) const noexcept { return b < L_.aliasSlot.size() && L_.aliasSlot[b] != g::kNone; }
  Value* aliasSlotPtr(uint32_t b, unsigned h) {
    return relPtr(buf_, kRelAlias, L_.aliasOff + 4ull * L_.aliasSlot[b] + 2ull * h, B_);
  }
  Value* aliasBase(uint32_t b, unsigned h, llvm::IRBuilderBase& bld) {
    Value* slot = relPtr(buf_, kRelAlias, L_.aliasOff + 4ull * L_.aliasSlot[b] + 2ull * h, bld);
    return bld.CreateAlignedLoad(ptr_, slot, llvm::Align(8));
  }
  Value* extBase(uint32_t e, unsigned h = 0) {
    const bool perGroup = s_.externals[e].poly == g::Poly::Voice;
    if (!perGroup) h = 0;
    auto it = extPtr_.find(e * 2 + h);
    if (it != extPtr_.end()) return it->second;
    llvm::IRBuilder<> eb(entryTerm_);
    Value* p = relGep(ptr_, ext_, kRelExt, static_cast<uint64_t>(e) * L_.groups, eb);
    if (perGroup) p = eb.CreateInBoundsGEP(ptr_, p, h ? group1_64_ : group64_);
    p = eb.CreateLoad(ptr_, p);
    extPtr_.emplace(e * 2 + h, p);
    return p;
  }
  Value* tabLoad(const void* p) {
    if (rel_) {  // PX.7 / SW.J6: the function's own slots, numbered from the record's kRelSlots
      const uint32_t own = ownSlot(p);
      const uint32_t key = 0x80000000u | own;
      if (auto c = tabLoad_.find(key); c != tabLoad_.end()) return c->second;
      llvm::IRBuilder<> eb(entryTerm_);
      Value* base = eb.CreateInBoundsGEP(ptr_, tabArg_, relOff(kRelSlots, eb));
      Value* v = eb.CreateLoad(ptr_, eb.CreateConstInBoundsGEP1_64(ptr_, base, own));
      tabLoad_.emplace(key, v);
      return v;
    }
    const uint32_t slot = tab_.slot(p);
    return tabSlot(slot);
  }
  // A host slot (buildHost's: a record or resource of this image). SW.J6: relocated, a slot of the function's own range
  // that the image fills with the host slot's pointer (kHostSlotTag).
  Value* tabSlot(uint32_t slot) {
    if (rel_) return tabLoad(reinterpret_cast<const void*>(kHostSlotTag | slot));
    auto it = tabLoad_.find(slot);
    if (it != tabLoad_.end()) return it->second;
    llvm::IRBuilder<> eb(entryTerm_);
    Value* v = eb.CreateLoad(ptr_, eb.CreateConstInBoundsGEP1_64(ptr_, tabArg_, slot));
    tabLoad_.emplace(slot, v);
    return v;
  }
  Value* statePtr(uint32_t entry, unsigned h = 0) {
    const g::StateEntry& e = s_.state.entries[entry];
    if (e.arena != g::Poly::Voice) h = 0;
    auto it = statePtr_.find(entry * 2 + h);
    if (it != statePtr_.end()) return it->second;
    llvm::IRBuilder<> eb(entryTerm_);
    Value* p = eb.CreateConstInBoundsGEP1_64(llvm::Type::getInt8Ty(C_), arenaBase(e, h), e.offset);
    statePtr_.emplace(entry * 2 + h, p);
    return p;
  }
  // The base an entry's offset is from: its arena argument, or (TX.smooth-fix1, StateEntry::side) the ramp side
  // table's part (global, or the group's block: the table slot plus group · stride, computed once in the entry block).
  Value* arenaBase(const g::StateEntry& e, unsigned h) {
    const bool voice = e.arena == g::Poly::Voice;
    if (!e.side) return voice ? (h ? vstate1_ : vstate_) : gstate_;
    const unsigned key = voice ? 1u + h : 0u;
    if (sideBase_[key]) return sideBase_[key];
    llvm::IRBuilder<> eb(entryTerm_);
    Value* p = tabSlot(voice ? L_.sideSlotVoice : L_.sideSlotGlobal);
    if (voice) p = eb.CreateInBoundsGEP(llvm::Type::getInt8Ty(C_), p, eb.CreateMul(h ? group1_64_ : group64_, c64(L_.sideVoiceStride)));
    sideBase_[key] = p;
    return p;
  }
  bool voiceArena(uint32_t entry) const noexcept { return s_.state.entries[entry].arena == g::Poly::Voice; }
  // TX.smooth: a state entry's address computed where it is used (a constant offset from the arena argument, folded
  // into the addressing mode), not cached in the entry block: a stage reads ~80 param ramps' states (the Operator), and
  // as entry-block values their pointers were live across the stage, spilled, and pushed the pair frame past 4 KiB.
  Value* statePtrHere(uint32_t entry, unsigned h) {
    const g::StateEntry& e = s_.state.entries[entry];
    if (e.arena != g::Poly::Voice) h = 0;
    return B_.CreateConstInBoundsGEP1_64(llvm::Type::getInt8Ty(C_), arenaBase(e, h), e.offset);
  }

  // ---- voice-stage operands (T1b.2): the 8 floats of operand o at frame t for half h; plus the lane in the
  // scalar baseline. Patterns are not offset by t.
  Value* voicePtr(const g::Operand& o, Value* t, unsigned h, llvm::IRBuilderBase& b) {
    Value* idx = nullptr;
    auto* ct = llvm::dyn_cast<llvm::ConstantInt>(t);
    if (!isPattern(o) && !(ct && ct->isZero())) idx = b.CreateMul(t, c64(lanesOf(o)), "", true, true);
    if (vw_ == 1) idx = idx ? b.CreateAdd(idx, lane64_, "", true, true) : lane64_;
    if (o.kind == g::Operand::Kind::Buffer && !s_.buffers[o.index].perGroup && aliased(o.index)) {
      Value* base = aliasBase(o.index, h, b);
      return idx ? b.CreateInBoundsGEP(f32_, base, idx) : base;
    }
    if (o.kind == g::Operand::Kind::Buffer && !s_.buffers[o.index].perGroup) {
      if (!idx) return bufHalfPtr(o.index, h, b);
      const auto [root, d] = bufRoot(o.index, h, b);
      return b.CreateInBoundsGEP(f32_, root, addOff(idx, d, b));  // see framePtr
    }
    Value* base = o.kind == g::Operand::Kind::Buffer     ? bufBase(o.index, &b, h)
                  : o.kind == g::Operand::Kind::External ? extBase(o.index, h)
                                                         : basePtr(o, &b);
    return idx ? b.CreateInBoundsGEP(f32_, base, idx) : base;
  }
  // Whether both halves of a pair read the same memory for o (params, constants, global values).
  bool sharedByHalves(const g::Operand& o) const noexcept {
    switch (o.kind) {
      case g::Operand::Kind::Buffer: return !s_.buffers[o.index].perGroup && !local_[o.index];
      case g::Operand::Kind::External: return s_.externals[o.index].poly != g::Poly::Voice;
      default: return true;
    }
  }
  llvm::Align voiceAlign(const g::Operand& o) const {
    if (vw_ == 1 || o.kind == g::Operand::Kind::External) return llvm::Align(4);
    return llvm::Align(32);
  }
  Value* concat(Value* lo, Value* hi) {
    llvm::SmallVector<int, 16> idx;
    for (int k = 0; k < 16; ++k) idx.push_back(k);
    return B_.CreateShuffleVector(lo, hi, idx);
  }
  Value* half(Value* v, unsigned h) {
    llvm::SmallVector<int, 8> idx;
    for (int k = 0; k < 8; ++k) idx.push_back(static_cast<int>(h) * 8 + k);
    return B_.CreateShuffleVector(v, idx);
  }
  Value* voiceLoad(const g::Operand& o, Value* t, llvm::IRBuilderBase& b, llvm::Type* elem = nullptr) {
    if (!elem) elem = f32_;
    if (vw_ == 1) return b.CreateAlignedLoad(elem, voicePtr(o, t, 0, b), llvm::Align(4));
    llvm::Type* v8 = llvm::FixedVectorType::get(elem, 8);
    Value* lo = b.CreateAlignedLoad(v8, voicePtr(o, t, 0, b), voiceAlign(o));
    if (vw_ == 8) return lo;
    Value* hi = sharedByHalves(o) ? lo : b.CreateAlignedLoad(v8, voicePtr(o, t, 1, b), voiceAlign(o));
    llvm::SmallVector<int, 16> idx;
    for (int k = 0; k < 16; ++k) idx.push_back(k);
    return b.CreateShuffleVector(lo, hi, idx);
  }
  void voiceStore(Value* val, const g::Operand& o, Value* t) {
    if (vw_ != 16) {
      B_.CreateAlignedStore(val, voicePtr(o, t, 0, B_), voiceAlign(o));
      return;
    }
    B_.CreateAlignedStore(half(val, 0), voicePtr(o, t, 0, B_), voiceAlign(o));
    B_.CreateAlignedStore(half(val, 1), voicePtr(o, t, 1, B_), voiceAlign(o));
  }
  // Pair functions stage the voice state of the stage's inline stateful ops (and solve guesses): each 32-byte lane
  // array of the two groups is one 16-lane value in a stack slot, filled at entry from both groups' blocks (in) and
  // written back at exit. The slots cannot alias the buffers (the groups' blocks could, for LLVM, not be told apart
  // from each other's halves), so SROA turns them into registers and a loop carries each state value in one
  // register: without staging, LICM kept every state value as two 256-bit halves, joined and split on every frame
  // (on the feedback path), measured 1.2× slower on osc_filter ×64.
  Value* stagedPtr(uint32_t entry, uint32_t off) {
    auto it = stageSlot_.find(static_cast<uint64_t>(entry) << 32 | off);
    if (it != stageSlot_.end()) return it->second;
    llvm::IRBuilder<> eb(entryTerm_);
    llvm::AllocaInst* a = eb.CreateAlloca(llvm::FixedVectorType::get(i32_, 16));
    a->setAlignment(llvm::Align(64));
    stageSlot_.emplace(static_cast<uint64_t>(entry) << 32 | off, a);
    return a;
  }
  void stagePairState(bool in) {
    llvm::Type* i8 = llvm::Type::getInt8Ty(C_);
    llvm::Type* v8 = llvm::FixedVectorType::get(i32_, 8);
    llvm::Type* v16 = llvm::FixedVectorType::get(i32_, 16);
    for (uint32_t e = 0; e < staged_.size(); ++e) {
      if (!staged_[e]) continue;
      const uint32_t size = (s_.state.entries[e].size + 31) / 32 * 32;
      for (uint32_t off = 0; off < size; off += 32) {
        Value* g0 = B_.CreateConstInBoundsGEP1_64(i8, statePtr(e, 0), off);
        Value* g1 = B_.CreateConstInBoundsGEP1_64(i8, statePtr(e, 1), off);
        if (in) {
          Value* lo = B_.CreateAlignedLoad(v8, g0, llvm::Align(32));
          Value* hi = B_.CreateAlignedLoad(v8, g1, llvm::Align(32));
          B_.CreateAlignedStore(concat(lo, hi), stagedPtr(e, off), llvm::Align(64));
        } else {
          Value* x = B_.CreateAlignedLoad(v16, stagedPtr(e, off), llvm::Align(64));
          B_.CreateAlignedStore(half(x, 0), g0, llvm::Align(32));
          B_.CreateAlignedStore(half(x, 1), g1, llvm::Align(32));
        }
      }
    }
  }

  // A state array (8 lanes × 4 bytes at byte offset off of a state entry), as a value of this width: the
  // global arena's (Control regions of global stages: 8 lanes; per-sample loops: 1), or a voice entry's per half
  // (and at the lane, scalar baseline).
  Value* ldState(uint32_t entry, uint32_t off, Vx& v, bool asInt) {
    llvm::Type* i8 = llvm::Type::getInt8Ty(C_);
    llvm::Type* elem = asInt ? i32_ : f32_;
    if (!voice_ || !voiceArena(entry))
      return B_.CreateAlignedLoad(asInt ? v.iT() : v.fT(), B_.CreateConstInBoundsGEP1_64(i8, statePtr(entry), off),
                                  llvm::Align(v.width() == 8 ? 32 : 4));
    if (vw_ == 1) {
      Value* p = B_.CreateConstInBoundsGEP1_64(i8, statePtr(entry), off);
      return B_.CreateAlignedLoad(elem, B_.CreateInBoundsGEP(elem, p, lane64_), llvm::Align(4));
    }
    if (vw_ == 16 && staged_[entry]) return B_.CreateAlignedLoad(asInt ? v.iT() : v.fT(), stagedPtr(entry, off), llvm::Align(64));
    llvm::Type* v8 = llvm::FixedVectorType::get(elem, 8);
    Value* lo = B_.CreateAlignedLoad(v8, B_.CreateConstInBoundsGEP1_64(i8, statePtr(entry, 0), off), llvm::Align(32));
    if (vw_ == 8) return lo;
    Value* hi = B_.CreateAlignedLoad(v8, B_.CreateConstInBoundsGEP1_64(i8, statePtr(entry, 1), off), llvm::Align(32));
    return concat(lo, hi);
  }
  void stState(uint32_t entry, uint32_t off, Value* x, Vx& v) {
    llvm::Type* i8 = llvm::Type::getInt8Ty(C_);
    if (!voice_ || !voiceArena(entry)) {
      B_.CreateAlignedStore(x, B_.CreateConstInBoundsGEP1_64(i8, statePtr(entry), off), llvm::Align(v.width() == 8 ? 32 : 4));
      return;
    }
    if (vw_ == 1) {
      Value* p = B_.CreateConstInBoundsGEP1_64(i8, statePtr(entry), off);
      B_.CreateAlignedStore(x, B_.CreateInBoundsGEP(x->getType(), p, lane64_), llvm::Align(4));
      return;
    }
    if (vw_ == 8) {
      B_.CreateAlignedStore(x, B_.CreateConstInBoundsGEP1_64(i8, statePtr(entry, 0), off), llvm::Align(32));
      return;
    }
    if (staged_[entry]) {
      B_.CreateAlignedStore(x, stagedPtr(entry, off), llvm::Align(64));
      return;
    }
    B_.CreateAlignedStore(half(x, 0), B_.CreateConstInBoundsGEP1_64(i8, statePtr(entry, 0), off), llvm::Align(32));
    B_.CreateAlignedStore(half(x, 1), B_.CreateConstInBoundsGEP1_64(i8, statePtr(entry, 1), off), llvm::Align(32));
  }

  bool isPattern(const g::Operand& o) const noexcept { return isPatternOperand(s_, o); }
  uint32_t lanesOf(const g::Operand& o) const noexcept { return lanesOfOperand(s_, o); }

  // Start of the operand's data: a block buffer's frame 0 or a pattern.
  Value* basePtr(const g::Operand& o, llvm::IRBuilderBase* at = nullptr) {
    llvm::IRBuilderBase& b = at ? *at : B_;
    switch (o.kind) {
      case g::Operand::Kind::Buffer: return bufBase(o.index, at);
      case g::Operand::Kind::Param: {
        const uint64_t abs = L_.paramOff + static_cast<uint64_t>(o.index) * 8;
        if (!rel_) return b.CreateConstInBoundsGEP1_64(f32_, aux_, abs);
        return b.CreateInBoundsGEP(f32_, aux_, dynOff(kDynParam | o.index, abs, b));
      }
      case g::Operand::Kind::Const: return constPtr(o.index, b);
      case g::Operand::Kind::External: return extBase(o.index);
      default: return llvm::ConstantPointerNull::get(llvm::cast<llvm::PointerType>(ptr_));
    }
  }
  // The operand's data at frame t (patterns: the pattern).
  Value* framePtr(const g::Operand& o, Value* t) {
    if (auto* c = llvm::dyn_cast<llvm::ConstantInt>(t); isPattern(o) || (c && c->isZero())) return basePtr(o);
    Value* idx = B_.CreateMul(t, c64(lanesOf(o)), "", true, true);
    // A buffer's frame t as buf + (t·lanes + offset): one loop-variant address, so LICM cannot hoist a base pointer
    // per buffer out of the loop (hundreds of them live across a long fused run spill; codegen.h).
    if (o.kind == g::Operand::Kind::Buffer && !s_.buffers[o.index].perGroup && !aliased(o.index)) {
      const auto [root, d] = bufRoot(o.index, 0, B_);
      return B_.CreateInBoundsGEP(f32_, root, addOff(idx, d, B_));
    }
    return B_.CreateInBoundsGEP(f32_, basePtr(o), idx);
  }
  llvm::Align alignOf(const g::Operand& o, unsigned w) const {
    if (w == 1) return llvm::Align(4);
    if (o.kind == g::Operand::Kind::External) return llvm::Align(4);  // engine buffers: no promise
    if (isPattern(o)) return llvm::Align(32);
    return lanesOf(o) == 8 ? llvm::Align(32) : llvm::Align(4);  // 1-lane: 8 frames from any frame
  }
  llvm::Type* vecTy(unsigned w) const {
    return w == 1 ? f32_ : static_cast<llvm::Type*>(llvm::FixedVectorType::get(f32_, w));
  }

  // ================================================================================================================
  // Operand access.
  // ================================================================================================================
  // TX.smooth (pq/graph/schedule.h "Param ramps"): the ramp of op input operand `o` (a reference into
  // s_.operands), or nullptr.
  uint32_t rampIndexOf(const g::Operand& o) const noexcept {
    if (s_.rampOf.empty() || &o < s_.operands.data() || &o >= s_.operands.data() + s_.operands.size()) return g::kNone;
    return s_.rampOf[static_cast<size_t>(&o - s_.operands.data())];
  }
  // In a ramp-mode copy, the block a ramped input reads instead of its pattern.
  const g::Operand* rampedOperand(const g::Operand& o) const noexcept {
    if (!rampMode_) return nullptr;
    const uint32_t r = rampIndexOf(o);
    return r == g::kNone ? nullptr : &s_.ramps[r].out;
  }
  // i1: ramp r wrote its block this block (ParamRampState::active), for half h.
  Value* rampActive(uint32_t r, unsigned h) {
    Value* q = B_.CreateConstInBoundsGEP1_64(llvm::Type::getInt8Ty(C_), statePtrHere(s_.ops[s_.ramps[r].op].state, h),
                                             offsetof(dsp::ParamRampState, active));
    return B_.CreateICmpNE(B_.CreateAlignedLoad(i32_, q, llvm::Align(4)), c32(0));
  }
  // dsp::rampsApart for the function a call of op uses (its kernel, or its pair's prepare / step: callWhich_).
  bool rampsApart(const g::Op& op, uint32_t ramped) const {
    if (!dsp::rampsApart(op.kernel, op.lanes, op.splMask, ramped)) return false;
    if (callWhich_ == 0) return true;
    for (uint32_t blocks = ramped; blocks != 0; blocks = (blocks - 1) & ramped)
      if (pairFn(op, op.splMask & ~blocks) != pairFn(op, op.splMask)) return false;
    return true;
  }
  // Unless ramp r moved this block (half h): fill its block with its value (dsp::paramRampHold).
  void emitRampHold(uint32_t r, unsigned h) {
    const g::Ramp& rp = s_.ramps[r];
    const g::Buffer& buf = s_.buffers[rp.out.index];
    llvm::BasicBlock* hold = llvm::BasicBlock::Create(C_, "ramp_hold", F_);
    llvm::BasicBlock* next = llvm::BasicBlock::Create(C_, "ramp_held", F_);
    B_.CreateCondBr(rampActive(r, h), next, hold);
    B_.SetInsertPoint(hold);
    Value* n = B_.CreateTrunc(B_.CreateMul(frames64_, c64(buf.factor), "", true, true), i32_);
    Value* out = voice_ ? voicePtr(rp.out, c64(0), h, B_) : framePtr(rp.out, c64(0));
    llvm::FunctionType* holdTy = llvm::FunctionType::get(void_, {ptr_, ptr_, i32_, i32_}, false);
    callPtr(holdTy, tabLoad(reinterpret_cast<const void*>(&dsp::paramRampHold)),
            {statePtrHere(s_.ops[rp.op].state, h), out, n, c32(buf.lanes)});
    B_.CreateBr(next);
    B_.SetInsertPoint(next);
  }
  // The ramps that inline code or calls in loops of regions r0..r1 read (block-wise calls choose for themselves,
  // emitCallHalf).
  std::vector<uint32_t> unitRamps(uint32_t r0, uint32_t r1) const {
    std::vector<uint32_t> out;
    if (s_.rampOf.empty()) return out;
    for (uint32_t r = r0; r <= r1; ++r)
      for (uint32_t i = s_.regions[r].firstOp; i < s_.regions[r].firstOp + s_.regions[r].numOps; ++i) {
        // Inline code reads ramps in place; calls in a loop run per frame or sub-block, so their holds go to the unit.
        if (!inline_[i] && s_.regions[r].kind != g::RegionKind::Loop) continue;
        const g::Op& op = s_.ops[i];
        for (uint32_t j = 0; j < op.numIn; ++j) {
          const uint32_t k = s_.rampOf[op.firstOperand + j];
          if (k != g::kNone && std::find(out.begin(), out.end(), k) == out.end()) out.push_back(k);
        }
      }
    return out;
  }
  // i1: some ramp of `ramps` (either half of a pair) is not at rest (each check clears the `active` of one that is).
  Value* emitRampsMoving(const std::vector<uint32_t>& ramps) {
    const unsigned halves = voice_ && vw_ == 16 ? 2u : 1u;
    Value* any = nullptr;
    for (const uint32_t r : ramps)
      for (unsigned h = 0; h < halves; ++h) {
        Value* a = B_.CreateNot(rampAtRest(r, h));
        any = any ? B_.CreateOr(any, a) : a;
      }
    return any ? any : static_cast<Value*>(llvm::ConstantInt::getFalse(C_));
  }
  // A pair function's ramp check (pairCanBail): a checked ramp of either group not at rest → the bail word
  // (jit_image.h, HostLayout::memoOff + 1) set and return; the host runs the two groups one by one.
  void emitRampBail(const std::vector<uint32_t>& ramps) {
    Value* any = emitRampsMoving(ramps);
    llvm::BasicBlock* moving = llvm::BasicBlock::Create(C_, "ramps_bail", F_);
    llvm::BasicBlock* steady = llvm::BasicBlock::Create(C_, "ramps_steady", F_);
    llvm::MDBuilder md(C_);
    B_.CreateCondBr(any, moving, steady, md.createBranchWeights(1, 63));
    B_.SetInsertPoint(moving);
    B_.CreateAlignedStore(c32(1), relPtr(buf_, kRelMemo, L_.memoOff + 1, B_), llvm::Align(4));
    B_.CreateRetVoid();
    B_.SetInsertPoint(steady);
  }
  Value* loadPattern(const g::Operand& o, unsigned w, bool hoist) {
    const auto key = std::make_tuple(static_cast<int>(o.kind), o.index, w);
    if (hoist && hoistIP_) {
      auto it = inv_.find(key);
      if (it != inv_.end()) return it->second;
      llvm::IRBuilder<> hb(hoistIP_);
      Value* v = slice_ != 0 ? slicePattern(o, hb) : voice_ ? voiceLoad(o, c64(0), hb) : hb.CreateAlignedLoad(vecTy(w), basePtr(o, &hb), alignOf(o, w));
      inv_.emplace(key, v);
      return v;
    }
    if (slice_ != 0) return slicePattern(o, B_);
    if (voice_) return voiceLoad(o, c64(0), B_);
    return B_.CreateAlignedLoad(vecTy(w), basePtr(o), alignOf(o, w));
  }

  // JF.2: ramp r moved this block (its `active`, i1), loaded once at the entry of a ramp-mode function (the prologue's
  // param_ramp ops have run by then).
  Value* rampActiveHere(uint32_t r) {
    if (auto it = rampAct_.find(r); it != rampAct_.end()) return it->second;
    const llvm::IRBuilderBase::InsertPoint ip = B_.saveIP();
    B_.SetInsertPoint(entryTerm_);
    Value* a = rampActive(r, 0);
    B_.restoreIP(ip);
    rampAct_.emplace(r, a);
    return a;
  }
  Value* read(const g::Operand& o, const Frame& fr) {
    if (const g::Operand* ro = rampedOperand(o)) {  // TX.smooth: the ramp's block
      // JF.2: inline code reads a ramp that nobody held as its block while it moves and as its pattern while it
      // rests (no hold: a held block only repeated the pattern). One select per read, `active` invariant over the
      // function; a pair's (two halves) and a held ramp's reads stay the block.
      const uint32_t r = rampIndexOf(o);
      if (vw_ == 16 || unitHeld_[r]) return read(*ro, fr);
      Value* moving = read(*ro, fr);
      Value* rest = readPlain(o, fr);
      return B_.CreateSelect(rampActiveHere(r), moving, rest);
    }
    return readPlain(o, fr);
  }
  Value* readPlain(const g::Operand& o, const Frame& fr) {
    Vx v(B_, fr.w);
    switch (o.kind) {
      case g::Operand::Kind::Const: return v.cbits(std::bit_cast<uint32_t>(s_.constants[o.index].value));
      case g::Operand::Kind::Buffer: {
        if (fr.map) {
          auto it = fr.map->find(o.index);
          if (it != fr.map->end()) return it->second;
        }
        if (isPattern(o)) return loadPattern(o, fr.w, fr.hoist);
        Value* x = loadBlk(o, fr);
        // Loaded once per evaluation: every write to a buffer in this evaluation goes through write() (which
        // updates the map) or a call / solve (which erase what they write).
        if (fr.map) (*fr.map)[o.index] = x;
        return x;
      }
      case g::Operand::Kind::Param: return loadPattern(o, fr.w, fr.hoist);
      case g::Operand::Kind::External: {
        if (isPattern(o)) return loadPattern(o, fr.w, fr.hoist);
        // OP.5: an engine block (voice.gate, a track input) is loaded once per evaluation too: nothing generated
        // writes one, and a fused loop that reads the gate in every envelope op is throughput-bound.
        if (!fr.map) return loadBlk(o, fr);
        const uint32_t key = kExternalKey | o.index;
        if (auto it = fr.map->find(key); it != fr.map->end()) return it->second;
        Value* x = loadBlk(o, fr);
        (*fr.map)[key] = x;
        return x;
      }
      default: return v.zero();
    }
  }

  // A block operand's frames (masked: frames past the slice are neither read nor written; their lanes compute
  // harmless garbage that is never stored).
  Value* loadBlk(const g::Operand& o, const Frame& fr) {
    if (slice_ != 0) return sliceLoad(o, fr.t);
    if (voice_) return voiceLoad(o, fr.t, B_);
    if (fr.mask)
      return B_.CreateMaskedLoad(vecTy(fr.w), framePtr(o, fr.t), alignOf(o, fr.w), fr.mask, Vx(B_, fr.w).zero());
    return B_.CreateAlignedLoad(vecTy(fr.w), framePtr(o, fr.t), alignOf(o, fr.w));
  }

  void write(uint32_t opIndex, uint32_t k, Value* val, const Frame& fr) {
    const g::Op& op = s_.ops[opIndex];
    const uint32_t operand = op.firstOperand + op.numIn + k;
    const g::Operand& o = s_.operands[operand];
    if (fr.map) (*fr.map)[o.index] = val;
    if (slice_ != 0) {  // (a slice stores nothing before it is known to stand: emitLoopSlice)
      sliceVal_[operand] = val;
      return;
    }
    if (!store_[operand]) return;
    if (voice_) {
      voiceStore(val, o, fr.t);
      return;
    }
    if (fr.mask && !isPattern(o)) B_.CreateMaskedStore(val, framePtr(o, fr.t), alignOf(o, fr.w), fr.mask);
    else B_.CreateAlignedStore(val, framePtr(o, fr.t), alignOf(o, fr.w));
  }

  // ================================================================================================================
  // Calls: dsp kernels and runtime helpers, through the pointer table.
  // ================================================================================================================
  llvm::CallInst* callPtr(llvm::FunctionType* ty, Value* fn, llvm::ArrayRef<Value*> args) {
    llvm::CallInst* c = B_.CreateCall(ty, fn, args);
    c->setDoesNotThrow();
    return c;
  }

  // Op i as a kernel/helper call on frames [t0, t0 + n): once, or in a pair function once per half (each group
  // with its own buffers, state and reducer record).
  // JF.1 (graph/schedule.h "Watched taps"): a call of a watched op runs only while its Schedule::watchOf mask shares a
  // bit with the block's watch mask (HostLayout::memoOff + 4, a u64: JitImage::process from ImageHost::watchMask).
  void emitCall(uint32_t i, Value* t0, Value* n32) {
    const uint64_t w = s_.watchOf.empty() ? 0 : s_.watchOf[i];
    llvm::BasicBlock* after = nullptr;
    if (w != 0) {
      llvm::Type* i64 = llvm::Type::getInt64Ty(C_);
      Value* mask = B_.CreateAlignedLoad(i64, relPtr(buf_, kRelMemo, L_.memoOff + 4, B_), llvm::Align(8));
      Value* on = B_.CreateICmpNE(B_.CreateAnd(mask, llvm::ConstantInt::get(i64, w)), llvm::ConstantInt::get(i64, 0));
      llvm::BasicBlock* body = llvm::BasicBlock::Create(C_, "watched_call", F_);
      after = llvm::BasicBlock::Create(C_, "watched_after", F_);
      llvm::MDBuilder md(C_);
      B_.CreateCondBr(on, body, after, md.createBranchWeights(1, 63));
      B_.SetInsertPoint(body);
    }
    for (unsigned h = 0; h < (vw_ == 16 ? 2u : 1u); ++h) emitCallHalf(i, t0, n32, h);
    if (after != nullptr) {
      B_.CreateBr(after);
      B_.SetInsertPoint(after);
    }
  }
  void emitCallHalf(uint32_t i, Value* t0, Value* n32, unsigned h) {
    const g::Op& op = s_.ops[i];
    if (op.kind == g::OpKind::Kernel && op.kernel == Atom::ParamRamp && op.state != g::kNone) {
      emitRampOp(i, t0, n32, h);
      return;
    }
    emitCallHalfBody(i, t0, n32, h);
  }
  // TX.smooth: a param_ramp at rest (every lane started, its input bitwise its target, no frames left) only clears its
  // `active` word; checked inline, so a block in which nothing moves costs no call (kernels_ramp.cpp: the call would
  // do exactly that).
  // i1: ramp r (half h) at rest: its `active` word is cleared then. (One that is not gets its kernel, which reads there whether it
  // ramped in the call before: VS.47, kernels_ramp.cpp.)
  Value* rampAtRest(uint32_t r, unsigned h) {
    const g::Op& op = s_.ops[s_.ramps[r].op];
    const unsigned L = op.lanes == 8 ? 8u : 1u;
    llvm::Type* i8 = llvm::Type::getInt8Ty(C_);
    Value* st = statePtrHere(op.state, h);
    llvm::Type* fv = L == 1 ? static_cast<llvm::Type*>(f32_) : llvm::FixedVectorType::get(f32_, L);
    llvm::Type* iv = L == 1 ? static_cast<llvm::Type*>(i32_) : llvm::FixedVectorType::get(i32_, L);
    const g::Operand& src = s_.inputs(op)[0];
    Value* xp = voice_ ? voicePtr(src, c64(0), h, B_) : basePtr(src);
    Value* x = B_.CreateAlignedLoad(iv, xp, llvm::Align(4));
    auto field = [&](size_t off, llvm::Type* t) {
      return B_.CreateAlignedLoad(t, B_.CreateConstInBoundsGEP1_64(i8, st, off), llvm::Align(4));
    };
    Value* same = B_.CreateICmpEQ(x, field(offsetof(dsp::ParamRampState, target), iv));
    Value* rest = B_.CreateFCmpOEQ(field(offsetof(dsp::ParamRampState, rem), fv), llvm::Constant::getNullValue(fv));
    Value* started = B_.CreateFCmpUNE(field(offsetof(dsp::ParamRampState, started), fv), llvm::Constant::getNullValue(fv));
    Value* ok = B_.CreateAnd(B_.CreateAnd(same, rest), started);
    if (L > 1) ok = B_.CreateAndReduce(ok);
    Value* active = B_.CreateConstInBoundsGEP1_64(i8, st, offsetof(dsp::ParamRampState, active));
    B_.CreateAlignedStore(B_.CreateSelect(ok, c32(0), B_.CreateAlignedLoad(i32_, active, llvm::Align(4))), active, llvm::Align(4));
    return ok;
  }
  void emitRampOp(uint32_t i, Value* t0, Value* n32, unsigned h) {
    const g::Op& op = s_.ops[i];
    const unsigned L = op.lanes == 8 ? 8u : 1u;
    llvm::Type* i8 = llvm::Type::getInt8Ty(C_);
    Value* st = statePtrHere(op.state, h);
    llvm::Type* fv = L == 1 ? static_cast<llvm::Type*>(f32_) : llvm::FixedVectorType::get(f32_, L);
    llvm::Type* iv = L == 1 ? static_cast<llvm::Type*>(i32_) : llvm::FixedVectorType::get(i32_, L);
    const g::Operand& src = s_.inputs(op)[0];
    Value* xp = voice_ ? voicePtr(src, c64(0), h, B_) : basePtr(src);
    Value* x = B_.CreateAlignedLoad(iv, xp, llvm::Align(4));
    auto field = [&](size_t off, llvm::Type* t) {
      return B_.CreateAlignedLoad(t, B_.CreateConstInBoundsGEP1_64(i8, st, off), llvm::Align(4));
    };
    Value* same = B_.CreateICmpEQ(x, field(offsetof(dsp::ParamRampState, target), iv));
    Value* rest = B_.CreateFCmpOEQ(field(offsetof(dsp::ParamRampState, rem), fv), llvm::Constant::getNullValue(fv));
    Value* started = B_.CreateFCmpUNE(field(offsetof(dsp::ParamRampState, started), fv), llvm::Constant::getNullValue(fv));
    Value* ok = B_.CreateAnd(B_.CreateAnd(same, rest), started);
    if (L > 1) ok = B_.CreateAndReduce(ok);
    llvm::BasicBlock* call = llvm::BasicBlock::Create(C_, "ramp_call", F_);
    llvm::BasicBlock* idle = llvm::BasicBlock::Create(C_, "ramp_rest", F_);
    llvm::BasicBlock* after = llvm::BasicBlock::Create(C_, "ramp_after", F_);
    llvm::MDBuilder md(C_);
    B_.CreateCondBr(ok, idle, call, md.createBranchWeights(63, 1));
    B_.SetInsertPoint(idle);
    B_.CreateAlignedStore(c32(0), B_.CreateConstInBoundsGEP1_64(i8, st, offsetof(dsp::ParamRampState, active)), llvm::Align(4));
    B_.CreateBr(after);
    B_.SetInsertPoint(call);
    emitCallHalfBody(i, t0, n32, h);
    B_.CreateBr(after);
    B_.SetInsertPoint(after);
  }
  // `age` (FD.1b): instead of the kernel, its tap-age query (dsp::findDelayAge) with the very arguments the kernel
  // would get (the same operands, ramps and Spl mask); *age is its i32 result.
  // `at` (SW.2, emitSvfChain): only the KernelArgs, written there (its own pointer arrays), no call.
  struct ArgsAt {
    Value* kargs;
    Value* in;
    Value* out;
  };
  void emitCallHalfBody(uint32_t i, Value* t0, Value* n32, unsigned h, Value** age = nullptr, const ArgsAt* at = nullptr) {
    const g::Op& op = s_.ops[i];
    const auto ins = s_.inputs(op);
    const auto outs = s_.outputsOf(op);
    const void* fn = nullptr;
    Value* state = llvm::ConstantPointerNull::get(llvm::cast<llvm::PointerType>(ptr_));
    Value* resource = state;
    uint32_t spl = op.splMask;
    switch (op.kind) {
      case g::OpKind::Kernel: {
        const bool control = s_.regions[regionOf(i)].kind == g::RegionKind::Control;
        fn = callWhich_ != 0 ? pairFn(op, op.splMask)
                             : reinterpret_cast<const void*>(dsp::findKernel(op.kernel, control ? 8u : op.lanes, op.splMask));
        if (op.state != g::kNone) state = op.kernel == Atom::ParamRamp ? statePtrHere(op.state, h) : statePtr(op.state, h);
        if (L_.opInfo[i] != g::kNone) resource = tabSlot(L_.opInfo[i]);
        break;
      }
      case g::OpKind::Broadcast:
        fn = reinterpret_cast<const void*>(&engine::host::broadcastKernel);
        spl = isPattern(ins[0]) ? 1u : 0u;
        break;
      case g::OpKind::Reduce:
        fn = reinterpret_cast<const void*>(&engine::host::reduceKernel);
        state = tabSlot(h ? L_.opInfoB[i] : L_.opInfo[i]);
        break;
      case g::OpKind::Send:
        fn = reinterpret_cast<const void*>(&engine::host::sendKernel);
        state = tabSlot(L_.opInfo[i]);
        break;
      case g::OpKind::Plugin:  // VP.4: the record (its slot, ids, last values) through the pointer table
        fn = reinterpret_cast<const void*>(&engine::host::pluginKernel);
        state = tabSlot(L_.opInfo[i]);
        break;
    }
    auto ptrOf = [&](const g::Operand& o) { return voice_ ? voicePtr(o, t0, h, B_) : framePtr(o, t0); };
    // TX.smooth: a call whose own ramps move reads every one of them as a block (a resting one's block filled with its
    // value first; in a unit's ramp-mode copy that was done for the unit), else its patterns: chosen per call, as the
    // interpreter chooses per record, so a unit whose ramps only calls read needs no ramp-mode copy. A kernel that takes
    // any mix (dsp::rampsApart) reads as blocks only the ramps that move: no holds, no per-sample work for the others.
    Value* opActive = nullptr;
    Value* active[32] = {};
    uint32_t ramped = 0;
    if (op.kind == g::OpKind::Kernel && !steady_)
      for (uint32_t j = 0; j < ins.size() && j < 32; ++j) {
        const uint32_t r = rampIndexOf(ins[j]);
        if (r == g::kNone) continue;
        ramped |= 1u << j;
        Value* a = active[j] = rampActive(r, h);
        opActive = opActive ? B_.CreateOr(opActive, a) : a;
      }
    const bool apart = ramped != 0 && rampsApart(op, ramped);
    uint32_t toHold = 0;  // ramps of this call the unit has not filled
    for (uint32_t j = 0; j < ins.size() && j < 32; ++j)
      if (((ramped >> j) & 1u) != 0 && !apart && !(rampMode_ && unitHeld_[rampIndexOf(ins[j])])) toHold |= 1u << j;
    if (toHold != 0) {
      llvm::BasicBlock* holds = llvm::BasicBlock::Create(C_, "call_ramp_holds", F_);
      llvm::BasicBlock* after = llvm::BasicBlock::Create(C_, "call_ramp_ready", F_);
      llvm::MDBuilder md(C_);
      B_.CreateCondBr(opActive, holds, after, md.createBranchWeights(1, 63));
      B_.SetInsertPoint(holds);
      for (uint32_t j = 0; j < ins.size() && j < 32; ++j)
        if (((toHold >> j) & 1u) != 0) emitRampHold(rampIndexOf(ins[j]), h);
      B_.CreateBr(after);
      B_.SetInsertPoint(after);
    }
    // Pointer arrays: on the stack, or for a wide call in buf (jit_image.h kStackCallOperands).
    Value* inArr = inArr_;
    Value* outArr = outArr_;
    if (wideCall(op)) {
      inArr = relPtr(buf_, kRelCall, L_.callOff, B_);
      outArr = B_.CreateConstInBoundsGEP1_64(ptr_, inArr, ins.size());
    }
    if (at) inArr = at->in, outArr = at->out;
    Value* ka = at ? at->kargs : kargs_;
    for (uint32_t j = 0; j < ins.size(); ++j) {
      Value* p = ptrOf(ins[j]);
      if (j < 32 && ((ramped >> j) & 1u) != 0) p = B_.CreateSelect(apart ? active[j] : opActive, ptrOf(s_.ramps[rampIndexOf(ins[j])].out), p);
      B_.CreateStore(p, B_.CreateConstInBoundsGEP1_64(ptr_, inArr, j));
    }
    for (uint32_t k = 0; k < outs.size(); ++k) B_.CreateStore(ptrOf(outs[k]), B_.CreateConstInBoundsGEP1_64(ptr_, outArr, k));
    B_.CreateStore(inArr, B_.CreateStructGEP(kargsTy_, ka, 0));
    B_.CreateStore(outArr, B_.CreateStructGEP(kargsTy_, ka, 1));
    B_.CreateStore(state, B_.CreateStructGEP(kargsTy_, ka, 2));
    B_.CreateStore(resource, B_.CreateStructGEP(kargsTy_, ka, 3));
    B_.CreateStore(n32, B_.CreateStructGEP(kargsTy_, ka, 4));
    B_.CreateStore(llvm::ConstantInt::get(i16_, op.numIn), B_.CreateStructGEP(kargsTy_, ka, 5));
    B_.CreateStore(llvm::ConstantInt::get(i16_, op.numOut), B_.CreateStructGEP(kargsTy_, ka, 6));
    Value* splV = c32(spl);
    if (apart) {
      for (uint32_t j = 0; j < 32; ++j)
        if (active[j] != nullptr) splV = B_.CreateAnd(splV, B_.CreateSelect(active[j], c32(~(1u << j)), c32(~0u)));
    } else if (ramped != 0) {
      splV = B_.CreateSelect(opActive, c32(op.splMask & ~ramped), splV);
    }
    B_.CreateStore(splV, B_.CreateStructGEP(kargsTy_, ka, 7));
    if (op.kind == g::OpKind::Kernel && dsp::kernelInfo(op.kernel).readsLanes) {
      // SM.14: the group's occupied lanes, from the host's run record (ImageHost::runCtx; 0xFF outside a voice).
      Value* lanes = c32(0xFFu);
      if (voice_ && op.lanes == 8)
        lanes = B_.CreateAlignedLoad(i32_, tabSlot(h ? L_.runSlotB : L_.runSlot), llvm::Align(4));
      B_.CreateStore(lanes, B_.CreateStructGEP(kargsTy_, ka, 8));
    }
    if (at) return;
    if (age) {
      llvm::FunctionType* ty = llvm::FunctionType::get(i32_, {ptr_}, false);
      *age = callPtr(ty, tabLoad(reinterpret_cast<const void*>(dsp::findDelayAge(op.kernel))), {kargs_});
      return;
    }
    Value* fnV = tabLoad(fn);
    if (ramped != 0 && !apart) {
      const void* fnRamp = callWhich_ != 0 ? pairFn(op, op.splMask & ~ramped)
                                           : reinterpret_cast<const void*>(dsp::findKernel(op.kernel, op.lanes, op.splMask & ~ramped));
      fnV = B_.CreateSelect(opActive, tabLoad(fnRamp), fnV);
    }
    llvm::FunctionType* ty = llvm::FunctionType::get(void_, {ptr_}, false);
    // CX.3: a pass op asks its predicate first; when the call would only copy, its outputs' slots take the inputs'
    // blocks and the kernel is skipped (a whole-block call only: t0 = 0).
    auto* t0c = llvm::dyn_cast<llvm::ConstantInt>(t0);
    if (op.kind == g::OpKind::Kernel && ramped == 0 && t0c != nullptr && t0c->isZero() && isPassOp(i)) {
      const void* pred = reinterpret_cast<const void*>(dsp::findPassThrough(op.kernel, 8));
      llvm::FunctionType* pty = llvm::FunctionType::get(llvm::Type::getInt8Ty(C_), {ptr_}, false);
      Value* pass = B_.CreateICmpNE(callPtr(pty, tabLoad(pred), {kargs_}), llvm::ConstantInt::get(llvm::Type::getInt8Ty(C_), 0));
      llvm::BasicBlock* copyBB = llvm::BasicBlock::Create(C_, "pass_through", F_);
      llvm::BasicBlock* callBB = llvm::BasicBlock::Create(C_, "pass_call", F_);
      llvm::BasicBlock* after = llvm::BasicBlock::Create(C_, "pass_after", F_);
      B_.CreateCondBr(pass, copyBB, callBB);
      B_.SetInsertPoint(copyBB);
      for (uint32_t k = 0; k < outs.size(); ++k) {
        const int32_t j = dsp::passThroughInput(op.kernel, k);
        B_.CreateAlignedStore(ptrOf(ins[static_cast<uint32_t>(j)]), aliasSlotPtr(outs[k].index, h), llvm::Align(8));
      }
      B_.CreateBr(after);
      B_.SetInsertPoint(callBB);
      callPtr(ty, fnV, {kargs_});
      B_.CreateBr(after);
      B_.SetInsertPoint(after);
      return;
    }
    callPtr(ty, fnV, {kargs_});
  }
  bool isPassOp(uint32_t i) const noexcept {
    if (!voice_ || std::find(s_.passOps.begin(), s_.passOps.end(), i) == s_.passOps.end()) return false;
    for (const g::Operand& o : s_.outputsOf(s_.ops[i]))
      if (o.kind != g::Operand::Kind::Buffer || !aliased(o.index)) return false;
    return true;
  }

  uint32_t regionOf(uint32_t op) const { return opRegion_[op]; }
  static bool wideCall(const g::Op& op) noexcept { return op.numIn > kStackCallOperands || op.numOut > kStackCallOperands; }

  // Exact transcendental through the CRT (scalar) or SVML (8-wide) wrapper.
  Value* exact(rt::Exact e, Value* a, Value* b, unsigned w) {
    const bool binary = rt::exactIsBinary(e);
    if (w == 16) {  // a pair: the 8-wide call per half (SVML's 512-bit functions need not round like the 256-bit ones)
      Value* lo = exact(e, half(a, 0), binary ? half(b, 0) : nullptr, 8);
      Value* hi = exact(e, half(a, 1), binary ? half(b, 1) : nullptr, 8);
      return concat(lo, hi);
    }
    if (w == 32) {  // a loop slice: per frame
      Vx v(B_, w);
      Value* q[4];
      for (unsigned k = 0; k < 4; ++k) q[k] = exact(e, v.part(a, 8 * k, 8), binary ? v.part(b, 8 * k, 8) : nullptr, 8);
      return v.join(q, 4);
    }
    if (w == 4) {  // ... of one lane: the 8-wide call with its upper half 1 (in every function's domain)
      Vx v(B_, w);
      auto wide = [&](Value* x) {
        Value* q[2] = {x, v.cf(1.0f)};
        return v.join(q, 2);
      };
      return v.part(exact(e, wide(a), binary ? wide(b) : nullptr, 8), 0, 4);
    }
    if (w == 1) {
      llvm::FunctionType* ty =
          binary ? llvm::FunctionType::get(f32_, {f32_, f32_}, false) : llvm::FunctionType::get(f32_, {f32_}, false);
      llvm::CallInst* c = binary ? callPtr(ty, tabLoad(rt::exactScalar(e)), {a, b}) : callPtr(ty, tabLoad(rt::exactScalar(e)), {a});
      c->setMemoryEffects(llvm::MemoryEffects::inaccessibleMemOnly());  // errno at most
      c->addFnAttr(llvm::Attribute::WillReturn);
      return c;
    }
    B_.CreateAlignedStore(a, slot_, llvm::Align(32));
    if (binary) B_.CreateAlignedStore(b, B_.CreateConstInBoundsGEP2_64(slot_->getAllocatedType(), slot_, 0, 8), llvm::Align(32));
    llvm::FunctionType* ty = llvm::FunctionType::get(void_, {ptr_}, false);
    llvm::CallInst* c = callPtr(ty, tabLoad(rt::exactVector(e)), {slot_});
    c->setMemoryEffects(llvm::MemoryEffects::argMemOnly());
    c->addFnAttr(llvm::Attribute::WillReturn);
    return B_.CreateAlignedLoad(vecTy(w), slot_, llvm::Align(32));
  }

  // ================================================================================================================
  // Inline ops.
  // ================================================================================================================
  // A state entry's lane array at byte offset `off` (ldState / stState).
  Value* ldF(uint32_t entry, uint32_t off, Vx& v) { return ldState(entry, off, v, false); }
  Value* ldI(uint32_t entry, uint32_t off, Vx& v) { return ldState(entry, off, v, true); }
  void st(uint32_t entry, uint32_t off, Value* x, Vx& v) { stState(entry, off, x, v); }
  Value* splatScalar(Value* x, unsigned w) { return w == 1 ? x : B_.CreateVectorSplat(w, x); }

  // round(x) when 1 ≤ x < 2^31, else `fallback` (kernels_logic.cpp countFrom).
  Value* countFrom(Vx& v, Value* x, int32_t fallback) {
    Value* valid = v.band(v.ge(x, v.cf(1.0f)), v.lt(x, v.cf(2147483648.0f)));
    return v.selecti(v.asI(valid), v.roundToInt(x), v.ci(fallback));
  }

  // `argsOut`: the input values (Newton's tangent rules read them).
  // MO.2c: a global delay line's ring ops inline in fused runs (codegen.h): the split write (any interpolation: a store),
  // and the whole-sample reads with a block-constant time (delay_whole, its split read). Exactly the kernel's arithmetic
  // (kernels_memory.cpp Delay<Whole>: the time clamped to [1, maxDelay], the tap floor(d + 1/2) back), so the same bits.
  bool ringKernel(Atom k) const noexcept { return k == Atom::DelayWrite || k == Atom::DelayWhole || k == Atom::DelayReadWhole; }
  bool ringInline(uint32_t i) const noexcept {
    const g::Op& op = s_.ops[i];
    if (op.kind != g::OpKind::Kernel || op.lanes != 1 || !ringKernel(op.kernel) || op.state == g::kNone) return false;
    if (op.kernel == Atom::DelayWrite) return true;
    const uint32_t k = op.kernel == Atom::DelayWhole ? 1 : 0;  // the time
    if (op.numIn <= k || ((op.splMask >> k) & 1u) == 0) return false;
    return s_.rampOf.empty() || s_.rampOf[op.firstOperand + k] == g::kNone;  // (a ramped time moves within the block)
  }
  void emitRing(uint32_t i, const std::vector<Value*>& a, const Frame& fr) {
    const g::Op& op = s_.ops[i];
    llvm::Type* i8 = llvm::Type::getInt8Ty(C_);
    Value* st = statePtr(op.state);
    auto fieldI = [&](uint64_t off) {
      return B_.CreateAlignedLoad(i32_, B_.CreateConstInBoundsGEP1_64(i8, st, off), llvm::Align(4));
    };
    Value* cap = fieldI(offsetof(dsp::DelayState, capacity));
    Value* mask = fieldI(offsetof(dsp::DelayState, mask));
    Value* wp = fieldI(offsetof(dsp::DelayState, writePos));
    Value* ring = B_.CreateConstInBoundsGEP1_64(i8, st, sizeof(dsp::DelayState));
    Value* base = B_.CreateAdd(wp, B_.CreateTrunc(B_.CreateSub(fr.t, runT0_), i32_));
    const unsigned w = fr.w;
    llvm::Type* vt = vecTy(w);
    auto ptrsFrom = [&](Value* start) {  // the ring frames (start + k) & mask, k < w
      llvm::SmallVector<llvm::Constant*, 16> ks;
      for (unsigned k = 0; k < w; ++k) ks.push_back(llvm::ConstantInt::get(i32_, k));
      Value* idx = B_.CreateAnd(B_.CreateAdd(B_.CreateVectorSplat(w, start), llvm::ConstantVector::get(ks)), B_.CreateVectorSplat(w, mask));
      return B_.CreateInBoundsGEP(f32_, ring, B_.CreateZExt(idx, llvm::FixedVectorType::get(i64_, w)));
    };
    Value* all = w == 1 ? nullptr : llvm::ConstantVector::getSplat(llvm::ElementCount::getFixed(w), B_.getTrue());
    Value* lanesOn = fr.mask ? fr.mask : all;
    // Contiguous (no wrap within the chunk): one vector access; else lane by lane (scatter / gather).
    auto access = [&](Value* start, auto&& contiguous, auto&& scattered) -> Value* {
      Value* s0 = B_.CreateAnd(start, mask);
      Value* p0 = B_.CreateInBoundsGEP(f32_, ring, B_.CreateZExt(s0, i64_));
      if (w == 1) return contiguous(p0);
      llvm::BasicBlock* one = llvm::BasicBlock::Create(C_, "ring_contig", F_);
      llvm::BasicBlock* wrap = llvm::BasicBlock::Create(C_, "ring_wrap", F_);
      llvm::BasicBlock* done = llvm::BasicBlock::Create(C_, "ring_done", F_);
      llvm::MDBuilder md(C_);
      B_.CreateCondBr(B_.CreateICmpULE(B_.CreateAdd(s0, c32(w)), cap), one, wrap, md.createBranchWeights(63, 1));
      B_.SetInsertPoint(one);
      Value* r1 = contiguous(p0);
      llvm::BasicBlock* oneEnd = B_.GetInsertBlock();
      B_.CreateBr(done);
      B_.SetInsertPoint(wrap);
      Value* r2 = scattered(ptrsFrom(start));
      llvm::BasicBlock* wrapEnd = B_.GetInsertBlock();
      B_.CreateBr(done);
      B_.SetInsertPoint(done);
      if (r1 == nullptr) return nullptr;
      llvm::PHINode* phi = B_.CreatePHI(vt, 2);
      phi->addIncoming(r1, oneEnd);
      phi->addIncoming(r2, wrapEnd);
      return phi;
    };
    if (op.kernel != Atom::DelayReadWhole) {  // the write (delay_whole writes its frames first, then reads)
      Value* x = a[0];
      access(
          base,
          [&](Value* p) -> Value* {
            if (fr.mask) B_.CreateMaskedStore(x, p, llvm::Align(4), fr.mask);
            else B_.CreateAlignedStore(x, p, llvm::Align(4));
            return nullptr;
          },
          [&](Value* ps) -> Value* {
            B_.CreateMaskedScatter(x, ps, llvm::Align(4), lanesOn);
            return nullptr;
          });
    }
    if (op.kernel == Atom::DelayWrite) return;
    Value* t = a[op.kernel == Atom::DelayWhole ? 1 : 0];
    if (w > 1) t = B_.CreateExtractElement(t, uint64_t{0});
    Value* maxD = B_.CreateAlignedLoad(f32_, B_.CreateConstInBoundsGEP1_64(i8, st, offsetof(dsp::DelayState, maxDelay)), llvm::Align(4));
    Value* one = llvm::ConstantFP::get(f32_, 1.0);
    Value* d = B_.CreateSelect(B_.CreateFCmpOGT(t, one), t, one);
    d = B_.CreateSelect(B_.CreateFCmpOLT(d, maxD), d, maxD);
    Value* n = B_.CreateFPToSI(B_.CreateUnaryIntrinsic(llvm::Intrinsic::floor, B_.CreateFAdd(d, llvm::ConstantFP::get(f32_, 0.5))), i32_);
    Value* y = access(
        B_.CreateSub(base, n),
        [&](Value* p) -> Value* { return B_.CreateAlignedLoad(vt, p, llvm::Align(4)); },
        [&](Value* ps) -> Value* { return B_.CreateMaskedGather(vt, ps, llvm::Align(4), all, llvm::PoisonValue::get(vt)); });
    write(i, 0, y, fr);
  }
  // After a fused run over n frames: each inline ring write moves its line's write position on by n.
  void advanceRings(uint32_t a, uint32_t b, Value* n) {
    llvm::Type* i8 = llvm::Type::getInt8Ty(C_);
    for (uint32_t i = a; i < b; ++i) {
      if (!ringInline(i) || s_.ops[i].kernel == Atom::DelayReadWhole) continue;
      Value* p = B_.CreateConstInBoundsGEP1_64(i8, statePtr(s_.ops[i].state), offsetof(dsp::DelayState, writePos));
      B_.CreateAlignedStore(B_.CreateAdd(B_.CreateAlignedLoad(i32_, p, llvm::Align(4)), B_.CreateTrunc(n, i32_)), p, llvm::Align(4));
    }
  }

  // CP.3: a global delay line in a per-frame loop (a feedback loop run one sample at a time: a per-sample Loop region,
  // or a run-time bounded loop's frame-by-frame form, FD.1b). A kernel call per line and frame paid the call, its
  // KernelArgs and the spills of every live register around it (the ticket 12-16_16-37-20's 8-lane Matrix ↔ Delay Tap
  // loop: 16 calls a frame). Inline: the split write is one store and writePos + 1 (in memory, so a kernel call on the
  // same line in a later frame sees it); a split read, or a whole line's write-then-read (the Matrix's stage delays fused
  // inside), is delayTap's arithmetic on one (whole), two (linear) or four (cubic) ring loads at this frame's time;
  // delay_fade's read (a pattern time, not ramped) is that cubic read at its head while the line is at rest (started, no
  // glide, no fade, the time where the head is: what its kernel then does, kernels_memory.cpp DelayFade), and a kernel
  // call for that frame otherwise. The kernels' operations, so the kernels' bits.
  bool pfRingInline(uint32_t i) const noexcept {
    const g::Op& op = s_.ops[i];
    if (op.kind != g::OpKind::Kernel || op.lanes != 1 || op.state == g::kNone) return false;
    uint32_t need = 1;  // the time is a pattern (delay_fade's fade and crossfade too)
    switch (op.kernel) {
      case Atom::DelayWrite: return true;
      case Atom::DelayReadLinear:
      case Atom::DelayReadCubic:
      case Atom::DelayReadWhole: break;
      case Atom::DelayReadFade: need = 0b111u; break;
      case Atom::DelayLinear:  // a whole line inside the loop (write, then read): (x, time)
      case Atom::DelayCubic:
      case Atom::DelayWhole: need = 0b10u; break;
      default: return false;
    }
    if (op.numIn < static_cast<uint32_t>(std::bit_width(need))) return false;
    if (op.kernel != Atom::DelayReadFade) return true;  // (a block or ramped time: read per frame, as the kernel does)
    if ((op.splMask & need) != need) return false;
    if (!s_.rampOf.empty())  // (delay_fade's moving time is its own path: called)
      for (uint32_t k = 0; k < op.numIn; ++k)
        if (s_.rampOf[op.firstOperand + k] != g::kNone) return false;
    return true;
  }
  void emitPfRing(uint32_t i, const std::vector<Value*>& a, const Frame& fr) {
    const g::Op& op = s_.ops[i];
    using DS = dsp::DelayState;
    llvm::Type* i8 = llvm::Type::getInt8Ty(C_);
    Vx v(B_, 1);
    Value* st = statePtr(op.state);
    auto at = [&](uint64_t off) { return B_.CreateConstInBoundsGEP1_64(i8, st, off); };
    auto ldI = [&](uint64_t off) { return B_.CreateAlignedLoad(i32_, at(off), llvm::Align(4)); };
    auto ldFl = [&](uint64_t off) { return B_.CreateAlignedLoad(f32_, at(off), llvm::Align(4)); };
    Value* ring = at(sizeof(DS));
    Value* mask = ldI(offsetof(DS, mask));
    Value* wp = ldI(offsetof(DS, writePos));
    auto slot = [&](Value* frame) { return B_.CreateInBoundsGEP(f32_, ring, B_.CreateZExt(B_.CreateAnd(frame, mask), i64_)); };
    const bool writes = op.kernel == Atom::DelayWrite || op.kernel == Atom::DelayLinear || op.kernel == Atom::DelayCubic ||
                        op.kernel == Atom::DelayWhole;
    if (writes) {  // (a whole line writes its frame first, then reads at the same position: every tap ≥ 1 frame old)
      B_.CreateAlignedStore(a[0], slot(wp), llvm::Align(4));
      B_.CreateAlignedStore(B_.CreateAdd(wp, c32(1)), at(offsetof(DS, writePos)), llvm::Align(4));
      if (op.kernel == Atom::DelayWrite) return;
    }
    Value* maxD = ldFl(offsetof(DS, maxDelay));
    auto clampD = [&](Value* t) { return v.min(v.max(t, v.cf(1.0f)), maxD); };  // NaN → 1, as delayTap
    auto tap = [&](Value* k) { return B_.CreateAlignedLoad(f32_, slot(B_.CreateSub(wp, k)), llvm::Align(4)); };
    Atom kind = op.kernel;
    switch (op.kernel) {
      case Atom::DelayReadFade: case Atom::DelayCubic: kind = Atom::DelayReadCubic; break;
      case Atom::DelayLinear: kind = Atom::DelayReadLinear; break;
      case Atom::DelayWhole: kind = Atom::DelayReadWhole; break;
      default: break;
    }
    auto readAt = [&](Value* dIn) -> Value* {  // kernels_memory.cpp delayTap<S1, K>
      Value* d = clampD(dIn);
      if (kind == Atom::DelayReadWhole) return tap(v.truncToInt(v.floor(v.add(d, v.cf(0.5f)))));
      Value* fl = v.floor(d);
      Value* frac = v.sub(d, fl);
      Value* n = v.truncToInt(fl);
      Value* x0 = tap(n);
      Value* x1 = tap(v.addi(n, v.ci(1)));
      Value* lin = v.fma(frac, v.sub(x1, x0), x0);
      if (kind == Atom::DelayReadLinear) return lin;
      Value* xm1 = tap(v.subi(n, v.ci(1)));
      Value* x2 = tap(v.addi(n, v.ci(2)));
      // simd.h cubic4
      Value* half = v.cf(0.5f);
      Value* c1 = v.mul(half, v.sub(x1, xm1));
      Value* c2 = v.add(v.fnma(v.cf(2.5f), x0, xm1), v.fnma(half, x2, v.add(x1, x1)));
      Value* c3 = v.fma(half, v.sub(x2, xm1), v.mul(v.cf(1.5f), v.sub(x0, x1)));
      Value* cub = v.fma(v.fma(v.fma(c3, frac, c2), frac, c1), frac, x0);
      return B_.CreateSelect(B_.CreateFCmpOLT(d, v.cf(2.0f)), lin, cub);
    };
    if (op.kernel != Atom::DelayReadFade) {
      write(i, 0, readAt(a[writes ? 1 : 0]), fr);
      return;
    }
    // delay_fade at rest (DelayFade::run with one frame and a pattern time: no mode conversion without a glide, the
    // plain read at the head, every head stored back unchanged). The time is a pattern, so a line at rest when the
    // region starts stays at rest through the block (its kernel, called on slices of it, keeps it there) and one that is
    // not calls its kernel every frame (always right; a glide that ends mid-block reads inline from the next block): the
    // test is made once, in the region's preheader. Without one (no hoisting here), every frame.
    auto restTest = [&](Value* time, Value* xf) {
      Value* r = B_.CreateICmpEQ(ldI(offsetof(DS, lanes)), c32(1));
      r = B_.CreateAnd(r, B_.CreateFCmpUNE(ldFl(offsetof(DS, fdStarted)), v.zero()));
      r = B_.CreateAnd(r, B_.CreateFCmpOEQ(ldFl(offsetof(DS, fdRem)), v.zero()));
      r = B_.CreateAnd(r, B_.CreateFCmpOEQ(ldFl(offsetof(DS, fdFadeRem)), v.zero()));
      Value* tgt = ldFl(offsetof(DS, fdTarget));
      r = B_.CreateAnd(r, B_.CreateFCmpOEQ(ldFl(offsetof(DS, fdEnd)), tgt));
      r = B_.CreateAnd(r, B_.CreateFCmpOEQ(v.min(v.max(time, v.cf(1.0f)), ldFl(offsetof(DS, maxDelay))), tgt));  // (clampD here)
      // The kernel stores the block's mode every call (Repitch = crossfade < 0.5); read only while a glide converts, so
      // at rest storing it once is the same. Not at rest it stays for the kernel's own conversion test.
      Value* p = at(offsetof(DS, fdRepitch));
      Value* mode = B_.CreateSelect(B_.CreateFCmpOLT(xf, v.cf(0.5f)), v.cf(1.0f), v.zero());
      B_.CreateAlignedStore(B_.CreateSelect(r, mode, B_.CreateAlignedLoad(f32_, p, llvm::Align(4))), p, llvm::Align(4));
      return r;
    };
    Value* rest = nullptr;
    if (fr.hoist && hoistIP_ != nullptr) {
      const auto key = std::make_pair(hoistIP_, i);
      if (auto it = fadeRest_.find(key); it != fadeRest_.end()) {
        rest = it->second;
      } else {
        llvm::IRBuilderBase::InsertPointGuard guard(B_);
        B_.SetInsertPoint(hoistIP_);
        const auto ins = s_.inputs(op);
        Value* xf = loadPattern(ins[2], 1, true);
        rest = restTest(loadPattern(ins[0], 1, true), xf);
        fadeRest_.emplace(key, rest);
      }
    } else {
      rest = restTest(a[0], a[2]);
    }
    llvm::BasicBlock* fast = llvm::BasicBlock::Create(C_, "fade_rest", F_);
    llvm::BasicBlock* slow = llvm::BasicBlock::Create(C_, "fade_call", F_);
    llvm::BasicBlock* join = llvm::BasicBlock::Create(C_, "fade_join", F_);
    llvm::MDBuilder md(C_);
    B_.CreateCondBr(rest, fast, slow, md.createBranchWeights(63, 1));
    B_.SetInsertPoint(fast);
    Value* yFast = readAt(ldFl(offsetof(DS, fdEnd)));
    llvm::BasicBlock* fastEnd = B_.GetInsertBlock();
    B_.CreateBr(join);
    B_.SetInsertPoint(slow);
    emitCall(i, fr.t, c32(1));
    const Frame plain{fr.t, fr.w, nullptr, fr.hoist, fr.mask};
    Value* ySlow = loadBlk(s_.outputsOf(op)[0], plain);
    llvm::BasicBlock* slowEnd = B_.GetInsertBlock();
    B_.CreateBr(join);
    B_.SetInsertPoint(join);
    llvm::PHINode* y = B_.CreatePHI(f32_, 2);
    y->addIncoming(yFast, fastEnd);
    y->addIncoming(ySlow, slowEnd);
    write(i, 0, y, fr);
  }

  void emitInline(uint32_t i, const Frame& fr, std::vector<Value*>* argsOut = nullptr) {
    const g::Op& op = s_.ops[i];
    const auto ins = s_.inputs(op);
    if (i == pickOp_ && pick_ > 0 && !argsOut) {  // TX.uniform-branch: a branch's select, one side chosen
      write(i, 0, read(ins[static_cast<uint32_t>(pick_)], fr), fr);
      return;
    }
    Vx v(B_, fr.w);
    IrScope scope(v);
    std::vector<Value*> a;
    a.reserve(ins.size());
    for (const g::Operand& o : ins) a.push_back(read(o, fr));
    if (argsOut) *argsOut = a;
    auto out = [&](Value* x) { write(i, 0, x, fr); };
    const int ex = exactOf(op.kernel);
    if (ex >= 0) {
      const auto e = static_cast<rt::Exact>(ex);
      out(exact(e, a[0], rt::exactIsBinary(e) ? a[1] : nullptr, fr.w));
      return;
    }
    using IrFm = IrS;
    switch (op.kernel) {
      // ---- math ----
      case Atom::Add: out(v.add(a[0], a[1])); return;
      case Atom::Sub: out(v.sub(a[0], a[1])); return;
      case Atom::Mul: out(v.mul(a[0], a[1])); return;
      case Atom::Div: out(v.div(a[0], a[1])); return;
      case Atom::Min: out(v.min(a[0], a[1])); return;
      case Atom::Max: out(v.max(a[0], a[1])); return;
      case Atom::Mod: {  // dsp modFloored: a result that rounds to b is 0
        Value* r = v.fnma(a[1], v.floor(v.div(a[0], a[1])), a[0]);
        out(v.andnot(v.eq(r, a[1]), r));
        return;
      }
      case Atom::PowFast:
        out(pq::detail::fm::exp2<IrFm>(v.mul(a[1], pq::detail::fm::log2<IrFm>(a[0]))));
        return;
      case Atom::CentsToHzFast:
        out(v.mul(a[1], pq::detail::fm::exp2<IrFm>(v.mul(a[0], v.cf(1.0f / 1200.0f)))));
        return;
      case Atom::HzToCentsFast:
        out(v.mul(v.cf(1200.0f), pq::detail::fm::log2<IrFm>(v.div(a[0], a[1]))));
        return;
      case Atom::Atan2: out(pq::detail::fm::atan2<IrFm>(a[0], a[1])); return;  // MX.2: the dsp kernel's arithmetic
      case Atom::Neg: out(v.neg(a[0])); return;
      case Atom::Abs: out(v.abs(a[0])); return;
      case Atom::Sign:
        out(v.sub(v.band(v.gt(a[0], v.zero()), v.cf(1.0f)), v.band(v.lt(a[0], v.zero()), v.cf(1.0f))));
        return;
      case Atom::Floor: out(v.floor(a[0])); return;
      case Atom::Frac: out(v.min(v.sub(a[0], v.floor(a[0])), v.cf(kBelowOne))); return;
      case Atom::Sqrt:
      case Atom::SqrtFast: out(v.sqrt(a[0])); return;
      case Atom::ExpFast: out(pq::detail::fm::exp2<IrFm>(v.mul(a[0], v.cf(kLog2e)))); return;
      case Atom::LogFast: out(v.mul(pq::detail::fm::log2<IrFm>(a[0]), v.cf(kLn2))); return;
      case Atom::SinFast:  // dsp SinFastOp: clamped to [−1, 1], NaN propagates
        out(v.max(v.cf(-1.0f), v.min(v.cf(1.0f), pq::detail::fm::sin<IrFm>(a[0]))));
        return;
      case Atom::TanFast: out(pq::detail::fm::tan<IrFm>(a[0])); return;
      case Atom::TanhFast: out(pq::detail::fm::tanh<IrFm>(a[0])); return;
      case Atom::DbToGainFast: out(pq::detail::fm::exp2<IrFm>(v.mul(a[0], v.cf(0.166096404744368118f)))); return;
      case Atom::GainToDbFast: out(v.mul(pq::detail::fm::log2<IrFm>(a[0]), v.cf(6.02059991327962390f))); return;
      case Atom::Const: out(a[0]); return;
      case Atom::SinePhase:
        out(pq::detail::fm::sinPi<IrFm>(v.add(v.sub(a[0], v.round(a[0])), v.sub(a[0], v.round(a[0])))));  // dsp SinePhaseOp
        return;
      case Atom::Clip: out(v.min(v.max(a[0], a[1]), a[2])); return;
      case Atom::Lerp: out(v.fma(a[2], v.sub(a[1], a[0]), a[0])); return;
      case Atom::Select: {
        // MO.2c: a select of two LOADED values (ramp buffers, inputs) stays a select of values: freeze (no code) keeps
        // instcombine from turning it into a load of a selected address, which in a per-sample loop puts compare →
        // address → load on the loop-carried chain (the envelope follower's ga / gr while its knob moves: 15 cycles
        // a frame instead of 9).
        auto keep = [&](Value* x) { return llvm::isa<llvm::LoadInst>(x) ? B_.CreateFreeze(x) : x; };
        out(v.select(a[0], keep(a[1]), keep(a[2])));
        return;
      }
      case Atom::MulAdd: out(v.fma(a[0], a[1], a[2])); return;
      // ---- logic ----
      case Atom::And: out(v.band(a[0], a[1])); return;
      case Atom::Or: out(v.bor(a[0], a[1])); return;
      case Atom::Xor: out(v.bxor(a[0], a[1])); return;
      case Atom::Nand: out(v.bnot(v.band(a[0], a[1]))); return;
      case Atom::Nor: out(v.bnot(v.bor(a[0], a[1]))); return;
      case Atom::Not: out(v.bnot(a[0])); return;
      case Atom::Gt: out(v.gt(a[0], a[1])); return;
      case Atom::Lt: out(v.lt(a[0], a[1])); return;
      case Atom::Ge: out(v.ge(a[0], a[1])); return;
      case Atom::Le: out(v.le(a[0], a[1])); return;
      case Atom::Eq: out(v.eq(a[0], a[1])); return;
      case Atom::Ne: out(v.ne(a[0], a[1])); return;
      case Atom::GateToReal: out(v.band(a[0], v.cf(1.0f))); return;
      case Atom::Mux: {
        Value* r = a[1];
        for (uint32_t k = 1; k + 1 < a.size(); ++k) r = v.select(v.ge(a[0], v.cf(static_cast<float>(k))), a[k + 1], r);
        out(r);
        return;
      }
      case Atom::Demux: {
        // max(floor, 0) returns 0 for NaN (second operand); then clamp to n − 1.
        Value* c = v.min(v.max(v.floor(a[0]), v.zero()), v.cf(static_cast<float>(op.numOut - 1)));
        for (uint32_t k = 0; k < op.numOut; ++k) write(i, k, v.band(v.eq(c, v.cf(static_cast<float>(k))), a[1]), fr);
        return;
      }
      default: break;
    }
    // ---- stateful (one frame per evaluation) ----
    if (pfLoop_ && pfRingInline(i)) {
      emitPfRing(i, a, fr);
      return;
    }
    if (ringInline(i)) {
      emitRing(i, a, fr);
      return;
    }
    const uint32_t sp = op.state;
    switch (op.kernel) {
      case Atom::Gain:
      case Atom::GainAdd: {  // inlineGain(): per frame the kernel's definition, vectorised the settled form
        const bool add = op.kernel == Atom::GainAdd;
        Value* x = a[add ? 1 : 0];
        Value* acc = add ? a[0] : v.zero();
        Vx s1(B_, 1);
        if (rampedGain(i)) {  // TX.smooth: the kernel's audio-rate path with g the ramp's frames (kernels_gain.cpp audio1)
          Value* gv = a[add ? 2 : 1];
          gv = v.select(v.lt(v.abs(gv), v.cf(std::numeric_limits<float>::infinity())), gv, v.zero());
          if (fr.w == 1 && !gainsSettled_) {
            Value* d = ldF(sp, static_cast<uint32_t>(offsetof(dsp::GainState, d)), s1);
            Value* r = ldF(sp, static_cast<uint32_t>(offsetof(dsp::GainState, r)), s1);
            Value* y = v.fma(x, v.add(gv, d), acc);
            out(v.select(v.band(v.eq(d, v.zero()), v.eq(gv, v.zero())), acc, y));
            Value* dn = v.mul(d, r);
            st(sp, static_cast<uint32_t>(offsetof(dsp::GainState, d)),
               v.select(v.lt(v.abs(dn), v.cf(dsp::kGainSettled)), v.zero(), dn), s1);
            return;
          }
          out(v.select(v.eq(gv, v.zero()), acc, v.fma(x, gv, acc)));
          return;
        }
        const auto pre = gainTarget_.find(i);  // loaded after the prologue, before the loop (the settled form's)
        Value* tgt = pre != gainTarget_.end() && (fr.w != 1 || gainsSettled_)
                         ? pre->second
                         : ldF(sp, static_cast<uint32_t>(offsetof(dsp::GainState, target)), s1);
        if (fr.w == 1 && !gainsSettled_) {
          Value* d = ldF(sp, static_cast<uint32_t>(offsetof(dsp::GainState, d)), s1);
          Value* r = ldF(sp, static_cast<uint32_t>(offsetof(dsp::GainState, r)), s1);
          Value* y = v.fma(x, v.add(tgt, d), acc);
          out(v.select(v.band(v.eq(d, v.zero()), v.eq(tgt, v.zero())), acc, y));
          Value* dn = v.mul(d, r);
          st(sp, static_cast<uint32_t>(offsetof(dsp::GainState, d)),
             v.select(v.lt(v.abs(dn), v.cf(dsp::kGainSettled)), v.zero(), dn), s1);
          return;
        }
        Value* t = splatScalar(tgt, fr.w);
        out(v.select(splatScalar(s1.eq(tgt, s1.zero()), fr.w), acc, v.fma(x, t, acc)));
        return;
      }
      case Atom::Z1: {
        if (!voice_ && fr.w > 1) {  // MO.2b: a global z1 vectorised over time: [state, x0 … x(w−2)], state = the last frame
          Vx s1(B_, 1);
          Value* prev = B_.CreateInsertElement(llvm::PoisonValue::get(vecTy(fr.w)), ldF(sp, 0, s1), uint64_t{0});
          llvm::SmallVector<int, 16> idx{0};
          for (unsigned k = 0; k + 1 < fr.w; ++k) idx.push_back(static_cast<int>(fr.w + k));
          out(B_.CreateShuffleVector(prev, a[0], idx));
          Value* last = c32(fr.w - 1);
          if (fr.mask) {  // a partial chunk: its last existing frame
            Value* bits = B_.CreateBitCast(fr.mask, llvm::Type::getIntNTy(C_, fr.w));
            last = B_.CreateSub(B_.CreateZExt(B_.CreateUnaryIntrinsic(llvm::Intrinsic::ctpop, bits), i32_), c32(1));
          }
          st(sp, 0, B_.CreateExtractElement(a[0], last), s1);
          return;
        }
        out(ldF(sp, 0, v));
        st(sp, 0, a[0], v);
        return;
      }
      case Atom::Z1Read: out(ldF(sp, 0, v)); return;
      case Atom::Z1Write: st(sp, 0, a[0], v); return;
      case Atom::Rise:
      case Atom::Fall:
      case Atom::Change: {
        Value* prev = ldF(sp, 0, v);
        Value* x = a[0];
        out(op.kernel == Atom::Rise ? v.andnot(prev, x) : op.kernel == Atom::Fall ? v.andnot(x, prev) : v.bxor(x, prev));
        st(sp, 0, x, v);
        return;
      }
      case Atom::Schmitt: {
        Value* q = ldF(sp, 0, v);
        q = v.select(v.gt(a[0], a[2]), v.ones(), v.andnot(v.lt(a[0], a[1]), q));
        out(q);
        st(sp, 0, q, v);
        return;
      }
      case Atom::SrFlipFlop: {
        Value* q = v.andnot(a[1], v.bor(a[0], ldF(sp, 0, v)));
        out(q);
        st(sp, 0, q, v);
        return;
      }
      case Atom::DFlipFlop:
      case Atom::TFlipFlop: {
        Value* q = ldF(sp, 0, v);
        Value* prev = ldF(sp, 32, v);
        Value* c = a[1];
        Value* edge = v.andnot(prev, c);
        q = op.kernel == Atom::TFlipFlop ? v.bxor(q, v.band(edge, a[0])) : v.select(edge, a[0], q);
        out(q);
        st(sp, 0, q, v);
        st(sp, 32, c, v);
        return;
      }
      case Atom::Counter: {
        Value* count = ldI(sp, 0, v);
        Value* u = a[0];
        Value* d = a[1];
        Value* eu = v.asI(v.andnot(ldF(sp, 32, v), u));  // −1 on an up edge
        Value* ed = v.asI(v.andnot(ldF(sp, 64, v), d));
        count = v.addi(v.subi(count, eu), ed);
        Value* n = countFrom(v, a[3], 0);
        Value* zero = v.ci(0);
        Value* wrap = v.gti(n, zero);
        Value* nm1 = v.subi(n, v.ci(1));
        count = v.selecti(v.andi(wrap, v.gti(count, nm1)), zero, count);
        count = v.selecti(v.andi(wrap, v.gti(zero, count)), nm1, count);
        count = v.selecti(v.asI(a[2]), zero, count);
        out(v.toFloat(count));
        st(sp, 0, count, v);
        st(sp, 32, u, v);
        st(sp, 64, d, v);
        return;
      }
      case Atom::ClockDiv: {
        Value* k = ldI(sp, 0, v);
        Value* c = a[0];
        Value* edge = v.asI(v.andnot(ldF(sp, 32, v), c));
        Value* n = countFrom(v, a[1], 1);
        Value* nextK = v.addi(k, v.ci(1));
        nextK = v.selecti(v.gti(n, nextK), nextK, v.ci(0));  // k + 1 ≥ n → 0
        k = v.selecti(edge, nextK, k);
        out(v.band(c, v.asF(v.eqi(k, v.ci(0)))));
        st(sp, 0, k, v);
        st(sp, 32, c, v);
        return;
      }
      case Atom::Pulse: {
        Value* r = ldI(sp, 0, v);
        Value* zero = v.ci(0);
        Value* fire = v.eqi(r, zero);
        Value* p = countFrom(v, a[0], 0);  // invalid → 0 → next value −1 (one-shot)
        Value* dec = v.addi(r, v.gti(r, zero));
        r = v.selecti(fire, v.subi(p, v.ci(1)), dec);
        out(v.asF(fire));
        st(sp, 0, r, v);
        return;
      }
      case Atom::Timer: {
        Value* r = ldI(sp, 0, v);
        Value* t = a[0];
        Value* edge = v.asI(v.andnot(ldF(sp, 32, v), t));
        Value* d = v.min(v.max(a[1], v.zero()), v.cf(2147483520.0f));  // NaN → 0 (dsp Timer)
        r = v.selecti(edge, v.roundToInt(d), r);
        Value* on = v.gti(r, v.ci(0));
        out(v.asF(on));
        r = v.addi(r, on);  // −1 while positive
        st(sp, 0, r, v);
        st(sp, 32, t, v);
        return;
      }
      case Atom::SampleHold: {
        Value* held = ldF(sp, 0, v);
        Value* t = a[1];
        held = v.select(v.andnot(ldF(sp, 32, v), t), a[0], held);
        out(held);
        st(sp, 0, held, v);
        st(sp, 32, t, v);
        return;
      }
      case Atom::Latch: {
        Value* held = v.select(a[1], a[0], ldF(sp, 0, v));
        out(held);
        st(sp, 0, held, v);
        return;
      }
      case Atom::Phasor:
      case Atom::SineHz: {
        Value* ph = ldI(sp, 0, v);
        // incScale and halfSr are per op (the same in every group's block): read from the first half's.
        Value* scale = B_.CreateAlignedLoad(f64_, B_.CreateConstInBoundsGEP1_64(llvm::Type::getInt8Ty(C_), statePtr(sp), 32), llvm::Align(8));
        Value* halfSr = splatScalar(
            B_.CreateAlignedLoad(f32_, B_.CreateConstInBoundsGEP1_64(llvm::Type::getInt8Ty(C_), statePtr(sp), 40), llvm::Align(8)), v.width());
        ph = v.selecti(v.asI(a[1]), v.ci(0), ph);
        if (op.kernel == Atom::Phasor) out(v.mul(v.toFloat(v.srli(ph, 8)), v.cf(k2pm24)));
        else out(pq::detail::fm::sinPi<IrFm>(v.mul(v.toFloat(ph), v.cf(k2pm31))));  // dsp phaseToSine
        // dsp PhasorK::increment: NaN hz → 0 Hz, then clamped to ±sr/2.
        Value* h = v.min(v.max(v.band(v.eq(a[0], a[0]), a[0]), v.neg(halfSr)), halfSr);
        ph = v.addi(ph, v.roundMulToInt(h, scale));
        st(sp, 0, ph, v);
        return;
      }
      default: break;
    }
  }

  // Whether frame `fr` runs a pair's prepare: a block's first frame (the loop's frames start there: not a bounded one)
  // and every kFramePairPrepareFrames base-rate frames from it.
  Value* prepareDue(uint32_t i, const Frame& fr) {
    const uint64_t every = uint64_t{dsp::kFramePairPrepareFrames} * std::max<uint32_t>(s_.regions[regionOf(i)].factor, 1u);
    llvm::Type* tt = fr.t->getType();
    return B_.CreateICmpEQ(B_.CreateAnd(fr.t, llvm::ConstantInt::get(tt, every - 1)), llvm::ConstantInt::get(tt, 0));
  }
  // An op in a per-frame context: inline, or a kernel call for this one frame.
  void emitFrameOp(uint32_t i, const Frame& fr) {
    if (inline_[i]) {
      emitInline(i, fr);
      return;
    }
    if (sineInline(i, voice_, vw_) && !(rampMode_ && opReadsRamps(i))) {
      emitWavetableSine(i, fr);
      return;
    }
    if (curveInline(i) && !(rampMode_ && opReadsRamps(i))) {
      emitCurveInline(i, fr);
      return;
    }
    if (waveLiveInline(i, fr)) {
      emitWaveLiveInline(i, fr);
      return;
    }
    if (voiceGainInline(i)) {
      emitVoiceGain(i, fr);
      return;
    }
    if (const dsp::KernelFramePair fp = framePairOf(i); fp.step != nullptr) {
      if (fp.prepare != nullptr) {
        llvm::BasicBlock* prep = llvm::BasicBlock::Create(C_, "frame_prepare", F_);
        llvm::BasicBlock* go = llvm::BasicBlock::Create(C_, "frame_step", F_);
        llvm::MDBuilder md(C_);
        B_.CreateCondBr(prepareDue(i, fr), prep, go, md.createBranchWeights(1, 63));
        B_.SetInsertPoint(prep);
        callWhich_ = 1;
        emitCall(i, fr.t, c32(1));
        B_.CreateBr(go);
        B_.SetInsertPoint(go);
      }
      callWhich_ = 2;
      emitCall(i, fr.t, c32(1));
      callWhich_ = 0;
      ++res_.framePairs;
    } else {
      emitCall(i, fr.t, c32(1));
    }
    const g::Op& op = s_.ops[i];
    if (fr.map)
      for (const g::Operand& o : s_.outputsOf(op)) fr.map->erase(o.index);
  }
  // CP.4 (pq/dsp/atoms.h "KernelFramePair"): a kernel with a per-frame pair, called a frame at a time in a per-sample
  // Loop region — not a run-time bounded one (its per-frame stretches do not start at the block's first frame), not a
  // solve body, not a pass op: `prepare` at the block's first frame, then `step` each frame, in the kernel's place (the
  // same KernelArgs; an op reading moving ramps selects its ramp form's pair as it selects the kernel's, so both forms
  // must have a step and agree on having a prepare). The interpreter calls the kernel.
  dsp::KernelFramePair framePairOf(uint32_t i) const {
    const g::Op& op = s_.ops[i];
    if (!framePairsOn_ || op.kind != g::OpKind::Kernel || body_[i]) return {};
    const g::Region& reg = s_.regions[regionOf(i)];
    if (reg.kind != g::RegionKind::Loop || bounded(reg) || !perFrame(reg) || isPassOp(i)) return {};
    const dsp::KernelFramePair p = dsp::findKernelFramePair(op.kernel, op.lanes, op.splMask);
    if (p.step == nullptr) return {};
    uint32_t ramped = 0;
    const auto ins = s_.inputs(op);
    for (uint32_t j = 0; j < ins.size() && j < 32; ++j)
      if (rampIndexOf(ins[j]) != g::kNone) ramped |= 1u << j;
    if (ramped != 0) {
      const dsp::KernelFramePair r = dsp::findKernelFramePair(op.kernel, op.lanes, op.splMask & ~ramped);
      if (r.step == nullptr || (r.prepare == nullptr) != (p.prepare == nullptr)) return {};
    }
    return p;
  }
  // A voice group's smoothed gain with a param target in a per-sample loop (a VCA in a feedback path) is generated inline:
  // what the kernel's one-frame call computes (kernels_gain.cpp param8), its prologue (prepare, retarget, start) once
  // before the loop, whose later calls in a block would change nothing. A call per frame costs ~30 ns, for the
  // KernelArgs, the prologue's lane loop and the spills around it. In ramp mode a gain that reads a ramp stays a call.
  bool voiceGainInlineOp(uint32_t i) const {
    const g::Op& op = s_.ops[i];
    if (op.kind != g::OpKind::Kernel || (op.kernel != Atom::Gain && op.kernel != Atom::GainAdd) || op.lanes != 8) return false;
    if (op.state == g::kNone || !voiceArena(op.state) || body_[i] || o_.scalarLanes) return false;
    const g::Region& reg = s_.regions[regionOf(i)];
    if (reg.kind != g::RegionKind::Loop || bounded(reg) || !perFrame(reg)) return false;
    const uint32_t kA = op.kernel == Atom::GainAdd ? 1u : 0u;
    if (op.numIn < kA + 3) return false;
    for (uint32_t k = kA + 1; k < op.numIn; ++k)
      if (((op.splMask >> k) & 1u) == 0) return false;
    return true;
  }
  bool voiceGainInline(uint32_t i) const { return voice_ && vw_ >= 8 && voiceGainInlineOp(i) && !(rampMode_ && opReadsRamps(i)); }
  // The prologues of the voice gains of regions [r0, r1], before their frame loop.
  void emitVoiceGainPrologues(uint32_t r0, uint32_t r1) {
    llvm::FunctionType* ty = llvm::FunctionType::get(void_, {ptr_, ptr_, ptr_, ptr_}, false);
    for (uint32_t i = s_.regions[r0].firstOp; i < s_.regions[r1].firstOp + s_.regions[r1].numOps; ++i) {
      if (!voiceGainInline(i)) continue;
      const g::Op& op = s_.ops[i];
      const auto ins = s_.inputs(op);
      const uint32_t kA = op.kernel == Atom::GainAdd ? 1u : 0u;
      for (unsigned h = 0; h < (vw_ == 16 ? 2u : 1u); ++h)
        callPtr(ty, tabLoad(reinterpret_cast<const void*>(&dsp::gainPrologue8)),
                {statePtr(op.state, h), voicePtr(ins[kA + 1], c64(0), h, B_), voicePtr(ins[kA + 2], c64(0), h, B_),
                 ins.size() > kA + 3 ? voicePtr(ins[kA + 3], c64(0), h, B_)
                                     : static_cast<Value*>(llvm::ConstantPointerNull::get(llvm::cast<llvm::PointerType>(ptr_)))});
    }
  }
  // settled: every lane's residual is known to be 0 (a loop slice).
  void emitVoiceGain(uint32_t i, const Frame& fr, bool settled = false) {
    const g::Op& op = s_.ops[i];
    const auto ins = s_.inputs(op);
    const bool add = op.kernel == Atom::GainAdd;
    Vx v(B_, fr.w);
    Value* x = read(ins[add ? 1 : 0], fr);
    Value* acc = add ? read(ins[0], fr) : v.zero();
    auto state = [&](size_t off) {
      return settled ? sliceRepeat(stateRow(statePtr(op.state), off)) : ldState(op.state, static_cast<uint32_t>(off), v, false);
    };
    Value* target = state(offsetof(dsp::GainState, target));
    // At rest a lane at exactly 0 reads its x as 0 (the kernel's xIfGain).
    Value* rest = v.fma(v.band(v.ne(target, v.zero()), x), target, acc);
    if (settled) {
      write(i, 0, rest, fr);
      return;
    }
    Value* d = state(offsetof(dsp::GainState, d));
    Value* moving = v.pred(v.ne(d, v.zero()));  // (any lane of the group: the kernel's branch)
    if (vw_ == 16)
      moving = concat(B_.CreateVectorSplat(8, B_.CreateOrReduce(half(moving, 0))), B_.CreateVectorSplat(8, B_.CreateOrReduce(half(moving, 1))));
    else moving = B_.CreateVectorSplat(8, B_.CreateOrReduce(moving));
    write(i, 0, B_.CreateSelect(moving, v.fma(x, v.add(target, d), acc), rest), fr);
    Value* dn = v.mul(d, state(offsetof(dsp::GainState, r)));
    stState(op.state, static_cast<uint32_t>(offsetof(dsp::GainState, d)), v.band(v.ge(v.abs(dn), v.cf(dsp::kGainSettled)), dn), v);
  }
  // SW.J1: a driven control's `curve` called a frame at a time in a per-sample Loop region (a feedback loop through a
  // control's cable, run at an oversampled region's inner rate: the ticket 12-17_23-52-58 patch's Frequency) is
  // generated inline for its common forms — one segment (Linear, Exp or the pure exp), any mode and step, no dB
  // conversion — with the kernel's operations (kernels_curve.cpp evalOne: the same clamps, fmas, pq::accurateExpm1's
  // template generated inline, the pure exp's SVML exp through rt::Exact; so the same bits). The slot's data is read
  // each frame (a publish between frames is seen as
  // the kernel would see it); any other form calls the kernel's per-frame step. A call costs ~25 ns a frame (the
  // KernelArgs, the spills of every live vector around it) against ~1 ns of arithmetic for a Linear curve.
  bool curveInline(uint32_t i) const {
    if (!curveInlineOp(i, voice_)) return false;
    return !voice_ || vw_ == 8 || vw_ == 16;
  }
  // ... what of it does not depend on the function being generated (SW.J5: frameCalls asks before generating).
  bool curveInlineOp(uint32_t i, bool voice) const {
    const g::Op& op = s_.ops[i];
    if (!curvesInlineOn_ || op.kind != g::OpKind::Kernel || op.kernel != Atom::Curve || body_[i] || L_.opInfo[i] == g::kNone) return false;
    if (op.numIn < 2 || s_.inputs(op)[1].kind != g::Operand::Kind::Const) return false;
    const g::Region& reg = s_.regions[regionOf(i)];
    if (reg.kind != g::RegionKind::Loop || !perFrame(reg)) return false;
    if (voice && o_.scalarLanes) return false;
    return voice ? op.lanes == 8 : op.lanes == 1;
  }
  void emitCurveInline(uint32_t i, const Frame& fr) {
    const g::Op& op = s_.ops[i];
    const auto ins = s_.inputs(op);
    llvm::Type* i8 = llvm::Type::getInt8Ty(C_);
    Vx v(B_, fr.w);
    IrScope scope(v);
    Value* x = read(ins[0], fr);  // before the branch: both paths' frames see it
    const bool convert = s_.constants[ins[1].index].value != 0.0f;
    // The data (CurveSlot::acquire: an acquire load, a plain load on x86).
    llvm::LoadInst* dl = B_.CreateAlignedLoad(ptr_, B_.CreateConstInBoundsGEP1_64(i8, tabSlot(L_.opInfo[i]), dsp::CurveSlot::pointerOffset()), llvm::Align(8));
    dl->setAtomic(llvm::AtomicOrdering::Acquire);
    Value* D = dl;
    auto u32At = [&](std::size_t off) { return B_.CreateAlignedLoad(i32_, B_.CreateConstInBoundsGEP1_64(i8, D, off), llvm::Align(4)); };
    auto f32At = [&](std::size_t off) {
      return splatScalar(B_.CreateAlignedLoad(f32_, B_.CreateConstInBoundsGEP1_64(i8, D, off), llvm::Align(4)), fr.w);
    };
    using CD = dsp::CurveData;
    llvm::BasicBlock* check = llvm::BasicBlock::Create(C_, "curve_check", F_);
    llvm::BasicBlock* lin = llvm::BasicBlock::Create(C_, "curve_lin", F_);
    llvm::BasicBlock* ex = llvm::BasicBlock::Create(C_, "curve_exp", F_);
    llvm::BasicBlock* pe = llvm::BasicBlock::Create(C_, "curve_pexp", F_);
    // (a loop slice makes no per-frame calls: any other form hands its frames to the per-frame loop)
    llvm::BasicBlock* slow = slice_ != 0 ? sliceBail_ : llvm::BasicBlock::Create(C_, "curve_call", F_);
    llvm::BasicBlock* join = llvm::BasicBlock::Create(C_, "curve_join", F_);
    llvm::MDBuilder md(C_);
    B_.CreateCondBr(B_.CreateICmpNE(D, llvm::ConstantPointerNull::get(llvm::cast<llvm::PointerType>(ptr_))), check, slow,
                    md.createBranchWeights(63, 1));
    // One segment and no conversion it would apply (the mode and the step are selects below).
    B_.SetInsertPoint(check);
    Value* ok = B_.CreateICmpEQ(u32At(offsetof(CD, segments)), c32(1));
    if (convert)
      ok = B_.CreateAnd(ok, B_.CreateICmpNE(u32At(offsetof(CD, output)), c32(static_cast<uint32_t>(dsp::CurveOutput::DbToGain))));
    // (runShape: the pure exp first, then the shape every segment shares)
    Value* shape = B_.CreateSelect(B_.CreateICmpNE(u32At(offsetof(CD, pureExp)), c32(0)), c32(0xFFu), u32At(offsetof(CD, single)));
    shape = B_.CreateSelect(ok, shape, c32(0xFEu));
    // evalOne's position and sign per mode (Wrap: frac below 1; Signed: |x| and its sign; Clip / other: the clamp;
    // NaN → 0 in each), then its step: computed before the branch (the shapes share them).
    Value* mode = u32At(offsetof(CD, mode));
    Value* isWrap = B_.CreateICmpEQ(mode, c32(static_cast<uint32_t>(dsp::CurveMode::Wrap)));
    Value* isSigned = B_.CreateICmpEQ(mode, c32(static_cast<uint32_t>(dsp::CurveMode::Signed)));
    Value* one = v.cf(1.0f);
    Value* pClip = v.min(v.max(x, v.zero()), one);
    Value* pWrap = v.max(v.min(v.sub(x, v.floor(x)), v.cf(0.99999994f)), v.zero());
    Value* pSigned = v.max(v.min(v.abs(x), one), v.zero());
    Value* sign = v.select(v.gt(x, v.zero()), one, v.select(v.lt(x, v.zero()), v.cf(-1.0f), v.zero()));
    Value* pos = B_.CreateSelect(isWrap, pWrap, B_.CreateSelect(isSigned, pSigned, pClip));
    llvm::SwitchInst* sw = B_.CreateSwitch(shape, slow, 3);
    sw->addCase(llvm::cast<llvm::ConstantInt>(c32(static_cast<uint32_t>(dsp::CurveShape::Linear))), lin);
    sw->addCase(llvm::cast<llvm::ConstantInt>(c32(static_cast<uint32_t>(dsp::CurveShape::Exp))), ex);
    sw->addCase(llvm::cast<llvm::ConstantInt>(c32(0xFFu)), pe);
    B_.SetInsertPoint(lin);
    Value* yLin = v.fma(f32At(offsetof(CD, b)), pos, f32At(offsetof(CD, a)));
    llvm::BasicBlock* linEnd = B_.GetInsertBlock();
    B_.CreateBr(join);
    B_.SetInsertPoint(ex);
    Value* yExp = v.fma(f32At(offsetof(CD, b)), pq::detail::fm::expm1<IrS>(v.mul(f32At(offsetof(CD, c)), pos)),
                        f32At(offsetof(CD, a)));
    llvm::BasicBlock* exEnd = B_.GetInsertBlock();
    B_.CreateBr(join);
    B_.SetInsertPoint(pe);
    Value* yPe = v.mul(f32At(offsetof(CD, a)), exact(rt::Exact::Exp, v.mul(f32At(offsetof(CD, c)), pos), nullptr, fr.w));
    llvm::BasicBlock* peEnd = B_.GetInsertBlock();
    B_.CreateBr(join);
    B_.SetInsertPoint(join);
    llvm::PHINode* yShape = B_.CreatePHI(v.fT(), 3);
    yShape->addIncoming(yLin, linEnd);
    yShape->addIncoming(yExp, exEnd);
    yShape->addIncoming(yPe, peEnd);
    Value* yInl = B_.CreateSelect(isSigned, v.mul(yShape, sign), yShape);
    Value* stepF = B_.CreateAlignedLoad(f32_, B_.CreateConstInBoundsGEP1_64(i8, D, offsetof(CD, step)), llvm::Align(4));
    Value* stepped = v.mul(v.floor(v.fma(yInl, f32At(offsetof(CD, invStep)), v.cf(0.5f))), splatScalar(stepF, fr.w));
    yInl = B_.CreateSelect(B_.CreateFCmpOGT(stepF, llvm::ConstantFP::get(f32_, 0.0)), stepped, yInl);
    if (slice_ != 0) {
      write(i, 0, yInl, fr);
      return;
    }
    llvm::BasicBlock* inlEnd = B_.GetInsertBlock();
    llvm::BasicBlock* done = llvm::BasicBlock::Create(C_, "curve_done", F_);
    B_.CreateBr(done);
    // Any other form: the kernel's per-frame step (it writes the output buffer).
    B_.SetInsertPoint(slow);
    if (const dsp::KernelFramePair fp = framePairOf(i); fp.step != nullptr) {
      callWhich_ = 2;
      emitCall(i, fr.t, c32(1));
      callWhich_ = 0;
    } else {
      emitCall(i, fr.t, c32(1));
    }
    const Frame plain{fr.t, fr.w, nullptr, fr.hoist, fr.mask};
    Value* ySlow = loadBlk(s_.outputsOf(op)[0], plain);
    llvm::BasicBlock* slowEnd = B_.GetInsertBlock();
    B_.CreateBr(done);
    B_.SetInsertPoint(done);
    llvm::PHINode* y = B_.CreatePHI(v.fT(), 2);
    y->addIncoming(yInl, inlEnd);
    y->addIncoming(ySlow, slowEnd);
    ++res_.curvesInline;
    write(i, 0, y, fr);
  }

  // SW.J2 (pq/dsp/wave_live_ir.h): the live Wavetable called a frame at a time in a per-sample Loop region (a feedback
  // loop through it inside its oversample region: the ticket 12-17_23-52-58 patch, one call per inner frame) runs its
  // frame as generated code: liveRun's arithmetic for one frame (kernels_wave_live.cpp, kN = 1) with the kernel's
  // operations in its order (the same clamps, fmas, fastSinPi through the shared template, SVML exp / tanh through
  // rt::Exact; so the same bits as the step), the table read through the view the pair's `prepare` leaves in the
  // state, the corrections' rare per-lane events through wavetableLiveIrEvents. Per frame it checks what the step
  // checks (the slot still holds the view's entry: no publish, no crossfade since prepare; no tap wanted; the voices'
  // lanes as the step runs them in place) and calls the step otherwise. A sparse group (≤ kWaveLiveSparseLanes voices)
  // computes all 8 lanes and keeps only the occupied ones (masked stores; the free lanes' rows stay zeros, as the step's
  // clearing leaves them). A ramped input (TX.smooth) is what the call would get: while any of the op's ramps moves, every
  // ramped input is a block (audio rate: no ramp from the previous value), else its pattern. Not in a pair function
  // (vw 16) or the scalar-lane baseline;
  // the warp mode and corrections must be constants. PQ_JIT_INLINE_WAVETABLE=0 calls the step instead (an A/B switch).
  bool waveLiveInline(uint32_t i, const Frame& fr) const {
    if (fr.mask != nullptr || !waveLiveInlineOp(i, voice_)) return false;
    // SW.J5: a pair (vw_ 16) runs the 8-lane frame once per group (emitWaveLiveInline).
    if (voice_) return (vw_ == 8 || vw_ == 16) && fr.w == vw_;
    return fr.w == 1;
  }
  // ... what of it does not depend on the function being generated (SW.J5: frameCalls asks before generating).
  bool waveLiveInlineOp(uint32_t i, bool voice) const {
    const g::Op& op = s_.ops[i];
    if (!waveLiveInlineOn_ || op.kind != g::OpKind::Kernel || op.kernel != Atom::WavetableLive) return false;
    if (op.state == g::kNone || L_.opInfo[i] == g::kNone || op.numIn != 10 || op.numOut != 1) return false;
    const dsp::KernelFramePair fp = framePairOf(i);
    if (fp.step == nullptr || fp.prepare == nullptr) return false;
    const auto ins = s_.inputs(op);
    if (ins[8].kind != g::Operand::Kind::Const || ins[9].kind != g::Operand::Kind::Const) return false;
    if (voice) return op.lanes == 8 && !o_.scalarLanes;
    return op.lanes == 1;
  }

  // `then` when c (an i1; a constant folds the branch away), else `other`: their values merged.
  template <class A, class B>
  std::vector<Value*> when(Value* c, A&& then, B&& other) {
    if (auto* k = llvm::dyn_cast<llvm::ConstantInt>(c)) return k->isOne() ? then() : other();
    llvm::BasicBlock* tb = llvm::BasicBlock::Create(C_, "wl_then", F_);
    llvm::BasicBlock* eb = llvm::BasicBlock::Create(C_, "wl_else", F_);
    llvm::BasicBlock* jb = llvm::BasicBlock::Create(C_, "wl_join", F_);
    B_.CreateCondBr(c, tb, eb);
    B_.SetInsertPoint(tb);
    std::vector<Value*> a = then();
    llvm::BasicBlock* tEnd = B_.GetInsertBlock();
    B_.CreateBr(jb);
    B_.SetInsertPoint(eb);
    std::vector<Value*> b = other();
    llvm::BasicBlock* eEnd = B_.GetInsertBlock();
    B_.CreateBr(jb);
    B_.SetInsertPoint(jb);
    std::vector<Value*> r(a.size());
    for (size_t k = 0; k < a.size(); ++k) {
      llvm::PHINode* p = B_.CreatePHI(a[k]->getType(), 2);
      p->addIncoming(a[k], tEnd);
      p->addIncoming(b[k], eEnd);
      r[k] = p;
    }
    return r;
  }

  void emitWaveLiveInline(uint32_t i, const Frame& fr) {
    const g::Op& op = s_.ops[i];
    const auto ins = s_.inputs(op);
    llvm::MDBuilder md(C_);
    llvm::IRBuilderBase::FastMathFlagGuard fmg(B_);
    B_.clearFastMathFlags();  // the kernel's roundings, operation by operation
    Value* in[8];
    for (uint32_t k = 0; k < 8; ++k) in[k] = read(ins[k], fr);  // before the branches: both paths' frames see them
    {  // the pair's prepare (it writes the view and samples the tap; a voice pair: each group's)
      llvm::BasicBlock* prep = llvm::BasicBlock::Create(C_, "wl_prepare", F_);
      llvm::BasicBlock* go = llvm::BasicBlock::Create(C_, "wl_frame", F_);
      B_.CreateCondBr(prepareDue(i, fr), prep, go, md.createBranchWeights(1, 63));
      B_.SetInsertPoint(prep);
      callWhich_ = 1;
      emitCall(i, fr.t, c32(1));
      callWhich_ = 0;
      B_.CreateBr(go);
      B_.SetInsertPoint(go);
    }
    if (!(voice_ && vw_ == 16)) {
      const WlHalf a = waveLiveInputs(i, fr, in, 0);
      const WlCheck c = waveLiveCheck(i, 0);
      write(i, 0, waveLiveHalf(i, fr, a, c, 0), fr);
      return;
    }
    // SW.J5: a voice pair. Both groups' frames as ONE 16-lane frame (each value one zmm register, or two ymm halves)
    // when both pass the step's checks and agree on what the frame decides per group (the shapers' flags, whether a
    // ramp moves): the two groups' recursions, each latency-bound, then run in the same instructions. Else each group
    // by itself (its 8-lane frame or its step), as a voice group's function runs it.
    Value* lo[8];
    Value* hi[8];
    for (uint32_t k = 0; k < 8; ++k) {
      const bool wide = in[k]->getType()->isVectorTy() && llvm::cast<llvm::FixedVectorType>(in[k]->getType())->getNumElements() == 16;
      lo[k] = wide ? half(in[k], 0) : in[k];
      hi[k] = wide ? half(in[k], 1) : in[k];
    }
    const WlHalf a0 = waveLiveInputs(i, fr, lo, 0);
    const WlHalf a1 = waveLiveInputs(i, fr, hi, 1);
    const WlCheck c0 = waveLiveCheck(i, 0);
    const WlCheck c1 = waveLiveCheck(i, 1);
    Value* both = B_.CreateAnd(c0.ok, c1.ok);
    for (uint32_t k = 0; k < 8; ++k)
      if (a0.active[k] != nullptr) both = B_.CreateAnd(both, B_.CreateICmpEQ(a0.active[k], a1.active[k]));
    Value* f0[4];
    Value* f1[4];
    waveLiveFlags(op, statePtr(op.state, 0), a0, f0);
    waveLiveFlags(op, statePtr(op.state, 1), a1, f1);
    for (uint32_t k = 0; k < 4; ++k) both = B_.CreateAnd(both, B_.CreateICmpEQ(f0[k], f1[k]));
    llvm::BasicBlock* wide = llvm::BasicBlock::Create(C_, "wl_pair", F_);
    llvm::BasicBlock* each = llvm::BasicBlock::Create(C_, "wl_each", F_);
    llvm::BasicBlock* join = llvm::BasicBlock::Create(C_, "wl_pair_done", F_);
    B_.CreateCondBr(both, wide, each, md.createBranchWeights(63, 1));
    B_.SetInsertPoint(wide);
    Value* in16[8];
    for (uint32_t k = 0; k < 8; ++k) in16[k] = a0.in[k]->getType()->isVectorTy() ? concat(a0.in[k], a1.in[k]) : a0.in[k];
    wlRamped_ = a0.ramped;
    std::copy(std::begin(a0.active), std::end(a0.active), wlActive_);
    Value* y16 = waveLiveFrame(op, statePtr(op.state, 0), in16, concat(c0.keep, c1.keep), 16, statePtr(op.state, 1), f0);
    ++res_.wavetablesInline;
    llvm::BasicBlock* wideEnd = B_.GetInsertBlock();
    B_.CreateBr(join);
    B_.SetInsertPoint(each);
    Value* y0 = waveLiveHalf(i, fr, a0, c0, 0);
    Value* y1 = waveLiveHalf(i, fr, a1, c1, 1);
    Value* yEach = concat(y0, y1);
    llvm::BasicBlock* eachEnd = B_.GetInsertBlock();
    B_.CreateBr(join);
    B_.SetInsertPoint(join);
    llvm::PHINode* y = B_.CreatePHI(y16->getType(), 2);
    y->addIncoming(y16, wideEnd);
    y->addIncoming(yEach, eachEnd);
    write(i, 0, y, fr);
  }
  // A group's inputs of a generated Wavetable frame (h: the pair's half; 0 for a group or the global op): the op's
  // inputs at this group's width, a moving ramp's block in place of its pattern; the ramped inputs and whether each one's
  // ramp moves (the kernel takes any mix, dsp::rampsApart: a resting ramp's input is read as the pattern it is).
  struct WlHalf {
    Value* in[8] = {};
    uint32_t ramped = 0;
    Value* active[8] = {};
  };
  WlHalf waveLiveInputs(uint32_t i, const Frame& fr, Value* const* inArg, unsigned h) {
    const g::Op& op = s_.ops[i];
    const auto ins = s_.inputs(op);
    const bool pair = voice_ && vw_ == 16;
    WlHalf a;
    for (uint32_t k = 0; k < 8; ++k) a.in[k] = inArg[k];
    for (uint32_t k = 0; k < 8 && !steady_; ++k) {  // (steady_: every ramp rests, the inputs are patterns)
      const uint32_t r = rampIndexOf(ins[k]);
      if (r == g::kNone) continue;
      a.ramped |= 1u << k;
      Value* act = rampActive(r, h);
      a.active[k] = act;
      // The value the call reads: a moving ramp's block (outside a ramp-mode copy read() gives the pattern).
      if (!rampMode_) a.in[k] = B_.CreateSelect(act, pair ? half(read(s_.ramps[r].out, fr), h) : read(s_.ramps[r].out, fr), a.in[k]);
    }
    return a;
  }
  // The step's checks for one group's frame (kernels_wave_live.cpp wavetableLiveStep): ok (i1) when the frame may run
  // inline; keep (<8 x i1>: the lanes whose rows and output the frame keeps; null: all) and lone (i1: one voice, on
  // lane 0; null: a global op).
  struct WlCheck {
    Value* ok = nullptr;
    Value* keep = nullptr;
    Value* lone = nullptr;
  };
  WlCheck waveLiveCheck(uint32_t i, unsigned h) {
    using St = dsp::WavetableLiveState;
    const g::Op& op = s_.ops[i];
    llvm::Type* i8 = llvm::Type::getInt8Ty(C_);
    Value* sp = statePtr(op.state, h);
    auto at = [&](size_t off) { return B_.CreateConstInBoundsGEP1_64(i8, sp, off); };
    auto ldPtr = [&](size_t off) { return B_.CreateAlignedLoad(ptr_, at(off), llvm::Align(8)); };
    WlCheck c;
    // The slot's entry (FrameTableSlot::acquire) is the one the view describes.
    llvm::LoadInst* entry = B_.CreateAlignedLoad(
        ptr_, B_.CreateConstInBoundsGEP1_64(i8, tabSlot(L_.opInfo[i]), dsp::FrameTableSlot::entryOffset()), llvm::Align(8));
    entry->setAtomic(llvm::AtomicOrdering::Acquire);
    c.ok = B_.CreateICmpEQ(entry, ldPtr(offsetof(St, irEntry)));
    if (voice_) {
      // The step's lane rule: a group with no voice, or a sparse one with a lane that ran and is free now (the kernel
      // clears it), calls it.
      Value* lanes = B_.CreateAnd(B_.CreateAlignedLoad(i32_, tabSlot(h ? L_.runSlotB : L_.runSlot), llvm::Align(4)), c32(0xFFu));
      llvm::Type* v8i = llvm::FixedVectorType::get(i32_, 8);
      Value* primedI = B_.CreateAlignedLoad(v8i, at(offsetof(St, primed)), llvm::Align(32));
      Value* ran = B_.CreateZExt(B_.CreateBitCast(B_.CreateICmpSLT(primedI, llvm::Constant::getNullValue(v8i)), llvm::Type::getInt8Ty(C_)), i32_);
      Value* occupied = B_.CreateUnaryIntrinsic(llvm::Intrinsic::ctpop, lanes);
      Value* sparse = B_.CreateICmpULE(occupied, c32(dsp::kWaveLiveSparseLanes));
      Value* stale = B_.CreateICmpNE(B_.CreateAnd(ran, B_.CreateXor(lanes, c32(0xFFu))), c32(0));
      c.ok = B_.CreateAnd(c.ok, B_.CreateAnd(B_.CreateICmpNE(lanes, c32(0)), B_.CreateNot(B_.CreateAnd(sparse, stale))));
      c.lone = B_.CreateICmpEQ(lanes, c32(1));
      Value* bits = B_.CreateSelect(sparse, lanes, c32(0xFFu));
      llvm::SmallVector<llvm::Constant*, 8> one;
      for (uint32_t l = 0; l < 8; ++l) one.push_back(llvm::ConstantInt::get(i32_, uint64_t{1} << l));
      c.keep = B_.CreateICmpNE(B_.CreateAnd(B_.CreateVectorSplat(8, bits), llvm::ConstantVector::get(one)),
                               llvm::Constant::getNullValue(v8i));
    }
    return c;
  }
  // The shapers' flags of one group's frame (wavetableLiveStep): a param that is 0 now and was 0 before is off — over
  // the op's 8 lanes (a voice op) or lane 0, before this frame changes anything; an audio-rate input is on. Fold, pd,
  // drive, bias (i1 each).
  void waveLiveFlags(const g::Op& op, Value* sp, const WlHalf& a, Value* (&flags)[4]) {
    using St = dsp::WavetableLiveState;
    llvm::Type* i8 = llvm::Type::getInt8Ty(C_);
    const uint32_t spl = op.splMask;
    const uint32_t ctl[4] = {1, 3, 4, 5};  // fold, pd, drive, bias (prevCtl order: warp, fold, sync, pd, drive, bias)
    for (uint32_t q = 0; q < 4; ++q) {
      const uint32_t c = ctl[q], k = 2 + c;
      Value* isSpl = ((spl >> k) & 1u) == 0         ? static_cast<Value*>(B_.getFalse())
                     : ((a.ramped >> k) & 1u) == 0 ? static_cast<Value*>(B_.getTrue())
                                                   : B_.CreateNot(a.active[k]);
      if (auto* kc = llvm::dyn_cast<llvm::ConstantInt>(isSpl); kc && kc->isZero()) {
        flags[q] = B_.getTrue();
        continue;
      }
      const unsigned L = op.lanes == 8 ? 8u : 1u;
      Vx vl(B_, L);
      Value* x = a.in[k];
      Value* p = B_.CreateAlignedLoad(vl.fT(), B_.CreateConstInBoundsGEP1_64(i8, sp, offsetof(St, prevCtl) + c * 32),
                                      llvm::Align(L == 8 ? 32 : 4));
      Value* nz = B_.CreateOr(B_.CreateFCmpUNE(x, llvm::Constant::getNullValue(vl.fT())),
                              B_.CreateFCmpUNE(p, llvm::Constant::getNullValue(vl.fT())));
      if (L == 8) nz = B_.CreateOrReduce(nz);
      flags[q] = B_.CreateOr(B_.CreateNot(isSpl), nz);
    }
  }
  // One group's frame of emitWaveLiveInline: the inline frame when its checks pass, else the step (one call, this
  // group's: h, the pair's half).
  Value* waveLiveHalf(uint32_t i, const Frame& fr, const WlHalf& a, const WlCheck& c, unsigned h) {
    const g::Op& op = s_.ops[i];
    llvm::MDBuilder md(C_);
    const bool pair = voice_ && vw_ == 16;
    wlRamped_ = a.ramped;
    std::copy(std::begin(a.active), std::end(a.active), wlActive_);
    Value* sp = statePtr(op.state, h);
    llvm::BasicBlock* fast = llvm::BasicBlock::Create(C_, "wl_inline", F_);
    llvm::BasicBlock* slow = llvm::BasicBlock::Create(C_, "wl_step", F_);
    llvm::BasicBlock* done = llvm::BasicBlock::Create(C_, "wl_done", F_);
    B_.CreateCondBr(c.ok, fast, slow, md.createBranchWeights(63, 1));
    B_.SetInsertPoint(fast);
    Value* flags[4];
    waveLiveFlags(op, sp, a, flags);
    Value* yFast = nullptr;
    if (c.lone != nullptr) {  // a lone voice on lane 0: the 1-lane form on lane 0 (as the step), else the 8-lane form
      yFast = when(c.lone, [&] { return std::vector<Value*>{waveLiveFrame(op, sp, a.in, nullptr, 1, nullptr, flags)}; },
                   [&] { return std::vector<Value*>{waveLiveFrame(op, sp, a.in, c.keep, 8, nullptr, flags)}; })[0];
    } else {
      yFast = waveLiveFrame(op, sp, a.in, c.keep, fr.w, nullptr, flags);
    }
    llvm::BasicBlock* fastEnd = B_.GetInsertBlock();
    B_.CreateBr(done);
    B_.SetInsertPoint(slow);
    callWhich_ = 2;
    if (pair) emitCallHalf(i, fr.t, c32(1), h);  // (this group's step; the other group's frame is its own)
    else emitCall(i, fr.t, c32(1));
    callWhich_ = 0;
    const g::Operand& o = s_.outputsOf(op)[0];
    Value* ySlow = pair ? B_.CreateAlignedLoad(llvm::FixedVectorType::get(f32_, 8), voicePtr(o, fr.t, h, B_), voiceAlign(o))
                        : loadBlk(o, Frame{fr.t, fr.w, nullptr, fr.hoist, fr.mask});
    llvm::BasicBlock* slowEnd = B_.GetInsertBlock();
    B_.CreateBr(done);
    B_.SetInsertPoint(done);
    llvm::PHINode* y = B_.CreatePHI(ySlow->getType(), 2);
    y->addIncoming(yFast, fastEnd);
    y->addIncoming(ySlow, slowEnd);
    ++res_.wavetablesInline;
    return y;
  }

  // One frame of liveRun<S, M, kCorr, 1> at width W (8: the group's lanes, S8; 1: lane 0, S1) on the state at sp, the
  // inputs in[0..8) at this frame; keep: the lanes to keep (W = 8; null: all); flagsIn: the shapers' flags
  // (waveLiveFlags). Returns the output.
  // SW.J5: W = 16 is a voice pair's two groups at once (sp: the first group's state, sp1: the second's; lanes 8–15 are
  // the second group's): every row is the two groups' rows side by side, the view (the same slot entry, prepared alike)
  // the first group's, and what the 8-lane frame decides over its lanes (a `when` on any lane) is decided per group —
  // both groups run the branch when either needs it, and a group that would not have keeps its other values (a select
  // per group), so each group's lanes get exactly the bits of its own 8-lane frame. The caller makes sure both groups
  // agree on the flags and the moving ramps.
  // In a loop slice (slice_ != 0; W = kSliceFrames · slice_ lanes, frame by frame) it is kSliceFrames frames of the group
  // at once: a row "of the previous frame" is the state's row, then the slice's own frames before the last; what the
  // 8-lane frame decides over its lanes is decided per frame; nothing is stored here (state rows go to sliceStates_,
  // the last frame's), a correction event in any frame leaves the slice (sliceBail_), and the return value is null: the
  // frames' outputs are in the ring already (waveLiveSliceOut).
  Value* waveLiveFrame(const g::Op& op, Value* sp, Value* const* in, Value* keep, unsigned W, Value* sp1, Value* const* flagsIn) {
    using St = dsp::WavetableLiveState;
    namespace fm = pq::detail::fm;
    llvm::Type* i8 = llvm::Type::getInt8Ty(C_);
    Vx v(B_, W);
    IrScope scope(v);
    const bool two = W == 16;
    const unsigned L = slice_;  // (0: one frame)
    llvm::Type* f8 = llvm::FixedVectorType::get(f32_, 8);
    const auto ins = s_.inputs(op);
    const uint32_t spl = op.splMask;
    // Input k read as a pattern (i1): its Spl bit, unless a ramp of the op moves (then a ramped input is a block).
    auto splOf = [&](uint32_t k) -> Value* {
      if (((spl >> k) & 1u) == 0) return B_.getFalse();
      if (((wlRamped_ >> k) & 1u) == 0) return B_.getTrue();
      return B_.CreateNot(wlActive_[k]);
    };
    const float modeF = s_.constants[ins[8].index].value;
    const uint32_t mode = modeF >= 1.5f ? 2u : modeF >= 0.5f ? 1u : 0u;  // (kernels_wave_live.cpp liveVariant)
    const bool corr = s_.constants[ins[9].index].value != 0.0f;
    const bool bend = mode == 0, mirror = mode == 1;  // (else Pulse width)
    const unsigned al = W >= 8 ? 32u : 4u;
    auto at = [&](size_t off) { return B_.CreateConstInBoundsGEP1_64(i8, sp, off); };
    auto at1 = [&](size_t off) { return B_.CreateConstInBoundsGEP1_64(i8, sp1, off); };
    // A row (two: the groups' rows at p and p1).
    auto rowAt2 = [&](Value* p, Value* p1) -> Value* {
      if (!two) return B_.CreateAlignedLoad(v.fT(), p, llvm::Align(al));
      return concat(B_.CreateAlignedLoad(f8, p, llvm::Align(32)), B_.CreateAlignedLoad(f8, p1, llvm::Align(32)));
    };
    // A state row (in a slice: every frame reads the same one).
    auto row = [&](size_t off) { return L != 0 ? sliceRepeat(stateRow(sp, off)) : rowAt2(at(off), two ? at1(off) : nullptr); };
    // The previous frame's row of a value that is `cur` in this frame.
    auto prev = [&](size_t off, Value* cur) { return L != 0 ? sliceShift(stateRow(sp, off), cur) : row(off); };
    auto ldPtr = [&](size_t off) { return B_.CreateAlignedLoad(ptr_, at(off), llvm::Align(8)); };
    auto store2 = [&](Value* x, Value* p, Value* p1) {
      if (!two) {
        B_.CreateAlignedStore(x, p, llvm::Align(al));
        return;
      }
      B_.CreateAlignedStore(half(x, 0), p, llvm::Align(32));
      B_.CreateAlignedStore(half(x, 1), p1, llvm::Align(32));
    };
    // A row's store: the kept lanes only.
    auto putAt2 = [&](Value* p, Value* p1, Value* x) {
      if (keep != nullptr) x = B_.CreateSelect(keep, x, rowAt2(p, p1));
      store2(x, p, p1);
    };
    auto put = [&](size_t off, Value* x) {
      if (L != 0) sliceStates_.push_back({at(off), sliceFrame(x, kSliceFrames - 1), keep});
      else putAt2(at(off), two ? at1(off) : nullptr, x);
    };
    auto any = [&](Value* m) -> Value* {
      if (W == 1) return v.pred(m);
      return B_.CreateOrReduce(v.pred(m));
    };
    // (W = 16) per group: <16 x i1>, each group's lanes all set when any of its lanes is.
    auto anyEach = [&](Value* m) -> Value* {
      Value* p = v.pred(m);
      Value* g0 = B_.CreateOrReduce(half(p, 0));
      Value* g1 = B_.CreateOrReduce(half(p, 1));
      return concat(B_.CreateVectorSplat(8, g0), B_.CreateVectorSplat(8, g1));
    };
    // when(any(m), then, other) with values only (no stores in either): a pair's group that would not take `then`
    // keeps `other`'s values.
    auto whenAny = [&](Value* m, auto&& then, auto&& other) -> std::vector<Value*> {
      if (!two && L == 0) return when(any(m), then, other);
      Value* each = L != 0 ? sliceAnyEach(v.pred(m)) : anyEach(m);
      return when(any(m), [&] {
        std::vector<Value*> t = then();
        std::vector<Value*> o = other();
        for (size_t k = 0; k < t.size(); ++k) t[k] = B_.CreateSelect(each, t[k], o[k]);
        return t;
      }, other);
    };
    auto splatS = [&](Value* s) { return W == 1 ? s : B_.CreateVectorSplat(W, s); };
    // An 8-lane input's value at this width (W = 1: lane 0).
    auto lane = [&](Value* x) { return W == 1 && x->getType()->isVectorTy() ? B_.CreateExtractElement(x, uint64_t{0}) : x; };
    // S1 / S8 exactExp / exactTanh: SVML's 8-wide function (S1: on lane 0 of a wide register; a pair: per group).
    auto exact8 = [&](rt::Exact e, Value* x) -> Value* {
      if (W != 1) return exact(e, x, nullptr, W);
      Value* r = exact(e, B_.CreateVectorSplat(8, x), nullptr, 8);
      return B_.CreateExtractElement(r, uint64_t{0});
    };
    auto gather8 = [&](Value* base, Value* idx) -> Value* {
      llvm::Function* g = llvm::Intrinsic::getOrInsertDeclaration(&M_, llvm::Intrinsic::x86_avx2_gather_d_ps_256);
      return B_.CreateCall(g, {llvm::Constant::getNullValue(f8), base, idx, Vx(B_, 8).ones(), B_.getInt8(4)});
    };
    auto gatherF = [&](Value* base, Value* idx) -> Value* {
      if (W == 1) return B_.CreateAlignedLoad(f32_, B_.CreateInBoundsGEP(f32_, base, B_.CreateSExt(idx, i64_)), llvm::Align(4));
      if (two) return concat(gather8(base, half(idx, 0)), gather8(base, half(idx, 1)));
      if (W == 4) {
        Value* q[4];
        for (unsigned k = 0; k < 4; ++k)
          q[k] = B_.CreateAlignedLoad(f32_, B_.CreateInBoundsGEP(f32_, base, B_.CreateSExt(v.part(idx, k, 1), i64_)), llvm::Align(4));
        return v.join(q, 4);
      }
      if (W == 32) {
        Value* q[4];
        for (unsigned k = 0; k < 4; ++k) q[k] = gather8(base, v.part(idx, 8 * k, 8));
        return v.join(q, 4);
      }
      return gather8(base, idx);
    };
    auto gatherU = [&](Value* base, Value* idx) { return v.asI(gatherF(base, idx)); };

    Value* phi = lane(in[0]);
    Value* pos = lane(in[1]);
    Value* ctlIn[6];  // warp, fold, sync, pd, drive, bias (WavetableLiveState::prevCtl order; inputs 2..7)
    for (uint32_t c = 0; c < 6; ++c) ctlIn[c] = lane(in[2 + c]);
    enum : uint32_t { kWarp, kFold, kSync, kPd, kDrive, kBias };
    auto prevCtlOff = [](uint32_t c) { return offsetof(St, prevCtl) + c * 32; };

    // The shapers' flags (waveLiveFlags: computed before this frame changes anything).
    Value* foldOn = flagsIn[0];
    Value* pdOn = flagsIn[1];
    Value* driveOn = flagsIn[2];
    Value* biasOn = flagsIn[3];

    Value* data = ldPtr(offsetof(St, irData));
    Value* bTop = ldPtr(offsetof(St, irBucketTop));
    Value* bInv = ldPtr(offsetof(St, irBucketInv));
    Value* bInfo = ldPtr(offsetof(St, irBucketInfo));
    Value* bRich = ldPtr(offsetof(St, irBucketRich));
    Value* osF = splatS(B_.CreateAlignedLoad(f32_, at(offsetof(St, irOs)), llvm::Align(4)));

    // ---- frame_table_ops.h / frame_table_simd.h ----
    auto levelBucket = [&](Value* x) {
      x = v.max(x, v.zero());
      Value* key = v.subi(v.srai(v.asI(x), 16), v.ci(static_cast<int32_t>(dsp::kFrameLevelBucketBase)));
      return v.mini(v.maxi(key, v.ci(0)), v.ci(static_cast<int32_t>(dsp::kFrameLevelBuckets) - 1));
    };
    struct Lv { Value *info, *rich, *w; };
    auto levelsFor = [&](Value* speed) {
      Value* b = levelBucket(speed);
      Value* s = v.max(speed, v.zero());
      Value* top = gatherF(bTop, b);
      Value* inv = gatherF(bInv, b);
      Value* w = v.min(v.max(v.mul(v.sub(top, s), inv), v.zero()), v.cf(1.0f));
      return Lv{gatherU(bInfo, b), gatherU(bRich, b), w};
    };
    struct Pick { Value *off, *step, *w, *moving; };
    auto pickFrames = [&](Value* u) {
      Value* uu = v.min(v.max(u, v.zero()), v.cf(1.0f));
      Value* fm1 = splatS(B_.CreateAlignedLoad(f32_, at(offsetof(St, irFramesMinus1)), llvm::Align(4)));
      Value* fp = v.mul(uu, fm1);
      Value* err = v.fma(uu, fm1, v.neg(fp));
      Value* kf = v.floor(fp);
      Value* wf = v.add(v.sub(fp, kf), err);
      Value* hi = v.ge(wf, v.cf(1.0f - dsp::kFramePositionSnap));
      kf = v.select(hi, v.add(kf, v.cf(1.0f)), kf);
      wf = v.band(v.bnot(v.bor(hi, v.le(wf, v.cf(dsp::kFramePositionSnap)))), wf);
      Value* k = v.truncToInt(kf);
      Value* stride = splatS(B_.CreateAlignedLoad(i32_, at(offsetof(St, irFrameStride)), llvm::Align(4)));
      Value* moving = v.ne(wf, v.zero());
      return Pick{v.muli(k, stride), v.andi(v.asI(moving), stride), wf, moving};
    };
    // Rows y_{−2} … y_3 at data + idx (frame_table_simd.h rows6: the same values, loaded the same way).
    auto rows8 = [&](Value* idx, Value* (&r)[6]) {
      if (W == 1) {
        Value* p = B_.CreateInBoundsGEP(f32_, data, B_.CreateSExt(idx, i64_));
        for (int q = 0; q < 6; ++q)
          r[q] = B_.CreateAlignedLoad(f32_, B_.CreateConstInBoundsGEP1_64(f32_, p, static_cast<uint64_t>(q)), llvm::Align(4));
        return;
      }
      llvm::Type* v4 = llvm::FixedVectorType::get(f32_, 4);
      Value* a[4];
      Value* b[4];
      for (int m = 0; m < 4; ++m) {
        Value* lo = B_.CreateInBoundsGEP(f32_, data, B_.CreateSExt(B_.CreateExtractElement(idx, static_cast<uint64_t>(m)), i64_));
        Value* hi = B_.CreateInBoundsGEP(f32_, data, B_.CreateSExt(B_.CreateExtractElement(idx, static_cast<uint64_t>(m + 4)), i64_));
        auto l4 = [&](Value* p, uint64_t o) { return B_.CreateAlignedLoad(v4, B_.CreateConstInBoundsGEP1_64(f32_, p, o), llvm::Align(4)); };
        a[m] = B_.CreateShuffleVector(l4(lo, 0), l4(hi, 0), {0, 1, 2, 3, 4, 5, 6, 7});
        b[m] = B_.CreateShuffleVector(l4(lo, 4), l4(hi, 4), {0, 1, 2, 3, 4, 5, 6, 7});
      }
      auto unpLo = [&](Value* x, Value* y) { return B_.CreateShuffleVector(x, y, {0, 8, 1, 9, 4, 12, 5, 13}); };
      auto unpHi = [&](Value* x, Value* y) { return B_.CreateShuffleVector(x, y, {2, 10, 3, 11, 6, 14, 7, 15}); };
      auto shLo = [&](Value* x, Value* y) { return B_.CreateShuffleVector(x, y, {0, 1, 8, 9, 4, 5, 12, 13}); };
      auto shHi = [&](Value* x, Value* y) { return B_.CreateShuffleVector(x, y, {2, 3, 10, 11, 6, 7, 14, 15}); };
      Value* t0 = unpLo(a[0], a[1]);
      Value* t1 = unpLo(a[2], a[3]);
      Value* t2 = unpHi(a[0], a[1]);
      Value* t3 = unpHi(a[2], a[3]);
      r[0] = shLo(t0, t1);
      r[1] = shHi(t0, t1);
      r[2] = shLo(t2, t3);
      r[3] = shHi(t2, t3);
      Value* u0 = unpLo(b[0], b[1]);
      Value* u1 = unpLo(b[2], b[3]);
      r[4] = shLo(u0, u1);
      r[5] = shHi(u0, u1);
    };
    auto rows6 = [&](Value* idx, Value* (&r)[6]) {
      if (W == 4) {  // (four rows of six: a 4 × 4 transpose and the last two columns)
        llvm::Type* v4 = llvm::FixedVectorType::get(f32_, 4);
        llvm::Type* v2 = llvm::FixedVectorType::get(f32_, 2);
        Value* a[4];
        Value* b[4];
        for (unsigned m = 0; m < 4; ++m) {
          Value* p = B_.CreateInBoundsGEP(f32_, data, B_.CreateSExt(v.part(idx, m, 1), i64_));
          a[m] = B_.CreateAlignedLoad(v4, p, llvm::Align(4));
          b[m] = B_.CreateAlignedLoad(v2, B_.CreateConstInBoundsGEP1_64(f32_, p, 4), llvm::Align(4));
        }
        Value* t0 = B_.CreateShuffleVector(a[0], a[1], {0, 4, 1, 5});
        Value* t1 = B_.CreateShuffleVector(a[2], a[3], {0, 4, 1, 5});
        Value* t2 = B_.CreateShuffleVector(a[0], a[1], {2, 6, 3, 7});
        Value* t3 = B_.CreateShuffleVector(a[2], a[3], {2, 6, 3, 7});
        r[0] = B_.CreateShuffleVector(t0, t1, {0, 1, 4, 5});
        r[1] = B_.CreateShuffleVector(t0, t1, {2, 3, 6, 7});
        r[2] = B_.CreateShuffleVector(t2, t3, {0, 1, 4, 5});
        r[3] = B_.CreateShuffleVector(t2, t3, {2, 3, 6, 7});
        Value* u0 = B_.CreateShuffleVector(b[0], b[1], {0, 2, 1, 3});
        Value* u1 = B_.CreateShuffleVector(b[2], b[3], {0, 2, 1, 3});
        r[4] = B_.CreateShuffleVector(u0, u1, {0, 1, 4, 5});
        r[5] = B_.CreateShuffleVector(u0, u1, {2, 3, 6, 7});
        return;
      }
      if (W == 32) {
        Value* q[6][4];
        for (unsigned k = 0; k < 4; ++k) {
          Value* one[6];
          rows8(v.part(idx, 8 * k, 8), one);
          for (int n = 0; n < 6; ++n) q[n][k] = one[n];
        }
        for (int n = 0; n < 6; ++n) r[n] = v.join(q[n], 4);
        return;
      }
      if (!two) return rows8(idx, r);
      Value* a[6];  // (a pair: each group's 8 lanes' rows)
      Value* b[6];
      rows8(half(idx, 0), a);
      rows8(half(idx, 1), b);
      for (int q = 0; q < 6; ++q) r[q] = concat(a[q], b[q]);
    };
    auto poly6 = [&](Value* const (&r)[6], Value* x) {
      Value* e0 = v.add(r[2], r[3]);
      Value* o0 = v.sub(r[2], r[3]);
      Value* e1 = v.add(r[1], r[4]);
      Value* o1 = v.sub(r[1], r[4]);
      Value* e2 = v.add(r[0], r[5]);
      Value* o2 = v.sub(r[0], r[5]);
      Value* z = v.sub(x, v.cf(0.5f));
      auto coef = [&](int n, Value* a0, Value* a1, Value* a2) {
        return v.fma(v.cf(dsp::kFrameInterp[2][n]), a2, v.fma(v.cf(dsp::kFrameInterp[1][n]), a1, v.mul(v.cf(dsp::kFrameInterp[0][n]), a0)));
      };
      Value* acc = coef(5, o0, o1, o2);
      acc = v.fma(acc, z, coef(4, e0, e1, e2));
      acc = v.fma(acc, z, coef(3, o0, o1, o2));
      acc = v.fma(acc, z, coef(2, e0, e1, e2));
      acc = v.fma(acc, z, coef(1, o0, o1, o2));
      return v.fma(acc, z, coef(0, e0, e1, e2));
    };
    // readAt: splitPhase, the rows (blended between frames when the pick blends), the polynomial.
    auto readAt = [&](Value* info, Value* p, const Pick& pk) {
      Value* off = v.andi(info, v.ci(static_cast<int32_t>((1u << dsp::kFrameInfoOffsetBits) - 1)));
      Value* len = v.toFloat(v.srli(info, static_cast<int>(dsp::kFrameInfoOffsetBits)));
      Value* f = v.max(v.sub(p, v.floor(p)), v.zero());
      Value* ps = v.mul(f, len);
      Value* err = v.fma(f, len, v.neg(ps));
      Value* fi = v.truncToInt(ps);
      Value* x = v.add(v.sub(ps, v.toFloat(fi)), err);
      Value* idx = v.addi(v.addi(off, pk.off), v.subi(fi, v.ci(2)));
      Value* r[6];
      rows6(idx, r);
      std::vector<Value*> rr(r, r + 6);
      rr = whenAny(pk.moving, [&] {
        Value* q[6];
        rows6(v.addi(idx, pk.step), q);
        std::vector<Value*> o(6);
        for (int k = 0; k < 6; ++k) o[k] = v.fma(pk.w, v.sub(q[k], r[k]), r[k]);
        return o;
      }, [&] { return rr; });
      Value* const rs[6] = {rr[0], rr[1], rr[2], rr[3], rr[4], rr[5]};
      return poly6(rs, x);
    };
    auto readPair = [&](const Lv& lv, Value* p, const Pick& pk) {
      Value* r0 = readAt(lv.info, p, pk);
      return whenAny(v.gt(lv.w, v.zero()), [&] {
        Value* vr = readAt(lv.rich, p, pk);
        return std::vector<Value*>{v.fma(lv.w, v.sub(vr, r0), r0)};
      }, [&] { return std::vector<Value*>{r0}; })[0];
    };
    // ---- kernels_wave_live.cpp ----
    const float invPi = static_cast<float>(1.0 / std::numbers::pi);
    // The value stage (valueStageS with the flags).
    auto valueStage = [&](Value* val, Value* theta, Value* g, Value* bias) {
      std::vector<Value*> bent = when(biasOn, [&] {
        Value* norm = v.div(v.cf(1.0f), v.fma(v.abs(bias), v.cf(0.5f), v.cf(1.0f)));
        return std::vector<Value*>{v.mul(v.fma(bias, v.fma(val, val, v.cf(-0.5f)), val), norm),
                                   v.mul(v.mul(bias, v.cf(-0.5f)), norm)};
      }, [&] { return std::vector<Value*>{val, v.zero()}; });
      // the wave (folded), the fold's value at the bias alone, the drive's centre
      std::vector<Value*> f = when(foldOn, [&] {
        Value* soft = v.lt(theta, v.cf(static_cast<float>(0.5 * std::numbers::pi)));
        Value* norm = v.select(soft, v.div(v.cf(1.0f), fm::sinPi<IrS>(v.mul(theta, v.cf(invPi)))), v.cf(1.0f));
        Value* off = v.eq(theta, v.zero());
        auto fold = [&](Value* u) {
          return v.select(off, u, v.mul(fm::sinPi<IrS>(v.mul(v.mul(theta, u), v.cf(invPi))), norm));
        };
        return when(biasOn, [&] {
          Value* p = fold(v.add(bent[0], bias));
          Value* offset = fold(bias);
          Value* centre = when(driveOn, [&] { return std::vector<Value*>{fold(v.add(bent[1], bias))}; },
                               [&] { return std::vector<Value*>{bent[1]}; })[0];
          return std::vector<Value*>{p, offset, centre, v.sub(p, offset)};
        }, [&] {
          Value* p = fold(bent[0]);
          return std::vector<Value*>{p, v.zero(), bent[1], p};
        });
      }, [&] { return std::vector<Value*>{bent[0], v.zero(), bent[1], bent[0]}; });
      return when(driveOn, [&] {
        Value* off = v.eq(g, v.zero());
        Value* gs = v.select(off, v.cf(1.0f), g);
        Value* g2 = v.mul(gs, gs);
        Value* k = v.div(v.sqrt(v.fma(g2, v.cf(0.5f), v.cf(1.0f))), gs);
        Value* y = when(biasOn, [&] {
          Value* rest = v.div(v.sub(f[2], f[1]), v.sqrt(v.add(g2, v.cf(1.0f))));
          return std::vector<Value*>{v.fma(exact8(rt::Exact::Tanh, v.mul(g, v.sub(f[0], f[2]))), k, rest)};
        }, [&] { return std::vector<Value*>{v.mul(exact8(rt::Exact::Tanh, v.mul(g, f[0])), k)}; })[0];
        return std::vector<Value*>{v.select(off, f[3], y)};
      }, [&] { return std::vector<Value*>{f[3]}; })[0];
    };
    auto pdTap = [&](Value* a, Value* pd, Value** slope, Value** dadp) {
      constexpr float k2Pi = static_cast<float>(2.0 * std::numbers::pi);
      Value* h = v.add(a, a);
      Value* sn = fm::sinPi<IrS>(h);
      Value* cs = fm::sinPi<IrS>(v.add(h, v.cf(0.5f)));
      *slope = v.fma(pd, cs, v.cf(1.0f));
      Value* d = v.mul(sn, v.cf(1.0f / k2Pi));
      if (dadp != nullptr) *dadp = d;
      return v.fma(pd, d, a);
    };
    auto control = [&](uint32_t c, Value* primed, float lo, float hi) {
      Value* x = ctlIn[c];
      Value* isSpl = splOf(2 + c);
      if (auto* k = llvm::dyn_cast<llvm::ConstantInt>(isSpl); !(k && k->isZero())) {
        // liveRun's prologue (the ramp's start: a lane without a previous sample starts from its value), then the ramp
        // at rampT = (f0 + f + 1) / total = 1.
        Value* pv = v.select(primed, prev(prevCtlOff(c), x), x);
        Value* r = v.select(primed, v.fma(v.sub(x, pv), v.cf(1.0f), pv), x);
        x = B_.CreateSelect(isSpl, r, x);
      }
      return v.min(v.max(x, v.cf(lo)), v.cf(hi));
    };

    Value* primed = prev(offsetof(St, primed), v.ones());
    Value* bendC = nullptr;
    Value* bendWarp = nullptr;
    if (bend) {
      bendC = row(offsetof(St, bendC));
      bendWarp = v.select(v.ne(bendC, v.zero()), row(offsetof(St, bendW)), v.cbits(0x7FC00000u));
    }
    Pick pk = pickFrames(pos);  // (Spl or not: this frame's position)
    Value* half = v.cf(0.5f);
    Value* prevPhi = prev(offsetof(St, prevPhase), phi);
    Value* warp = control(kWarp, primed, -1.0f, 1.0f);
    Value* sync = control(kSync, primed, 0.0f, 1.0f);
    Value* dl0 = v.sub(phi, prevPhi);
    Value* dl = v.max(v.abs(v.sub(dl0, v.round(dl0))), v.zero());
    Value* inc = v.min(dl, prev(offsetof(St, prevDelta), dl));
    put(offsetof(St, prevDelta), dl);
    Value* d0 = v.sub(phi, prevPhi);
    Value* dir = v.select(v.lt(v.sub(d0, v.round(d0)), v.zero()), v.cf(-1.0f), v.cf(1.0f));
    Value* incDir = v.mul(inc, dir);
    Value* s = v.fma(sync, v.cf(static_cast<float>(dsp::kSyncMaxRatio - 1.0)), v.cf(1.0f));
    Value* prod = v.mul(phi, s);
    Value* perr = v.fma(phi, s, v.neg(prod));
    Value* sub = v.floor(prod);
    Value* psi = v.add(v.sub(prod, sub), perr);
    Value* fl = v.floor(psi);
    sub = v.add(sub, fl);
    psi = v.sub(psi, fl);
    Value* ta = psi;
    Value* tb = psi;
    Value* mix = v.zero();
    Value* slopeA = v.cf(1.0f);
    Value* dadw = v.zero();
    const float kPwSlope = static_cast<float>(-(0.5 - dsp::kPulseMinWidth));
    if (bend) {
      std::vector<Value*> bc = whenAny(v.ne(warp, bendWarp), [&] {
        return std::vector<Value*>{warp, exact8(rt::Exact::Exp, v.mul(warp, v.cf(static_cast<float>(-2.0 * std::numbers::ln2))))};
      }, [&] { return std::vector<Value*>{bendWarp, bendC}; });
      bendWarp = bc[0];
      bendC = bc[1];
      Value* c = bendC;
      Value* den = v.fma(v.sub(v.cf(1.0f), c), psi, c);
      ta = v.div(psi, den);
      slopeA = v.div(c, v.mul(den, den));
      dadw = v.mul(v.mul(v.cf(static_cast<float>(2.0 * std::numbers::ln2)), slopeA), v.mul(psi, v.sub(v.cf(1.0f), psi)));
    } else if (mirror) {
      Value* lo = v.lt(psi, half);
      Value* fwd = v.bnot(v.bxor(lo, v.gt(warp, v.zero())));
      tb = v.select(fwd, psi, v.sub(v.cf(1.0f), psi));
      mix = v.abs(warp);
    } else {
      Value* pw = v.fma(warp, v.cf(kPwSlope), half);
      Value* lo = v.lt(psi, pw);
      slopeA = v.select(lo, v.div(half, pw), v.div(half, v.sub(v.cf(1.0f), pw)));
      ta = v.select(lo, v.mul(psi, slopeA), v.fma(v.sub(psi, pw), slopeA, half));
      Value* dadpw = v.select(lo, v.neg(v.mul(v.mul(psi, slopeA), v.mul(slopeA, v.cf(2.0f)))),
                              v.mul(v.sub(psi, v.cf(1.0f)), v.mul(v.mul(slopeA, slopeA), v.cf(2.0f))));
      dadw = v.mul(dadpw, v.cf(kPwSlope));
    }
    // Phase distortion (pdOn): pd, the taps, their slopes, ∂a/∂pd and Δpd; prevP ← pd (0 while off).
    std::vector<Value*> pdv = when(pdOn, [&] {
      Value* pd = control(kPd, primed, -1.0f, 1.0f);
      Value* g = nullptr;
      Value* dadp = nullptr;
      Value* sB = v.cf(1.0f);
      Value* ta2 = pdTap(ta, pd, &g, &dadp);
      Value* tb2 = tb;
      if (mirror) tb2 = pdTap(tb, pd, &sB, nullptr);
      Value* dP = v.select(primed, v.sub(pd, prev(offsetof(St, prevP), pd)), v.zero());
      return std::vector<Value*>{pd, ta2, v.mul(slopeA, g), v.mul(dadw, g), tb2, sB, dadp, dP};
    }, [&] {
      return std::vector<Value*>{v.zero(), ta, slopeA, dadw, tb, v.cf(1.0f), v.zero(), v.zero()};
    });
    Value* pd = pdv[0];
    put(offsetof(St, prevP), pd);
    ta = pdv[1];
    slopeA = pdv[2];
    dadw = pdv[3];
    tb = pdv[4];
    Value* slopeB = pdv[5];
    Value* dadp = pdv[6];
    Value* dP = pdv[7];
    Value* dS = v.select(primed, v.sub(s, prev(offsetof(St, prevS), s)), v.zero());
    Value* dW = v.select(primed, v.sub(warp, prev(offsetof(St, prevW), warp)), v.zero());
    put(offsetof(St, prevS), s);
    put(offsetof(St, prevW), warp);
    // The lanes with a correction event in this frame (a wrap, a sync segment, a warp corner).
    auto events = [&](Value* wrapped) {
      Value* ev = v.bor(wrapped, v.band(primed, v.ne(sub, prev(offsetof(St, prevSub), sub))));
      if (!bend) {
        Value* prevPsi = prev(offsetof(St, prevPsi), psi);
        Value* k = mirror ? half : v.fma(warp, v.cf(kPwSlope), half);
        Value* on = mirror ? v.ne(mix, v.zero()) : v.ne(warp, v.zero());
        ev = v.bor(ev, v.band(v.band(primed, on), v.bor(v.band(v.lt(prevPsi, k), v.ge(psi, k)), v.band(v.ge(prevPsi, k), v.lt(psi, k)))));
        if (mirror) ev = v.bor(ev, v.band(primed, v.bxor(v.gt(warp, v.zero()), v.gt(v.sub(warp, dW), v.zero()))));
      }
      if (keep != nullptr) {  // (a free lane's events: none)
        Value* kept = L != 0 ? sliceRepeat(keep) : keep;
        ev = v.band(ev, v.asF(B_.CreateSExt(kept, v.iT())));
      }
      return ev;
    };
    if (L != 0) {  // an event writes corrections into the outputs this slice has read already: the frames one by one
      llvm::BasicBlock* quiet = llvm::BasicBlock::Create(C_, "wl_quiet", F_);
      B_.CreateCondBr(any(events(v.band(primed, v.gt(v.abs(d0), half)))), sliceBail_, quiet, llvm::MDBuilder(C_).createBranchWeights(1, 63));
      B_.SetInsertPoint(quiet);
    }
    Value* rate = v.fma(phi, dS, v.mul(incDir, s));
    Value* fold = v.zero();
    Value* theta = v.zero();
    Value* drive = v.zero();
    Value* gain = v.zero();
    Value* bias = v.zero();
    Value* lvScale = v.cf(static_cast<float>(dsp::kLiveBandScale));
    {
      std::vector<Value*> f = when(foldOn, [&] {
        Value* x = control(kFold, primed, 0.0f, 1.0f);
        return std::vector<Value*>{x, v.mul(x, v.cf(static_cast<float>(dsp::kFoldMaxTheta)))};
      }, [&] { return std::vector<Value*>{v.zero(), v.zero()}; });
      fold = f[0];
      theta = f[1];
      std::vector<Value*> d = when(driveOn, [&] {
        Value* x = control(kDrive, primed, 0.0f, 1.0f);
        return std::vector<Value*>{x, v.mul(x, v.cf(static_cast<float>(dsp::kDriveMaxGain)))};
      }, [&] { return std::vector<Value*>{v.zero(), v.zero()}; });
      drive = d[0];
      gain = d[1];
      bias = when(biasOn, [&] { return std::vector<Value*>{control(kBias, primed, -1.0f, 1.0f)}; },
                  [&] { return std::vector<Value*>{v.zero()}; })[0];
      Value* anyOn = B_.CreateOr(foldOn, B_.CreateOr(driveOn, biasOn));
      lvScale = when(anyOn, [&] {
        Value* b1 = v.add(v.cf(1.0f), v.abs(bias));
        return std::vector<Value*>{v.mul(lvScale, v.mul(v.mul(v.fma(theta, b1, v.cf(1.0f)), v.add(v.cf(1.0f), gain)), b1))};
      }, [&] { return std::vector<Value*>{lvScale}; })[0];
    }
    Value* incRep = gatherF(bTop, levelBucket(v.mul(inc, osF)));
    Value* rateRep = v.fma(v.mul(phi, dS), osF, v.mul(v.mul(incRep, dir), s));
    Value* speedA = v.mul(v.abs(v.fma(v.fma(dadw, dW, v.mul(dadp, dP)), osF, v.mul(rateRep, slopeA))), lvScale);
    const Lv lvA = levelsFor(speedA);
    Value* val = readPair(lvA, ta, pk);
    Value* speedB = v.zero();
    if (mirror) {
      speedB = v.mul(v.abs(v.mul(rateRep, slopeB)), lvScale);
      val = whenAny(v.ne(mix, v.zero()), [&] {
        Value* vb = readPair(levelsFor(speedB), tb, pk);
        return std::vector<Value*>{v.fma(mix, v.sub(vb, val), val)};
      }, [&] { return std::vector<Value*>{val}; })[0];
    }
    Value* y = valueStage(val, theta, gain, bias);
    Value* out = y;
    if (L != 0) {
      waveLiveSliceRing(sp, y, keep);
      put(offsetof(St, prevSub), sub);
      put(offsetof(St, prevSpA), speedA);
      put(offsetof(St, prevSpB), speedB);
    } else if (corr) {
      // (a pair: each group's ring position, rows and events)
      Value* ringPosP = at(offsetof(St, ringPos));
      Value* ringPos = B_.CreateAlignedLoad(i32_, ringPosP, llvm::Align(4));
      Value* ringPosP1 = two ? at1(offsetof(St, ringPos)) : nullptr;
      Value* ringPos1 = two ? B_.CreateAlignedLoad(i32_, ringPosP1, llvm::Align(4)) : nullptr;
      auto ringRow = [&](Value* base, Value* slot) {
        return B_.CreateInBoundsGEP(i8, base, B_.CreateMul(B_.CreateZExt(slot, i64_), c64(32)));
      };
      Value* slotP = ringRow(at(offsetof(St, ring)), ringPos);
      Value* slotP1 = two ? ringRow(at1(offsetof(St, ring)), ringPos1) : nullptr;
      putAt2(slotP, slotP1, v.add(rowAt2(slotP, slotP1), y));
      Value* wrapped = v.band(primed, v.gt(v.abs(d0), half));
      Value* ev = events(wrapped);
      llvm::BasicBlock* evB = llvm::BasicBlock::Create(C_, "wl_events", F_);
      llvm::BasicBlock* evDone = llvm::BasicBlock::Create(C_, "wl_events_done", F_);
      llvm::MDBuilder md(C_);
      B_.CreateCondBr(any(ev), evB, evDone, md.createBranchWeights(1, 63));
      B_.SetInsertPoint(evB);
      Value* prevPsiEv = row(offsetof(St, prevPsi));
      Value* prevSpAEv = row(offsetof(St, prevSpA));
      Value* prevSpBEv = row(offsetof(St, prevSpB));
      for (unsigned h = 0; h < (two ? 2u : 1u); ++h) {
        llvm::BasicBlock* gB = nullptr;
        llvm::BasicBlock* gDone = nullptr;
        Value* evH = two ? this->half(v.pred(ev), h) : nullptr;
        if (two) {  // this group's events, if it has any
          gB = llvm::BasicBlock::Create(C_, "wl_group_events", F_);
          gDone = llvm::BasicBlock::Create(C_, "wl_group_events_done", F_);
          B_.CreateCondBr(B_.CreateOrReduce(evH), gB, gDone);
          B_.SetInsertPoint(gB);
        }
        Value* buf = evBuf();
        auto putEv = [&](uint32_t r, Value* x) {
          if (two) x = this->half(x, h);
          B_.CreateAlignedStore(x, B_.CreateConstInBoundsGEP1_64(i8, buf, r * 32u), llvm::Align(W >= 8 ? 32 : 4));
        };
        putEv(dsp::kEvPhi, phi);
        putEv(dsp::kEvPrevPhi, prevPhi);
        putEv(dsp::kEvPsi, psi);
        putEv(dsp::kEvPrevPsi, prevPsiEv);
        putEv(dsp::kEvWrapped, wrapped);
        putEv(dsp::kEvS, s);
        putEv(dsp::kEvWarp, warp);
        putEv(dsp::kEvFold, fold);
        putEv(dsp::kEvInc, inc);
        putEv(dsp::kEvPos, pos);
        putEv(dsp::kEvRate, rate);
        putEv(dsp::kEvSpeedA, speedA);
        putEv(dsp::kEvSpeedB, speedB);
        putEv(dsp::kEvPrevSpeedA, prevSpAEv);
        putEv(dsp::kEvPrevSpeedB, prevSpBEv);
        putEv(dsp::kEvDw, dW);
        putEv(dsp::kEvPsiRate0, v.mul(incDir, s));
        putEv(dsp::kEvPd, pd);
        putEv(dsp::kEvDrive, drive);
        putEv(dsp::kEvBias, bias);
        Value* bits = W == 1 ? c32(1)
                             : B_.CreateZExt(B_.CreateBitCast(two ? evH : v.pred(ev), llvm::Type::getInt8Ty(C_)), i32_);
        llvm::FunctionType* ty = llvm::FunctionType::get(void_, {ptr_, ptr_, i32_, i32_}, false);
        callPtr(ty, tabLoad(reinterpret_cast<const void*>(&dsp::wavetableLiveIrEvents)), {h ? sp1 : sp, buf, bits, c32(mode)});
        if (two) {
          B_.CreateBr(gDone);
          B_.SetInsertPoint(gDone);
        }
      }
      B_.CreateBr(evDone);
      B_.SetInsertPoint(evDone);
      auto outRow = [&](Value* base, Value* pos) {
        return ringRow(base, B_.CreateAnd(B_.CreateAdd(pos, c32(dsp::kLiveCorrHalf)), c32(7)));
      };
      Value* outP = outRow(at(offsetof(St, ring)), ringPos);
      Value* outP1 = two ? outRow(at1(offsetof(St, ring)), ringPos1) : nullptr;
      out = rowAt2(outP, outP1);
      putAt2(outP, outP1, v.zero());
      B_.CreateAlignedStore(B_.CreateAnd(B_.CreateAdd(ringPos, c32(1)), c32(7)), ringPosP, llvm::Align(4));
      if (two) B_.CreateAlignedStore(B_.CreateAnd(B_.CreateAdd(ringPos1, c32(1)), c32(7)), ringPosP1, llvm::Align(4));
      put(offsetof(St, prevSub), sub);
      put(offsetof(St, prevSpA), speedA);
      put(offsetof(St, prevSpB), speedB);
    }
    put(offsetof(St, prevPsi), psi);
    put(offsetof(St, prevPhase), phi);
    put(offsetof(St, primed), v.ones());
    if (bend) {  // (a cache: every lane's, as the 8-lane run keeps it)
      if (L != 0) {
        sliceStates_.push_back({at(offsetof(St, bendW)), sliceFrame(bendWarp, kSliceFrames - 1), nullptr});
        sliceStates_.push_back({at(offsetof(St, bendC)), sliceFrame(bendC, kSliceFrames - 1), nullptr});
      } else {
        store2(bendWarp, at(offsetof(St, bendW)), two ? at1(offsetof(St, bendW)) : nullptr);
        store2(bendC, at(offsetof(St, bendC)), two ? at1(offsetof(St, bendC)) : nullptr);
      }
    }
    // a.last: the controls' values become the previous ones (this frame's inputs).
    for (uint32_t c = 0; c < 6; ++c) put(prevCtlOff(c), ctlIn[c]);
    if (L != 0) return nullptr;
    if (keep != nullptr) out = B_.CreateSelect(keep, out, v.zero());
    if (W == 1 && voice_) out = B_.CreateInsertElement(llvm::Constant::getNullValue(llvm::FixedVectorType::get(f32_, 8)), out, uint64_t{0});
    return out;
  }
  // The event rows of a generated Wavetable frame (SW.J2): one per function, in its entry block.
  Value* evBuf() {
    if (evBuf_ == nullptr) {
      llvm::IRBuilder<> eb(entryTerm_);
      evBuf_ = eb.CreateAlloca(llvm::ArrayType::get(f32_, 8 * dsp::kEvRows));
      evBuf_->setAlignment(llvm::Align(32));
    }
    return evBuf_;
  }

  // ================================================================================================================
  // Loop slices: a per-sample feedback loop whose every cycle passes a live Wavetable with corrections, kSliceFrames
  // frames at a time.
  //
  // With corrections the Wavetable's output is delayed by kLiveCorrHalf frames (its ring), and a later frame changes an
  // output not read yet only through a correction event (a wrap, a sync segment, a warp corner: a few frames per cycle
  // of the wave). So kSliceFrames = kLiveCorrHalf outputs are known before those frames' inputs are, and in frames
  // without an event the loop has no recursion shorter than that. One frame at a time the loop is latency-bound: ~700
  // instructions of one dependency chain, more than the out-of-order window holds, so no two frames ever overlap. A slice evaluates
  // kSliceFrames frames as one vector (4 lanes for a lone voice, 32 for a group), op by op:
  //   - first the Wavetables' outputs (the ring), then the ops in an order in which every value is there before it is
  //     read (slicePlan: a z1 needs the value written to it, one frame shifted);
  //   - nothing is stored until all of it stands. An event, or a form an op has no inline code for, leaves the slice
  //     (sliceBail_) with the state untouched, and the per-frame loop runs these frames;
  //   - then the outputs that reach memory and the states of the last frame.
  // The arithmetic is the per-frame code's, frame by frame: the same bits. Free lanes: a lone voice's slice writes lane
  // 0 and zeros beside it, and leaves the free lanes' state (a lane is reset when a voice takes it).
  // The first frames of a block and those a Wavetable's checks refuse run per frame. PQ_JIT_LOOP_SLICES=0: always (A/B).
  // ================================================================================================================
  static constexpr uint32_t kSliceFrames = dsp::kLiveCorrHalf;
  static_assert(kSliceFrames == 4);  // (Vx's widths 4 and 32, the phase's prefix sum)
  struct SlicePlan {
    std::vector<uint32_t> order;     // the region's ops as a slice runs them
    std::vector<uint32_t> producer;  // per input operand of the region (from its first op's): the operand it takes, or kNone
    uint32_t firstOperand = 0;
  };
  struct SliceState {  // a state row to store when the slice stands: `x` in the kept lanes (keep null: all)
    Value* p;
    Value* x;
    Value* keep;
  };
  unsigned slice_ = 0;                             // the lanes of the slice being emitted (1 or 8); 0: none
  llvm::BasicBlock* sliceBail_ = nullptr;          // where it goes when it cannot stand
  std::unordered_map<uint32_t, Value*> sliceVal_;  // output operand → its value
  std::vector<SliceState> sliceStates_;
  mutable std::unordered_map<uint32_t, std::unique_ptr<SlicePlan>> slicePlans_;

  // The ops a slice has a form for (besides the elementwise ones).
  bool sliceable(uint32_t i) const {
    const g::Op& op = s_.ops[i];
    if (op.kind != g::OpKind::Kernel || op.lanes != 8 || body_[i]) return false;
    for (const g::Operand& o : s_.outputsOf(op))
      if (o.kind != g::Operand::Kind::Buffer || isPattern(o)) return false;
    if (waveLiveInlineOp(i, true)) return s_.constants[s_.inputs(op)[9].index].value != 0.0f;
    if (curveInlineOp(i, true) || voiceGainInlineOp(i)) return true;
    if (!inline_[i]) return false;
    switch (op.kernel) {
      case Atom::Z1:
      case Atom::Z1Read:
      case Atom::Z1Write:
      case Atom::Phasor:
      case Atom::SineHz: return true;
      default: return isElementwise(op.kernel);
    }
  }
  // Region r's slice plan, or null when it runs frame by frame.
  const SlicePlan* slicePlan(uint32_t r) const {
    if (auto it = slicePlans_.find(r); it != slicePlans_.end()) return it->second.get();
    std::unique_ptr<SlicePlan>& plan = slicePlans_[r];
    const g::Region& reg = s_.regions[r];
    if (!loopSlicesOn_ || o_.scalarLanes || reg.kind != g::RegionKind::Loop || reg.poly != g::Poly::Voice || bounded(reg) ||
        !perFrame(reg) || reg.numSolves != 0 || reg.numOps == 0)
      return nullptr;
    const uint32_t a = reg.firstOp, b = reg.firstOp + reg.numOps;
    bool wave = false;
    for (uint32_t i = a; i < b; ++i) {
      if (!sliceable(i)) return nullptr;
      wave = wave || s_.ops[i].kernel == Atom::WavetableLive;
    }
    if (!wave) return nullptr;
    auto p = std::make_unique<SlicePlan>();
    p->firstOperand = s_.ops[a].firstOperand;
    // Who writes what each input reads (buffers are reused within a region: the last write before it, not the index).
    std::unordered_map<uint32_t, uint32_t> writer, writerOp, z1Write;  // buffer → operand / op; z1 state → its write
    std::unordered_map<uint32_t, uint32_t> producerOp;                 // input operand → op
    std::unordered_map<uint32_t, uint32_t> producer;
    for (uint32_t i = a; i < b; ++i) {
      const g::Op& op = s_.ops[i];
      for (uint32_t k = 0; k < op.numIn; ++k) {
        const g::Operand& o = s_.operands[op.firstOperand + k];
        if (o.kind != g::Operand::Kind::Buffer) continue;
        if (auto w = writer.find(o.index); w != writer.end()) {
          producer[op.firstOperand + k] = w->second;
          producerOp[op.firstOperand + k] = writerOp[o.index];
        }
      }
      for (uint32_t k = 0; k < op.numOut; ++k) {
        const uint32_t q = op.firstOperand + op.numIn + k;
        writer[s_.operands[q].index] = q;
        writerOp[s_.operands[q].index] = i;
      }
      if (op.kernel == Atom::Z1Write && !z1Write.emplace(op.state, i).second) return nullptr;
    }
    // Depth first in the schedule's order; a cycle that no ring cuts has no order.
    std::vector<uint8_t> mark(b - a, 0);  // 1: being visited, 2: placed
    auto visit = [&](auto&& self, uint32_t i) -> bool {
      if (mark[i - a] == 2) return true;
      if (mark[i - a] == 1) return false;
      mark[i - a] = 1;
      auto inputs = [&](uint32_t q) {
        const g::Op& op = s_.ops[q];
        for (uint32_t k = 0; k < op.numIn; ++k) {
          const auto it = producerOp.find(op.firstOperand + k);
          if (it == producerOp.end() || s_.ops[it->second].kernel == Atom::WavetableLive) continue;
          if (!self(self, it->second)) return false;
        }
        return true;
      };
      if (!inputs(i)) return false;
      if (s_.ops[i].kernel == Atom::Z1Read) {
        const auto w = z1Write.find(s_.ops[i].state);
        if (w == z1Write.end() || !inputs(w->second)) return false;
      }
      mark[i - a] = 2;
      p->order.push_back(i);
      return true;
    };
    for (uint32_t i = a; i < b; ++i)
      if (!visit(visit, i)) return nullptr;
    const g::Op& last = s_.ops[b - 1];
    p->producer.assign(last.firstOperand + last.numIn + last.numOut - p->firstOperand, g::kNone);
    for (const auto& [in, out] : producer) {
      if (in < p->firstOperand || in - p->firstOperand >= p->producer.size()) return nullptr;
      p->producer[in - p->firstOperand] = out;
    }
    for (uint32_t i = a; i < b; ++i)
      if (s_.ops[i].kernel == Atom::Z1Read) sliceZ1_[i] = z1Write[s_.ops[i].state];
    plan = std::move(p);
    return plan.get();
  }
  mutable std::unordered_map<uint32_t, uint32_t> sliceZ1_;  // a Z1Read → the Z1Write of its state

  // A group's (or lane 0's) row at every frame of the slice; frame k's row; the row before the slice, then the
  // slice's rows but the last; per frame, whether any of its lanes is set.
  Value* sliceRepeat(Value* row) {
    if (slice_ == 1) return B_.CreateVectorSplat(kSliceFrames, row);
    llvm::SmallVector<int, 32> idx;
    for (unsigned k = 0; k < kSliceFrames * 8; ++k) idx.push_back(static_cast<int>(k % 8));
    return B_.CreateShuffleVector(row, idx);
  }
  Value* sliceFrame(Value* x, unsigned k) { return Vx(B_, kSliceFrames * slice_).part(x, k * slice_, slice_); }
  Value* sliceShift(Value* before, Value* x) {
    const unsigned w = kSliceFrames * slice_;
    Value* first = nullptr;
    if (slice_ == 1) {
      first = B_.CreateInsertElement(llvm::PoisonValue::get(x->getType()), before, uint64_t{0});
    } else {
      llvm::SmallVector<int, 32> up(w, -1);
      for (unsigned k = 0; k < slice_; ++k) up[k] = static_cast<int>(k);
      first = B_.CreateShuffleVector(before, up);
    }
    llvm::SmallVector<int, 32> idx;
    for (unsigned k = 0; k < slice_; ++k) idx.push_back(static_cast<int>(w + k));
    for (unsigned k = 0; k + slice_ < w; ++k) idx.push_back(static_cast<int>(k));
    return B_.CreateShuffleVector(x, first, idx);
  }
  Value* sliceAnyEach(Value* pred) {
    if (slice_ == 1) return pred;
    Value* q[kSliceFrames];
    for (unsigned k = 0; k < kSliceFrames; ++k) q[k] = B_.CreateVectorSplat(8, B_.CreateOrReduce(sliceFrame(pred, k)));
    return Vx(B_, kSliceFrames * 8).join(q, kSliceFrames);
  }
  Value* stateRow(Value* sp, size_t off, bool asInt = false) {
    llvm::Type* e = asInt ? i32_ : f32_;
    return B_.CreateAlignedLoad(slice_ == 1 ? e : static_cast<llvm::Type*>(llvm::FixedVectorType::get(e, 8)),
                                B_.CreateConstInBoundsGEP1_64(llvm::Type::getInt8Ty(C_), sp, off), llvm::Align(slice_ == 1 ? 4 : 32));
  }
  Value* slicePattern(const g::Operand& o, llvm::IRBuilder<>& b) {
    Value* x = voiceLoad(o, c64(0), b);
    llvm::SmallVector<int, 32> idx;
    for (unsigned k = 0; k < kSliceFrames * slice_; ++k) idx.push_back(static_cast<int>(k % slice_));
    return b.CreateShuffleVector(x, idx);
  }
  Value* sliceLoad(const g::Operand& o, Value* t) {
    Value* q[kSliceFrames];
    for (unsigned k = 0; k < kSliceFrames; ++k) {
      Value* tk = B_.CreateAdd(t, c64(k), "", true, true);
      q[k] = slice_ == 1 ? B_.CreateAlignedLoad(f32_, voicePtr(o, tk, 0, B_), llvm::Align(4)) : voiceLoad(o, tk, B_);
    }
    return Vx(B_, kSliceFrames * slice_).join(q, kSliceFrames);
  }

  // The ring slot (of 8) `ahead` after the state's position.
  Value* ringSlot(Value* sp, Value* pos, uint32_t ahead) {
    using St = dsp::WavetableLiveState;
    llvm::Type* i8 = llvm::Type::getInt8Ty(C_);
    Value* slot = B_.CreateAnd(B_.CreateAdd(pos, c32(ahead)), c32(2 * dsp::kLiveCorrHalf - 1));
    return B_.CreateInBoundsGEP(i8, B_.CreateConstInBoundsGEP1_64(i8, sp, offsetof(St, ring)),
                                B_.CreateMul(B_.CreateZExt(slot, i64_), c64(32)));
  }
  Value* ringPosition(Value* sp) {
    return B_.CreateAlignedLoad(i32_, B_.CreateConstInBoundsGEP1_64(llvm::Type::getInt8Ty(C_), sp, offsetof(dsp::WavetableLiveState, ringPos)),
                                llvm::Align(4));
  }
  // A Wavetable's outputs in the slice's frames: the slots written kLiveCorrHalf frames before each.
  Value* waveLiveSliceOut(Value* sp, Value* keep) {
    Value* pos = ringPosition(sp);
    Value* q[kSliceFrames];
    for (uint32_t k = 0; k < kSliceFrames; ++k) {
      q[k] = stateRow(ringSlot(sp, pos, dsp::kLiveCorrHalf + k), 0);
      if (keep != nullptr) q[k] = B_.CreateSelect(keep, q[k], llvm::Constant::getNullValue(q[k]->getType()));
    }
    return Vx(B_, kSliceFrames * slice_).join(q, kSliceFrames);
  }
  // ... its frames' values into their slots, the read slots cleared, the position moved on.
  void waveLiveSliceRing(Value* sp, Value* y, Value* keep) {
    Value* pos = ringPosition(sp);
    for (uint32_t k = 0; k < kSliceFrames; ++k) {
      Value* in = ringSlot(sp, pos, k);
      sliceStates_.push_back({in, B_.CreateFAdd(stateRow(in, 0), sliceFrame(y, k)), keep});
      Value* read = ringSlot(sp, pos, dsp::kLiveCorrHalf + k);
      sliceStates_.push_back({read, llvm::Constant::getNullValue(sliceFrame(y, k)->getType()), keep});
    }
    sliceStates_.push_back({B_.CreateConstInBoundsGEP1_64(llvm::Type::getInt8Ty(C_), sp, offsetof(dsp::WavetableLiveState, ringPos)),
                            B_.CreateAnd(B_.CreateAdd(pos, c32(kSliceFrames)), c32(2 * dsp::kLiveCorrHalf - 1)), nullptr});
  }

  // phasor / sine_hz: the phase is a running sum of the increments, modulo 2^32, so its frames are a prefix sum (exact).
  void emitSlicePhase(uint32_t i, const Frame& fr) {
    const g::Op& op = s_.ops[i];
    const auto ins = s_.inputs(op);
    Vx v(B_, fr.w);
    IrScope scope(v);
    Value* hz = read(ins[0], fr);
    if (ins[1].kind != g::Operand::Kind::Const || std::bit_cast<uint32_t>(s_.constants[ins[1].index].value) != 0) {  // a reset: rare
      llvm::BasicBlock* runs = llvm::BasicBlock::Create(C_, "phase_runs", F_);
      B_.CreateCondBr(B_.CreateOrReduce(v.pred(read(ins[1], fr))), sliceBail_, runs, llvm::MDBuilder(C_).createBranchWeights(1, 63));
      B_.SetInsertPoint(runs);
    }
    llvm::Type* i8 = llvm::Type::getInt8Ty(C_);
    Value* sp = statePtr(op.state);
    Value* scale = B_.CreateAlignedLoad(f64_, B_.CreateConstInBoundsGEP1_64(i8, sp, 32), llvm::Align(8));
    Value* halfSr = splatScalar(B_.CreateAlignedLoad(f32_, B_.CreateConstInBoundsGEP1_64(i8, sp, 40), llvm::Align(8)), fr.w);
    Value* h = v.min(v.max(v.band(v.eq(hz, hz), hz), v.neg(halfSr)), halfSr);
    Value* inc = v.roundMulToInt(h, scale);
    // sums[k] = inc[0] + … + inc[k]
    Value* zero = llvm::Constant::getNullValue(inc->getType());
    llvm::SmallVector<int, 32> by2;
    for (unsigned k = 0; k < fr.w; ++k) by2.push_back(static_cast<int>(k < 2 * slice_ ? fr.w + k : k - 2 * slice_));
    Value* zeroRow = slice_ == 1 ? static_cast<Value*>(c32(0)) : llvm::Constant::getNullValue(llvm::FixedVectorType::get(i32_, 8));
    Value* sums = v.addi(inc, sliceShift(zeroRow, inc));
    sums = v.addi(sums, B_.CreateShuffleVector(sums, zero, by2));
    Value* ph0 = stateRow(sp, 0, true);
    Value* after = v.addi(sliceRepeat(ph0), sums);
    Value* ph = sliceShift(ph0, after);
    if (op.kernel == Atom::Phasor) write(i, 0, v.mul(v.toFloat(v.srli(ph, 8)), v.cf(k2pm24)), fr);
    else write(i, 0, pq::detail::fm::sinPi<IrS>(v.mul(v.toFloat(ph), v.cf(k2pm31))), fr);
    sliceStates_.push_back({B_.CreateConstInBoundsGEP1_64(i8, sp, 0), sliceFrame(after, kSliceFrames - 1), nullptr});
  }

  // Op i's frames in the slice at fr.t (inputs from the slice's values: fr.map).
  void emitSliceOp(uint32_t i, const SlicePlan& plan, const Frame& fr, const WlCheck& check) {
    const g::Op& op = s_.ops[i];
    const auto ins = s_.inputs(op);
    auto take = [&](uint32_t q) {  // op q's inputs the slice computed
      const g::Op& oq = s_.ops[q];
      for (uint32_t k = 0; k < oq.numIn; ++k)
        if (const uint32_t w = plan.producer[oq.firstOperand + k - plan.firstOperand]; w != g::kNone)
          (*fr.map)[s_.operands[oq.firstOperand + k].index] = sliceVal_.at(w);
    };
    if (op.kernel == Atom::Z1Read) {  // the value its write takes, a frame later
      const uint32_t w = sliceZ1_.at(i);
      take(w);
      Value* x = read(s_.inputs(s_.ops[w])[0], fr);
      fr.map->clear();
      write(i, 0, sliceShift(stateRow(statePtr(op.state), 0), x), fr);
      return;
    }
    take(i);
    switch (op.kernel) {
      case Atom::Z1:
      case Atom::Z1Write: {
        Value* x = read(ins[0], fr);
        Value* sp = statePtr(op.state);
        if (op.kernel == Atom::Z1) write(i, 0, sliceShift(stateRow(sp, 0), x), fr);
        sliceStates_.push_back({sp, sliceFrame(x, kSliceFrames - 1), nullptr});
        return;
      }
      case Atom::Phasor:
      case Atom::SineHz: emitSlicePhase(i, fr); return;
      case Atom::Curve: emitCurveInline(i, fr); return;
      case Atom::Gain:
      case Atom::GainAdd: emitVoiceGain(i, fr, true); return;
      case Atom::WavetableLive: break;
      default: emitInline(i, fr); return;
    }
    llvm::IRBuilderBase::FastMathFlagGuard fmg(B_);
    B_.clearFastMathFlags();  // (as emitWaveLiveInline)
    Value* sp = statePtr(op.state);
    // The shapers' flags of the first frame, which must be the later frames' too: there the previous frame's controls
    // are this slice's (in the lanes kept).
    WlHalf a;
    const unsigned lanes = std::exchange(slice_, 0u);
    for (uint32_t k = 0; k < 8; ++k)
      if (((op.splMask >> k) & 1u) != 0) a.in[k] = read(ins[k], Frame{fr.t, 8, nullptr, fr.hoist});
    Value* flags[4];
    waveLiveFlags(op, sp, a, flags);
    Value* change = B_.getFalse();
    const uint32_t ctl[4] = {1, 3, 4, 5};
    for (uint32_t q = 0; q < 4; ++q) {
      if (a.in[2 + ctl[q]] == nullptr) continue;
      Vx v8(B_, 8);
      Value* before = B_.CreateAlignedLoad(v8.fT(),
                                           B_.CreateConstInBoundsGEP1_64(llvm::Type::getInt8Ty(C_), sp,
                                                                         offsetof(dsp::WavetableLiveState, prevCtl) + ctl[q] * 32),
                                           llvm::Align(32));
      Value* x = B_.CreateSelect(check.keep, a.in[2 + ctl[q]], before);
      Value* later = B_.CreateOrReduce(B_.CreateOr(B_.CreateFCmpUNE(x, v8.zero()), B_.CreateFCmpUNE(a.in[2 + ctl[q]], v8.zero())));
      change = B_.CreateOr(change, B_.CreateXor(flags[q], later));
    }
    slice_ = lanes;
    llvm::BasicBlock* go = llvm::BasicBlock::Create(C_, "wl_slice", F_);
    B_.CreateCondBr(change, sliceBail_, go, llvm::MDBuilder(C_).createBranchWeights(1, 63));
    B_.SetInsertPoint(go);
    Value* in[8];
    for (uint32_t k = 0; k < 8; ++k) in[k] = read(ins[k], fr);
    wlRamped_ = 0;
    (void)waveLiveFrame(op, sp, in, slice_ == 1 ? nullptr : check.keep, fr.w, nullptr, flags);
  }

  // One slice at frame t over `lanes` lanes: leaves to `bail` with nothing stored, or falls through with all of it done.
  void emitLoopSlice(uint32_t ri, const SlicePlan& plan, Value* t, unsigned lanes, const WlCheck& check, llvm::BasicBlock* bail) {
    const g::Region& reg = s_.regions[ri];
    slice_ = lanes;
    sliceBail_ = bail;
    sliceVal_.clear();
    sliceStates_.clear();
    for (uint32_t i = reg.firstOp; i < reg.firstOp + reg.numOps; ++i)
      if (const g::Op& op = s_.ops[i]; op.kernel == Atom::WavetableLive)
        sliceVal_[op.firstOperand + op.numIn] = waveLiveSliceOut(statePtr(op.state), lanes == 1 ? nullptr : check.keep);
    for (const uint32_t i : plan.order) {
      Map m;
      emitSliceOp(i, plan, Frame{t, kSliceFrames * lanes, &m, true}, check);
    }
    // It stands: the outputs (in the ops' order: a buffer written twice keeps its last value), then the states.
    for (uint32_t i = reg.firstOp; i < reg.firstOp + reg.numOps; ++i) {
      const g::Op& op = s_.ops[i];
      for (uint32_t k = 0; k < op.numOut; ++k) {
        const uint32_t operand = op.firstOperand + op.numIn + k;
        if (!store_[operand]) continue;
        for (unsigned f = 0; f < kSliceFrames; ++f) {
          Value* x = sliceFrame(sliceVal_.at(operand), f);
          if (lanes == 1) x = B_.CreateInsertElement(llvm::Constant::getNullValue(llvm::FixedVectorType::get(f32_, 8)), x, uint64_t{0});
          voiceStore(x, s_.operands[operand], B_.CreateAdd(t, c64(f), "", true, true));
        }
      }
    }
    // (every row was read before this point: the loads are above)
    std::vector<Value*> rows;
    for (const SliceState& q : sliceStates_)
      rows.push_back(q.keep == nullptr ? q.x
                                       : B_.CreateSelect(q.keep, q.x, B_.CreateAlignedLoad(q.x->getType(), q.p, llvm::Align(32))));
    for (size_t q = 0; q < rows.size(); ++q)
      B_.CreateAlignedStore(rows[q], sliceStates_[q].p, llvm::Align(rows[q]->getType()->isVectorTy() ? 32 : 4));
    slice_ = 0;
    sliceBail_ = nullptr;
    // A frame-pair kernel's `prepare` that was due at t (prepareDue; its inputs are in memory now): the view it writes is
    // the one the slice just used, for the frames after it.
    for (uint32_t i = reg.firstOp; i < reg.firstOp + reg.numOps; ++i) {
      if (s_.ops[i].kernel != Atom::WavetableLive) continue;
      llvm::BasicBlock* prep = llvm::BasicBlock::Create(C_, "slice_prepare", F_);
      llvm::BasicBlock* go = llvm::BasicBlock::Create(C_, "slice_prepared", F_);
      B_.CreateCondBr(prepareDue(i, Frame{t, 8, nullptr, false}), prep, go, llvm::MDBuilder(C_).createBranchWeights(1, 63));
      B_.SetInsertPoint(prep);
      callWhich_ = 1;
      emitCall(i, t, c32(1));
      callWhich_ = 0;
      B_.CreateBr(go);
      B_.SetInsertPoint(go);
    }
  }

  void emitSlicedLoop(uint32_t ri, const SlicePlan& plan) {
    const g::Region& reg = s_.regions[ri];
    llvm::MDBuilder md(C_);
    Value* frames = regionFrames(ri);
    forLoop(c64(0), frames, kSliceFrames, [&](Value* t) {
      Value* end = B_.CreateAdd(t, c64(kSliceFrames), "", true, true);
      auto block = [&](const char* name) { return llvm::BasicBlock::Create(C_, name, F_); };
      llvm::BasicBlock *check = block("slice_check"), *slice = block("slice"), *lone = block("slice_lone"), *group = block("slice_group"),
                       *each = block("slice_frames"), *done = block("slice_done");
      // The block's first frames run per frame: their `prepare` takes the table's view (under this block's epoch).
      B_.CreateCondBr(B_.CreateAnd(B_.CreateICmpNE(t, c64(0)), B_.CreateICmpSLE(end, frames)), check, each, md.createBranchWeights(63, 1));
      B_.SetInsertPoint(check);
      WlCheck c;
      Value* ok = B_.getTrue();
      for (uint32_t i = reg.firstOp; i < reg.firstOp + reg.numOps; ++i)
        if (s_.ops[i].kernel == Atom::WavetableLive) {
          c = waveLiveCheck(i, 0);  // (keep and lone: the group's lanes, the same for each)
          ok = B_.CreateAnd(ok, c.ok);
        } else if (voiceGainInlineOp(i)) {  // (a moving gain has a recursion of its own: per frame until it settles)
          Vx v(B_, 8);
          Value* d = ldState(s_.ops[i].state, static_cast<uint32_t>(offsetof(dsp::GainState, d)), v, false);
          ok = B_.CreateAnd(ok, B_.CreateNot(B_.CreateOrReduce(B_.CreateFCmpUNE(d, v.zero()))));
        }
      B_.CreateCondBr(ok, slice, each, md.createBranchWeights(63, 1));
      B_.SetInsertPoint(slice);
      B_.CreateCondBr(c.lone, lone, group);
      B_.SetInsertPoint(lone);
      emitLoopSlice(ri, plan, t, 1, c, each);
      B_.CreateBr(done);
      B_.SetInsertPoint(group);
      emitLoopSlice(ri, plan, t, 8, c, each);
      B_.CreateBr(done);
      B_.SetInsertPoint(each);
      forLoop(t, B_.CreateBinaryIntrinsic(llvm::Intrinsic::smin, end, frames), 1, [&](Value* f) {
        Map m;
        emitPerFrame(reg, f, 8, m, true);
      });
      B_.CreateBr(done);
      B_.SetInsertPoint(done);
    });
    ++res_.slicedLoops;
  }

  // The pair's prepare / step (callWhich_ 1 / 2) for Spl mask `mask`.
  const void* pairFn(const g::Op& op, uint32_t mask) const {
    const dsp::KernelFramePair p = dsp::findKernelFramePair(op.kernel, op.lanes, mask);
    return reinterpret_cast<const void*>(callWhich_ == 1 ? p.prepare : p.step);
  }

  // TMM.12-fix1: wavetable_pos in a per-sample loop (a feedback loop through a Wavetable: the Meta Operator's
  // operator D). A kernel call per frame costs the call and the spills of every live vector around it, so frames
  // whose read the readers would do as a sine (frame_table.h "Sine tables") are computed inline instead: the kernel
  // runs at the block's first frame (swaps, crossfades, taps, the frame choice: everything the slot decides) and
  // leaves WavetablePosState::sineMask with the lanes' coefficients: which of the following frames run inline and which
  // call the kernel. The inline step is the readers' sine path with the same operations (the same bits as the
  // interpreter) and updates the reader state as they do. Not in solve bodies, Control regions or the scalar-lane
  // voice baseline (calls there).
  bool opReadsRamps(uint32_t i) const noexcept {
    if (s_.rampOf.empty()) return false;
    const g::Op& op = s_.ops[i];
    for (uint32_t j = 0; j < op.numIn; ++j)
      if (s_.rampOf[op.firstOperand + j] != g::kNone) return true;
    return false;
  }
  bool sineInline(uint32_t i, bool voice, unsigned vw) const {
    const g::Op& op = s_.ops[i];
    if (op.kind != g::OpKind::Kernel || op.kernel != Atom::WavetablePos) return false;
    if (op.state == g::kNone || body_[i]) return false;
    if (s_.regions[regionOf(i)].kind != g::RegionKind::Loop) return false;
    if (bounded(s_.regions[regionOf(i)])) return false;  // FD.1b: its frames do not start at the block's first (the kernel's)
    return voice ? (vw == 8 || vw == 16) && op.lanes == 8 : op.lanes == 1;
  }
  void emitWavetableSine(uint32_t i, const Frame& fr) {
    const g::Op& op = s_.ops[i];
    const uint32_t sp = op.state;
    llvm::Type* i8 = llvm::Type::getInt8Ty(C_);
    Vx v(B_, fr.w);
    IrScope scope(v);
    Value* p = read(s_.inputs(op)[0], fr);  // before the branch: both paths' frames see it
    auto maskOf = [&](unsigned h) {
      Value* q = B_.CreateConstInBoundsGEP1_64(i8, statePtr(sp, h), offsetof(dsp::WavetablePosState, sineMask));
      return B_.CreateAlignedLoad(i32_, q, llvm::Align(4));
    };
    Value* mask = maskOf(0);
    if (voice_ && vw_ == 16) mask = B_.CreateAnd(mask, maskOf(1));  // (a pair's groups share the table and its tap)
    Value* on = B_.CreateICmpNE(B_.CreateAnd(B_.CreateTrunc(fr.t, i32_), mask), c32(0));
    llvm::BasicBlock* fast = llvm::BasicBlock::Create(C_, "wt_sine", F_);
    llvm::BasicBlock* slow = llvm::BasicBlock::Create(C_, "wt_call", F_);
    llvm::BasicBlock* join = llvm::BasicBlock::Create(C_, "wt_join", F_);
    llvm::MDBuilder md(C_);
    B_.CreateCondBr(on, fast, slow, md.createBranchWeights(63, 1));
    // Inline: dc + amp·sinPi(2r + 2θ), r = p − round(p), NaN → 0 (frame_table_read.cpp sineStep; sineTh holds 2θ).
    B_.SetInsertPoint(fast);
    using S = dsp::WavetablePosState;
    auto off = [](std::size_t o) { return static_cast<uint32_t>(o); };
    Value* r = v.sub(p, v.round(p));
    r = v.band(r, v.eq(r, r));
    Value* h = v.fma(r, v.cf(2.0f), ldF(sp, off(offsetof(S, sineTh)), v));
    Value* yFast =
        v.fma(ldF(sp, off(offsetof(S, sineAmp)), v), pq::detail::fm::sinPi<IrS>(h), ldF(sp, off(offsetof(S, sineDc)), v));
    // The reader state (frame_table_ops.h phaseDelta): |Δphase| wrapped to [0, ½], NaN → 0; then the phase.
    Value* d = v.sub(p, ldF(sp, off(offsetof(S, prevPhase)), v));
    d = v.max(v.abs(v.sub(d, v.round(d))), v.zero());
    st(sp, off(offsetof(S, prevDelta)), d, v);
    st(sp, off(offsetof(S, prevPhase)), p, v);
    llvm::BasicBlock* fastEnd = B_.GetInsertBlock();
    B_.CreateBr(join);
    // The kernel for this frame (it writes the output buffer and decides sineMask for the next frames).
    B_.SetInsertPoint(slow);
    for (unsigned g = 0; g < (voice_ && vw_ == 16 ? 2u : 1u); ++g)
      B_.CreateAlignedStore(c32(1), B_.CreateConstInBoundsGEP1_64(i8, statePtr(sp, g), offsetof(S, sineCall)), llvm::Align(4));
    emitCall(i, fr.t, c32(1));
    const Frame plain{fr.t, fr.w, nullptr, fr.hoist, fr.mask};
    Value* ySlow = loadBlk(s_.outputsOf(op)[0], plain);
    llvm::BasicBlock* slowEnd = B_.GetInsertBlock();
    B_.CreateBr(join);
    B_.SetInsertPoint(join);
    llvm::PHINode* y = B_.CreatePHI(v.fT(), 2);
    y->addIncoming(yFast, fastEnd);
    y->addIncoming(ySlow, slowEnd);
    write(i, 0, y, fr);
  }

  // ================================================================================================================
  // Loops and regions.
  // ================================================================================================================
  template <class Body>
  void forLoop(Value* start, Value* end, uint64_t step, Body&& body) {
    llvm::BasicBlock* pre = B_.GetInsertBlock();
    llvm::BasicBlock* head = llvm::BasicBlock::Create(C_, "loop", F_);
    llvm::BasicBlock* bodyBB = llvm::BasicBlock::Create(C_, "body", F_);
    llvm::BasicBlock* exit = llvm::BasicBlock::Create(C_, "exit", F_);
    B_.CreateBr(head);
    B_.SetInsertPoint(head);
    llvm::PHINode* i = B_.CreatePHI(i64_, 2);
    i->addIncoming(start, pre);
    B_.CreateCondBr(B_.CreateICmpSLT(i, end), bodyBB, exit);
    B_.SetInsertPoint(bodyBB);
    body(static_cast<Value*>(i));
    Value* next = B_.CreateAdd(i, c64(step), "", true, true);
    i->addIncoming(next, B_.GetInsertBlock());
    B_.CreateBr(head);
    B_.SetInsertPoint(exit);
  }

  // TMM.6: the frames a region's ops run on: the block's frames times its oversample factor (computed once per
  // function, in the entry block).
  Value* regionFrames(uint32_t ri) {
    const uint32_t f = s_.regions[ri].factor;
    if (f <= 1) return frames64_;
    auto it = framesF_.find(f);
    if (it != framesF_.end()) return it->second;
    llvm::IRBuilder<> eb(entryTerm_);
    Value* v = eb.CreateMul(frames64_, c64(f), "", true, true);
    framesF_.emplace(f, v);
    return v;
  }

  // DQ.1c: STEADY FRAMES. A frame loop over inline ops computes each frame as f(its state, its inputs). When one frame
  // leaves the state exactly as it found it and the loop's block inputs hold one value over the frames, every later
  // frame computes exactly the same: the loop runs its first frame, then fills the frames after it with that frame's
  // stored values (an envelope at its sustain or at rest with its gate steady, a settled smoother). Bit-identical to
  // running every frame. Taken for the runs of a voice stage (8 lanes) whose every op is inline arithmetic or a simple
  // stateful atom (state in the arena: z1, rise, flip-flops, counters ...; no kernel calls, no ramp mode) and that are
  // big enough for the check to pay: the state compare costs a few vector ops, the input scan a load and a compare per
  // frame and input, against the run's every op per frame.
  static constexpr uint32_t kSteadyMinOps = 8;
  // BR.AG: emitSteady compares state in 32-byte loads; StateEntry sizes are multiples of kStateAlign (steadyOps checks
  // each entry too).
  static_assert(dsp::kStateAlign % 32 == 0, "emitSteady reads state entries in whole 32-byte vectors");
  using OpRanges = std::vector<std::pair<uint32_t, uint32_t>>;
  bool steadyRun(uint32_t a, uint32_t b) const { return steadyOps(OpRanges{{a, b}}); }
  bool steadyOps(const OpRanges& rs) const {
    uint32_t count = 0;
    for (const auto& [a, b] : rs) count += b - a;
    if (!voice_ || vw_ != 8 || o_.scalarLanes || rampMode_ || gainsSettled_ || count < kSteadyMinOps) return false;
    bool state = false;
    for (const auto& [a, b] : rs)
      for (uint32_t i = a; i < b; ++i) {
        const g::Op& op = s_.ops[i];
        if (op.kind != g::OpKind::Kernel || !inline_[i] || body_[i] || op.lanes != 8) return false;
        const dsp::InlineForm f = dsp::inlineForm(op.kernel);
        if (f != dsp::InlineForm::Elementwise && f != dsp::InlineForm::Exact && f != dsp::InlineForm::Stateful) return false;
        if (f == dsp::InlineForm::Stateful) {
          // (emitSteady compares a state entry in 32-byte loads: one of another size would be read past its end)
          if (op.state == g::kNone || s_.state.entries[op.state].size % 32 != 0) return false;
          state = true;
        }
      }
    return state;
  }
  // The ops of `rs` over frames [t0, t0 + n) (n >= 1): `first(map)` emits frame t0 into `map`, `rest(from)` the frames
  // [from, t0 + n) as the loop runs them.
  template <class First, class Rest>
  void emitSteady(const OpRanges& rs, Value* t0, Value* n, First&& first, Rest&& rest) {
    auto each = [&](auto&& fn) {
      for (const auto& [a, b] : rs)
        for (uint32_t i = a; i < b; ++i) fn(i);
    };
    ++res_.steadyLoops;
    llvm::Type* i8 = llvm::Type::getInt8Ty(C_);
    llvm::Type* v8i = llvm::FixedVectorType::get(i32_, 8);
    Value* end = B_.CreateAdd(t0, n, "", true, true);
    Value* t1 = B_.CreateAdd(t0, c64(1), "", true, true);
    // The state the ops keep (each entry once), and what it is before the first frame.
    std::vector<uint32_t> entries;
    each([&](uint32_t i) {
      if (const uint32_t e = s_.ops[i].state; e != g::kNone && std::find(entries.begin(), entries.end(), e) == entries.end())
        entries.push_back(e);
    });
    // (values, not a stack copy: a copy per loop grew the stage's frame past the stack-probe page)
    std::vector<Value*> before;
    for (const uint32_t e : entries)
      for (uint32_t off = 0; off < s_.state.entries[e].size; off += 32)
        before.push_back(B_.CreateAlignedLoad(v8i, B_.CreateConstInBoundsGEP1_64(i8, statePtr(e), off), llvm::Align(32)));
    // The block inputs: every buffer or engine block an op reads before an op of the loop wrote it in the frame (in
    // op order: an op that writes its own input in place still reads the block's frame). AQ.21 (audit jit-4): their first
    // frame is loaded before the ops run it: one that writes in place stores its output there, and the scan compared
    // the later inputs with that.
    std::vector<uint32_t> written;
    std::vector<g::Operand> inputs;
    each([&](uint32_t i) {
      for (const g::Operand& o : s_.inputs(s_.ops[i])) {
        if ((o.kind != g::Operand::Kind::Buffer && o.kind != g::Operand::Kind::External) || isPattern(o)) continue;
        if (o.kind == g::Operand::Kind::Buffer && std::find(written.begin(), written.end(), o.index) != written.end()) continue;
        if (std::find(inputs.begin(), inputs.end(), o) == inputs.end()) inputs.push_back(o);
      }
      for (const g::Operand& o : s_.outputsOf(s_.ops[i]))
        if (o.kind == g::Operand::Kind::Buffer) written.push_back(o.index);
    });
    std::vector<Value*> at0;
    for (const g::Operand& o : inputs) at0.push_back(B_.CreateBitCast(voiceLoad(o, t0, B_), v8i));
    Map m0;
    first(m0);
    Value* diff = llvm::Constant::getNullValue(v8i);
    size_t q = 0;
    for (const uint32_t e : entries)
      for (uint32_t off = 0; off < s_.state.entries[e].size; off += 32) {
        Value* y = B_.CreateAlignedLoad(v8i, B_.CreateConstInBoundsGEP1_64(i8, statePtr(e), off), llvm::Align(32));
        diff = B_.CreateOr(diff, B_.CreateXor(before[q++], y));
      }
    Value* stateSame = B_.CreateICmpEQ(B_.CreateOrReduce(diff), c32(0));
    llvm::BasicBlock* scan = llvm::BasicBlock::Create(C_, "steady_scan", F_);
    llvm::BasicBlock* fill = llvm::BasicBlock::Create(C_, "steady_fill", F_);
    llvm::BasicBlock* moving = llvm::BasicBlock::Create(C_, "steady_moving", F_);
    llvm::BasicBlock* done = llvm::BasicBlock::Create(C_, "steady_done", F_);
    B_.CreateCondBr(stateSame, scan, moving);
    // Every input frame the same bits as the first?
    B_.SetInsertPoint(scan);
    if (inputs.empty()) {
      B_.CreateBr(fill);
    } else {
      llvm::BasicBlock* pre = B_.GetInsertBlock();
      llvm::BasicBlock* head = llvm::BasicBlock::Create(C_, "steady_scan_head", F_);
      llvm::BasicBlock* body = llvm::BasicBlock::Create(C_, "steady_scan_body", F_);
      llvm::BasicBlock* out = llvm::BasicBlock::Create(C_, "steady_scan_end", F_);
      B_.CreateBr(head);
      B_.SetInsertPoint(head);
      llvm::PHINode* t = B_.CreatePHI(i64_, 2);
      llvm::PHINode* acc = B_.CreatePHI(v8i, 2);
      t->addIncoming(t1, pre);
      acc->addIncoming(llvm::Constant::getNullValue(v8i), pre);
      B_.CreateCondBr(B_.CreateICmpSLT(t, end), body, out);
      B_.SetInsertPoint(body);
      Value* x = acc;
      for (size_t k = 0; k < inputs.size(); ++k)
        x = B_.CreateOr(x, B_.CreateXor(at0[k], B_.CreateBitCast(voiceLoad(inputs[k], t, B_), v8i)));
      t->addIncoming(B_.CreateAdd(t, c64(1), "", true, true), body);
      acc->addIncoming(x, body);
      B_.CreateBr(head);
      B_.SetInsertPoint(out);
      B_.CreateCondBr(B_.CreateICmpEQ(B_.CreateOrReduce(acc), c32(0)), fill, moving);
    }
    // Steady: the first frame's stored values in the frames after it.
    B_.SetInsertPoint(fill);
    std::vector<std::pair<g::Operand, Value*>> outs;
    each([&](uint32_t i) {
      const g::Op& op = s_.ops[i];
      for (uint32_t k = 0; k < op.numOut; ++k) {
        const uint32_t operand = op.firstOperand + op.numIn + k;
        const g::Operand& o = s_.operands[operand];
        if (!store_[operand] || isPattern(o)) continue;
        if (auto it = m0.find(o.index); it != m0.end()) outs.emplace_back(o, it->second);
      }
    });
    forLoop(t1, end, 1, [&](Value* t) {
      for (const auto& [o, val] : outs) voiceStore(val, o, t);
    });
    B_.CreateBr(done);
    // Moving: the frames after the first, as the loop runs them.
    B_.SetInsertPoint(moving);
    rest(t1);
    B_.CreateBr(done);
    B_.SetInsertPoint(done);
  }

  void emitRegion(uint32_t ri) {
    const g::Region& reg = s_.regions[ri];
    if (reg.kind == g::RegionKind::Control) {
      Map m;
      emitPerFrame(reg, c64(0), voice_ ? vw_ : 8u, m, false);
      return;
    }
    // Preheader for the region's invariant pattern loads.
    llvm::BasicBlock* body = llvm::BasicBlock::Create(C_, "region", F_);
    hoistIP_ = B_.CreateBr(body);
    inv_.clear();
    fadeRest_.clear();  // (CP.3: its tests live in the same preheader)
    B_.SetInsertPoint(body);
    const unsigned lanes = voice_ ? vw_ : 1u;
    if (reg.kind == g::RegionKind::Block) {
      emitBranchStates(ri);
      const auto [a, b] = ownOps(ri);
      emitSlice(a, b, c64(0), regionFrames(ri));
      guardOn_.clear();
      branchAll_.clear();
      branchNone_.clear();
    } else if (bounded(reg)) {
      emitBoundedLoop(ri);
    } else if (const SlicePlan* plan = voice_ && vw_ == 8 && !rampMode_ && perFrame(reg) ? slicePlan(ri) : nullptr) {
      emitVoiceGainPrologues(ri, ri);
      emitSlicedLoop(ri, *plan);
    } else if (perFrame(reg)) {
      if (voice_) emitVoiceGainPrologues(ri, ri);
      emitGainBranch(voice_ ? nullptr : emitRegionGainPrologues(ri, ri), [&] {
        forLoop(c64(0), regionFrames(ri), 1, [&](Value* t) {
          Map m;
          emitPerFrame(reg, t, lanes, m, true);
        });
      });
    } else {
      const uint32_t sub = reg.subBlock;
      forLoop(c64(0), regionFrames(ri), sub, [&](Value* t) {
        Value* n = B_.CreateBinaryIntrinsic(llvm::Intrinsic::smin, c64(sub), B_.CreateSub(regionFrames(ri), t));
        emitSlice(reg.firstOp, reg.firstOp + reg.numOps, t, n);
      });
    }
    hoistIP_ = nullptr;
    inv_.clear();
    fadeRest_.clear();  // (CP.3: its tests live in the same preheader)
  }

  // FD.1b (graph/schedule.h "Run-time bounds"): a loop whose sub-block is found while it runs. At frame t the tap-age
  // query of each cut delay line (dsp::findDelayAge, called with its read op's own arguments for the frames left)
  // gives `sub`, capped by the region's compile-time sub-block; the next max(sub, kLoopBoundRequery, frames / 16)
  // frames then run in one of the region's two forms, and the bound is asked for again:
  //   - sub ≥ kMinBoundSlice: slices of `sub` frames (emitSlice: fused runs and block-wise kernel calls), as a
  //     sub-blocked loop;
  //   - below: frame by frame, every op inline or a one-frame call, values in registers within the frame (the region's
  //     per-frame analysis, analyse()), as a per-sample loop. Its inline gains get their prologue per stretch (the
  //     kernel's own slicing: a call per slice).
  // Both forms compute what the per-sample schedule computes; which one runs only changes the cost.
  void emitBoundedLoop(uint32_t ri) {
    const g::Region& reg = s_.regions[ri];
    Value* frames = regionFrames(ri);
    Value* requery = B_.CreateBinaryIntrinsic(llvm::Intrinsic::umax, c64(g::kLoopBoundRequery), B_.CreateLShr(frames, c64(4)));
    llvm::BasicBlock* pre = B_.GetInsertBlock();
    llvm::BasicBlock* head = llvm::BasicBlock::Create(C_, "bound_head", F_);
    llvm::BasicBlock* query = llvm::BasicBlock::Create(C_, "bound_query", F_);
    llvm::BasicBlock* slices = llvm::BasicBlock::Create(C_, "bound_slices", F_);
    llvm::BasicBlock* sliceBody = llvm::BasicBlock::Create(C_, "bound_slice", F_);
    llvm::BasicBlock* perFrameBB = llvm::BasicBlock::Create(C_, "bound_frames", F_);
    llvm::BasicBlock* latch = llvm::BasicBlock::Create(C_, "bound_next", F_);
    llvm::BasicBlock* exit = llvm::BasicBlock::Create(C_, "bound_exit", F_);
    B_.CreateBr(head);
    B_.SetInsertPoint(head);
    llvm::PHINode* t = B_.CreatePHI(i64_, 2);
    t->addIncoming(c64(0), pre);
    B_.CreateCondBr(B_.CreateICmpSLT(t, frames), query, exit);
    // The bound for the frames left.
    B_.SetInsertPoint(query);
    Value* left = B_.CreateSub(frames, t, "", true, true);
    Value* sub = c64(std::clamp<uint32_t>(reg.subBlock, 1u, 1u << 20));
    for (uint32_t k = reg.firstBound; k < reg.firstBound + reg.numBounds; ++k) {
      const g::LoopBound& lb = s_.loopBounds[k];
      Value* age = nullptr;
      emitCallHalfBody(lb.op, t, B_.CreateTrunc(left, i32_), 0, &age);
      Value* a = B_.CreateAdd(B_.CreateZExt(age, i64_), llvm::ConstantInt::getSigned(i64_, lb.bias));
      a = B_.CreateBinaryIntrinsic(llvm::Intrinsic::smax, a, c64(1));
      sub = B_.CreateBinaryIntrinsic(llvm::Intrinsic::smin, sub, a);
    }
    Value* stretch = B_.CreateBinaryIntrinsic(llvm::Intrinsic::smin, left, B_.CreateBinaryIntrinsic(llvm::Intrinsic::smax, sub, requery));
    Value* end = B_.CreateAdd(t, stretch, "", true, true);
    B_.CreateCondBr(B_.CreateICmpSGE(sub, c64(kMinBoundSlice)), slices, perFrameBB);
    // Slices of `sub` frames.
    B_.SetInsertPoint(slices);
    llvm::BasicBlock* sliceHead = llvm::BasicBlock::Create(C_, "bound_slice_head", F_);
    B_.CreateBr(sliceHead);
    B_.SetInsertPoint(sliceHead);
    llvm::PHINode* u = B_.CreatePHI(i64_, 2);
    u->addIncoming(t, slices);
    B_.CreateCondBr(B_.CreateICmpSLT(u, end), sliceBody, latch);
    B_.SetInsertPoint(sliceBody);
    Value* n = B_.CreateBinaryIntrinsic(llvm::Intrinsic::smin, sub, B_.CreateSub(end, u, "", true, true));
    emitSlice(reg.firstOp, reg.firstOp + reg.numOps, u, n);
    u->addIncoming(B_.CreateAdd(u, n, "", true, true), B_.GetInsertBlock());
    B_.CreateBr(sliceHead);
    // Frame by frame.
    B_.SetInsertPoint(perFrameBB);
    swapBoundedForm();
    emitGainBranch(emitGainPrologues(reg.firstOp, reg.firstOp + reg.numOps, t, B_.CreateSub(end, c64(1))), [&] {
      forLoop(t, end, 1, [&](Value* f) {
        Map m;
        emitPerFrame(reg, f, 1u, m, true);
      });
    });
    swapBoundedForm();
    B_.CreateBr(latch);
    B_.SetInsertPoint(latch);
    t->addIncoming(end, latch);
    B_.CreateBr(head);
    B_.SetInsertPoint(exit);
  }

  // T1.x-silence: sleepable regions r0..r1 (one region, or a chain of one segment) behind their segment's flag (the
  // host decides it at the stage's start, image_host.h): asleep, their fill buffers are zeroed (the constant-output
  // kernel) instead of running them. One branch per block.
  template <class Body>
  void emitSleeping(uint32_t r0, uint32_t r1, Body&& body) {
    const g::RegionSleep& rs = s_.sleep.regions[r0];
    Value* flag = B_.CreateAlignedLoad(i32_, relPtr(aux_, kRelSleep, L_.sleepOff + rs.segment, B_),
                                       llvm::Align(4));
    llvm::BasicBlock* asleep = llvm::BasicBlock::Create(C_, "asleep", F_);
    llvm::BasicBlock* awake = llvm::BasicBlock::Create(C_, "awake", F_);
    llvm::BasicBlock* done = llvm::BasicBlock::Create(C_, "after", F_);
    B_.CreateCondBr(B_.CreateICmpNE(flag, c32(0)), asleep, awake);
    B_.SetInsertPoint(asleep);
    llvm::Constant* zero8 = llvm::Constant::getNullValue(vecTy(8));
    for (const uint32_t b : fillsOf(r0, r1)) {
      const g::Buffer& buf = s_.buffers[b];
      // Whole 8-float chunks: a buffer is sized in 16-float units (image_host.cpp layoutMemory), so the rounded-up
      // tail stays inside it.
      Value* n = buf.cls == g::Buffer::Class::Pattern ? static_cast<Value*>(c64(8))
                                                      : B_.CreateMul(frames64_, c64(uint64_t{buf.lanes} * buf.factor), "", true, true);
      n = B_.CreateAnd(B_.CreateAdd(n, c64(7)), c64(~uint64_t{7}));
      forLoop(c64(0), n, 8, [&](Value* i) {
        const auto [root, d] = bufRoot(b, 0, B_);
        Value* p = B_.CreateInBoundsGEP(f32_, root, addOff(i, d, B_));
        B_.CreateAlignedStore(zero8, p, llvm::Align(32));
      });
    }
    B_.CreateBr(done);
    B_.SetInsertPoint(awake);
    body();
    B_.CreateBr(done);
    B_.SetInsertPoint(done);
  }

  // DQ.1a: voice cone regions r0..r1 (one region, or a chain of one cone) behind their cone's flag (the host decided
  // it after the stage's Control region, decideConesCall): asleep, their fill buffers are zeroed instead of running
  // them. One branch per region (or chain) per group and block.
  template <class Body>
  void emitConeAsleep(uint32_t r0, uint32_t r1, Body&& body) {
    const uint32_t cone = s_.cones.regions[r0].cone;
    Value* flag = B_.CreateAlignedLoad(i32_, relPtr(aux_, kRelCone, L_.coneOff + cone, B_), llvm::Align(4));
    llvm::BasicBlock* asleep = llvm::BasicBlock::Create(C_, "cone_asleep", F_);
    llvm::BasicBlock* awake = llvm::BasicBlock::Create(C_, "cone_awake", F_);
    llvm::BasicBlock* done = llvm::BasicBlock::Create(C_, "cone_after", F_);
    B_.CreateCondBr(B_.CreateICmpNE(flag, c32(0)), asleep, awake);
    B_.SetInsertPoint(asleep);
    llvm::Constant* zero8 = llvm::Constant::getNullValue(vecTy(8));
    for (uint32_t r = r0; r <= r1; ++r) {
      const g::VoiceConeRegion& cr = s_.cones.regions[r];
      for (uint32_t q = cr.firstFill; q < cr.firstFill + cr.numFills; ++q) {
        const uint32_t b = s_.cones.fills[q];
        const g::Buffer& buf = s_.buffers[b];
        // Whole 8-float chunks (a buffer is sized in 16-float units: the rounded-up tail stays inside it).
        Value* n = buf.cls == g::Buffer::Class::Pattern ? static_cast<Value*>(c64(8))
                                                        : B_.CreateMul(frames64_, c64(uint64_t{buf.lanes} * buf.factor), "", true, true);
        n = B_.CreateAnd(B_.CreateAdd(n, c64(7)), c64(~uint64_t{7}));
        forLoop(c64(0), n, 8, [&](Value* i) {
          const auto [root, d] = bufRoot(b, 0, B_);
          Value* p = B_.CreateInBoundsGEP(f32_, root, addOff(i, d, B_));
          B_.CreateAlignedStore(zero8, p, llvm::Align(32));
        });
      }
    }
    B_.CreateBr(done);
    B_.SetInsertPoint(awake);
    body();
    B_.CreateBr(done);
    B_.SetInsertPoint(done);
  }

  // T1b.x-perf (Q126): a memo Control region (analyse()) runs only in a block whose params differ from the previous
  // block's (the flag word JitImage::process writes); otherwise its buffers still hold this block's values. One
  // branch per block: a settled mixer's dB / pan math (exact transcendentals) costs nothing, as in the interpreter.
  void emitMemo(uint32_t r) {
    Value* flag = B_.CreateAlignedLoad(i32_, relPtr(buf_, kRelMemo, L_.memoOff, B_), llvm::Align(4));
    llvm::BasicBlock* run = llvm::BasicBlock::Create(C_, "memo_run", F_);
    llvm::BasicBlock* done = llvm::BasicBlock::Create(C_, "memo_after", F_);
    B_.CreateCondBr(B_.CreateICmpEQ(flag, c32(0)), run, done);
    B_.SetInsertPoint(run);
    if (masked_[r]) emitMaskedRegion(r);
    else emitRegion(r);
    B_.CreateBr(done);
    B_.SetInsertPoint(done);
  }

  // TX.vca-knob2: a memo region in runs of one param mask (graph::Schedule::memoMask), each behind a test of the
  // block's changed-param mask (HostLayout::memoOff + 2, a u64: JitImage::process from ImageHost::paramsChangedMask;
  // all bits in the first block and when a curve or the tempo changed). A run without params (mask 0) runs in those. The values a run hands on
  // are in memory (store elimination: each run is a group), so each run starts with an empty value map.
  void emitMaskedRegion(uint32_t r) {
    const g::Region& reg = s_.regions[r];
    llvm::Type* i64 = llvm::Type::getInt64Ty(C_);
    Value* changed = B_.CreateAlignedLoad(i64, relPtr(buf_, kRelMemo, L_.memoOff + 2, B_), llvm::Align(8));
    const uint32_t end = reg.firstOp + reg.numOps;
    for (uint32_t i = reg.firstOp; i < end;) {
      const uint64_t m = s_.memoMask[i];
      uint32_t j = i + 1;
      while (j < end && s_.memoMask[j] == m) ++j;
      Value* cond = m != 0 ? B_.CreateICmpNE(B_.CreateAnd(changed, llvm::ConstantInt::get(i64, m)), llvm::ConstantInt::get(i64, 0))
                           : B_.CreateICmpEQ(changed, llvm::ConstantInt::get(i64, ~uint64_t{0}));
      llvm::BasicBlock* body = llvm::BasicBlock::Create(C_, "memo_part", F_);
      llvm::BasicBlock* after = llvm::BasicBlock::Create(C_, "memo_part_after", F_);
      B_.CreateCondBr(cond, body, after);
      B_.SetInsertPoint(body);
      Map map;
      const Frame fr{c64(0), 8u, &map, false};
      for (uint32_t k = i; k < j; ++k) emitFrameOp(k, fr);
      B_.CreateBr(after);
      B_.SetInsertPoint(after);
      i = j;
    }
  }

  // A global Control region whose results stay valid while the params do (the interpreter's RegionRun::memo rule,
  // src/engine/src/interpreter.cpp): no solve, every op a graph::memoOp reading params, constants, the tempo
  // (graph::memoExternal) and values of the region itself, into buffers that no other op (and no solve unknown) writes.
  bool memoizable(const g::Region& reg) const {
    if (reg.kind != g::RegionKind::Control || reg.poly != g::Poly::Global || reg.numSolves != 0) return false;
    std::vector<uint32_t> written;
    for (uint32_t i = reg.firstOp; i < reg.firstOp + reg.numOps; ++i) {
      const g::Op& op = s_.ops[i];
      if (!g::memoOp(op)) return false;
      for (const g::Operand& o : s_.inputs(op)) {
        if (o.kind == g::Operand::Kind::Param || o.kind == g::Operand::Kind::Const) continue;
        if (o.kind == g::Operand::Kind::External && g::memoExternal(s_.externals[o.index])) continue;
        if (o.kind != g::Operand::Kind::Buffer) return false;
        if (std::find(written.begin(), written.end(), o.index) == written.end()) return false;
      }
      for (const g::Operand& o : s_.outputsOf(op)) {
        if (o.kind != g::Operand::Kind::Buffer) return false;
        written.push_back(o.index);
      }
    }
    for (uint32_t i = 0; i < s_.ops.size(); ++i) {
      if (i >= reg.firstOp && i < reg.firstOp + reg.numOps) continue;
      for (const g::Operand& o : s_.outputsOf(s_.ops[i]))
        if (o.kind == g::Operand::Kind::Buffer && std::find(written.begin(), written.end(), o.index) != written.end())
          return false;
    }
    for (const g::SolveUnknown& u : s_.unknowns)
      if (u.value.kind == g::Operand::Kind::Buffer && std::find(written.begin(), written.end(), u.value.index) != written.end())
        return false;
    return true;
  }

  // The buffers sleeping regions r0..r1 fill.
  std::vector<uint32_t> fillsOf(uint32_t r0, uint32_t r1) const {
    std::vector<uint32_t> f;
    for (uint32_t r = r0; r <= r1; ++r) {
      const g::RegionSleep& rs = s_.sleep.regions[r];
      f.insert(f.end(), s_.sleep.fills.begin() + rs.firstFill, s_.sleep.fills.begin() + rs.firstFill + rs.numFills);
    }
    return f;
  }

  // Regions [r0, r1] of a stage as one loop over frames (a chain, analyse()): per frame, every region's ops in order
  // (Block regions' inline ops, per-sample regions with their solves), values in one map. A voice chain runs one
  // frame of the group's (pair's, lane's) voices per iteration, a global chain one frame (scalar).
  void emitChain(uint32_t r0, uint32_t r1) {
    const unsigned w = voice_ ? vw_ : 1u;
    llvm::BasicBlock* body = llvm::BasicBlock::Create(C_, "chain", F_);
    hoistIP_ = B_.CreateBr(body);
    inv_.clear();
    fadeRest_.clear();  // (CP.3: its tests live in the same preheader)
    B_.SetInsertPoint(body);
    // DQ.1c: the chain's ops (with its head and tail edges) for the steady-frames check (emitSteady).
    OpRanges rs;
    if (const uint32_t k = chainHead_[r0]) {
      const g::Region& reg = s_.regions[r0 - 1];
      rs.emplace_back(reg.firstOp + reg.numOps - k, reg.firstOp + reg.numOps);
    }
    bool plain = true;
    for (uint32_t r = r0; r <= r1; ++r) {
      const g::Region& reg = s_.regions[r];
      plain = plain && reg.numSolves == 0 && reg.factor <= 1 && !bounded(reg);
      rs.emplace_back(reg.firstOp, reg.firstOp + reg.numOps);
    }
    if (const uint32_t k = chainTail_[r0]) {
      const g::Region& reg = s_.regions[r1 + 1];
      rs.emplace_back(reg.firstOp, reg.firstOp + k);
    }
    auto frameAt = [&](Value* t, Map& m) {
      const Frame edge{t, w, &m, true};
      if (const uint32_t k = chainHead_[r0]) {
        const g::Region& reg = s_.regions[r0 - 1];
        for (uint32_t i = reg.firstOp + reg.numOps - k; i < reg.firstOp + reg.numOps; ++i) emitInline(i, edge);
      }
      for (uint32_t r = r0; r <= r1; ++r) {
        const g::Region& reg = s_.regions[r];
        if (reg.kind == g::RegionKind::Block) {
          const Frame fr{t, w, &m, true};
          for (uint32_t i = reg.firstOp; i < reg.firstOp + reg.numOps; ++i) emitInline(i, fr);
        } else {
          emitPerFrame(reg, t, w, m, true);
        }
      }
      if (const uint32_t k = chainTail_[r0]) {
        const g::Region& reg = s_.regions[r1 + 1];
        for (uint32_t i = reg.firstOp; i < reg.firstOp + k; ++i) emitInline(i, edge);
      }
    };
    if (voice_) emitVoiceGainPrologues(r0, r1);
    emitGainBranch(voice_ ? nullptr : emitRegionGainPrologues(r0, r1), [&] {
      if (plain && steadyOps(rs)) {
        emitSteady(
            rs, c64(0), regionFrames(r0), [&](Map& m) { frameAt(c64(0), m); },
            [&](Value* from) {
              forLoop(from, regionFrames(r0), 1, [&](Value* t) {
                Map m;
                frameAt(t, m);
              });
            });
        return;
      }
      forLoop(c64(0), regionFrames(r0), 1, [&](Value* t) {
        Map m;
        const Frame edge{t, w, &m, true};
        if (const uint32_t k = chainHead_[r0]) {
          const g::Region& reg = s_.regions[r0 - 1];
          for (uint32_t i = reg.firstOp + reg.numOps - k; i < reg.firstOp + reg.numOps; ++i) emitInline(i, edge);
        }
        for (uint32_t r = r0; r <= r1; ++r) {
          const g::Region& reg = s_.regions[r];
          if (reg.kind == g::RegionKind::Block) {
            const Frame fr{t, w, &m, true};
            for (uint32_t i = reg.firstOp; i < reg.firstOp + reg.numOps; ++i) emitInline(i, fr);
          } else {
            emitPerFrame(reg, t, w, m, true);
          }
        }
        if (const uint32_t k = chainTail_[r0]) {
          const g::Region& reg = s_.regions[r1 + 1];
          for (uint32_t i = reg.firstOp; i < reg.firstOp + k; ++i) emitInline(i, edge);
        }
      });
    });
    hoistIP_ = nullptr;
    inv_.clear();
    fadeRest_.clear();  // (CP.3: its tests live in the same preheader)
  }

  // TX.uniform-branch: at a Block region's start, per taken branch of it (outer first): whether its condition is true
  // in ALL lanes of the pattern its select reads (8; a pair's 16; the scalar baseline's one) or in NONE (the sign bits,
  // as the select reads them), and so whether each of its guards runs this block (guardOn_; under its parent's).
  void emitBranchStates(uint32_t ri) {
    guardOn_.clear();
    branchAll_.clear();
    branchNone_.clear();
    for (uint32_t b = 0; b < s_.branches.size(); ++b) {
      if (!taken_[b] || s_.branches[b].region != ri) continue;
      const g::Op& op = s_.ops[s_.branches[b].op];
      const unsigned w = voice_ ? vw_ : 8u;
      Value* c = read(s_.inputs(op)[0], Frame{c64(0), w, nullptr, true});
      llvm::Type* ity = c->getType()->isVectorTy()
                            ? static_cast<llvm::Type*>(llvm::FixedVectorType::get(
                                  i32_, llvm::cast<llvm::FixedVectorType>(c->getType())->getNumElements()))
                            : i32_;
      Value* neg = B_.CreateICmpSLT(B_.CreateBitCast(c, ity), llvm::Constant::getNullValue(ity));
      Value* all = ity->isVectorTy() ? B_.CreateAndReduce(neg) : neg;
      Value* any = ity->isVectorTy() ? B_.CreateOrReduce(neg) : neg;
      Value* on = nullptr;
      const uint32_t parent = takenGuard(s_.branches[b].parent);
      if (parent != g::kNone) {
        auto it = guardOn_.find(parent);
        on = it != guardOn_.end() ? it->second : nullptr;
      }
      Value* t = any;
      Value* f = B_.CreateNot(all);
      if (on) t = B_.CreateAnd(on, t), f = B_.CreateAnd(on, f);
      guardOn_[2 * b] = t;
      guardOn_[2 * b + 1] = f;
      branchAll_[b] = all;
      branchNone_[b] = B_.CreateNot(any);
    }
  }

  // Ops [a, b) of a Block region or sub-block on frames [t0, t0 + n): fused runs and calls. TX.uniform-branch: ops of a
  // taken guard behind one branch on it (guardOn_), a taken branch's select as the side its condition chose.
  void emitSlice(uint32_t a, uint32_t b, Value* t0, Value* n) {
    if (guardOn_.empty()) {
      emitSliceOps(a, b, t0, n);
      return;
    }
    uint32_t i = a;
    while (i < b) {
      const uint32_t gd = guardEff_[i];
      uint32_t j = i + 1;
      if (!branchSelect(i))
        while (j < b && guardEff_[j] == gd && !branchSelect(j)) ++j;
      llvm::BasicBlock* after = nullptr;
      if (gd != g::kNone) {
        auto it = guardOn_.find(gd);
        if (it != guardOn_.end()) {
          llvm::BasicBlock* run = llvm::BasicBlock::Create(C_, "guarded", F_);
          after = llvm::BasicBlock::Create(C_, "guarded_after", F_);
          B_.CreateCondBr(it->second, run, after);
          B_.SetInsertPoint(run);
        }
      }
      if (branchSelect(i)) emitBranchSelect(i, t0, n);
      else emitSliceOps(i, j, t0, n);
      if (after) {
        B_.CreateBr(after);
        B_.SetInsertPoint(after);
      }
      i = j;
    }
  }

  // A taken branch's select (alone in its run): cond ? a : b while the condition is mixed, else its output is the
  // chosen input (pick_: what the select gives when every lane chose it; the other input is not read).
  void emitBranchSelect(uint32_t i, Value* t0, Value* n) {
    const uint32_t b = branchOf_[i];
    auto it = branchAll_.find(b);
    if (it == branchAll_.end()) {
      emitSliceOps(i, i + 1, t0, n);
      return;
    }
    llvm::BasicBlock* pickA = llvm::BasicBlock::Create(C_, "branch_true", F_);
    llvm::BasicBlock* notA = llvm::BasicBlock::Create(C_, "branch_not_true", F_);
    llvm::BasicBlock* pickB = llvm::BasicBlock::Create(C_, "branch_false", F_);
    llvm::BasicBlock* mixed = llvm::BasicBlock::Create(C_, "branch_mixed", F_);
    llvm::BasicBlock* done = llvm::BasicBlock::Create(C_, "branch_after", F_);
    B_.CreateCondBr(it->second, pickA, notA);
    B_.SetInsertPoint(notA);
    B_.CreateCondBr(branchNone_[b], pickB, mixed);
    const std::pair<llvm::BasicBlock*, int> cases[] = {{pickA, 1}, {pickB, 2}, {mixed, -1}};
    for (const auto& [bb, pick] : cases) {
      B_.SetInsertPoint(bb);
      pickOp_ = i;
      pick_ = pick;
      emitSliceOps(i, i + 1, t0, n);
      pickOp_ = g::kNone;
      pick_ = -1;
      B_.CreateBr(done);
    }
    B_.SetInsertPoint(done);
  }

  // SW.2 (SW-B-04): consecutive 1-lane svf calls of a global slice (an EQ's bands, both channels, with the signal taps
  // between them) as one dsp::svfChain call: each member's KernelArgs as its own call would get them (ramps included),
  // in per-function arrays. AQ.5: the 8-lane ones of a voice slice too (a stereo filter's channels), one call per half.
  // 1: an svf member (one that only a display needs is a call of its own: emitCall skips it), 2: a signal_tap (a sink,
  // which asks for its readers itself), 0: neither.
  uint32_t chainMember(uint32_t i) const {
    const g::Op& op = s_.ops[i];
    if (inline_[i] || op.kind != g::OpKind::Kernel || op.lanes != (voice_ ? 8u : 1u) || op.numIn > kChainOperands) return 0;
    if (s_.regions[regionOf(i)].kind == g::RegionKind::Control) return 0;
    const bool watched = !s_.watchOf.empty() && s_.watchOf[i] != 0;
    if (op.kernel == Atom::Svf && op.state != g::kNone && op.numOut == 1 && !watched) return 1;
    if (op.kernel == Atom::SignalTap && op.numOut == 0) return 2;
    return 0;
  }
  // The end of the chain starting at op i (< b), or i when it is not one: at least two svf calls, ending at one.
  uint32_t chainEnd(uint32_t i, uint32_t b) const {
    if (chainMember(i) != 1) return i;
    uint32_t end = i, svfs = 0;
    for (uint32_t j = i; j < b && j - i < dsp::kSvfChainMax; ++j) {
      const uint32_t m = chainMember(j);
      if (m == 0) break;
      if (m == 1) ++svfs, end = j + 1;
    }
    return svfs >= 2 ? end : i;
  }
  static constexpr uint32_t kChainOperands = 8;  // pointer cells per member's input array
  void emitSvfChain(uint32_t a, uint32_t b, Value* t0, Value* n32) {
    if (chainArgs_ == nullptr) {
      llvm::IRBuilder<> eb(entryTerm_);
      chainArgs_ = eb.CreateAlloca(llvm::ArrayType::get(kargsTy_, dsp::kSvfChainMax));
      chainIn_ = eb.CreateAlloca(llvm::ArrayType::get(ptr_, dsp::kSvfChainMax * kChainOperands));
      chainOut_ = eb.CreateAlloca(llvm::ArrayType::get(ptr_, dsp::kSvfChainMax));
      chainList_ = eb.CreateAlloca(llvm::ArrayType::get(ptr_, dsp::kSvfChainMax));
      for (uint32_t k = 0; k < dsp::kSvfChainMax; ++k)
        eb.CreateStore(eb.CreateConstInBoundsGEP2_64(chainArgs_->getAllocatedType(), chainArgs_, 0, k),
                       eb.CreateConstInBoundsGEP1_64(ptr_, chainList_, k));
    }
    ++res_.svfChains;
    for (unsigned h = 0; h < (vw_ == 16 ? 2u : 1u); ++h) {
      uint32_t sinks = 0;
      for (uint32_t i = a; i < b; ++i) {
        const uint32_t k = i - a;
        if (chainMember(i) == 2) sinks |= 1u << k;
        const ArgsAt at{B_.CreateConstInBoundsGEP2_64(chainArgs_->getAllocatedType(), chainArgs_, 0, k),
                        B_.CreateConstInBoundsGEP1_64(ptr_, chainIn_, static_cast<uint64_t>(k) * kChainOperands),
                        B_.CreateConstInBoundsGEP1_64(ptr_, chainOut_, k)};
        emitCallHalfBody(i, t0, n32, h, nullptr, &at);
      }
      llvm::FunctionType* ty = llvm::FunctionType::get(void_, {ptr_, i32_, i32_}, false);
      callPtr(ty, tabLoad(reinterpret_cast<const void*>(&dsp::svfChain)), {chainList_, c32(b - a), c32(sinks)});
    }
  }

  void emitSliceOps(uint32_t a, uint32_t b, Value* t0, Value* n) {
    uint32_t i = a;
    while (i < b) {
      if (!inline_[i]) {
        uint32_t j = chainEnd(i, b);
        if (j > i) {
          emitSvfChain(i, j, t0, B_.CreateTrunc(n, i32_));
        } else {
          emitCall(i, t0, B_.CreateTrunc(n, i32_));
          j = i + 1;
        }
        i = j;
        continue;
      }
      uint32_t j = i;
      while (j < b && inline_[j] && grp_[j] == grp_[i]) ++j;
      emitFused(i, j, t0, n);
      i = j;
    }
  }

  // Rough instruction count of one op in a fused run's body (fast_ functions expand to ~20 instructions).
  uint32_t opCost(uint32_t i) const {
    switch (s_.ops[i].kernel) {
      case Atom::PowFast: return 45;
      case Atom::CentsToHzFast: case Atom::HzToCentsFast: case Atom::ExpFast: case Atom::LogFast: case Atom::SinFast:
      case Atom::TanFast: case Atom::TanhFast: case Atom::DbToGainFast: case Atom::GainToDbFast: case Atom::SinePhase:
      case Atom::Atan2:
        return 22;
      case Atom::Mux: case Atom::Demux: return 2 * s_.ops[i].numIn + 2 * s_.ops[i].numOut;
      case Atom::Gain: case Atom::GainAdd: return 4;
      default: return 2;
    }
  }
  uint32_t runCost(uint32_t a, uint32_t b) const {
    uint32_t c = 0;
    for (uint32_t i = a; i < b; ++i) c += opCost(i);
    return c;
  }
  // Critical path of a fused run's body (opCost units): the longest chain of ops that feed each other.
  uint32_t runDepth(uint32_t a, uint32_t b) const {
    std::unordered_map<uint32_t, uint32_t> depthOf;  // buffer → depth of the value the run wrote there
    uint32_t depth = 0;
    for (uint32_t i = a; i < b; ++i) {
      uint32_t d = 0;
      for (const g::Operand& o : s_.inputs(s_.ops[i]))
        if (o.kind == g::Operand::Kind::Buffer)
          if (auto it = depthOf.find(o.index); it != depthOf.end()) d = std::max(d, it->second);
      d += opCost(i);
      for (const g::Operand& o : s_.outputsOf(s_.ops[i]))
        if (o.kind == g::Operand::Kind::Buffer) depthOf[o.index] = d;
      depth = std::max(depth, d);
    }
    return depth;
  }
  // How many chunks one iteration of a fused run interleaves. Interleaving exists for latency-bound runs (a long
  // dependency chain: one chunk leaves the core idle); a run whose chunk already holds many independent chains (a
  // row of products feeding a mux) gains nothing from it. So: enough chunks for ~8 chains in flight
  // (8 · depth / cost, rounded up to a power of two, at most 8), none for short runs, and never more copies than
  // kInterleaveBudget allows (code size and compile time grow with u · cost; the u-chunk body plus the one-chunk
  // remainder loop are u + 1 copies of the run).
  static unsigned interleaveFor(uint32_t cost, uint32_t depth) noexcept {
    if (cost < 40) return 1;
    unsigned u = 1;
    while (u < 8 && static_cast<uint64_t>(u) * cost < 8ull * depth) u *= 2;
    while (u > 1 && u * cost > kInterleaveBudget) u /= 2;
    return u;
  }

  // A fused run over frames [t0, t0 + n). Each loop iteration evaluates `u` independent chunks (8 frames of a
  // 1-lane run, or one frame of 8 voices), emitted op by op across the chunks so the chunks' dependency chains
  // interleave: a long run is otherwise latency-bound (one serial chain per iteration, and an iteration of a long
  // run does not fit the out-of-order window), where the interpreter's op-at-a-time loops are throughput-bound.
  // What the u-chunk loop leaves is done one chunk at a time; a 1-lane run's chunks are masked to the frames that
  // exist (vmaskmov), so one body serves full and partial chunks. Every op is element-wise and none of them is an
  // exact transcendental (those are calls in slices), so the masked lanes compute exactly what the kernels' scalar
  // tail does: results stay bit-identical.
  // The prologues of the inline gains among ops [a, b) (dsp::gainPrologue: prepare, retarget, start), at the insert
  // point; returns whether all of them are settled (their residual is 0), or nullptr if there are none.
  Value* emitGainPrologues(uint32_t a, uint32_t b, Value* t0 = nullptr, Value* tLast = nullptr) {
    Value* settled = nullptr;
    for (uint32_t i = a; i < b; ++i) {
      if (!inline_[i] || (s_.ops[i].kernel != Atom::Gain && s_.ops[i].kernel != Atom::GainAdd)) continue;
      const g::Op& op = s_.ops[i];
      const auto ins = s_.inputs(op);
      const uint32_t kA = op.kernel == Atom::GainAdd ? 1u : 0u;
      const Frame f0{c64(0), 1, nullptr, false};
      Value* tau = read(ins[kA + 2], f0);
      Value* start = ins.size() > kA + 3 ? read(ins[kA + 3], f0) : static_cast<Value*>(llvm::ConstantFP::get(f32_, 0.0));
      if (rampedGain(i)) {
        // TX.smooth, a ramp-mode copy: g is the ramp's block, the kernel's audio-rate start (gainAudioPrologue: prepare,
        // a first call's `start`, no retarget) with g at the slice's first frame. The target the kernel leaves at the
        // call's end, its last g (finite or 0), is stored here, before the frames run: the audio-rate path never reads
        // it, and later ops of the run may take the ramp's buffer for their own values once its last frame is read.
        Value* g0 = read(ins[kA + 1], Frame{t0 ? t0 : c64(0), 1, nullptr, false});
        llvm::FunctionType* ty = llvm::FunctionType::get(llvm::Type::getVoidTy(C_), {ptr_, f32_, f32_, f32_}, false);
        callPtr(ty, tabLoad(reinterpret_cast<const void*>(&dsp::gainAudioPrologue)), {statePtr(op.state), g0, tau, start});
        {
          Vx v(B_, 1);
          Value* gl = read(ins[kA + 1], Frame{tLast ? tLast : B_.CreateSub(frames64_, c64(1)), 1, nullptr, false});
          gl = v.select(v.lt(v.abs(gl), v.cf(std::numeric_limits<float>::infinity())), gl, v.zero());
          B_.CreateAlignedStore(gl, B_.CreateConstInBoundsGEP1_64(llvm::Type::getInt8Ty(C_), statePtr(op.state),
                                                                  offsetof(dsp::GainState, target)),
                                llvm::Align(4));
        }
        Value* d = B_.CreateAlignedLoad(
            f32_, B_.CreateConstInBoundsGEP1_64(llvm::Type::getInt8Ty(C_), statePtr(op.state), offsetof(dsp::GainState, d)),
            llvm::Align(4));
        Value* z = B_.CreateFCmpOEQ(d, llvm::ConstantFP::get(f32_, 0.0));
        settled = settled ? B_.CreateAnd(settled, z) : z;
        gainTarget_.erase(i);
        continue;
      }
      Value* g = read(ins[kA + 1], f0);
      // The steady case needs no call: started, the same target and the same time constant leave the state as it is
      // (retarget and prepare change nothing then).
      auto field = [&](size_t off) {
        return B_.CreateAlignedLoad(f32_, B_.CreateConstInBoundsGEP1_64(llvm::Type::getInt8Ty(C_), statePtr(op.state), off),
                                    llvm::Align(4));
      };
      Value* steady = B_.CreateAnd(B_.CreateFCmpUNE(field(offsetof(dsp::GainState, started)), llvm::ConstantFP::get(f32_, 0.0)),
                                   B_.CreateAnd(B_.CreateFCmpOEQ(field(offsetof(dsp::GainState, target)), g),
                                                B_.CreateFCmpOEQ(field(offsetof(dsp::GainState, tau)), tau)));
      llvm::BasicBlock* call = llvm::BasicBlock::Create(C_, "gain_prologue", F_);
      llvm::BasicBlock* after = llvm::BasicBlock::Create(C_, "gain_ready", F_);
      B_.CreateCondBr(steady, after, call);
      B_.SetInsertPoint(call);
      llvm::FunctionType* ty = llvm::FunctionType::get(llvm::Type::getVoidTy(C_), {ptr_, f32_, f32_, f32_}, false);
      callPtr(ty, tabLoad(reinterpret_cast<const void*>(&dsp::gainPrologue)), {statePtr(op.state), g, tau, start});
      B_.CreateBr(after);
      B_.SetInsertPoint(after);
      Value* d = B_.CreateAlignedLoad(
          f32_, B_.CreateConstInBoundsGEP1_64(llvm::Type::getInt8Ty(C_), statePtr(op.state), offsetof(dsp::GainState, d)),
          llvm::Align(4));
      Value* z = B_.CreateFCmpOEQ(d, llvm::ConstantFP::get(f32_, 0.0));
      settled = settled ? B_.CreateAnd(settled, z) : z;
      gainTarget_[i] = B_.CreateAlignedLoad(
          f32_, B_.CreateConstInBoundsGEP1_64(llvm::Type::getInt8Ty(C_), statePtr(op.state), offsetof(dsp::GainState, target)),
          llvm::Align(4));
    }
    return settled;
  }
  // TX.smooth: an inline gain whose g reads a ramp, in a ramp-mode copy (the kernel's audio-rate path, frame by frame).
  bool rampedGain(uint32_t i) const {
    if (!rampMode_ || i >= inline_.size() || !inline_[i]) return false;
    const g::Op& op = s_.ops[i];
    if (op.kernel != Atom::Gain && op.kernel != Atom::GainAdd) return false;
    return rampIndexOf(s_.inputs(op)[op.kernel == Atom::GainAdd ? 2u : 1u]) != g::kNone;
  }
  // ... of the inline gains of regions [r0, r1] (a chain or a per-sample loop: before its frame loop).
  Value* emitRegionGainPrologues(uint32_t r0, uint32_t r1) {
    Value* settled = nullptr;
    Value* tLast = nullptr;
    for (uint32_t r = r0; r <= r1; ++r)
      if (Value* s = emitGainPrologues(s_.regions[r].firstOp, s_.regions[r].firstOp + s_.regions[r].numOps, nullptr,
                                       tLast ? tLast : (tLast = B_.CreateSub(regionFrames(r0), c64(1)))))
        settled = settled ? B_.CreateAnd(settled, s) : s;
    return settled;
  }
  // A frame loop whose body has inline gains: once per block, settled (every residual 0: the gains are a multiply-add
  // each) or moving (their per-frame definition). `loop` emits the loop at the insert point.
  template <class Loop>
  void emitGainBranch(Value* settled, Loop&& loop) {
    if (!settled) {
      loop();
      return;
    }
    llvm::BasicBlock* fast = llvm::BasicBlock::Create(C_, "gains_settled", F_);
    llvm::BasicBlock* slow = llvm::BasicBlock::Create(C_, "gains_moving", F_);
    llvm::BasicBlock* done = llvm::BasicBlock::Create(C_, "gains_after", F_);
    B_.CreateCondBr(settled, fast, slow);
    B_.SetInsertPoint(slow);
    loop();
    B_.CreateBr(done);
    B_.SetInsertPoint(fast);
    gainsSettled_ = true;
    loop();
    gainsSettled_ = false;
    B_.CreateBr(done);
    B_.SetInsertPoint(done);
  }

  void emitFused(uint32_t a, uint32_t b, Value* t0, Value* n) {
    if (Value* settled = emitGainPrologues(a, b, t0, B_.CreateSub(B_.CreateAdd(t0, n, "", true, true), c64(1)))) {
      // A gain is moving (rare: ~20 time constants after a change): the run frame by frame, every gain per its
      // definition; else the vectorised run with the gains' settled form.
      llvm::BasicBlock* fast = llvm::BasicBlock::Create(C_, "gains_settled", F_);
      llvm::BasicBlock* slow = llvm::BasicBlock::Create(C_, "gains_moving", F_);
      llvm::BasicBlock* done = llvm::BasicBlock::Create(C_, "gains_after", F_);
      B_.CreateCondBr(settled, fast, slow);
      B_.SetInsertPoint(slow);
      runT0_ = t0;
      forLoop(c64(0), n, 1, [&](Value* f) {
        Map m;
        const Frame fr{B_.CreateAdd(t0, f, "", true, true), 1, &m, true};
        for (uint32_t i = a; i < b; ++i) emitInline(i, fr);
      });
      advanceRings(a, b, n);
      B_.CreateBr(done);
      B_.SetInsertPoint(fast);
      emitFusedRun(a, b, t0, n);
      B_.CreateBr(done);
      B_.SetInsertPoint(done);
      return;
    }
    emitFusedRun(a, b, t0, n);
  }

  void emitFusedRun(uint32_t a, uint32_t b, Value* t0, Value* n) {
    const unsigned lanes = s_.ops[a].lanes;
    const uint64_t chunk = lanes == 8 ? 1 : 8;  // frames per <8 x float>
    // 8 chunks: a 64-frame block of a 1-lane run is one iteration with eight independent chains (measured: 4 chunks
    // reach 1.4×, 8 chunks 2× the interpreter on a 36-op fast_ chain; bench/RESULTS.md). Short runs are not
    // latency-bound (the out-of-order window overlaps their iterations) and stay at one chunk: less code. Wide
    // runs get fewer chunks (interleaveFor): one chunk of them already holds enough independent work.
    // TX.smooth: a unit's ramp-mode copy (blocks in which a param moves) is not interleaved: less code for the rare case.
    unsigned u = rampMode_ ? 1u : interleaveFor(runCost(a, b), runDepth(a, b));
    // MO.2b: a 1-lane run with inline z1s (which carry a frame from chunk to chunk through their state) is not
    // interleaved: such runs are longer than the call-split runs they replace (whose pieces were too short to
    // interleave), and copies of a long run are code — compile time — that the carried values do not use (measured:
    // the 100-step chain's runtime equal, its IR 1.6× at 2 chunks, 3.6× at 8).
    if (lanes == 1 && u > 1)
      for (uint32_t i = a; i < b; ++i)
        if (s_.ops[i].kernel == Atom::Z1) {
          u = 1;
          break;
        }
    const unsigned w = lanes == 8 ? vw_ : 8u;  // a voice run: one frame of the group's (pair's, lane's) voices
    auto bodyAt = [&](Value* t, unsigned chunks, Value* mask) {
      std::vector<Map> maps(chunks);
      std::vector<Frame> frs;
      for (unsigned c = 0; c < chunks; ++c)
        frs.push_back({c == 0 ? t : B_.CreateAdd(t, c64(c * chunk), "", true, true), w, &maps[c], true, mask});
      for (uint32_t i = a; i < b; ++i)
        for (unsigned c = 0; c < chunks; ++c) emitInline(i, frs[c]);
    };
    runT0_ = t0;
    if (lanes == 8 && steadyRun(a, b)) {  // DQ.1c
      emitSteady(
          OpRanges{{a, b}}, t0, n,
          [&](Map& m) {
            const Frame fr{t0, w, &m, true, nullptr};
            for (uint32_t i = a; i < b; ++i) emitInline(i, fr);
          },
          [&](Value* from) {
            forLoop(B_.CreateSub(from, t0, "", true, true), n, 1,
                    [&](Value* f) { bodyAt(B_.CreateAdd(t0, f, "", true, true), 1, nullptr); });
          });
      return;
    }
    Value* done = c64(0);
    if (u > 1) {
      Value* nu = B_.CreateAnd(n, c64(~(u * chunk - 1)));
      forLoop(c64(0), nu, u * chunk, [&](Value* k) { bodyAt(B_.CreateAdd(t0, k, "", true, true), u, nullptr); });
      done = nu;
    }
    if (lanes == 8) {
      forLoop(done, n, 1, [&](Value* f) { bodyAt(B_.CreateAdd(t0, f, "", true, true), 1, nullptr); });
      return;
    }
    forLoop(done, n, 8, [&](Value* k) {
      // lane l exists when l < n − k (n − k ≤ 2^20: i32 is exact)
      Value* lanesIdx = llvm::ConstantVector::get({c32(0), c32(1), c32(2), c32(3), c32(4), c32(5), c32(6), c32(7)});
      Value* mask = B_.CreateICmpSLT(lanesIdx, B_.CreateVectorSplat(8, B_.CreateTrunc(B_.CreateSub(n, k), i32_)));
      bodyAt(B_.CreateAdd(t0, k, "", true, true), 1, mask);
    });
    advanceRings(a, b, n);
  }

  // A Control region (t = 0, 8 lanes) or one frame of a per-sample Loop region: ops and solve blocks in order.
  void emitPerFrame(const g::Region& reg, Value* t, unsigned lanes, Map& map, bool hoist) {
    const Frame fr{t, lanes, &map, hoist};
    pfLoop_ = reg.kind == g::RegionKind::Loop;  // CP.3: emitInline's per-frame ring ops
    struct Reset {
      bool& f;
      ~Reset() { f = false; }
    } reset{pfLoop_};
    uint32_t sIdx = reg.firstSolve;
    const uint32_t sEnd = reg.firstSolve + reg.numSolves;
    uint32_t i = reg.firstOp;
    const uint32_t end = reg.firstOp + reg.numOps;
    while (i < end || sIdx < sEnd) {
      if (sIdx < sEnd && s_.solves[sIdx].firstOp <= i) {
        const g::SolveBlock& sb = s_.solves[sIdx];
        emitSolve(sb, t, lanes, map, hoist);
        i = std::max(i, sb.firstOp + sb.numOps);
        ++sIdx;
        continue;
      }
      if (i >= end) break;
      emitFrameOp(i, fr);
      ++i;
    }
  }

  // ================================================================================================================
  // Solve blocks: Newton exactly as the interpreter (pq/engine/newton.h): forward-mode tangents through the inlined
  // body (one evaluation per iteration), finite differences for bodies without tangent rules and for lanes whose
  // tangent Jacobian is not finite.
  // ================================================================================================================
  // The arithmetic newton::tangentOp needs, as IR (fast-math flags are cleared in solve blocks).
  struct IrOps {
    using F = llvm::Value*;
    Gen& g;
    Vx& v;
    F c(float x) { return v.cf(x); }
    F add(F a, F b) { return v.add(a, b); }
    F sub(F a, F b) { return v.sub(a, b); }
    F mul(F a, F b) { return v.mul(a, b); }
    F div(F a, F b) { return v.div(a, b); }
    F neg(F a) { return v.neg(a); }
    F floor(F a) { return v.floor(a); }
    F round(F a) { return v.round(a); }
    F lt(F a, F b) { return v.lt(a, b); }
    F gt(F a, F b) { return v.gt(a, b); }
    F ge(F a, F b) { return v.ge(a, b); }
    F eq(F a, F b) { return v.eq(a, b); }
    F sel(F m, F a, F b) { return v.select(m, a, b); }
    F cosE(F x) { return g.perLaneCall(reinterpret_cast<const void*>(&newton::cosExact), x, v.width()); }
    F logE(F x) { return g.perLaneCall(reinterpret_cast<const void*>(&newton::logExact), x, v.width()); }
  };

  // float f(float) per lane through the pointer table (the interpreter calls the same function per lane).
  Value* perLaneCall(const void* fn, Value* x, unsigned w) {
    llvm::FunctionType* ty = llvm::FunctionType::get(f32_, {f32_}, false);
    auto call = [&](Value* s) {
      llvm::CallInst* c = callPtr(ty, tabLoad(fn), {s});
      c->setMemoryEffects(llvm::MemoryEffects::inaccessibleMemOnly());  // errno at most
      c->addFnAttr(llvm::Attribute::WillReturn);
      return static_cast<Value*>(c);
    };
    if (w == 1) return call(x);
    Value* r = llvm::PoisonValue::get(x->getType());
    for (unsigned l = 0; l < w; ++l) r = B_.CreateInsertElement(r, call(B_.CreateExtractElement(x, uint64_t{l})), uint64_t{l});
    return r;
  }

  void emitSolve(const g::SolveBlock& sb, Value* t, unsigned lanes, Map& outer, bool hoist) {
    const uint32_t n = sb.numUnknowns;
    // Values the solver or the body write are in memory from here on.
    for (uint32_t k = 0; k < n; ++k) outer.erase(s_.unknowns[sb.firstUnknown + k].value.index);
    for (uint32_t i = sb.firstOp; i < sb.firstOp + sb.numOps; ++i)
      for (const g::Operand& o : s_.outputsOf(s_.ops[i])) outer.erase(o.index);
    llvm::IRBuilderBase::FastMathFlagGuard guard(B_);
    B_.clearFastMathFlags();  // the interpreter's arithmetic, exactly
    Vx v(B_, lanes);
    llvm::Type* vt = v.fT();
    const newton::TangentPlan plan = newton::planTangents(s_, sb);
    std::vector<llvm::AllocaInst*> u(n);
    {
      llvm::IRBuilder<> eb(entryTerm_);
      for (uint32_t j = 0; j < n; ++j) u[j] = eb.CreateAlloca(vt);
    }
    auto unk = [&](uint32_t j) -> const g::SolveUnknown& { return s_.unknowns[sb.firstUnknown + j]; };
    auto storeUnknown = [&](uint32_t j, Value* x) {
      const g::Operand& o = unk(j).value;
      if (voice_) voiceStore(x, o, t);
      else B_.CreateAlignedStore(x, framePtr(o, t), alignOf(o, lanes));
    };
    const Frame memFrame{t, lanes, nullptr, hoist};
    auto residuals = [&]() {
      std::vector<Value*> r(n);
      for (uint32_t q = 0; q < n; ++q) {
        const g::SolveEquation& e = s_.equations[sb.firstEquation + q];
        r[q] = v.sub(read(e.lhs, memFrame), read(e.rhs, memFrame));
      }
      return r;
    };
    auto evalBody = [&]() {
      Map m;
      const Frame fr{t, lanes, &m, hoist};
      for (uint32_t i = sb.firstOp; i < sb.firstOp + sb.numOps; ++i) emitFrameOp(i, fr);
    };
    auto isFinite = [&](Value* x) {  // std::isfinite: |x| < inf, false for NaN
      return B_.CreateFCmpOLT(B_.CreateUnaryIntrinsic(llvm::Intrinsic::fabs, x), llvm::ConstantFP::getInfinity(x->getType()));
    };
    // Initial guess: the init operand, or the previous frame's solution (state).
    for (uint32_t j = 0; j < n; ++j) {
      Value* x0 = unk(j).init.kind != g::Operand::Kind::None ? read(unk(j).init, memFrame) : ldF(unk(j).state, 0, v);
      B_.CreateStore(x0, u[j]);
      storeUnknown(j, x0);
    }
    // J by finite differences around u (newton.h): relative step, one-sided where a side is not finite.
    auto fdJacobian = [&](const std::vector<Value*>& r0) {
      std::vector<Value*> J(static_cast<size_t>(n) * n);
      for (uint32_t j = 0; j < n; ++j) {
        Value* saved = B_.CreateLoad(vt, u[j]);
        Value* absS = v.abs(saved);
        Value* m = B_.CreateSelect(B_.CreateFCmpOLT(absS, v.cf(newton::kStepFloor)), v.cf(newton::kStepFloor), absS);  // std::max
        Value* step = v.mul(v.cf(newton::kStep), m);
        Value* h = B_.CreateSelect(isFinite(step), step, v.zero());
        Value* up = v.add(saved, h);
        Value* um = v.sub(saved, h);
        storeUnknown(j, up);
        evalBody();
        const std::vector<Value*> rp = residuals();
        storeUnknown(j, um);
        evalBody();
        const std::vector<Value*> rm = residuals();
        storeUnknown(j, saved);
        Value* hh = v.sub(up, um);  // the steps actually taken in float
        Value* hp = v.sub(up, saved);
        Value* hm = v.sub(saved, um);
        for (uint32_t q = 0; q < n; ++q) {
          Value* fp = isFinite(rp[q]);
          Value* fm = isFinite(rm[q]);
          Value* central = v.div(v.sub(rp[q], rm[q]), hh);
          Value* fwd = v.div(v.sub(rp[q], r0[q]), hp);
          Value* bwd = v.div(v.sub(r0[q], rm[q]), hm);
          J[q * n + j] = B_.CreateSelect(B_.CreateAnd(fp, fm), central, B_.CreateSelect(fp, fwd, bwd));
        }
      }
      return J;
    };
    // One body evaluation carrying tangents; J from the equations' tangents.
    auto adJacobian = [&]() {
      using TanV = newton::Tan<Value*>;
      Map m;
      const Frame fr{t, lanes, &m, hoist};
      std::unordered_map<uint32_t, std::vector<Value*>> tm;  // buffer → its value's tangent per direction
      for (uint32_t j = 0; j < n; ++j) {
        std::vector<Value*>& seed = tm[unk(j).value.index];
        seed.assign(n, nullptr);
        seed[j] = v.cf(1.0f);
      }
      auto tangentOf = [&](const g::Operand& o, uint32_t nzBits, uint32_t j) -> TanV {
        if (((nzBits >> j) & 1u) == 0) return {};
        return {tm.at(o.index).at(j), true};
      };
      IrOps ops{*this, v};
      for (uint32_t k = 0; k < sb.numOps; ++k) {
        const uint32_t i = sb.firstOp + k;
        const g::Op& op = s_.ops[i];
        std::vector<Value*> a;
        const auto ins = s_.inputs(op);
        const auto outs = s_.outputsOf(op);
        Value* y = nullptr;
        if (inline_[i]) {
          emitInline(i, fr, &a);
          y = m.at(outs[0].index);
        } else {  // a wide mux/demux: the rules read a[0..2] and y; take the inputs before an in-place call
          for (uint32_t q = 0; q < std::min<uint32_t>(op.numIn, 3); ++q) a.push_back(read(ins[q], fr));
          emitFrameOp(i, fr);
          y = read(outs[0], fr);
        }
        a.resize(std::max<size_t>(a.size(), 3), nullptr);
        std::vector<std::vector<Value*>> res(op.numOut, std::vector<Value*>(n, nullptr));
        std::vector<TanV> d(op.numIn), dy(op.numOut);
        uint32_t any = 0;
        for (uint32_t o = 0; o < op.numOut; ++o) any |= plan.outNz[plan.firstOut[k] + o];
        for (uint32_t j = 0; j < n; ++j) {
          if (((any >> j) & 1u) == 0) continue;
          for (uint32_t q = 0; q < op.numIn; ++q) d[q] = tangentOf(ins[q], plan.inNz[plan.firstIn[k] + q], j);
          newton::tangentOp(ops, static_cast<Atom>(op.kernel), op.numIn, op.numOut, a.data(), &y, d.data(), dy.data());
          for (uint32_t o = 0; o < op.numOut; ++o)
            if ((plan.outNz[plan.firstOut[k] + o] >> j) & 1u) res[o][j] = dy[o].v;
        }
        for (uint32_t o = 0; o < op.numOut; ++o) tm[outs[o].index] = std::move(res[o]);
      }
      std::vector<Value*> J(static_cast<size_t>(n) * n);
      for (uint32_t q = 0; q < n; ++q) {
        const g::SolveEquation& e = s_.equations[sb.firstEquation + q];
        for (uint32_t j = 0; j < n; ++j) {
          const TanV l = tangentOf(e.lhs, plan.lhsNz[q], j), r = tangentOf(e.rhs, plan.rhsNz[q], j);
          J[q * n + j] = l.on && r.on ? v.sub(l.v, r.v) : l.on ? l.v : r.on ? v.neg(r.v) : v.zero();
        }
      }
      return J;
    };
    auto iteration = [&]() {
      std::vector<Value*> J, r0;
      if (plan.ad) {
        J = adJacobian();
        r0 = residuals();
        // Lanes whose tangent Jacobian is not finite take finite differences (a rarely taken branch).
        Value* bad = nullptr;
        for (Value* x : J) {
          Value* nf = B_.CreateNot(isFinite(x));
          bad = bad ? B_.CreateOr(bad, nf) : nf;
        }
        Value* anyBad = lanes == 1 ? bad : B_.CreateOrReduce(bad);
        llvm::BasicBlock* pre = B_.GetInsertBlock();
        llvm::BasicBlock* fdBB = llvm::BasicBlock::Create(C_, "newton_fd", F_);
        llvm::BasicBlock* join = llvm::BasicBlock::Create(C_, "newton_j", F_);
        B_.CreateCondBr(anyBad, fdBB, join);
        B_.SetInsertPoint(fdBB);
        const std::vector<Value*> Jfd = fdJacobian(r0);
        std::vector<Value*> Jsel(J.size());
        for (size_t e = 0; e < J.size(); ++e) Jsel[e] = B_.CreateSelect(bad, Jfd[e], J[e]);
        llvm::BasicBlock* fdEnd = B_.GetInsertBlock();
        B_.CreateBr(join);
        B_.SetInsertPoint(join);
        for (size_t e = 0; e < J.size(); ++e) {
          llvm::PHINode* p = B_.CreatePHI(vt, 2);
          p->addIncoming(J[e], pre);
          p->addIncoming(Jsel[e], fdEnd);
          J[e] = p;
        }
      } else {
        evalBody();
        r0 = residuals();
        J = fdJacobian(r0);
      }
      if (n == 1) {
        llvm::Type* dt = lanes == 1 ? f64_ : static_cast<llvm::Type*>(llvm::FixedVectorType::get(f64_, lanes));  // 1, 8, 16
        Value* uu = B_.CreateLoad(vt, u[0]);
        Value* d = B_.CreateFDiv(B_.CreateFPExt(r0[0], dt), B_.CreateFPExt(J[0], dt));
        Value* nu = B_.CreateFPTrunc(B_.CreateFSub(B_.CreateFPExt(uu, dt), d), vt);
        Value* ok = B_.CreateAnd(isFinite(d), isFinite(nu));
        B_.CreateStore(B_.CreateSelect(ok, nu, uu), u[0]);
      } else {
        // Per lane: Gaussian elimination in double with partial pivoting (newton::linearUpdate, shared with the interpreter).
        const uint32_t N8 = L_.maxSolveN * 8;
        Value* uS = relPtr(buf_, kRelSolve, L_.solveOff, B_);
        Value* rS = relPtr(buf_, kRelSolve, L_.solveOff + N8, B_);
        Value* jS = relPtr(buf_, kRelSolve, L_.solveOff + 2 * N8, B_);
        Value* mS = relPtr(buf_, kRelSolve, L_.solveOff + 2 * N8 + L_.maxSolveN * N8, B_);
        // A pair solves its halves one after the other in the same scratch (8 lanes each).
        const unsigned halves = lanes == 16 ? 2u : 1u;
        const unsigned hl = lanes == 16 ? 8u : lanes;
        llvm::Type* ht = hl == 1 ? f32_ : static_cast<llvm::Type*>(llvm::FixedVectorType::get(f32_, hl));
        const llvm::Align al(hl == 8 ? 32 : 4);
        auto part = [&](Value* x, unsigned h) { return halves == 2 ? half(x, h) : x; };
        std::vector<Value*> uh(n);
        for (unsigned h = 0; h < halves; ++h) {
          for (uint32_t j = 0; j < n; ++j)
            B_.CreateAlignedStore(part(B_.CreateLoad(vt, u[j]), h), B_.CreateConstInBoundsGEP1_64(f32_, uS, j * 8), al);
          for (uint32_t q = 0; q < n; ++q) B_.CreateAlignedStore(part(r0[q], h), B_.CreateConstInBoundsGEP1_64(f32_, rS, q * 8), al);
          for (uint32_t q = 0; q < n * n; ++q) B_.CreateAlignedStore(part(J[q], h), B_.CreateConstInBoundsGEP1_64(f32_, jS, q * 8), al);
          llvm::FunctionType* ty = llvm::FunctionType::get(void_, {ptr_, ptr_, ptr_, ptr_, i32_, i32_}, false);
          llvm::CallInst* c = callPtr(ty, tabLoad(reinterpret_cast<const void*>(&engine::newton::linearUpdate)), {uS, jS, rS, mS, c32(n), c32(hl)});
          c->setMemoryEffects(llvm::MemoryEffects::argMemOnly());
          c->addFnAttr(llvm::Attribute::WillReturn);
          for (uint32_t j = 0; j < n; ++j) {
            Value* x = B_.CreateAlignedLoad(ht, B_.CreateConstInBoundsGEP1_64(f32_, uS, j * 8), al);
            uh[j] = h == 0 ? x : concat(uh[j], x);
          }
        }
        for (uint32_t j = 0; j < n; ++j) B_.CreateStore(uh[j], u[j]);
      }
      for (uint32_t j = 0; j < n; ++j) storeUnknown(j, B_.CreateLoad(vt, u[j]));
    };
    const uint32_t iterations = std::max<uint32_t>(sb.iterations, 1);
    if (iterations == 1) iteration();
    else forLoop(c64(0), c64(iterations), 1, [&](Value*) { iteration(); });
    if (newton::bodyReadAfter(s_, sb)) evalBody();  // body values read after the block match the solution
    for (uint32_t j = 0; j < n; ++j)
      if (unk(j).state != g::kNone) st(unk(j).state, 0, B_.CreateLoad(vt, u[j]), v);
  }

  const g::Schedule& s_;
  const HostLayout& L_;
  PtrTable& tab_;
  llvm::Module& M_;
  llvm::LLVMContext& C_;
  llvm::IRBuilder<> B_;
  const GenOptions& o_;
  llvm::FastMathFlags fmf_;
  llvm::Type *f32_ = nullptr, *f64_ = nullptr, *i16_ = nullptr, *i32_ = nullptr, *i64_ = nullptr, *ptr_ = nullptr,
             *void_ = nullptr;
  llvm::StructType* kargsTy_ = nullptr;
  GenResult res_;
  // analysis
  std::vector<bool> inline_, body_, store_;
  std::vector<int32_t> grp_;
  // FD.1b (analyse()): the per-frame form's answers for the ops of run-time bounded loops.
  std::vector<bool> pfInline_, pfStore_;
  std::vector<int32_t> pfGrp_;
  bool boundedPerFrame_ = false;
  bool pfLoop_ = false;  // CP.3: emitPerFrame of a Loop region is running (emitInline's per-frame ring ops)
  std::map<std::pair<llvm::Instruction*, uint32_t>, Value*> fadeRest_;  // CP.3: (preheader, op) → delay_fade at rest
  std::vector<uint32_t> opRegion_;
  std::vector<int32_t> chainEnd_;  // per region: the last region of the chain it starts, or −1
  // OP.5 (joinEdges): per chain start, the inline ops it takes from the end of the region before it and from the
  // start of the region after it; per region, the ops a chain took from its start / end.
  std::vector<uint32_t> chainHead_, chainTail_, skipHead_, skipTail_;
  std::vector<uint32_t> chainCost_;  // per stage: the cost of its largest chain (T4.12: pair functions)
  std::vector<uint8_t> memo_;        // per region: a memo Control region (Q126)
  std::vector<uint8_t> masked_;      // per region: a memo region run in param-mask runs (TX.vca-knob2)
  // TX.uniform-branch (analyseBranches): per branch whether the slices take it, per op its taken guard and (for a taken
  // branch's select) its branch; while emitting a Block region, its guards' and branches' i1 flags.
  std::vector<uint8_t> taken_;
  std::vector<uint32_t> guardEff_, branchOf_;
  std::unordered_map<uint32_t, Value*> guardOn_, branchAll_, branchNone_;
  bool coneOn_ = false;  // DQ.1a: the stage function being emitted runs its voice cones (emitConeAsleep)
  uint32_t pickOp_ = g::kNone;
  int pick_ = -1;
  // current function
  bool rampMode_ = false;          // TX.smooth: emitting a unit's copy for a block in which one of its ramps moves
  bool steady_ = false;            // TX.smooth: emitting a stage's code for a block in which every ramp rests
  std::vector<std::pair<uint32_t, uint32_t>> rampSpans_;  // PF.3: the stage function's ramp-mode spans
  std::vector<uint8_t> unitHeld_;  // TX.smooth: per ramp, filled by the ramp-mode prologue (stageFunction)
  std::unordered_map<uint32_t, Value*> rampAct_;  // JF.2: per ramp, its `active` (i1), loaded at the function's entry
  bool voice_ = false;             // a voice stage's function
  unsigned vw_ = 8;                // its voice width: 1 (scalar lanes), 8 (a group), 16 (a pair)
  std::vector<uint8_t> local_;     // pair functions: per buffer, a value of this stage kept per group (altOff)
  std::vector<uint8_t> staged_;    // pair functions: per state entry, staged in 16-lane stack slots
  std::unordered_map<uint64_t, llvm::Value*> stageSlot_;  // (entry, lane-array offset) → its slot
  llvm::Function* F_ = nullptr;
  llvm::Instruction* entryTerm_ = nullptr;
  Value *buf_ = nullptr, *aux_ = nullptr, *gstate_ = nullptr, *vstate_ = nullptr, *vstate1_ = nullptr, *ext_ = nullptr,
        *tabArg_ = nullptr;
  Value* rampArg_ = nullptr;  // i32 argument: the host runs this block in ramp mode (StageFn `ramp`)
  Value* rec_ = nullptr;      // SW.J6: ptr argument: the function's relocation record (StageFn `rec`)
  // PX.7 parts / SW.J6: the function being emitted: relocated addressing (relPtr, bufRoot, tabLoad); a part's code
  bool rel_ = false, part_ = false;
  Value* relVal_[kRelFields] = {};                         // its relocation record's fields (relOff)
  bool relSet_[kRelFields] = {};                           // … which have their base (relDelta)
  std::vector<FnRec> recs_;                                // every function's record, in the order generated
  std::unordered_map<uint64_t, uint32_t> dynAt_;          // the function's fields after kRelFields, by what they hold
  uint32_t curStage_ = 0;                                  // the stage being emitted
  std::vector<uint32_t> bufOwner_;                         // per buffer: the one stage whose ops use it, else kNone
  uint32_t curRec_ = 0;                                    // the function being emitted
  uint32_t fnSlotBase_ = 0;                                // its first pointer-table slot
  std::unordered_map<const void*, uint32_t> fnSlots_;      // its pointers → slot − fnSlotBase_
  // SW.J6: PQ_JIT_RELOCATE=0 addresses absolutely outside parts, as before SW.J6 (an A/B switch; read once per compile).
  const bool relocOn_ = [] {
    const char* e = std::getenv("PQ_JIT_RELOCATE");
    return e == nullptr || *e != '0';
  }();
  uint32_t rampZone_ = 0;  // the first ramp buffer when the ramp buffers are the last ones (else the buffer count)
  Value *group32_ = nullptr, *frames64_ = nullptr, *group64_ = nullptr, *group1_64_ = nullptr, *lane64_ = nullptr;
  Value* runT0_ = nullptr;  // MO.2c: the first frame of the fused run being emitted (ring ops address frames from it)
  std::map<uint32_t, Value*> framesF_;  // TMM.6: regionFrames(), per oversample factor
  Value* meterOn_ = nullptr;  // i1: this block is metered (T4.5)
  llvm::AllocaInst *kargs_ = nullptr, *inArr_ = nullptr, *outArr_ = nullptr, *slot_ = nullptr;
  llvm::AllocaInst* evBuf_ = nullptr;  // SW.J2
  uint32_t wlRamped_ = 0;              // SW.J2: emitWaveLiveInline's ramped inputs and whether each one's ramp moves
  Value* wlActive_[8] = {};
  llvm::AllocaInst *chainArgs_ = nullptr, *chainIn_ = nullptr, *chainOut_ = nullptr, *chainList_ = nullptr;  // SW.2
  std::unordered_map<uint32_t, Value*> bufBase_, extPtr_, tabLoad_, statePtr_;
  Value* sideBase_[3] = {nullptr, nullptr, nullptr};  // TX.smooth-fix1: the ramp side table (global, half 0, half 1)
  llvm::Instruction* hoistIP_ = nullptr;
  uint8_t callWhich_ = 0;  // CP.4: 1 / 2: a per-frame pair's prepare / step in the kernel's place (emitFrameOp)
  // CP.4: PQ_JIT_FRAME_PAIRS=0 compiles the kernels' own calls instead (a benchmark's A/B; read once per compile).
  const bool framePairsOn_ = [] {
    const char* e = std::getenv("PQ_JIT_FRAME_PAIRS");
    return e == nullptr || *e != '0';
  }();
  // SW.J1: PQ_JIT_INLINE_CURVES=0 calls the curve kernel in loops instead (a benchmark's A/B; read once per compile).
  const bool curvesInlineOn_ = [] {
    const char* e = std::getenv("PQ_JIT_INLINE_CURVES");
    return e == nullptr || *e != '0';
  }();
  // SW.J5: PQ_JIT_PAIR_FRAMES=0 keeps a voice stage with inline curves / Wavetable frames in a per-sample loop from its
  // pair function, as before SW.J5 (an A/B switch; read once per compile).
  const bool pairFramesOn_ = [] {
    const char* e = std::getenv("PQ_JIT_PAIR_FRAMES");
    return e == nullptr || *e != '0';
  }();
  // SW.J2: PQ_JIT_INLINE_WAVETABLE=0 calls the live Wavetable's step in loops instead (an A/B switch; read once per compile).
  const bool waveLiveInlineOn_ = [] {
    const char* e = std::getenv("PQ_JIT_INLINE_WAVETABLE");
    return e == nullptr || *e != '0';
  }();
  // PQ_JIT_LOOP_SLICES=0 runs every per-sample loop frame by frame (an A/B switch; read once per compile).
  const bool loopSlicesOn_ = [] {
    const char* e = std::getenv("PQ_JIT_LOOP_SLICES");
    return e == nullptr || *e != '0';
  }();
  std::map<std::tuple<int, uint32_t, unsigned>, Value*> inv_;
};

}  // namespace

Result<GenResult> generate(const g::Schedule& s, const HostLayout& layout, PtrTable& tab, llvm::Module& m,
                           const GenOptions& options) {
  return Gen(s, layout, tab, m, options).run();
}

std::vector<uint32_t> meterUnits(const g::Schedule& s, const HostLayout& layout, const GenOptions& options) {
  llvm::LLVMContext ctx;
  llvm::Module mod("pq_units", ctx);
  PtrTable tab;
  return Gen(s, layout, tab, mod, options).units();
}

std::vector<uint8_t> pairPlan(const g::Schedule& s, const HostLayout& layout, const GenOptions& options) {
  llvm::LLVMContext ctx;
  llvm::Module m("pq_plan", ctx);
  PtrTable tab;
  return Gen(s, layout, tab, m, options).pairPlan();
}

}  // namespace pq::jit::detail
