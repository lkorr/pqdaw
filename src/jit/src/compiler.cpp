// Compiler: LLJIT for the target CPU, the IR pipeline, image assembly and the compile cache (pq/jit/compiler.h,
// pq/jit/cache.h).

#include "pq/jit/compiler.h"

#include <llvm/ExecutionEngine/Orc/CompileUtils.h>
#include <llvm/ExecutionEngine/Orc/JITTargetMachineBuilder.h>
#include <llvm/ExecutionEngine/Orc/LLJIT.h>
#include <llvm/ExecutionEngine/Orc/ObjectTransformLayer.h>
#include <llvm/ExecutionEngine/Orc/RTDyldObjectLinkingLayer.h>
#include <llvm/ExecutionEngine/Orc/ThreadSafeModule.h>
#include <llvm/ExecutionEngine/SectionMemoryManager.h>
#include <llvm/IR/LLVMContext.h>
#include <llvm/IR/Module.h>
#include <llvm/Object/COFF.h>
#include <llvm/Object/ObjectFile.h>
#include <llvm/Passes/PassBuilder.h>
#include <llvm/Transforms/Scalar/EarlyCSE.h>
#include <llvm/Transforms/Scalar/LICM.h>
#include <llvm/Transforms/Scalar/LoopPassManager.h>
#include <llvm/Transforms/Scalar/LoopRotation.h>
#include <llvm/Transforms/Scalar/LoopStrengthReduce.h>
#include <llvm/Transforms/Scalar/SROA.h>
#include <llvm/Transforms/Scalar/SimplifyCFG.h>
#include <llvm/Support/CommandLine.h>
#include <llvm/Support/Error.h>
#include <llvm/Support/ErrorHandling.h>
#include <llvm/Support/MemoryBuffer.h>
#include <llvm/Support/TargetSelect.h>
#include <llvm/Support/raw_ostream.h>
#include <llvm/Target/TargetMachine.h>
#include <llvm/TargetParser/Host.h>

#include <llvm/Bitcode/BitcodeReader.h>
#include <llvm/Bitcode/BitcodeWriter.h>
#include <llvm/IR/LegacyPassManager.h>
#include <llvm/Transforms/Utils/Cloning.h>
#include <llvm/Support/FileSystem.h>
#include <atomic>
#include <cassert>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <list>
#include <mutex>
#include <new>
#include <optional>
#include <shared_mutex>
#include <string_view>
#include <unordered_map>
#include <system_error>
#include <thread>
#include <unordered_set>
#include <functional>

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include "cache.h"
#include "codegen.h"
#include "ir_key.h"
#include "jit_image.h"

namespace pq::jit {

namespace {

double msSince(std::chrono::steady_clock::time_point t0) {
  return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
}

Error llvmError(const char* what, llvm::Error e) {
  return Error{ErrorCode::Unknown, std::string("jit: ") + what + ": " + llvm::toString(std::move(e)), {}};
}

// TMM.13-fix1 L10: an allocation LLVM cannot make ("Buffer allocation failed", SmallVector growth …) killed the process
// (exit / abort: the DAW with unsaved work). It throws std::bad_alloc instead, which Compiler::compile catches: that
// compile fails (the previous image keeps playing) and the session is poisoned (LLVM is built without exceptions, so
// its frames were unwound without their destructors: its state is not trusted again — later compiles fail at once,
// its code is never released, the app keeps running on the images it has and the interpreter). The handler allocates
// nothing.
[[noreturn]] void onLlvmBadAlloc(void*, const char*, bool) { throw std::bad_alloc(); }

void initialiseLlvmOnce() {
  static std::once_flag once;
  std::call_once(once, [] {
    llvm::install_bad_alloc_error_handler(&onLlvmBadAlloc);
    llvm::InitializeNativeTarget();
    llvm::InitializeNativeTargetAsmPrinter();
    // PF.1: no Loop Strength Reduction in the machine-code pipeline: it was 15 % (+ IV Users 3.4 %) of a compile, spent
    // on the long global stages, where it gained no run time (bench/RESULTS.md "PF.1"). Small functions still get it
    // from the light IR pipeline (SmallFunctionLsr). LLVM's options are process-wide; only the JIT runs LLVM here.
    const char* args[] = {"pqdaw", "-disable-lsr"};
    [[maybe_unused]] const bool parsed = llvm::cl::ParseCommandLineOptions(2, args, "", &llvm::nulls());
    assert(parsed && "LLVM has no -disable-lsr");
  });
}

constexpr llvm::CodeGenOptLevel kCodeGenLevels[] = {llvm::CodeGenOptLevel::None, llvm::CodeGenOptLevel::Less,
                                                     llvm::CodeGenOptLevel::Default, llvm::CodeGenOptLevel::Aggressive};

// SW.J7: tiered compile (CompileOptions::quickFirst; CompilerConfig::tierInstructions, on by default since SW.J8;
// PQ_JIT_TIERED). When the stage codes an image must compile (its misses) hold at least tierInstructions IR
// instructions, they are compiled at kQuickCodeGenLevel (None: FastISel and the fast register allocator) for a first
// image, and the final image (the session's level) is compiled after it (CompileStats::refine). Every level computes the
// same bits (tests/jit "every optimisation level"), so the swap to the final image is sample-exact. Measured
// (bench/RESULTS.md SW.J7): the machine code of a ticket edit 150 – 175 -> 45 – 60 ms (Less costs what Aggressive does;
// FastISel above None gains nothing: vector code falls back to SelectionDAG). The fast allocator's frames pass 4 KiB on
// most large codes (stack probes, __chkstk); SW.J8 allows them (the audio threads' stacks are pre-faulted,
// pq/core/audio_stack.h; a code's stack is bounded instead, kMaxStackBytes), so the quick codes keep them (tierProbes;
// without it, PQ_JIT_TIERED=1, such a code is compiled at the session's level: the SW.J7 A/B). Edit -> first plays
// (SW.J8, median of 18): ticket 208 -> 137 ms, 16-37-20 101 -> 72 ms.
constexpr uint32_t kQuickCodeGenLevel = 0;

// optLevel 1 (the default): the few IR passes generated code needs, since codegen.h already emits SSA values,
// explicit vectors and hoisted invariants: SROA (the Newton unknowns' allocas), CSE, and LICM after loop rotation,
// which keeps per-sample state (z1, phasor …) in registers across a loop. Measured against LLVM's O2/O3 pipelines
// (bench/RESULTS.md): the same run time within noise at 3–5× less compile time. InstCombine is left out on purpose:
// with it the interleaved fused loops ran slower (chain32_fast 4.5 vs 3.8 ns/sample).
//
// PF.1: Loop Strength Reduction runs here, on small functions only, instead of in the machine-code pipeline (which runs
// it on every loop; -disable-lsr, initialiseLlvmOnce). On the long global stages it cost ~15 % of a compile and
// gained nothing; on small voice loops it still pays (fm_osc x8: 1.15 vs 1.40 ns/voice-sample without it). PX.7: nor
// on the parts of a split global stage ("pq-no-lsr", codegen.cpp), which are small functions of the same long code.
constexpr unsigned kLsrMaxInstructions = 2000;
struct SmallFunctionLsr : llvm::PassInfoMixin<SmallFunctionLsr> {
  llvm::FunctionToLoopPassAdaptor lsr = llvm::createFunctionToLoopPassAdaptor(llvm::LoopStrengthReducePass());
  llvm::PreservedAnalyses run(llvm::Function& f, llvm::FunctionAnalysisManager& fam) {
    if (f.getInstructionCount() > kLsrMaxInstructions || f.hasFnAttribute("pq-no-lsr")) return llvm::PreservedAnalyses::all();
    return lsr.run(f, fam);
  }
};

llvm::ModulePassManager lightPipeline() {
  llvm::FunctionPassManager fpm;
  fpm.addPass(llvm::SROAPass(llvm::SROAOptions::ModifyCFG));
  fpm.addPass(llvm::EarlyCSEPass(true));
  fpm.addPass(llvm::SimplifyCFGPass());
  llvm::LoopPassManager lpm;
  lpm.addPass(llvm::LoopRotatePass());
  lpm.addPass(llvm::LICMPass(llvm::LICMOptions()));
  fpm.addPass(llvm::createFunctionToLoopPassAdaptor(std::move(lpm), /*UseMemorySSA=*/true));
  fpm.addPass(llvm::SimplifyCFGPass());
  fpm.addPass(SmallFunctionLsr());
  llvm::ModulePassManager mpm;
  mpm.addPass(llvm::createModuleToFunctionPassAdaptor(std::move(fpm)));
  return mpm;
}

// PX.5: a stage code: the machine code of a stage (or pair) function, or of the ramp-mode functions one calls, in its
// own JITDylib, keyed by its own IR (canonical names) and the compile options / target / binary (the stage key).
// Shared by every image code that contains an equal one (an edit recompiles only the stages it changed, equal stages
// of other units compile once) and released with the last of them, or later (Session::retained); through the gate,
// as SharedCode.
struct StageCode {
  detail::Key key;
  std::string sym;  // its first function's symbol (stageSymbol(key, 0)): a stage code's stage function
  llvm::orc::ExecutionSession* es = nullptr;
  llvm::orc::JITDylib* jd = nullptr;
  detail::StageFn fn = nullptr;
  std::vector<uint8_t> object;  // the COFF object (for its file in the disk cache)
  uint64_t heldBytes = 0;       // OPT G2a: the memory it holds: the object and the block it is linked into
  uint32_t irInstructions = 0;  // after optimisation
  bool stackProbes = false;
  uint32_t frameBytes = 0;  // SW.J8: its own functions' frames, summed (objectFrameBytes)
  uint32_t stackBytes = 0;  // … plus the deepest of the codes it calls (deps): one call's stack, <= kMaxStackBytes
  bool quick = false;  // SW.J7: compiled at the quick tier (kQuickCodeGenLevel): shared while live, never retained or stored
  std::vector<std::shared_ptr<StageCode>> deps;  // the stage codes of the functions it calls (its JITDylib links them)
  // (a stage code of ramp-mode functions: `fn` is its first; its stage function finds the others by symbol)
  StageCode() = default;
  StageCode(const StageCode&) = delete;
  StageCode& operator=(const StageCode&) = delete;
  ~StageCode() {
    if (es != nullptr && jd != nullptr) llvm::consumeError(es->removeJITDylib(*jd));
  }
};

// One image's machine code: its stage codes, the stage functions, and the pointer-table slots after the host's.
// Shared by every live image with the same key; released with the last of them (CodeReleaser: while no compile runs
// in the session, never waiting for one — M1 review L6), which lets go of its stage codes.
struct SharedCode {
  detail::Key key;
  std::vector<std::shared_ptr<StageCode>> parts;  // PX.5: its distinct stage codes (callees before their callers)
  std::vector<detail::StageFn> fns;
  std::vector<detail::StageFn> pairFns;  // per stage: the two-group function or null (T1b.2)
  uint32_t pairedStages = 0;
  std::vector<const void*> fnSlots;  // pointer-table slots hostSlots…: functions (and data) inside the executable
  uint32_t hostSlots = 0;
  std::vector<uint32_t> records, stageRecords, pairRecords;  // SW.J6: the functions' relocation records (codegen.h)
  detail::Key irHash;                // recorded when compiled with CacheConfig::verify (else zero) …
  detail::Key irKey;                 // … from IR whose functions are named after this key
  bool baselineIr = false;           // … for Target::Baseline
  uint64_t objectBytes = 0;
  uint32_t objects = 0;
  bool stackProbes = false;
  uint32_t stackBytes = 0;  // SW.J8: the deepest of its parts' (StageCode::stackBytes)
  uint32_t irInstructions = 0, inlinedOps = 0, calledOps = 0, chainedOps = 0;
  SharedCode() = default;
  SharedCode(const SharedCode&) = delete;
  SharedCode& operator=(const SharedCode&) = delete;
};

}  // namespace

// PF.4 (survey #5): compiles run concurrently (BackgroundCompiler's pool). They share the LLJIT (ORC's
// ExecutionSession and object linking layer are thread-safe; each compile links its own JITDylib) and the session
// state below; each compile has its own LLVMContext and module and leases a TargetMachine of its own for the IR
// pipeline and instruction selection (a TargetMachine caches subtargets: one thread at a time). The machine code is
// compiled to an object here (orc::SimpleCompiler on the leased TargetMachine) and linked with addObjectFile, as a
// cached entry is: the same bytes whatever the number of compile threads.
struct Compiler::Session {
  std::unique_ptr<llvm::orc::LLJIT> jit;
  std::optional<llvm::orc::JITTargetMachineBuilder> jtmb;  // what LLJIT targets: makes the leased TargetMachines
  std::string cpu, features;
  uint32_t codeGenLevel = CompilerConfig::kDefaultCodeGenLevel;
  uint32_t tierInstructions = CompilerConfig::kTierOff;
  bool tierProbes = false;
  uint32_t maxStackBytes = kMaxStackBytes;  // CompilerConfig::maxStackBytes
  bool baseline = false;
  void (*beforeCompile)(void*) = nullptr;  // CompilerConfig's test hook
  void* beforeCompileUser = nullptr;

  // Idle TargetMachines per CodeGenOptLevel (one is leased per compile thread in flight; made on demand, kept for the
  // next compile). SW.J7: the quick tier leases kQuickCodeGenLevel ones.
  std::mutex tmMutex;
  std::vector<std::unique_ptr<llvm::TargetMachine>> tms[4];

  // `llvmGate`: every compile holds it SHARED while it runs (lookups, loads, LLVM); releasing machine code takes it
  // EXCLUSIVE, so code is removed only while no compile runs (TMM.13-fix1 L10: after an LLVM out-of-memory unwind
  // LLVM's state is not trusted; nothing is removed then). A release never WAITS for it (M1 review L6: an image freed
  // off the audio thread must not stall behind a compile of seconds): a release that finds a compile running parks
  // the code in `released`, and the last compile to leave frees it (drainIfIdle).
  std::shared_mutex llvmGate;
  std::mutex releaseMutex;                 // guards `released` only (held for a push or a swap)
  std::vector<SharedCode*> released;       // codes whose last image is gone, waiting for the gate
  std::vector<StageCode*> releasedStages;  // PX.5: stage codes whose last unit code is gone, waiting for the gate
  std::atomic<bool> pendingRelease{false};
  std::atomic<uint64_t> releasesDeferred{0};
  std::atomic<bool> poisoned{false};  // TMM.13-fix1 L10: LLVM ran out of memory inside a compile (see onLlvmBadAlloc)
  std::atomic<uint64_t> nextId{0};    // image numbers (PQ_JIT_DUMP) and JITDylib names
  std::atomic<uint32_t> active{0};    // compiles running (Compiling)
  uint64_t binarySalt = 0;            // CompilerConfig's test hook
  // OPT G1: quickFirst looks for the final image's stage codes one by one before it makes a first image (compileImpl,
  // cacheOnly). That takes a code generation, lost when one is missing, as in most edits: after so many misses in a row it
  // looks no more. A song opened by a new build finds them all, and gets its final images at once.
  static constexpr int32_t kStageProbes = 8;
  std::atomic<int32_t> stageProbes{kStageProbes};

  // `mutex`: short holds only (never across LLVM work or file I/O, never while a SharedCode reference is dropped):
  // the cache configuration, the counters, the live codes and the keys being compiled.
  mutable std::mutex mutex;
  CacheConfig cache;
  CacheCounters counters;
  // Live code by key (weak: an image's code lives as long as its images). Every code is released while LLJIT
  // lives (~Session).
  std::unordered_map<detail::Key, std::weak_ptr<SharedCode>, detail::KeyHash> codes;
  // PX.5: live stage codes by stage key (weak: a stage code lives as long as a unit code that links it, or `retained`).
  std::unordered_map<detail::Key, std::weak_ptr<StageCode>, detail::KeyHash> stageCodes;
  // SW.J6 (CacheConfig::verify): per IR key (ir_key.h), the hash of its code's bitcode with every value name cleared;
  // one key seen with two bitcodes is a verify mismatch (the walk missed something the code depends on).
  std::unordered_map<detail::Key, detail::Key, detail::KeyHash> irKeyBitcode;

  // PX.5: the stage codes images used most recently, kept alive after their images are gone up to kRetainedStageBytes
  // of memory (StageCode::heldBytes; least recently used out). An edit replaces the unit's JIT image with an interpreted
  // one before the new JIT compile starts (engine::ProjectProgram), so the stages it did not change would otherwise be
  // gone by then.
  // `retainMutex` guards these only; codes it lets go are dropped after it is released (their deleters take `mutex`).
  static constexpr uint64_t kRetainedStageBytes = uint64_t{32} << 20;
  std::mutex retainMutex;
  std::list<std::shared_ptr<StageCode>> retained;
  std::unordered_map<const StageCode*, std::list<std::shared_ptr<StageCode>>::iterator> retainedAt;
  uint64_t retainedBytes = 0;
  void retain(const std::vector<std::shared_ptr<StageCode>>& parts) {
    std::vector<std::shared_ptr<StageCode>> out;
    {
      std::lock_guard lock(retainMutex);
      for (const std::shared_ptr<StageCode>& p : parts) {
        if (p->quick) continue;  // SW.J7: a first-tier code goes with its image (the final image replaces it)
        if (const auto it = retainedAt.find(p.get()); it != retainedAt.end()) {
          retained.splice(retained.end(), retained, it->second);
          continue;
        }
        retainedAt[p.get()] = retained.insert(retained.end(), p);
        retainedBytes += p->heldBytes;
      }
      while (retainedBytes > kRetainedStageBytes && retained.size() > parts.size()) {  // (quick parts counted: a bound)
        retainedBytes -= retained.front()->heldBytes;
        retainedAt.erase(retained.front().get());
        out.push_back(std::move(retained.front()));
        retained.pop_front();
      }
    }
  }
  // Keys an LLVM compile is running for: another compile of the same key waits for it and shares its code (64 tracks
  // of one instrument compile once, not once per compile thread).
  std::unordered_set<detail::Key, detail::KeyHash> inflight;
  std::condition_variable inflightDone;

  // The read-write directory's size as this process last saw it (eviction bookkeeping; `storeMutex`).
  std::mutex storeMutex;
  std::filesystem::path sizedDir;
  uint64_t dirBytes = 0;
  uint32_t storesSinceScan = 0;

  // The gate held exclusive: frees one image code (letting go of its stage codes) and forgets its key unless a newer
  // code took it.
  void freeCode(SharedCode* c) noexcept {
    {
      std::lock_guard lock(mutex);
      if (auto it = codes.find(c->key); it != codes.end() && it->second.expired()) codes.erase(it);
      ++counters.codesReleased;
    }
    delete c;  // lets go of its stage codes: freed here (exclusiveBy: this thread holds the gate) unless shared
  }
  // The gate held exclusive: frees one stage code (its JITDylib) and forgets its key unless a newer code took it.
  void freeStage(StageCode* c) noexcept {
    {
      std::lock_guard lock(mutex);
      if (auto it = stageCodes.find(c->key); it != stageCodes.end() && it->second.expired()) stageCodes.erase(it);
    }
    if (poisoned.load()) c->es = nullptr;  // L10: LLVM's locks may be held: its code is leaked, never removed
    delete c;
  }
  // The gate held exclusive: frees what releases parked meanwhile.
  void drainReleased() noexcept {
    for (;;) {
      std::vector<SharedCode*> list;
      std::vector<StageCode*> stages;
      {
        std::lock_guard lock(releaseMutex);
        list.swap(released);
        stages.swap(releasedStages);
        pendingRelease.store(false);
      }
      if (list.empty() && stages.empty()) return;
      for (SharedCode* c : list) freeCode(c);
      for (StageCode* c : stages) freeStage(c);
    }
  }
  // PX.5: the session whose gate this thread holds EXCLUSIVE (a release freeing codes): a stage code dropped then is
  // freed at once (its deleter must not try_lock the gate this thread holds).
  static const Session*& exclusiveBy() noexcept {
    thread_local const Session* s = nullptr;
    return s;
  }
  struct Exclusive {  // the gate is held exclusive by this thread (taken by the caller)
    const Session* outer;
    explicit Exclusive(const Session& s) : outer(exclusiveBy()) { exclusiveBy() = &s; }
    ~Exclusive() { exclusiveBy() = outer; }
    Exclusive(const Exclusive&) = delete;
    Exclusive& operator=(const Exclusive&) = delete;
  };
  // After a compile let go of the gate: frees parked codes if no compile runs now. A release that parks after our
  // drain either finds the gate free and drains itself, or we see its flag here and drain again; a compile still
  // running drains when it leaves.
  void drainIfIdle() noexcept {
    while (pendingRelease.load() && llvmGate.try_lock()) {
      {
        Exclusive ex(*this);
        drainReleased();
      }
      llvmGate.unlock();
    }
  }
  // RAII: the gate, shared, for one compile. SW-B-14: it also marks this thread as holding the gate of this session
  // (heldBy), so a release on this thread (a dropped live code, a rejected disk entry) parks its code instead of
  // try_lock-ing a shared_mutex the same thread holds shared (undefined behaviour; MSVC's SRWLOCK merely says no).
  static const Session*& heldBy() noexcept {
    thread_local const Session* s = nullptr;
    return s;
  }
  struct Compiling {
    Session& s;
    const Session* outer;
    explicit Compiling(Session& session) : s(session), outer(heldBy()) {
      s.llvmGate.lock_shared();
      s.active.fetch_add(1);
      heldBy() = &s;
    }
    ~Compiling() {
      heldBy() = outer;
      s.active.fetch_sub(1);
      s.llvmGate.unlock_shared();
      if (outer != &s) s.drainIfIdle();  // (nested in another compile of this session on this thread: it drains)
    }
    Compiling(const Compiling&) = delete;
    Compiling& operator=(const Compiling&) = delete;
  };

  // A TargetMachine for one compile, back to the pool when the lease ends.
  struct TmLease {
    Session* s = nullptr;
    uint32_t level = 0;
    std::unique_ptr<llvm::TargetMachine> tm;
    TmLease() = default;
    TmLease(TmLease&& o) noexcept : s(o.s), level(o.level), tm(std::move(o.tm)) {}
    TmLease& operator=(TmLease&&) = delete;
    ~TmLease() {
      if (s == nullptr || tm == nullptr) return;
      std::lock_guard lock(s->tmMutex);
      s->tms[level].push_back(std::move(tm));
    }
    llvm::TargetMachine* operator->() const noexcept { return tm.get(); }
    llvm::TargetMachine& operator*() const noexcept { return *tm; }
  };
  Result<TmLease> leaseTm() { return leaseTm(codeGenLevel); }
  Result<TmLease> leaseTm(uint32_t level) {
    TmLease l;
    l.s = this;
    l.level = level;
    std::lock_guard lock(tmMutex);
    if (!tms[level].empty()) {
      l.tm = std::move(tms[level].back());
      tms[level].pop_back();
      return l;
    }
    llvm::orc::JITTargetMachineBuilder b = *jtmb;
    b.setCodeGenOptLevel(kCodeGenLevels[level]);
    auto tm = b.createTargetMachine();
    if (!tm) return llvmError("creating a target machine", tm.takeError());
    l.tm = std::move(*tm);
    return l;
  }

  ~Session() {
    codes.clear();
    {
      Exclusive ex(*this);  // every image is gone (each holds the session): nothing races this
      retainedAt.clear();
      retained.clear();
      for (SharedCode* c : released) delete c;
      released.clear();
      for (StageCode* c : releasedStages) {
        if (poisoned.load()) c->es = nullptr;
        delete c;
      }
      releasedStages.clear();
    }
    if (poisoned.load()) {  // L10: LLJIT's state is not trusted (its locks may be held): leaked, not destroyed
      (void)jit.release();
      for (auto& pool : tms)
        for (auto& tm : pool) (void)tm.release();
    }
  }
};

namespace {

// The deleter of a SharedCode (its last owner is gone): frees it if no compile runs right now, else parks it for the
// last compile to leave (Session::drainIfIdle). Never blocks on a compile (M1 review L6).
struct CodeReleaser {
  Compiler::Session* s = nullptr;
  void operator()(SharedCode* c) const noexcept {
    if (Compiler::Session::heldBy() != s && s->llvmGate.try_lock()) {  // (held shared by this thread: park it)
      {
        Compiler::Session::Exclusive ex(*s);
        s->freeCode(c);
        s->drainReleased();
      }
      s->llvmGate.unlock();
      return;
    }
    {
      std::lock_guard lock(s->releaseMutex);
      s->released.push_back(c);
      s->pendingRelease.store(true);
    }
    s->releasesDeferred.fetch_add(1);
    if (Compiler::Session::heldBy() != s) s->drainIfIdle();  // the compiles may have left between our two looks
  }
};

std::shared_ptr<SharedCode> newCode(Compiler::Session& s) {
  return std::shared_ptr<SharedCode>(new SharedCode, CodeReleaser{&s});
}

// PX.5: the deleter of a StageCode (no unit code links it any more): freed at once while this thread holds the gate
// exclusive (a unit code being freed) or can take it, else parked for the last compile to leave, like a SharedCode.
// Not counted in CacheCounters::codesReleased / releasesDeferred (those count unit codes).
struct StageReleaser {
  Compiler::Session* s = nullptr;
  void operator()(StageCode* c) const noexcept {
    if (Compiler::Session::exclusiveBy() == s) {
      s->freeStage(c);
      return;
    }
    if (Compiler::Session::heldBy() != s && s->llvmGate.try_lock()) {
      {
        Compiler::Session::Exclusive ex(*s);
        s->freeStage(c);
        s->drainReleased();
      }
      s->llvmGate.unlock();
      return;
    }
    {
      std::lock_guard lock(s->releaseMutex);
      s->releasedStages.push_back(c);
      s->pendingRelease.store(true);
    }
    if (Compiler::Session::heldBy() != s) s->drainIfIdle();
  }
};

std::shared_ptr<StageCode> newStageCode(Compiler::Session& s) {
  return std::shared_ptr<StageCode>(new StageCode, StageReleaser{&s});
}

// Keeps an image's machine code (and the session that releases it) alive. Members are destroyed in reverse order:
// the code first, while the session lives.
struct ImageCode {
  std::shared_ptr<Compiler::Session> session;
  std::shared_ptr<SharedCode> code;
  ImageCode(std::shared_ptr<Compiler::Session> s, std::shared_ptr<SharedCode> c) : session(std::move(s)), code(std::move(c)) {}
  ImageCode(const ImageCode&) = delete;
  ImageCode& operator=(const ImageCode&) = delete;
};

}  // namespace

Compiler::Compiler(std::shared_ptr<Session> s) noexcept : session_(std::move(s)) {}
Compiler::~Compiler() = default;

Result<std::unique_ptr<Compiler>> Compiler::create(const CompilerConfig& config) {
  if (config.codeGenLevel > 3) return Error{ErrorCode::InvalidArgument, "jit: codeGenLevel must be 0..3", {}};
  startBinaryIdentity();  // PF.1: hashed while LLJIT is created and the first unit is lowered
  initialiseLlvmOnce();
  auto jtmb = llvm::orc::JITTargetMachineBuilder::detectHost();
  if (!jtmb) return llvmError("detecting the host", jtmb.takeError());
  if (config.target == Target::Baseline) {
    // x86-64-v3 and what it implies, nothing of the build machine's.
    jtmb->setCPU(kBaselineCpu);
    jtmb->getFeatures() = llvm::SubtargetFeatures();
  } else {
    // Host CPU and every feature it has (AVX2, FMA, and AVX-512 where present).
    jtmb->setCPU(llvm::sys::getHostCPUName().str());
    llvm::SubtargetFeatures features;
    for (const auto& f : llvm::sys::getHostCPUFeatures()) features.AddFeature(f.first(), f.second);
    jtmb->getFeatures() = features;
  }
  jtmb->setCodeGenOptLevel(kCodeGenLevels[config.codeGenLevel]);
  auto session = std::make_shared<Session>();
  session->cpu = jtmb->getCPU();
  session->features = jtmb->getFeatures().getString();
  session->codeGenLevel = config.codeGenLevel;
  session->tierInstructions = config.tierInstructions;
  session->tierProbes = config.tierProbes;
  session->maxStackBytes = std::min(config.maxStackBytes, kMaxStackBytes);
  // SW.J7 A/B: PQ_JIT_TIERED=0 never tiers; 1 tiers at the default threshold (unless the config sets one); "probes" also
  // lets quick codes keep stack probes.
  if (const char* e = std::getenv("PQ_JIT_TIERED"); e != nullptr && *e != '\0') {
    const std::string_view v(e);
    if (v == "0") session->tierInstructions = CompilerConfig::kTierOff;
    else {
      if (session->tierInstructions == CompilerConfig::kTierOff) session->tierInstructions = CompilerConfig::kDefaultTierInstructions;
      session->tierProbes = v == "probes";  // SW.J8: "1" is the SW.J7 probe fallback (A/B)
    }
  }
  session->baseline = config.target == Target::Baseline;
  session->cache = config.cache;
  session->beforeCompile = config.beforeCompile;
  session->beforeCompileUser = config.beforeCompileUser;
  session->binarySalt = config.binarySalt;
  llvm::orc::LLJITBuilder builder;
  builder.setJITTargetMachineBuilder(std::move(*jtmb)).setSupportConcurrentCompilation(true);
  // LLJIT's own layer for COFF, but every object in ONE block of memory. Its default takes a block per section, and an object's
  // unwind records reach its code and its unwind info by 32-bit offsets: in a process of several GB the blocks could be more than
  // 4 GB apart, for which LLVM ends the process (report_fatal_error: nothing to catch). It is less memory too, each block being
  // a multiple of 64 KiB: 40 images of 15 KB of code committed 279 instead of 422 KB each.
  builder.setObjectLinkingLayerCreator(
      [](llvm::orc::ExecutionSession& es, llvm::jitlink::JITLinkMemoryManager&) -> llvm::Expected<std::unique_ptr<llvm::orc::ObjectLayer>> {
        auto layer = std::make_unique<llvm::orc::RTDyldObjectLinkingLayer>(
            es, [](const llvm::MemoryBuffer&) { return std::make_unique<llvm::SectionMemoryManager>(nullptr, true); });
        layer->setOverrideObjectFlagsWithResponsibilityFlags(true);
        layer->setAutoClaimResponsibilityForObjectSymbols(true);
        return layer;
      });
  if (auto err = builder.prepareForConstruction()) return llvmError("configuring LLJIT", std::move(err));
  session->jtmb = *builder.JTMB;  // as LLJIT has it (prepareForConstruction may adjust it)
  auto jit = builder.create();
  if (!jit) return llvmError("creating LLJIT", jit.takeError());
  session->jit = std::move(*jit);
  if (auto tm = session->leaseTm(); !tm) return std::move(tm).error();  // the first TargetMachine: fails here, not later
  return std::unique_ptr<Compiler>(new Compiler(std::move(session)));
}

const std::string& Compiler::hostCpu() const noexcept { return session_->cpu; }
const std::string& Compiler::hostFeatures() const noexcept { return session_->features; }

void Compiler::setCache(const CacheConfig& cache) {
  {
    std::lock_guard lock(session_->mutex);
    session_->cache = cache;
  }
  std::lock_guard lock(session_->storeMutex);
  session_->sizedDir.clear();  // size the (new) directory again at the next store
}

CacheConfig Compiler::cache() const {
  std::lock_guard lock(session_->mutex);
  return session_->cache;
}

CacheCounters Compiler::counters() const {
  std::lock_guard lock(session_->mutex);
  CacheCounters c = session_->counters;
  c.releasesDeferred = session_->releasesDeferred.load();
  std::lock_guard retain(session_->retainMutex);
  c.retainedBytes = session_->retainedBytes;
  return c;
}

namespace {

using detail::Key;

// The generated IR's hash (CacheConfig::verify): the module printed right after code generation, with the function
// names the key gives it. `fnSlots` receives the pointer-table slots code generation added after the host's.
Result<Key> irDigest(const graph::Schedule& schedule, const detail::HostLayout& layout, std::vector<const void*> hostTab,
                     const detail::GenOptions& go, const llvm::TargetMachine& tm, std::vector<const void*>& fnSlots) {
  detail::PtrTable tab;
  for (const void* p : hostTab) tab.slot(p);
  llvm::LLVMContext ctx;
  llvm::Module mod("pq_verify", ctx);
  mod.setDataLayout(tm.createDataLayout());
  mod.setTargetTriple(tm.getTargetTriple());
  auto gen = detail::generate(schedule, layout, tab, mod, go);
  if (!gen) return std::move(gen).error();
  std::string text;
  llvm::raw_string_ostream os(text);
  for (const llvm::Function& f : mod) f.print(os);  // the functions only: the module header names the module
  os.flush();
  fnSlots.assign(tab.ptrs().begin() + static_cast<std::ptrdiff_t>(hostTab.size()), tab.ptrs().end());
  return detail::hashBytes(text.data(), text.size());
}

// PF.4 (survey #7) / PX.5: every stage code is compiled to its own object. While a compile is the session's
// only one (an edit: its latency matters) and its stage codes to compile hold at least kParallelInstructions IR
// instructions, a helper thread takes codes too (largest first, from a shared queue); with other compiles running
// every core is busy already. An object depends on its stage code's IR only, so the code is the same bytes whatever the
// threads. 3 or more threads gained nothing on the 30-track fixture (PF.4: its largest function is the critical path);
// PX.7 split that function (a global stage's parts), so an edit now uses up to 1 + kCompileHelpers threads.
constexpr uint64_t kParallelInstructions = 3000;
// PX.7: helper threads of one compile (with this one: 4 threads; a split global stage is 4 – 8 parts).
constexpr size_t kCompileHelpers = 3;

// The COFF object calls __chkstk (a stage function with a frame over 4 KiB: CompileStats::stackProbes). False if the
// object does not parse (linking it fails later).
bool objectCallsChkstk(const std::vector<uint8_t>& object) {
  const llvm::StringRef bytes(reinterpret_cast<const char*>(object.data()), object.size());
  auto file = llvm::object::ObjectFile::createObjectFile(llvm::MemoryBufferRef(bytes, "pq_stage"));
  if (!file) {
    llvm::consumeError(file.takeError());
    return false;
  }
  for (const llvm::object::SymbolRef& sym : (*file)->symbols()) {
    auto name = sym.getName();
    if (!name) {
      llvm::consumeError(name.takeError());
      return false;
    }
    if (*name == "__chkstk" || *name == "__chkstk_ms" || *name == "___chkstk_ms") return true;
  }
  return false;
}

// OPT G1: the bytes are a COFF object that defines `symbol` (a stage code read from disk is linked only if so).
bool objectDefines(const std::vector<uint8_t>& object, const std::string& symbol) {
  const llvm::StringRef bytes(reinterpret_cast<const char*>(object.data()), object.size());
  auto file = llvm::object::ObjectFile::createObjectFile(llvm::MemoryBufferRef(bytes, "pq_stage"));
  if (!file) {
    llvm::consumeError(file.takeError());
    return false;
  }
  for (const llvm::object::SymbolRef& sym : (*file)->symbols()) {
    auto name = sym.getName();
    auto flags = sym.getFlags();
    const bool found = name && flags && *name == symbol && (*flags & llvm::object::BasicSymbolRef::SF_Undefined) == 0;
    if (!name) llvm::consumeError(name.takeError());
    if (!flags) llvm::consumeError(flags.takeError());
    if (found) return true;
  }
  return false;
}

// SW.J8: the stack the functions of a COFF object use, from their unwind info (.pdata → .xdata: pushes, allocations,
// saves are inside those), summed over the functions (a stage code's functions may call each other: a ramp-mode
// stage function calls its others), each + 8 (the return address) + 64 (stack realignment for 32 / 64-byte vector
// spills, not in the unwind codes), + 64 for the leaf functions without unwind info. UINT32_MAX if the object or an
// unwind record does not parse (never linked: kMaxStackBytes).
uint32_t objectFrameBytes(const llvm::object::ObjectFile& file) {
  const auto* coff = llvm::dyn_cast<llvm::object::COFFObjectFile>(&file);
  if (coff == nullptr) return UINT32_MAX;
  constexpr uint32_t kBad = UINT32_MAX;
  llvm::StringRef pdata, xdata;
  llvm::object::SectionRef pdataSec;
  uint64_t xdataIndex = UINT64_MAX;
  for (const llvm::object::SectionRef& sec : coff->sections()) {
    auto name = sec.getName();
    if (!name) {
      llvm::consumeError(name.takeError());
      return kBad;
    }
    if (*name != ".pdata" && *name != ".xdata") continue;
    auto contents = sec.getContents();
    if (!contents) {
      llvm::consumeError(contents.takeError());
      return kBad;
    }
    if (*name == ".pdata") pdata = *contents, pdataSec = sec;
    else xdata = *contents, xdataIndex = sec.getIndex();
  }
  uint64_t total = 64;
  if (pdata.empty()) return static_cast<uint32_t>(total);
  if (xdata.empty() || pdata.size() % 12 != 0) return kBad;
  auto u16 = [&](size_t at) { return static_cast<uint32_t>(static_cast<uint8_t>(xdata[at]) | static_cast<uint8_t>(xdata[at + 1]) << 8); };
  uint32_t records = 0;
  for (const llvm::object::RelocationRef& rel : pdataSec.relocations()) {
    const uint64_t at = rel.getOffset();
    if (at % 12 != 8 || at + 4 > pdata.size()) continue;  // the unwind-info field of a RUNTIME_FUNCTION
    const llvm::object::symbol_iterator sym = rel.getSymbol();
    if (sym == coff->symbol_end()) return kBad;
    auto symSec = sym->getSection();
    auto symValue = sym->getValue();
    if (!symSec || !symValue) {
      if (!symSec) llvm::consumeError(symSec.takeError());
      if (!symValue) llvm::consumeError(symValue.takeError());
      return kBad;
    }
    if (*symSec == coff->section_end() || (*symSec)->getIndex() != xdataIndex) return kBad;
    uint32_t addend = 0;
    std::memcpy(&addend, pdata.data() + at, 4);  // (COFF: the addend is in place)
    const uint64_t info = *symValue + addend;
    if (info + 4 > xdata.size()) return kBad;
    const auto version = static_cast<uint8_t>(xdata[info]) & 7u;
    const uint32_t codes = static_cast<uint8_t>(xdata[info + 2]);
    if ((version != 1 && version != 2) || info + 4 + 2ull * codes > xdata.size()) return kBad;
    uint64_t frame = 8 + 64;
    for (uint32_t k = 0; k < codes;) {
      const uint32_t code = u16(info + 4 + 2ull * k);
      const uint32_t op = (code >> 8) & 15u, opInfo = code >> 12;
      auto slot = [&](uint32_t i) { return k + i < codes ? u16(info + 4 + 2ull * (k + i)) : 0u; };
      switch (op) {
        case 0: frame += 8, k += 1; break;                    // UWOP_PUSH_NONVOL
        case 1:                                               // UWOP_ALLOC_LARGE
          if (opInfo == 0) frame += 8ull * slot(1), k += 2;
          else frame += slot(1) | static_cast<uint64_t>(slot(2)) << 16, k += 3;
          break;
        case 2: frame += 8ull * opInfo + 8, k += 1; break;   // UWOP_ALLOC_SMALL
        case 3: k += 1; break;                                // UWOP_SET_FPREG
        case 4: case 8: k += 2; break;                        // UWOP_SAVE_NONVOL, UWOP_SAVE_XMM128 (inside an allocation)
        case 5: case 9: k += 3; break;                        // …_FAR
        case 6: k += version == 2 ? 1 : 2; break;             // UWOP_EPILOG (version 2) / SAVE_XMM (version 1)
        case 10: frame += opInfo == 0 ? 40 : 48, k += 1; break;  // UWOP_PUSH_MACHFRAME
        default: return kBad;
      }
    }
    total += frame;
    ++records;
  }
  if (records != pdata.size() / 12) return kBad;  // a RUNTIME_FUNCTION without a relocated unwind-info field
  return total > kBad - 1 ? kBad : static_cast<uint32_t>(total);
}

uint32_t objectFrameBytes(const std::vector<uint8_t>& object) {
  const llvm::StringRef bytes(reinterpret_cast<const char*>(object.data()), object.size());
  auto file = llvm::object::ObjectFile::createObjectFile(llvm::MemoryBufferRef(bytes, "pq_stage"));
  if (!file) {
    llvm::consumeError(file.takeError());
    return UINT32_MAX;
  }
  return objectFrameBytes(**file);
}

// PX.5: the symbol of function `index` of a stage code in its object (0: the stage function).
std::string stageSymbol(const detail::Key& key, uint32_t index) { return "pqs_" + key.hex() + "_" + std::to_string(index); }


// PX.7: a code slot that holds an aux offset (detail::kAuxSlotTag) or (SW.J6) a host slot's index (kHostSlotTag), not a
// pointer: the same in every image of the key, resolved per image (attach).
bool auxSlot(const void* p) noexcept {
  return (reinterpret_cast<uintptr_t>(p) & (detail::kAuxSlotTag | detail::kHostSlotTag)) != 0;
}

bool insideBinary(const void* p, const detail::BinaryIdentity& bin) noexcept {
  const auto a = reinterpret_cast<uintptr_t>(p);
  return bin.ok && a >= bin.base && a < bin.base + bin.size;
}

}  // namespace

namespace {
VoiceCode resolveVoiceCode(VoiceCode vc, bool avx512) noexcept {
  if (vc == VoiceCode::Auto) vc = avx512 ? VoiceCode::Pairs512 : VoiceCode::Pairs256;
  if (vc == VoiceCode::Pairs512 && !avx512) vc = VoiceCode::Pairs256;
  return vc;
}
}  // namespace

Result<std::unique_ptr<engine::ProgramImage>> Compiler::compile(const graph::Schedule& schedule, const CompileOptions& options,
                                                                CompileStats* stats) {
  if (session_->poisoned.load())
    return Error{ErrorCode::Unsupported,
                 "jit: LLVM ran out of memory in an earlier compile; this session compiles no more (the images that play "
                 "keep playing; save and restart pqdaw to compile again)", {}};
  try {
    return compileGuarded(schedule, options, stats);
  } catch (const std::bad_alloc&) {  // TMM.13-fix1 L10 (onLlvmBadAlloc)
    session_->poisoned.store(true);
    return Error{ErrorCode::Overflow,
                 "jit: out of memory while compiling (LLVM); the previous image keeps playing; save your work and restart "
                 "pqdaw to compile again", {}};
  }
}

void simulateLlvmOutOfMemory() { llvm::report_bad_alloc_error("simulated (tests)"); }

Result<std::unique_ptr<engine::ProgramImage>> Compiler::compileGuarded(const graph::Schedule& schedule,
                                                                       const CompileOptions& options, CompileStats* stats) {
  if (!options.quickFirst) return compileImpl(schedule, options, stats, false, true, false);
  CompileOptions o = options;
  o.quickFirst = false;
  // SW.J7: a first image may compile its new stage codes at the quick tier (kQuickCodeGenLevel; compileImpl decides by
  // their size and sets CompileStats::refine).
  const bool tier = session_->tierInstructions != CompilerConfig::kTierOff && session_->codeGenLevel > kQuickCodeGenLevel;
  // A quick code whose OWN frames pass the stack bound is compiled at the session's level inside compileImpl; one that passes it
  // only with its callees' frames is known when it is linked, its callees compiled. Then the image is made again without the quick
  // tier (it spills every value: several times the final code's stack), so that only a unit the final level cannot hold either is
  // refused. Before, such a unit was refused at once and stayed interpreted for good.
  auto firstImage = [&](const CompileOptions& op, bool store) {
    uint64_t tooDeep = 0;
    auto r = compileImpl(schedule, op, stats, false, store, tier, &tooDeep);
    if (r.ok() || !tier || tooDeep == 0) return r;
    r = compileImpl(schedule, op, stats, false, store, false);
    if (r.ok() && stats != nullptr) stats->stackRetries = 1;
    return r;
  };
  const VoiceCode vc = resolveVoiceCode(o.voiceCode, session_->features.find("+avx512f") != std::string::npos);
  if (vc != VoiceCode::Pairs256 && vc != VoiceCode::Pairs512) return firstImage(o, true);
  // Q111 C: the final image if the cache has it (memory, disk, AOT seed: about a millisecond) …
  auto cached = compileImpl(schedule, o, stats, true, true, false);
  if (cached.ok() || cached.error().code != ErrorCode::NotFound) return cached;
  // … else voice groups only, when the paired stages are most of the unit (SW-B-08: else the first image costs about
  // what the final one does, and the final one would come twice as late: a small instrument before a big Reverb).
  if (pairedOpShare(schedule, o) <= 0.5) return firstImage(o, true);
  CompileOptions q = o;
  q.voiceCode = VoiceCode::Groups;
  auto first = firstImage(q, false);
  if (first.ok() && stats != nullptr) stats->refine = true;
  return first;
}

double Compiler::pairedOpShare(const graph::Schedule& schedule, const CompileOptions& options) const {
  const VoiceCode vc = resolveVoiceCode(options.voiceCode, session_->features.find("+avx512f") != std::string::npos);
  if ((vc != VoiceCode::Pairs256 && vc != VoiceCode::Pairs512) || schedule.ops.empty()) return 0.0;
  detail::PtrTable tab;
  auto host = detail::buildHost(schedule, options.maxBlockFrames, options.maxVoiceGroups, options.resources, true, tab,
                                options.sleep);
  if (!host) return 0.0;
  detail::GenOptions go;
  go.cpu = session_->cpu;
  go.features = session_->features;
  go.pairs = true;
  const std::vector<uint8_t> plan = detail::pairPlan(schedule, (*host)->layout_, go);
  size_t paired = 0;
  for (size_t k = 0; k < plan.size() && k < schedule.stages.size(); ++k)
    if (plan[k]) paired += schedule.stages[k].numOps;
  return static_cast<double>(paired) / static_cast<double>(schedule.ops.size());
}

Result<std::unique_ptr<engine::ProgramImage>> Compiler::compileImpl(const graph::Schedule& schedule, const CompileOptions& options,
                                                                    CompileStats* stats, bool cacheOnly, bool storeEntry,
                                                                    bool tier, uint64_t* refusedStack) {
  using clock = std::chrono::steady_clock;
  using Source = CompileStats::Source;
  const auto t0 = clock::now();
  CompileStats st;
  if (options.optLevel > 3) return Error{ErrorCode::InvalidArgument, "jit: optLevel must be 0..3", {}};
  // Voice code (T1b.2): pairs where possible; 512-bit pairs only where the target has AVX-512F.
  auto resolve = [&](bool avx512) { return resolveVoiceCode(options.voiceCode, avx512); };
  const VoiceCode vc = resolve(session_->features.find("+avx512f") != std::string::npos);
  const VoiceCode baselineVc = resolve(false);  // what a Target::Baseline compiler makes of the same options
  const bool pairs = vc == VoiceCode::Pairs256 || vc == VoiceCode::Pairs512;
  detail::PtrTable tab;
  auto host = detail::buildHost(schedule, options.maxBlockFrames, options.maxVoiceGroups, options.resources, pairs, tab,
                                options.sleep);
  if (!host) return std::move(host).error();
  std::unique_ptr<detail::JitImage> image = std::move(host.value());
  st.hostMs = msSince(t0);
  const auto hostSlots = static_cast<uint32_t>(tab.ptrs().size());

  Session& s = *session_;
  Session::Compiling compiling(s);  // PF.4: shared with the other compiles; code is released only between them
  CacheConfig cc;
  {
    std::lock_guard lock(s.mutex);
    cc = s.cache;
  }
  auto tc = clock::now();
  const detail::BinaryIdentity& bin = detail::binaryIdentity();
  const Key digest = detail::codegenDigest(schedule, image->layout_, hostSlots);
  detail::KeyOptions ko{s.cpu, s.features, s.codeGenLevel, options.optLevel, options.contract, static_cast<uint8_t>(vc),
                        detail::loopSlicesOn()};
  Key binary = bin.hash;
  binary.lo ^= s.binarySalt;
  const Key key = detail::cacheKey(digest, ko, binary);
  const uint64_t id = s.nextId.fetch_add(1);  // the image's number in this process (PQ_JIT_DUMP)
  auto count = [&](uint64_t CacheCounters::*field) {
    std::lock_guard lock(s.mutex);
    ++(s.counters.*field);
  };
  // PX.5: the stage code of `stageKey`: a live one (shared), else `object` linked into a JITDylib of its own (its top
  // function looked up now: no linking on the audio thread) and registered. Null if the object does not link.
  // PX.7: a new code's function is looked up later, with every other new code of this image, by linkPending (one lookup:
  // ORC links their objects together, measured: one lookup per object was most of a warm open's time).
  std::vector<std::shared_ptr<StageCode>> pending;
  uint64_t tooDeep = 0;  // SW.J8: the deepest stack of a code linkStage refused (kMaxStackBytes; UINT32_MAX: no unwind)
  auto liveStage = [&](const Key& stageKey) -> std::shared_ptr<StageCode> {
    std::lock_guard lock(s.mutex);
    const auto it = s.stageCodes.find(stageKey);
    return it != s.stageCodes.end() ? it->second.lock() : nullptr;
  };
  auto linkStage = [&](const Key& stageKey, const std::vector<uint8_t>& object, uint32_t irInstructions,
                       const std::vector<std::shared_ptr<StageCode>>& deps, bool quick) -> std::shared_ptr<StageCode> {
    if (std::shared_ptr<StageCode> live = liveStage(stageKey)) return live;
    auto c = newStageCode(s);
    c->key = stageKey;
    c->sym = stageSymbol(stageKey, 0);
    c->object = object;
    c->irInstructions = irInstructions;
    c->quick = quick;
    const llvm::StringRef bytes(reinterpret_cast<const char*>(object.data()), object.size());
    auto file = llvm::object::ObjectFile::createObjectFile(llvm::MemoryBufferRef(bytes, "pq_stage"));
    if (!file) {
      llvm::consumeError(file.takeError());
      return nullptr;
    }
    for (const llvm::object::SymbolRef& sym : (*file)->symbols()) {
      auto name = sym.getName();
      if (!name) {
        llvm::consumeError(name.takeError());
        return nullptr;
      }
      if (*name == "__chkstk" || *name == "__chkstk_ms" || *name == "___chkstk_ms") c->stackProbes = true;
    }
    // OPT G2a: linked, it is one block (Compiler::create): its code and its data in whole pages, in all a multiple of 64 KiB.
    uint64_t code = 0, data = 0;
    for (const llvm::object::SectionRef& sec : (*file)->sections()) (sec.isText() ? code : data) += sec.getSize();
    const auto whole = [](uint64_t n, uint64_t unit) { return (n + unit - 1) / unit * unit; };
    c->heldBytes = object.size() + whole(whole(code, 4096) + whole(data, 4096), 65536);
    // SW.J8: one call's stack (its frames + the deepest callee's) within what the audio threads pre-fault.
    c->frameBytes = objectFrameBytes(**file);
    uint64_t deepest = 0;
    for (const std::shared_ptr<StageCode>& d : deps) deepest = std::max<uint64_t>(deepest, d->stackBytes);
    const uint64_t stack = static_cast<uint64_t>(c->frameBytes) + deepest;
    if (stack > s.maxStackBytes) {
      tooDeep = std::max<uint64_t>(tooDeep, stack);
      return nullptr;
    }
    c->stackBytes = static_cast<uint32_t>(stack);
    auto jd = s.jit->createJITDylib("pq_code" + std::to_string(s.nextId.fetch_add(1)));
    if (!jd) {
      llvm::consumeError(jd.takeError());
      return nullptr;
    }
    c->es = &s.jit->getExecutionSession();
    c->jd = &*jd;  // from here `c` owns the JITDylib: released if anything below fails
    c->deps = deps;
    for (const std::shared_ptr<StageCode>& d : deps) c->jd->addToLinkOrder(*d->jd);  // the functions it calls
    if (llvm::Error err = s.jit->addObjectFile(*c->jd, llvm::MemoryBuffer::getMemBufferCopy(bytes, "pq_stage"))) {
      llvm::consumeError(std::move(err));
      return nullptr;
    }
    pending.push_back(c);
    return c;
  };
  // Looks up the functions of the codes linkStage made (their objects are linked now, not on the audio thread) and
  // registers them for sharing. False if any does not link (the caller drops them).
  auto linkPending = [&]() -> bool {
    if (pending.empty()) return true;
    llvm::orc::ExecutionSession& es = s.jit->getExecutionSession();
    std::vector<llvm::orc::JITDylib*> jds;
    llvm::orc::SymbolLookupSet names;
    for (const auto& c : pending) {
      jds.push_back(c->jd);
      names.add(s.jit->mangleAndIntern(c->sym));
    }
    auto found = es.lookup(llvm::orc::makeJITDylibSearchOrder(jds), std::move(names));
    std::vector<std::shared_ptr<StageCode>> done = std::move(pending);
    pending.clear();
    if (!found) {
      llvm::consumeError(found.takeError());
      return false;
    }
    for (const auto& c : done) {
      const auto it = found->find(s.jit->mangleAndIntern(c->sym));
      if (it == found->end()) return false;
      c->fn = it->second.getAddress().toPtr<detail::StageFn>();
    }
    // Developer aid (DQ.1c): PQ_JIT_MAP=<file> appends "<hex address> <symbol>" per linked stage function, the
    // --jit-map of tools/bench/symbolize_samples.py (with PQ_JIT_DUMP's assembly: tools/bench/annotate_jit.py).
    if (const char* map = std::getenv("PQ_JIT_MAP"); map != nullptr && *map != '\0')
      if (FILE* f = std::fopen(map, "a")) {
        for (const auto& c : done)
          std::fprintf(f, "%llx %s\n", static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(c->fn)), c->sym.c_str());
        std::fclose(f);
      }
    std::lock_guard lock(s.mutex);
    for (const auto& c : done) s.stageCodes[c->key] = c;
    return true;
  };

  detail::GenOptions go;
  go.contract = options.contract;
  go.cpu = s.cpu;
  go.features = s.features;
  go.prefix = "pq_" + key.hex();
  go.scalarLanes = vc == VoiceCode::ScalarLanes;
  go.pairs = pairs;
  go.pairsZmm = vc == VoiceCode::Pairs512;

  // Hands `code` to the image (its stage and pair functions, its pointer table: the host's slots + the code's).
  auto attach = [&](const std::shared_ptr<SharedCode>& code, Source source) -> Result<std::unique_ptr<engine::ProgramImage>> {
    std::vector<const void*>& t = tab.ptrs();
    t.resize(hostSlots);  // (a compile left its own slots here: the code's, unresolved)
    for (const void* p : code->fnSlots) {  // (PX.7: an aux slot resolved to this image's aux block; SW.J6: a host slot)
      const auto v = reinterpret_cast<uintptr_t>(p);
      if ((v & detail::kAuxSlotTag) != 0) t.push_back(image->host_.aux() + (v & ~detail::kAuxSlotTag));
      else if ((v & detail::kHostSlotTag) != 0) {
        const void* host = t[v & ~detail::kHostSlotTag];  // (< hostSlots: validated)
        t.push_back(host);
      }
      else t.push_back(p);
    }
    image->recs_.assign(code->records.begin(), code->records.end());
    image->stageRec_.assign(code->stageRecords.begin(), code->stageRecords.end());
    image->pairRec_.assign(code->pairRecords.begin(), code->pairRecords.end());
    image->fns_.assign(code->fns.begin(), code->fns.end());
    image->pairFns_.assign(code->pairFns.begin(), code->pairFns.end());
    image->scalarLanes_ = go.scalarLanes;
    detail::finishPairs(*image, schedule);
    image->host_.setMeterUnits(detail::meterUnits(schedule, image->layout_, go));  // T4.5
    image->tab_.assign(t.begin(), t.end());
    image->codeOwner_ = std::make_shared<ImageCode>(session_, code);
    s.retain(code->parts);  // PX.5: most recently used
    st.source = source;
    st.objectBytes = code->objectBytes;
    st.objects = code->objects;
    st.stackProbes = code->stackProbes;
    st.stackBytes = code->stackBytes;
    st.irInstructions = code->irInstructions;
    st.inlinedOps = code->inlinedOps;
    st.calledOps = code->calledOps;
    st.chainedOps = code->chainedOps;
    st.pairedStages = code->pairedStages;
    if (source != Source::Compiled) st.cacheMs = msSince(tc);
    st.totalMs = msSince(t0);
    if (const char* log = std::getenv("PQ_JIT_STATS"); log != nullptr && *log != '\0')  // SW.J6 (compiler.h)
      if (FILE* f = std::fopen(log, "a")) {
        static constexpr const char* kSource[] = {"compiled", "memory", "disk", "aot"};
        std::fprintf(f, "%s total %.1f host %.1f codegen %.1f key %.1f optimise %.1f machine %.1f cache %.1f stages %u compiled %u shared buffers %u KB key fallbacks %u%s%s\n",
                     kSource[static_cast<int>(source)], st.totalMs, st.hostMs, st.codegenMs, st.keyMs, st.optimiseMs,
                     st.machineCodeMs, st.cacheMs, st.stagesCompiled, st.stagesShared, image->layout_.solveOff / 256u, st.keyFallbacks,
                     st.quickTier ? " quick tier" : "", st.stackProbes ? " stack probes" : "");
        std::fprintf(f, "  stack %u B (bound %u)\n", st.stackBytes, s.maxStackBytes);
        if (st.quickProbeFallbacks > 0) std::fprintf(f, "  (%u quick codes compiled at the final level: stack probes)\n", st.quickProbeFallbacks);
        std::fclose(f);
      }
    if (stats) *stats = st;
    return std::unique_ptr<engine::ProgramImage>(std::move(image));
  };
  // CacheConfig::verify: the IR this schedule generates now must be the IR the code was compiled from (for the target
  // and with the function names of the key it was stored under: a baseline entry is baseline IR).
  auto verified = [&](const SharedCode& code) {
    if (!cc.verify || code.irHash == Key{}) return true;
    count(&CacheCounters::verified);
    detail::GenOptions vo = go;
    vo.prefix = "pq_" + code.irKey.hex();
    if (code.baselineIr) {
      vo.cpu = kBaselineCpu;
      vo.features.clear();
      vo.scalarLanes = baselineVc == VoiceCode::ScalarLanes;
      vo.pairs = baselineVc == VoiceCode::Pairs256 || baselineVc == VoiceCode::Pairs512;
      vo.pairsZmm = false;
    }
    std::vector<const void*> slots;
    auto tm = s.leaseTm();
    if (!tm) return false;
    auto h = irDigest(schedule, image->layout_, tab.ptrs(), vo, **tm, slots);
    if (h.ok() && *h == code.irHash && slots == code.fnSlots) return true;
    count(&CacheCounters::verifyMismatches);
    return false;
  };

  // 1. A live image with this key: share its code. A compile of this key in flight: wait for it, then share (PF.4).
  // `owner`: this compile is the key's one LLVM compile (cleared, and the waiters woken, however it ends).
  bool owner = false;
  std::shared_ptr<SharedCode> liveCode;
  {
    std::unique_lock lock(s.mutex);
    for (;;) {
      if (auto it = s.codes.find(key); it != s.codes.end()) liveCode = it->second.lock();
      if (liveCode || cacheOnly || !s.inflight.contains(key)) break;
      s.inflightDone.wait(lock);
    }
    if (!liveCode && !cacheOnly) owner = s.inflight.insert(key).second;
  }
  struct Inflight {
    Session& s;
    const Key& key;
    bool owner;
    ~Inflight() {
      if (!owner) return;
      {
        std::lock_guard lock(s.mutex);
        s.inflight.erase(key);
      }
      s.inflightDone.notify_all();
    }
  } inflightGuard{s, key, owner};
  if (liveCode && verified(*liveCode)) {
    count(&CacheCounters::memoryHits);
    return attach(liveCode, Source::Memory);
  }
  const bool liveUnverified = liveCode != nullptr;  // (verify, tests) a live code that failed: compile, keep it registered
  liveCode.reset();  // (outside s.mutex: dropping the last reference releases the code)

  // 2. Disk: the read-write directory, then the read-only ones (also under the baseline target's key).
  if (bin.ok && !liveUnverified) {
    std::error_code fsError;  // a failed delete of a bad entry is not an error of the compile
    auto tryDir = [&](const std::filesystem::path& dir, const Key& k, bool writable) -> std::shared_ptr<SharedCode> {
      detail::Entry e;
      const detail::ReadResult r = detail::readEntry(dir, k, writable, e);
      if (r == detail::ReadResult::Miss) return nullptr;
      bool ok = r == detail::ReadResult::Hit && e.hostSlots == hostSlots && e.stageFunctions.size() == schedule.stages.size() &&
                e.pairFunctions.size() == schedule.stages.size();
      for (uint64_t off : e.fnOffsets) {
        const bool aux = (off & detail::kAuxSlotTag) != 0, host = !aux && (off & detail::kHostSlotTag) != 0;
        ok = ok && (aux || (host ? (off & ~detail::kHostSlotTag) < hostSlots : off < bin.size));
      }
      ok = ok && e.stageRecords.size() == schedule.stages.size() && e.pairRecords.size() == schedule.stages.size();
      if (!ok) {  // did not validate, or validated but does not describe this schedule (never expected)
        count(&CacheCounters::rejected);
        if (writable && r == detail::ReadResult::Hit) std::filesystem::remove(detail::entryPath(dir, k), fsError);
        return nullptr;
      }
      auto code = newCode(s);
      code->key = key;
      code->hostSlots = hostSlots;
      for (uint64_t off : e.fnOffsets)
        code->fnSlots.push_back(reinterpret_cast<const void*>(
            (off & (detail::kAuxSlotTag | detail::kHostSlotTag)) != 0 ? off : bin.base + off));
      code->records = e.records;
      code->stageRecords = e.stageRecords;
      code->pairRecords = e.pairRecords;
      code->irHash = e.irHash;
      code->irKey = k;
      code->baselineIr = k != key || s.baseline;
      if (!verified(*code)) return nullptr;
      // PX.5: its stage codes (callees first); one that is live already is shared, not read or linked. OPT G3: each is a file
      // of its own beside the entry. One that is gone or damaged: the unit is compiled (the others are found there again).
      bool linked = true;
      std::unordered_map<std::string, detail::StageFn> bySym;
      std::unordered_map<Key, std::shared_ptr<StageCode>, detail::KeyHash> partOf;
      for (const Key& sk : e.objectKeys) {
        std::shared_ptr<StageCode> part = liveStage(sk);
        if (!part) {
          detail::StageFile f;
          if (const detail::ReadResult got = detail::readStage(dir, sk, writable, f); got != detail::ReadResult::Hit) {
            if (got == detail::ReadResult::Rejected) count(&CacheCounters::rejected);
            pending.clear();
            return nullptr;
          }
          std::vector<std::shared_ptr<StageCode>> deps;
          for (const Key& d : f.deps)
            if (const auto it = partOf.find(d); it != partOf.end()) deps.push_back(it->second);
          if (deps.size() == f.deps.size()) part = linkStage(sk, f.object, f.irInstructions, deps, false);
        }
        linked = part != nullptr;
        if (!linked) break;
        partOf.emplace(sk, part);
        code->parts.push_back(std::move(part));
      }
      if (!linked) pending.clear();  // (released with `code`)
      else if (!linkPending()) linked = false;
      for (size_t i = 0; linked && i < code->parts.size(); ++i) bySym[code->parts[i]->sym] = code->parts[i]->fn;
      auto lookUp = [&](const std::string& name, detail::StageFn& fn) {
        const auto it = bySym.find(name);
        if (it == bySym.end()) return false;
        fn = it->second;
        return true;
      };
      code->fns.assign(e.stageFunctions.size(), nullptr);
      code->pairFns.assign(e.stageFunctions.size(), nullptr);
      for (size_t k2 = 0; linked && k2 < e.stageFunctions.size(); ++k2) {
        linked = lookUp(e.stageFunctions[k2], code->fns[k2]);
        if (linked && !e.pairFunctions[k2].empty()) {
          linked = lookUp(e.pairFunctions[k2], code->pairFns[k2]);
          ++code->pairedStages;
        }
      }
      if (!linked) {
        count(&CacheCounters::rejected);
        if (writable) std::filesystem::remove(detail::entryPath(dir, k), fsError);
        return nullptr;  // its new stage codes are released with it
      }
      for (const auto& part : code->parts) {
        code->stackProbes = code->stackProbes || part->stackProbes;
        code->stackBytes = std::max(code->stackBytes, part->stackBytes);
      }
      code->objectBytes = e.objectBytes;
      code->objects = static_cast<uint32_t>(e.objectKeys.size());
      code->irInstructions = e.irInstructions;
      code->inlinedOps = e.inlinedOps;
      code->calledOps = e.calledOps;
      code->chainedOps = e.chainedOps;
      std::lock_guard lock(s.mutex);
      s.codes[key] = code;
      return code;
    };
    if (!cc.dir.empty())
      if (auto code = tryDir(cc.dir, key, true)) {
        count(&CacheCounters::diskHits);
        return attach(code, Source::Disk);
      }
    if (!cc.readOnly.empty()) {
      Key baselineKey = key;
      // A baseline entry fits only where the voice code it was built with gives the same host layout and image.
      if (!s.baseline && (baselineVc == VoiceCode::Pairs256 || baselineVc == VoiceCode::Pairs512) == pairs) {
        detail::KeyOptions kb = ko;
        kb.cpu = kBaselineCpu;
        kb.features = {};
        kb.voiceCode = static_cast<uint8_t>(baselineVc);
        baselineKey = detail::cacheKey(digest, kb, binary);
      }
      for (const std::filesystem::path& dir : cc.readOnly)
        for (const Key& k : {key, baselineKey}) {
          if (auto code = tryDir(dir, k, false)) {
            count(&CacheCounters::aotHits);
            return attach(code, Source::Aot);
          }
          if (k == baselineKey) break;
        }
    }
  }
  st.cacheMs = msSince(tc);
  // OPT G1: the unit is not on disk, its stage codes may be (written by another build, or in another unit): the IR is
  // generated either way, then each stage code is looked up by its key. (verify: they are compiled to be compared.)
  const bool stageFiles = bin.ok && !cc.dir.empty() && !liveUnverified;
  if (cacheOnly && (!stageFiles || cc.verify || s.stageProbes.load() <= 0))
    return Error{ErrorCode::NotFound, "jit: not in the cache", {}};

  // 3. Compile, on this thread, with a TargetMachine of its own.
  if (!cacheOnly) {
    if (s.beforeCompile != nullptr) s.beforeCompile(s.beforeCompileUser);
    count(&CacheCounters::compiles);
  }
  auto tm = s.leaseTm();
  if (!tm) return std::move(tm).error();
  auto ctx = std::make_unique<llvm::LLVMContext>();
  auto mod = std::make_unique<llvm::Module>(go.prefix, *ctx);
  mod->setDataLayout((*tm)->createDataLayout());
  mod->setTargetTriple((*tm)->getTargetTriple());

  auto t1 = clock::now();
  auto gen = detail::generate(schedule, image->layout_, tab, *mod, go);
  if (!gen) return std::move(gen).error();
  st.codegenMs = msSince(t1);
  st.inlinedOps = gen->inlinedOps;
  st.calledOps = gen->calledOps;
  st.chainedOps = gen->chainedOps;
  st.steadyLoops = gen->steadyLoops;
  st.framePairs = gen->framePairs;
  st.svfChains = gen->svfChains;
  st.curvesInline = gen->curvesInline;
  st.slicedLoops = gen->slicedLoops;
  st.wavetablesInline = gen->wavetablesInline;
  Key irHash;
  if (cc.verify) {
    std::string text;
    llvm::raw_string_ostream os(text);
    for (const llvm::Function& f : *mod) f.print(os);
    os.flush();
    irHash = detail::hashBytes(text.data(), text.size());
  }

  // The light pipeline (or O0/O2/O3) on one module, with that TargetMachine's target information.
  auto optimise = [&](llvm::Module& m, llvm::TargetMachine& machine) {
    llvm::LoopAnalysisManager lam;
    llvm::FunctionAnalysisManager fam;
    llvm::CGSCCAnalysisManager cgam;
    llvm::ModuleAnalysisManager mam;
    llvm::PassBuilder pb(&machine);
    pb.registerModuleAnalyses(mam);
    pb.registerCGSCCAnalyses(cgam);
    pb.registerFunctionAnalyses(fam);
    pb.registerLoopAnalyses(lam);
    pb.crossRegisterProxies(lam, fam, cgam, mam);
    llvm::ModulePassManager mpm =
        options.optLevel == 0   ? pb.buildO0DefaultPipeline(llvm::OptimizationLevel::O0)
        : options.optLevel == 1 ? lightPipeline()
                                : pb.buildPerModuleDefaultPipeline(options.optLevel == 2 ? llvm::OptimizationLevel::O2
                                                                                          : llvm::OptimizationLevel::O3);
    mpm.run(m, mam);
  };
  // PX.5: the module as stage codes. A stage (or pair) function is one; the ramp-mode functions it calls are another,
  // together (so a big stage's ramp-mode copies compile beside it, not after it, and small ones share one object).
  // Each is keyed by its own IR: SW.J6, one walk over its functions (ir_key.h: types, opcodes, operands, flags,
  // attributes, metadata; the functions they call in another stage code by that code's key, callees keyed first; no
  // clone, no bitcode: 20–35 ms an edit of the ticket unit before) + the options, target, LLVM and what is done with it,
  // not the executable (OPT G1, detail::stageKey: why that is enough). A miss is read from its file (loadStage), or
  // cloned into a module of its own, functions named "f_<i>", those it calls in another code declared under that code's
  // symbols ("pqs_<key>_<i>"), and written as bitcode for its compile.
  // CacheConfig::verify checks the walk against that bitcode (one key with two bitcodes is a mismatch). A stage code
  // some live (or recently used) image has already is shared: an edit recompiles only the stages it changed (SW.J6:
  // relocated addressing keeps a stage's IR when only what it addresses moved, codegen.cpp "Relocation record"), equal
  // stages of different units compile once. The others are compiled each to its own object, functions named "pqs_<key>_<i>", linked into a JITDylib of its
  // own that links the JITDylibs of the codes it calls; on up to four threads while no other compile runs (PX.7: a split
  // global stage's parts are codes of their own, each with its ramp-mode functions).
  struct Group {
    std::vector<llvm::Function*> fns;  // [0] the stage function (a ramp-mode group: its functions)
    std::vector<uint32_t> callees;     // groups whose functions these call (earlier in `groups`)
    Key key;
    Key ir;               // its IR's key (detail::irKey, or its bitcode's hash): what `key` is made of
    bool quick = false;   // SW.J7: a miss compiled at the quick tier (`key` is then the quick tier's)
    int32_t sameAs = -1;  // an earlier group of this module with the same key
    std::shared_ptr<StageCode> code;
    uint32_t instructions = 0;
    llvm::SmallVector<char, 0> bitcode;  // (misses) the group's module, for a fresh context
    std::vector<uint8_t> object;
    uint32_t irInstructions = 0;  // after optimisation
    std::vector<uint8_t> onDisk;  // OPT G1 (verify): the object its file holds, compared with the one compiled now
  };
  std::vector<Group> groups;  // callees before their callers
  std::unordered_map<const llvm::Function*, std::pair<uint32_t, uint32_t>> placeOf;  // function → (group, index)
  auto definedCallees = [](llvm::Function& f) {
    std::vector<llvm::Function*> out;
    for (llvm::BasicBlock& bb : f)
      for (llvm::Instruction& in : bb)
        if (auto* call = llvm::dyn_cast<llvm::CallBase>(&in))
          if (llvm::Function* callee = call->getCalledFunction(); callee != nullptr && !callee->isDeclaration() &&
                                                                  std::find(out.begin(), out.end(), callee) == out.end())
            out.push_back(callee);
    return out;
  };
  // PX.7: a split global stage's part functions are stage codes of their own (each with its ramp-mode functions as
  // another), so they compile in parallel and an edit recompiles only the parts it changed.
  std::unordered_set<const llvm::Function*> partFns;
  for (const std::string& name : gen->partFunctions) partFns.insert(mod->getFunction(name));
  std::function<uint32_t(llvm::Function*)> addGroup = [&](llvm::Function* top) -> uint32_t {
    if (const auto it = placeOf.find(top); it != placeOf.end()) return it->second.first;
    for (llvm::Function* callee : definedCallees(*top))
      if (partFns.contains(callee)) addGroup(callee);
    // The ramp-mode functions it calls (and theirs, if any), in first-call order.
    Group helpers;
    std::vector<llvm::Function*> stack = definedCallees(*top);
    std::reverse(stack.begin(), stack.end());
    while (!stack.empty()) {
      llvm::Function* f = stack.back();
      stack.pop_back();
      if (placeOf.contains(f) || partFns.contains(f) || std::find(helpers.fns.begin(), helpers.fns.end(), f) != helpers.fns.end())
        continue;
      helpers.fns.push_back(f);
      std::vector<llvm::Function*> more = definedCallees(*f);
      stack.insert(stack.end(), more.rbegin(), more.rend());
    }
    Group gr;
    gr.fns = {top};
    // PX.7: a part's ramp-mode functions (and a split stage function's prologue) are in its own code: parts are small
    // enough to compile beside each other, and every object costs its link (a warm open is mostly linking).
    bool calls = partFns.contains(top);
    for (llvm::Function* callee : definedCallees(*top)) calls = calls || partFns.contains(callee);
    if (calls) {
      const auto g = static_cast<uint32_t>(groups.size());
      gr.fns.insert(gr.fns.end(), helpers.fns.begin(), helpers.fns.end());
      for (uint32_t i = 0; i < gr.fns.size(); ++i) {
        placeOf[gr.fns[i]] = {g, i};
        gr.instructions += static_cast<uint32_t>(gr.fns[i]->getInstructionCount());
      }
      groups.push_back(std::move(gr));
      return g;
    }
    if (!helpers.fns.empty()) {
      const auto h = static_cast<uint32_t>(groups.size());
      for (uint32_t i = 0; i < helpers.fns.size(); ++i) {
        placeOf[helpers.fns[i]] = {h, i};
        helpers.instructions += static_cast<uint32_t>(helpers.fns[i]->getInstructionCount());
      }
      groups.push_back(std::move(helpers));
    }
    gr.instructions = static_cast<uint32_t>(top->getInstructionCount());
    groups.push_back(std::move(gr));
    const auto g = static_cast<uint32_t>(groups.size() - 1);
    placeOf[top] = {g, 0};
    return g;
  };
  std::vector<uint32_t> stageGroup(gen->stageFunctions.size()), pairGroup(gen->stageFunctions.size(), UINT32_MAX);
  for (size_t k = 0; k < gen->stageFunctions.size(); ++k) {
    stageGroup[k] = addGroup(mod->getFunction(gen->stageFunctions[k]));
    if (!gen->pairFunctions[k].empty()) pairGroup[k] = addGroup(mod->getFunction(gen->pairFunctions[k]));
  }
  for (uint32_t g = 0; g < groups.size(); ++g)  // the groups each group's functions call (always earlier ones)
    for (llvm::Function* f : groups[g].fns)
      for (llvm::Function* callee : definedCallees(*f))
        if (const uint32_t c = placeOf.at(callee).first;
            c != g && std::find(groups[g].callees.begin(), groups[g].callees.end(), c) == groups[g].callees.end()) {
          if (c > g) return Error{ErrorCode::Unknown, "jit: a stage function calls a later one", {}};
          groups[g].callees.push_back(c);
        }
  auto origin = [&](uint32_t g) { return groups[g].sameAs >= 0 ? static_cast<uint32_t>(groups[g].sameAs) : g; };
  t1 = clock::now();
  std::unordered_map<Key, uint32_t, detail::KeyHash> firstOf;
  std::vector<uint32_t> misses;
  uint64_t missInstructions = 0;
  // The group's module (its functions defined, the functions they call in other codes declared under those codes'
  // symbols) as bitcode: what a miss compiles, in a context of its own. `clearNames` (verify): every value name cleared.
  auto bitcodeOf = [&](uint32_t g, bool clearNames, llvm::SmallVector<char, 0>& out) {
    Group& gr = groups[g];
    const std::unordered_set<const llvm::GlobalValue*> in(gr.fns.begin(), gr.fns.end());
    llvm::ValueToValueMapTy vmap;
    std::unique_ptr<llvm::Module> one = llvm::CloneModule(*mod, vmap, [&](const llvm::GlobalValue* gv) { return in.contains(gv); });
    for (const uint32_t c : gr.callees)  // declared under their stage codes' symbols
      for (uint32_t i = 0; i < groups[c].fns.size(); ++i) {
        auto* decl = llvm::cast<llvm::Function>(vmap[groups[c].fns[i]]);
        const std::string name = stageSymbol(groups[c].key, i);
        if (llvm::Function* same = one->getFunction(name); same != nullptr && same != decl) {  // (never expected)
          decl->replaceAllUsesWith(same);
          decl->eraseFromParent();
        } else {
          decl->setName(name);
        }
      }
    for (auto it = one->begin(); it != one->end();) {  // the module's other functions, declared by the clone
      llvm::Function& f = *it++;
      if (f.isDeclaration() && f.use_empty()) f.eraseFromParent();
    }
    one->setModuleIdentifier("pq_stage");
    one->setSourceFileName("pq_stage");
    std::vector<llvm::Function*> fs;
    for (llvm::Function* f : gr.fns) {
      fs.push_back(llvm::cast<llvm::Function>(vmap[f]));
      fs.back()->setLinkage(llvm::GlobalValue::ExternalLinkage);  // (ramp-mode functions: called from another object)
    }
    for (uint32_t i = 0; i < fs.size(); ++i) fs[i]->setName("f_" + std::to_string(i));
    if (clearNames)
      for (llvm::Function* f : fs) {
        for (llvm::Argument& a : f->args()) a.setName("");
        for (llvm::BasicBlock& bb : *f) {
          bb.setName("");
          for (llvm::Instruction& i : bb) i.setName("");
        }
      }
    llvm::raw_svector_ostream os(out);
    llvm::WriteBitcodeToFile(*one, os);
  };
  // SW.J6: a group's key is its IR's (ir_key.h: one walk, no clone, no bitcode); the bitcode is written for misses only.
  // A function a group calls in another group is that group's key and the function's index in it.
  std::vector<uint8_t> keyScratch;
  const std::function<bool(const llvm::Function*, Key&, uint32_t&)> calleeKey = [&](const llvm::Function* f, Key& k, uint32_t& index) {
    const auto it = placeOf.find(f);
    if (it == placeOf.end()) return false;
    k = groups[it->second.first].key;
    index = it->second.second;
    return true;
  };
  // OPT G1: the group's object from its file, if that is whole and names the codes this group calls. Not when one of those is
  // about to be compiled: at the quick tier it would get another symbol than the object calls.
  auto loadStage = [&](Group& gr) -> bool {
    std::vector<Key> deps;
    for (const uint32_t c : gr.callees) {
      const Group& from = groups[origin(c)];
      if (!cc.verify && !from.code && from.object.empty()) return false;
      deps.push_back(from.key);
    }
    detail::StageFile f;
    const detail::ReadResult got = detail::readStage(cc.dir, gr.key, true, f);
    if (got == detail::ReadResult::Rejected) count(&CacheCounters::rejected);
    if (got != detail::ReadResult::Hit || f.deps != deps || !objectDefines(f.object, stageSymbol(gr.key, 0))) return false;
    gr.object = std::move(f.object);
    gr.irInstructions = f.irInstructions;
    return true;
  };
  uint32_t loaded = 0;     // stage codes from disk
  bool comparing = false;  // (verify) some are compiled again to be compared
  for (uint32_t g = 0; g < groups.size(); ++g) {
    Group& gr = groups[g];
    uint32_t failLine = 0;
    const std::optional<Key> ir = detail::irKey(gr.fns, calleeKey, keyScratch, &failLine);
    if (ir) {
      gr.ir = *ir;
      gr.key = detail::stageKey(*ir, ko);
      if (cc.verify) {  // the walk must tell apart every two codes whose bitcode differs (names aside)
        llvm::SmallVector<char, 0> bc;
        bitcodeOf(g, true, bc);
        const Key bk = detail::hashBytes(bc.data(), bc.size());
        bool same = true;
        {
          std::lock_guard lock(s.mutex);
          const auto [it, fresh] = s.irKeyBitcode.emplace(gr.key, bk);
          same = fresh || it->second == bk;
        }
        if (!same) {
          count(&CacheCounters::verifyMismatches);
          return Error{ErrorCode::Unknown, "jit: two stage codes of different IR got one key (ir_key.cpp)", {}};
        }
      }
    } else {
      ++st.keyFallbacks;
      if (const char* log = std::getenv("PQ_JIT_STATS"); log != nullptr && *log != '\0')  // (what to teach ir_key.cpp)
        if (FILE* f = std::fopen(log, "a")) {
          std::fprintf(f, "key fallback: ir_key.cpp line %u\n", failLine);
          std::fclose(f);
        }
      bitcodeOf(g, false, gr.bitcode);
      gr.ir = detail::hashBytes(gr.bitcode.data(), gr.bitcode.size());
      gr.key = detail::stageKey(gr.ir, ko);
    }
    if (const auto [it, fresh] = firstOf.emplace(gr.key, g); !fresh) {
      gr.sameAs = static_cast<int32_t>(it->second);
      gr.bitcode = {};
      continue;
    }
    gr.code = liveStage(gr.key);
    if (gr.code) {
      gr.bitcode = {};
      continue;
    }
    if (stageFiles && loadStage(gr)) {
      if (!cc.verify) {
        gr.bitcode = {};
        ++loaded;
        continue;
      }
      gr.onDisk = std::move(gr.object);
      gr.object.clear();
      comparing = true;
    }
    if (cacheOnly) {  // one is missing: a first image is quicker
      s.stageProbes.fetch_sub(1);
      return Error{ErrorCode::NotFound, "jit: not in the cache", {}};
    }
    misses.push_back(g);  // (its functions get their symbols, stageSymbol, when its bitcode is read to compile it)
    missInstructions += gr.instructions;
  }
  if (cacheOnly) s.stageProbes.store(Session::kStageProbes);
  // SW.J7: a first image whose misses are big compiles them at the quick tier, under keys of that tier (a quick code
  // a live image has is shared; callers' keys hold their callees' final keys, and a miss's callers are misses too: a
  // live code keeps the codes it calls alive). The final image compiles them again at the session's level.
  const bool tiered = tier && !comparing && missInstructions >= s.tierInstructions;
  if (tiered) {
    detail::KeyOptions kq = ko;
    kq.codeGenLevel = kQuickCodeGenLevel;
    std::vector<uint32_t> quickMisses;
    missInstructions = 0;
    for (const uint32_t g : misses) {  // (in group order: callees first)
      Group& gr = groups[g];
      gr.key = detail::stageKey(gr.ir, kq);
      gr.quick = true;
      gr.code = liveStage(gr.key);
      if (gr.code) continue;
      gr.bitcode = {};  // (a key fallback's names its callees by their final keys)
      quickMisses.push_back(g);
      missInstructions += gr.instructions;
    }
    misses = std::move(quickMisses);
    for (Group& gr : groups)  // the same codes later in the module
      if (gr.sameAs >= 0 && groups[static_cast<uint32_t>(gr.sameAs)].quick) gr.key = groups[static_cast<uint32_t>(gr.sameAs)].key;
  }
  for (const uint32_t g : misses)  // the misses' modules (their callees' keys are final now)
    if (groups[g].bitcode.empty()) bitcodeOf(g, false, groups[g].bitcode);
  mod.reset();  // the IR and its context go before the compiles
  ctx.reset();
  st.keyMs = msSince(t1);
  st.codegenMs += st.keyMs;
  // Largest first: with two threads the last group to start is a small one.
  std::stable_sort(misses.begin(), misses.end(), [&](uint32_t a, uint32_t b) { return groups[a].instructions > groups[b].instructions; });

  struct Worker {
    double optimiseMs = 0, machineCodeMs = 0;
    uint32_t probeFallbacks = 0;  // SW.J7
    std::string error;
    std::exception_ptr thrown;
  };
  std::atomic<size_t> nextMiss{0};
  auto work = [&](Worker& w) {
    try {
      auto machine = s.leaseTm(tiered ? kQuickCodeGenLevel : s.codeGenLevel);
      if (!machine) {
        w.error = machine.error().message;
        return;
      }
      std::optional<Session::TmLease> finalMachine;  // SW.J7: a quick code with stack probes, compiled again
      // The group's bitcode → its object on `tm` (false: w.error says why).
      auto compileOne = [&](Group& gr, llvm::TargetMachine& tm) -> bool {
        llvm::LLVMContext c;
        auto m = llvm::parseBitcodeFile(llvm::MemoryBufferRef(llvm::StringRef(gr.bitcode.data(), gr.bitcode.size()), "pq_stage"), c);
        if (!m) {
          w.error = llvm::toString(m.takeError());
          return false;
        }
        for (uint32_t i = 0; i < gr.fns.size(); ++i)  // "f_<i>" → what its callers declare
          if (llvm::Function* f = (*m)->getFunction("f_" + std::to_string(i))) f->setName(stageSymbol(gr.key, i));
        // SW.J8: unwind info (.pdata / .xdata) for every function: what objectFrameBytes reads each code's stack from
        // (also lets a debugger or a crash dump walk through JIT frames). Tables only: run time measured equal (ticket
        // 8 keys pinned min of 5 10.47 vs 10.40 %, 16-37-20 6.88 vs 6.85 %).
        for (llvm::Function& f : **m)
          if (!f.isDeclaration()) f.setUWTableKind(llvm::UWTableKind::Async);
        auto t = clock::now();
        optimise(**m, tm);
        w.optimiseMs += msSince(t);
        // Developer aid (compiler.h): PQ_JIT_DUMP=<path prefix> writes each compiled group's optimised IR and assembly.
        if (const char* dump = std::getenv("PQ_JIT_DUMP"); dump != nullptr && *dump != '\0') {
          const std::string base = std::string(dump) + std::to_string(id) + "_" + gr.key.hex();
          std::error_code ec;
          llvm::raw_fd_ostream os(base + ".ll", ec);
          if (!ec) (*m)->print(os, nullptr);
          llvm::raw_fd_ostream as(base + ".s", ec);
          if (!ec) {
            llvm::legacy::PassManager pm;
            auto clone = llvm::CloneModule(**m);
            if (!tm.addPassesToEmitFile(pm, as, nullptr, llvm::CodeGenFileType::AssemblyFile)) pm.run(*clone);
          }
        }
        gr.irInstructions = 0;
        for (const llvm::Function& f : **m) gr.irInstructions += static_cast<uint32_t>(f.getInstructionCount());
        t = clock::now();
        auto obj = llvm::orc::SimpleCompiler(tm)(**m);
        if (!obj) {
          w.error = llvm::toString(obj.takeError());
          return false;
        }
        const auto* b = reinterpret_cast<const uint8_t*>((*obj)->getBufferStart());
        gr.object.assign(b, b + (*obj)->getBufferSize());
        w.machineCodeMs += msSince(t);
        return true;
      };
      for (size_t q; (q = nextMiss.fetch_add(1)) < misses.size();) {
        Group& gr = groups[misses[q]];
        if (!compileOne(gr, **machine)) return;
        // SW.J7: the fast register allocator spills more; a quick code whose frame passes 4 KiB (stack probes, which the
        // session's level does not need for most codes: tests/jit) is compiled at the session's level instead (it keeps
        // its quick key: its callers name it so; still a first-tier code, never stored).
        // SW.J8: so is a quick code whose own frames pass kMaxStackBytes (its callees' are added at linking).
        if (gr.quick && ((!s.tierProbes && objectCallsChkstk(gr.object)) || objectFrameBytes(gr.object) > s.maxStackBytes)) {
          if (!finalMachine) {
            auto l = s.leaseTm(s.codeGenLevel);
            if (!l) {
              w.error = l.error().message;
              return;
            }
            finalMachine.emplace(std::move(*l));
          }
          if (!compileOne(gr, **finalMachine)) return;
          ++w.probeFallbacks;
        }
      }
    } catch (...) {
      w.thrown = std::current_exception();
    }
  };
  // PX.7: up to kCompileHelpers helper threads (one per code beyond the first) while no other compile runs.
  const bool parallel = s.active.load() == 1 && misses.size() >= 2 && missInstructions >= kParallelInstructions;
  const size_t helpers = parallel ? std::min<size_t>(misses.size() - 1, kCompileHelpers) : 0;
  std::vector<Worker> workers(1 + helpers);
  {
    std::vector<std::thread> threads;
    if (helpers > 0) try {
        const int priority = GetThreadPriority(GetCurrentThread());
        for (size_t h = 1; h <= helpers; ++h)
          threads.emplace_back([&, priority, h] {
            SetThreadPriority(GetCurrentThread(), priority);
            work(workers[h]);
          });
      } catch (const std::system_error&) {  // fewer threads: the rest compiled by those running
      }
    work(workers[0]);
    for (std::thread& t : threads) t.join();
  }
  for (Worker& w : workers) {
    if (w.thrown) std::rethrow_exception(w.thrown);
    if (!w.error.empty()) return Error{ErrorCode::Unknown, "jit: compiling a stage function: " + w.error, {}};
    st.optimiseMs = std::max(st.optimiseMs, w.optimiseMs);  // (the longest thread's)
    st.machineCodeMs = std::max(st.machineCodeMs, w.machineCodeMs);
    st.quickProbeFallbacks += w.probeFallbacks;
  }

  for (const uint32_t g : misses) {  // OPT G1 (verify): the same key must be the same bytes
    const Group& gr = groups[g];
    if (gr.onDisk.empty() || gr.onDisk == gr.object) continue;
    count(&CacheCounters::verifyMismatches);
    std::error_code ec;
    std::filesystem::remove(detail::stagePath(cc.dir, gr.key), ec);  // (the store below writes the new one)
  }

  // The code may be shared and stored only if every pointer-table slot it added is inside the executable (functions,
  // static data): those are the same in every image of this key and at the same offset in every run of this binary.
  auto code = newCode(s);
  code->key = key;
  code->hostSlots = hostSlots;
  code->fnSlots.assign(tab.ptrs().begin() + hostSlots, tab.ptrs().end());
  code->records = gen->records;
  code->stageRecords = gen->stageRecords;
  code->pairRecords = gen->pairRecords;
  code->irHash = irHash;
  code->irKey = key;
  code->baselineIr = s.baseline;
  bool cacheable = bin.ok;
  for (const void* p : code->fnSlots) cacheable = cacheable && (auxSlot(p) || insideBinary(p, bin));
  if (!cacheable) count(&CacheCounters::uncacheable);
  const bool store = cacheable && !cc.dir.empty() && storeEntry && !tiered;  // SW.J7: the final tier only

  // Link each compiled group into a JITDylib of its own (stage functions looked up now, not on the audio thread).
  t1 = clock::now();
  for (uint32_t g = 0; g < groups.size(); ++g) {  // callees first
    Group& gr = groups[g];
    if (gr.code || gr.sameAs >= 0) continue;
    std::vector<std::shared_ptr<StageCode>> deps;
    for (const uint32_t c : gr.callees) deps.push_back(groups[origin(c)].code);
    gr.code = linkStage(gr.key, gr.object, gr.irInstructions, deps, gr.quick);
    if (!gr.code && tooDeep != 0 && refusedStack != nullptr) *refusedStack = tooDeep;
    if (!gr.code && tooDeep != 0)
      return Error{ErrorCode::Unsupported,
                   "jit: a stage function would use " + std::to_string(tooDeep) + " bytes of stack, more than the " +
                       std::to_string(s.maxStackBytes) + " the audio threads keep for it (too many values live at once in "
                       "one stage: split the patch)", {}};
    if (!gr.code) return Error{ErrorCode::Unknown, "jit: linking a stage object failed", {}};
  }
  if (!linkPending()) return Error{ErrorCode::Unknown, "jit: linking a stage object failed", {}};
  uint32_t distinct = 0;
  for (const Group& gr : groups) distinct += gr.sameAs < 0 ? 1u : 0u;
  {
    std::lock_guard lock(s.mutex);
    s.counters.stageCompiles += misses.size();
    s.counters.stageHits += distinct - misses.size() - loaded;
    s.counters.stageLoads += loaded;
  }
  st.stagesCompiled = static_cast<uint32_t>(misses.size());
  st.stagesShared = distinct - static_cast<uint32_t>(misses.size()) - loaded;
  st.stagesLoaded = loaded;
  auto stageCode = [&](uint32_t g) -> const std::shared_ptr<StageCode>& { return groups[origin(g)].code; };
  for (const Group& gr : groups)
    if (gr.sameAs < 0) {
      code->parts.push_back(gr.code);
      code->objectBytes += gr.code->object.size();
      code->stackProbes = code->stackProbes || gr.code->stackProbes;
      code->stackBytes = std::max(code->stackBytes, gr.code->stackBytes);
      st.irInstructions += gr.code->irInstructions;
    }
  code->objects = static_cast<uint32_t>(code->parts.size());
  code->fns.assign(gen->stageFunctions.size(), nullptr);
  code->pairFns.assign(gen->stageFunctions.size(), nullptr);
  for (size_t k = 0; k < gen->stageFunctions.size(); ++k) {
    code->fns[k] = stageCode(stageGroup[k])->fn;
    if (pairGroup[k] == UINT32_MAX) continue;
    code->pairFns[k] = stageCode(pairGroup[k])->fn;
    ++code->pairedStages;
  }
  st.machineCodeMs += msSince(t1);
  st.objectBytes = code->objectBytes;
  st.stackProbes = code->stackProbes;
  st.stackBytes = code->stackBytes;
  code->irInstructions = st.irInstructions;
  code->inlinedOps = st.inlinedOps;
  code->calledOps = st.calledOps;
  code->chainedOps = st.chainedOps;

  tc = clock::now();
  if (store) {
    detail::Entry e;
    for (size_t k = 0; k < gen->stageFunctions.size(); ++k) {
      e.stageFunctions.push_back(stageCode(stageGroup[k])->sym);
      e.pairFunctions.push_back(pairGroup[k] == UINT32_MAX ? std::string() : stageCode(pairGroup[k])->sym);
    }
    e.hostSlots = hostSlots;
    for (const void* p : code->fnSlots)
      e.fnOffsets.push_back(auxSlot(p) ? reinterpret_cast<uintptr_t>(p) : reinterpret_cast<uintptr_t>(p) - bin.base);
    e.records = code->records;
    e.stageRecords = code->stageRecords;
    e.pairRecords = code->pairRecords;
    e.irHash = irHash;
    e.objectBytes = code->objectBytes;
    e.irInstructions = code->irInstructions;
    e.inlinedOps = code->inlinedOps;
    e.calledOps = code->calledOps;
    e.chainedOps = code->chainedOps;
    e.stackProbes = code->stackProbes;
    // OPT G3: the stage codes first, each in a file of its own and only if it is not there yet; then the entry, which names
    // them (never one without its codes, unless they are evicted: a miss then).
    bool stored = true;
    uint64_t written = 0;
    for (const auto& part : code->parts) {  // (callees come first)
      std::vector<Key> deps;
      for (const auto& d : part->deps) deps.push_back(d->key);
      const detail::StageWrite w = detail::writeStage(cc.dir, part->key, part->irInstructions, deps, part->object);
      stored = stored && w.ok;
      written += w.bytes;
      e.objectKeys.push_back(part->key);
    }
    if (stored) {
      const uint64_t entry = detail::writeEntry(cc.dir, key, e);
      stored = entry > 0;
      written += entry;
    }
    std::lock_guard storeLock(s.storeMutex);
    const bool sized = s.sizedDir == cc.dir;
    if (!sized) {  // (a first store, or another directory: its size now, this entry included)
      s.sizedDir = cc.dir;
      s.dirBytes = detail::directoryBytes(cc.dir);
      s.storesSinceScan = 0;
    }
    if (sized) s.dirBytes += written;
    if (stored) {
      count(&CacheCounters::stores);
      // Other processes write here too: look at the real size now and then, and whenever ours says it is over.
      if (s.dirBytes > cc.maxBytes || ++s.storesSinceScan >= 64) {
        const detail::EvictResult r = detail::evict(cc.dir, cc.maxBytes);
        s.dirBytes = r.bytes;
        s.storesSinceScan = 0;
        std::lock_guard lock(s.mutex);
        s.counters.evictedFiles += r.evictedFiles;
        s.counters.evictedBytes += r.evictedBytes;
      }
    } else {
      count(&CacheCounters::storeErrors);
    }
  }
  if (cacheable && !liveUnverified && !tiered) {  // (a verify mismatch leaves the live one registered; SW.J7: a first
    std::lock_guard lock(s.mutex);                // tier's image is not the key's code: its stage codes are shared)
    s.codes[key] = code;
  }
  st.quickTier = tiered;
  st.refine = tiered;
  st.cacheMs += msSince(tc);
  return attach(code, Source::Compiled);
}

}  // namespace pq::jit
