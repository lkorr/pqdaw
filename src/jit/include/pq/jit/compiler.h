#pragma once

// The LLVM JIT backend (T1b.1, SPEC §7.4 step 6): a graph::Schedule → an engine::ProgramImage with the same ABI as
// the interpreter (pq/engine/interpreter.h), compiled to native code for the host CPU with LLVM ORC LLJIT.
//
// What the image computes is exactly what the interpreter computes (same slots, state layout, engine data, special
// ops, Newton scheme), bit for bit with the default options; tests/jit compares the two on the whole T1.7 corpus plus
// the M1 review probes (T1b.1-fix1). Opting into contraction (CompileOptions::contract) gives up bit-identity. How: one generated function per stage; element-wise ops are fused into loops (vectorised over
// time for global signals, over the 8 voices of a group for voice signals), per-sample feedback loops and Control
// regions are generated inline including the simple stateful atoms, and the remaining atoms call the dsp kernels
// (src/jit/src/codegen.h has the details and the inlined-vs-called list).
//
// Target: the host CPU (llvm::sys::getHostCPUName + host features, e.g. AVX-512 when present). IR pipeline: a light
// one by default (CompileOptions::optLevel 1), measured as fast as LLVM's O2/O3 on the generated code at a fraction
// of the compile time (bench/RESULTS.md); machine code at CompilerConfig::codeGenLevel. Fast-math policy
// (T1b.1-fix1, QUESTIONS Q64 reversed): no fast-math flags by default, so every float operation rounds exactly as
// the interpreter's kernels do. A feedback loop amplifies any one-ulp difference without bound (the M1 review's
// 5-op logistic map differed by 0.988 with contraction), and T1b.5's interpreter → JIT swap must be seamless.
// `contract = true` opts into `contract` + `afn` (never nnan/ninf/nsz/reassoc) for patches that are not
// chaotic; the a·b + c fusions that matter are already explicit muladd atoms from the optimiser, so it buys
// little (bench/RESULTS.md, T1b.1-fix1). The functions declare FTZ/DAZ denormal handling, which the audio
// thread's DenormalGuard provides (generated code uses SSE/AVX only, so MXCSR applies; it never changes MXCSR
// itself).
//
// Developer aid: with the environment variable PQ_JIT_DUMP=<path prefix>, compile() writes every image's optimised
// IR and assembly per stage code it compiles (<prefix><n>_<stage key>.ll / .s), n = the image's number in
// this process (T1b.2; PX.5: per group). SW.J6: PQ_JIT_STATS=<file> appends one line of CompileStats per compile
// (source, ms per phase, stage codes compiled / shared): what an edit's compile cost.
//
// Compile cache (T1b.4, pq/jit/cache.h): compile() first looks the machine code up in memory (a live image with the
// same key shares it), then on disk (CacheConfig), and runs LLVM only on a miss. A cached image is bit-identical in
// output to a freshly compiled one. counters() says what happened (the "no JIT compile" test hook).
//
// Threads: Compiler::compile is NOT RT-safe (compiler worker threads; it allocates, takes locks, runs LLVM, reads and
// writes the cache directory). PF.4: any number of threads may compile at once (engine::BackgroundCompiler's pool):
// each compile has its own LLVM context and a TargetMachine of its own, they share the LLJIT and the cache; a compile
// of a key another compile is running waits for it and shares its code. The machine code does not depend on how many
// compile at once. PX.5: an image's code is one object per stage code (a stage or pair function; the ramp-mode
// functions one calls), keyed by its own IR and the options; a stage code equal to one a live image has (or a recently
// used one: up to 32 MiB of them stay alive after their images are gone) is shared, not compiled, so an edit compiles
// only the stages it changed (a constant in the 30-track fixture's voice code 77 → 37 ms). PX.7: a big global stage
// (an effect chain) is split into part functions, each a stage code of its own, so an effect edit compiles one part and
// an edit that moves the layout only past a part keeps it. The codes to compile run on up to four threads while no
// other compile runs (an edit's latency), on this one otherwise; each object depends on its code only. The returned image's process() is RT-safe. An image
// keeps its machine code alive on its own (it may outlive the Compiler); destroy it off the audio thread. Destroying it
// never waits for a compile in progress (M1 review L6): its code is released at once when no compile runs, else by
// the last running compile when it ends.

#include <cstdint>
#include <memory>
#include <string>

#include "pq/core/audio_stack.h"
#include "pq/core/result.h"
#include "pq/engine/interpreter.h"
#include "pq/engine/program_image.h"
#include "pq/graph/schedule.h"
#include "pq/jit/cache.h"

namespace pq::jit {

// SW.J8 (QUESTIONS Q?-SW.J7-a (b)): the most stack one stage function call may use: its stage code's frames plus
// those of every stage code it calls, from the objects' unwind info (CompileStats::stackBytes). Half of what every
// audio thread has pre-faulted below its engine entry (pq/core/audio_stack.h); the other half is the engine's frames
// above the call and the dsp kernels' below it. Stack probes (__chkstk: frames over 4 KiB) are allowed: within the
// pre-faulted region a probe is a load per page, never a fault. A code over the bound is never linked: a quick-tier one
// is compiled at the session's level instead (its own frames over the bound: that code; with its callees' over it: the image,
// CompileStats::stackRetries), a final one fails the compile (and a cache entry with one is rejected).
inline constexpr uint32_t kMaxStackBytes = static_cast<uint32_t>(pq::kAudioStackBytes / 2);

// How voice stages are generated (T1b.2, src/jit/src/codegen.h). Every choice computes the same bits.
enum class VoiceCode : uint8_t {
  Auto,         // the default: Pairs512 on hosts with AVX-512, Pairs256 elsewhere (QUESTIONS Q111)
  Groups,       // one voice group (8 lanes, <8 x float>) per call: T1b.1's code
  Pairs256,     // two occupied groups per call as <16 x float> on two 256-bit halves; a lone group as Groups
  Pairs512,     // the same on 512-bit registers (AVX-512 hosts; Pairs256 on hosts without AVX-512F)
  ScalarLanes,  // the benchmark baseline "scalar JIT": one voice lane per call, scalar code. An error for a schedule
                // whose voice stages need kernel or special-op calls (only fully inline voices can be run this way)
};

struct CompileOptions {
  uint32_t maxBlockFrames = 1024;  // largest ProcessContext::frames
  uint32_t maxVoiceGroups = 8;     // voice groups with state (8 → 64 voices)
  const engine::Resources* resources = nullptr;  // as InterpretOptions::resources (must outlive the image)
  uint32_t optLevel = 1;           // 0: no IR passes; 1: the light pipeline (SROA, CSE, LICM; compiler.cpp); 2/3: LLVM O2/O3
  bool contract = false;           // true: allow fmul + fadd → fma contraction (and `afn`); NOT bit-identical to the
                                   // interpreter (and unboundedly different in chaotic feedback loops)
  VoiceCode voiceCode = VoiceCode::Auto;
  engine::SleepMode sleep = engine::SleepMode::On;  // T1.x-silence (pq/engine/program_image.h); not part of the code
  // T1b.x-perf (QUESTIONS Q111 option C): a quick FIRST image. When the voice code would give some voice stage a pair
  // function and the cache has no image of these options, the image is compiled with VoiceCode::Groups instead
  // (roughly half the compile of a big voice stage) and not stored on disk, and CompileStats::refine says so: compiling
  // again without quickFirst gives the final image, bit-identical in output (so an Instant swap replaces the first).
  // A cache hit, or options without pairs to add, give the final image at once (refine = false). Not in the key.
  // SW-B-08: so does a unit whose paired voice stages hold at most half of its ops (pairedOpShare ≤ ½: a small
  // instrument before a big global effect), where the first image would cost about as much as the final one.
  // SW.J7: with CompilerConfig::tierInstructions set (SW.J8: the default), a first image also compiles big new stage codes
  // at the quick tier (CodeGenOptLevel None; CompileStats::quickTier, refine), never stored.
  bool quickFirst = false;
};

struct CompileStats {
  enum class Source : uint8_t { Compiled, Memory, Disk, Aot };  // where the machine code came from (pq/jit/cache.h)
  Source source = Source::Compiled;
  double cacheMs = 0;         // key + lookups + (hits) loading and linking the object, (compiles) writing the entry
  double hostMs = 0;          // schedule checks, memory layout, state init
  double codegenMs = 0;       // Schedule → LLVM IR (the stage codes' keys included)
  double keyMs = 0;           // SW.J6: of codegenMs, the stage codes' keys (and the misses' bitcode)
  uint32_t keyFallbacks = 0;  // SW.J6: stage codes keyed by their bitcode (IR the key's walk does not describe; 0 expected)
  double optimiseMs = 0;      // LLVM IR pipeline
  double machineCodeMs = 0;   // instruction selection, register allocation, linking (ORC)
  double totalMs = 0;
  uint32_t irInstructions = 0;  // after optimisation
  uint32_t inlinedOps = 0;      // schedule ops generated inline
  uint32_t calledOps = 0;       // schedule ops that call a dsp kernel or a runtime helper
  uint32_t chainedOps = 0;      // inline ops that run in a chain: one loop over frames for several regions (OP.5)
  uint32_t steadyLoops = 0;     // DQ.1c: frame loops with a steady-frames check (codegen.cpp emitSteady); fresh compiles only
  uint32_t framePairs = 0;      // CP.4: per-frame kernel calls made through a pair (dsp::KernelFramePair); fresh compiles only
  uint32_t svfChains = 0;       // SW.2, AQ.5: runs of svf calls made as one dsp::svfChain call; fresh compiles only
  uint32_t curvesInline = 0;    // SW.J1: curve ops generated inline in per-sample loops; fresh compiles only
  uint32_t wavetablesInline = 0;  // SW.J2: live Wavetable frames generated inline in per-sample loops; fresh compiles only
  uint32_t pairedStages = 0;    // voice stages that got a two-group function (VoiceCode::Pairs*, T1b.2)
  uint64_t objectBytes = 0;     // size of the machine-code object(s) linked
  uint32_t objects = 0;         // machine-code objects linked: PX.5, one per distinct stage code
  uint32_t stagesCompiled = 0;  // PX.5 (fresh compiles): stage codes (a stage or pair function, a stage's ramp-mode
                                // functions) compiled by LLVM …
  uint32_t stagesShared = 0;    // … and taken from live code (an edit's unchanged stages, equal stages of other units)
  uint32_t stagesLoaded = 0;    // … and loaded from their files (OPT G1: a new build finds the last one's)
  bool stackProbes = false;     // some object calls __chkstk (a frame > 4 KiB; allowed since SW.J8, kMaxStackBytes)
  uint32_t stackBytes = 0;      // SW.J8: the deepest stack one stage function call uses (<= kMaxStackBytes)
  bool refine = false;          // CompileOptions::quickFirst gave a first image: compile without it for the final one
  bool quickTier = false;       // SW.J7: … whose new stage codes were compiled at the quick tier (CompileOptions::quickFirst),
  uint32_t quickProbeFallbacks = 0;  // … except these, compiled at the session's level (stack probes without
                                     // tierProbes, or SW.J8 its own frames over kMaxStackBytes)
  uint32_t stackRetries = 0;      // 1: a first image whose quick codes passed kMaxStackBytes with their callees' frames: this one was
                                  // compiled at the session's level
  uint32_t slicedLoops = 0;       // per-sample loops that run several frames at once between events; fresh compiles only
};

// What the machine code is compiled for.
enum class Target : uint8_t {
  Host,      // this CPU and every feature it has (AVX-512 where present)
  Baseline,  // kBaselineCpu (x86-64-v3: AVX2, FMA, BMI2), pqdaw's own baseline, so it runs wherever pqdaw runs. The
             // AOT seed is compiled for it (QUESTIONS Q116); a Host compiler finds such entries in
             // CacheConfig::readOnly directories.
};
inline constexpr const char* kBaselineCpu = "x86-64-v3";

// Per-Compiler settings (one LLJIT instance each; target machines, one per compile running, made from it).
struct CompilerConfig {
  // LLVM CodeGenOptLevel for instruction selection and register allocation: 0 None (FastISel, fast register
  // allocator), 1 Less, 2 Default, 3 Aggressive. Measured in bench/RESULTS.md (T1b.1-fix1).
  uint32_t codeGenLevel = kDefaultCodeGenLevel;
  static constexpr uint32_t kDefaultCodeGenLevel = 3;  // Aggressive, as in T1b.1: levels 1–3 measured equal (Q99)
  Target target = Target::Host;
  CacheConfig cache;  // default: code shared in memory, no disk cache
  // SW.J7: CompileOptions::quickFirst compiles an image's new stage codes at the quick tier (CodeGenOptLevel None) for a
  // first image when they hold at least this many IR instructions (compiler.cpp "tiered compile"; 0: always; kTierOff:
  // never). SW.J8: on by default, with stack probes allowed (tierProbes; audio-thread stacks are pre-faulted,
  // kMaxStackBytes). PQ_JIT_TIERED=0 off, =1 on without tierProbes (the SW.J7 probe fallback, A/B), =probes on.
  uint32_t tierInstructions = kDefaultTierInstructions;
  static constexpr uint32_t kTierOff = UINT32_MAX;
  static constexpr uint32_t kDefaultTierInstructions = 8000;
  bool tierProbes = true;  // a quick code may keep stack probes (__chkstk) instead of being compiled at this level
  // The stack bound of this compiler, at most kMaxStackBytes (tests lower it to reach the refusals with a small patch).
  uint32_t maxStackBytes = kMaxStackBytes;
  // Test hook: called by compile() on its thread right before an LLVM compile (cache misses only), while that compile
  // counts as running (code released meanwhile waits for it); may block (a simulated slow compile).
  void (*beforeCompile)(void* user) = nullptr;
  void* beforeCompileUser = nullptr;
  // Test hook (OPT G1): not 0, the cache takes this compiler for one of another build of the executable.
  uint64_t binarySalt = 0;
};

class Compiler {
public:
  // Creates the LLJIT instance for the host CPU. Not RT-safe. Errors: codeGenLevel > 3, LLVM failures.
  static Result<std::unique_ptr<Compiler>> create(const CompilerConfig& config = {});
  ~Compiler();
  Compiler(const Compiler&) = delete;
  Compiler& operator=(const Compiler&) = delete;

  // Not RT-safe. Errors: whatever buildInterpreted() rejects (invalid options, malformed schedules, unknown engine
  // sources), and LLVM failures (reported, never thrown). TMM.13-fix1 L10: LLVM running out of memory fails the compile
  // (ErrorCode::Overflow) instead of ending the process, and every later compile of this compiler fails at once.
  Result<std::unique_ptr<engine::ProgramImage>> compile(const graph::Schedule& schedule, const CompileOptions& options = {},
                                                        CompileStats* stats = nullptr);

  // SW-B-08: the share of the schedule's ops in the voice stages the voice code of `options` would pair (0 … 1; 0 when
  // nothing pairs), what CompileOptions::quickFirst weighs. Not RT-safe (builds a host layout).
  double pairedOpShare(const graph::Schedule& schedule, const CompileOptions& options) const;

  // The CPU the machine code is for: the host's name and features (e.g. "rocketlake", "+avx2,+fma,…"), or
  // kBaselineCpu and no extra features with Target::Baseline.
  const std::string& hostCpu() const noexcept;
  const std::string& hostFeatures() const noexcept;

  // Thread-safe; applies from the next compile(). Images already built keep their code.
  void setCache(const CacheConfig& cache);
  CacheConfig cache() const;
  CacheCounters counters() const;  // thread-safe snapshot

  struct Session;  // LLJIT + target machine, shared with the images it compiled

private:
  explicit Compiler(std::shared_ptr<Session> s) noexcept;
  Result<std::unique_ptr<engine::ProgramImage>> compileGuarded(const graph::Schedule& schedule, const CompileOptions& options,
                                                               CompileStats* stats);
  // compile() without quickFirst. cacheOnly: ErrorCode::NotFound instead of an LLVM compile on a cache miss; store:
  // false keeps a compiled image off the disk cache; tier (SW.J7): big new stage codes may compile at the quick tier
  // (a first image: CompileStats::refine, never stored); refusedStack: set to the stack of the code that passed the bound with
  // its callees, when the compile failed for that.
  Result<std::unique_ptr<engine::ProgramImage>> compileImpl(const graph::Schedule& schedule, const CompileOptions& options,
                                                            CompileStats* stats, bool cacheOnly, bool store, bool tier,
                                                            uint64_t* refusedStack = nullptr);
  std::shared_ptr<Session> session_;
};

// PF.1 (survey #10): starts hashing the executable (part of every cache key; 15–22 ms on pqdaw.exe) on a background
// thread, once per process, so the first compile does not wait for it (or waits only for the rest). Compiler::create
// calls it; the app calls it at startup (compile::setJitCache). Not RT-safe; never fails (a thread that cannot be
// started leaves the hash to the first compile).
void startBinaryIdentity() noexcept;
// AU.app L7: a 64-bit fold of that hash (0 when it could not be computed): what a cache of audio rendered by this
// executable (frozen tracks, pq/app/freeze_service.h) keys on, so a new build re-renders. Waits for the hash on the
// first call. Not RT-safe.
uint64_t binaryHash() noexcept;

// Tests (TMM.13-fix1 L10): what LLVM does when an allocation fails (llvm::report_bad_alloc_error); call it inside a
// compile, e.g. from CompilerConfig::beforeCompile.
[[noreturn]] void simulateLlvmOutOfMemory();

}  // namespace pq::jit
