#pragma once

// The JIT backend's ProgramImage (T1b.1): the shared image host (pq/engine/image_host.h, T1.x-arch2 — validation,
// memory, interface, params, engine sources, reducers / sends / broadcast, the stage loop and output copies, the same
// code the interpreter runs) plus the generated stage functions. process() is the host's begin() + run() with one call
// of the stage's generated function per global stage, or per occupied voice group with that group's voice-state block.
// Everything inside a stage (ops, loops, solves, special-op calls) is generated code (codegen.h).
//
// Memory (all the host's, allocated when the image is built):
//   buf    scratch buffers (Schedule::buffers; per-group copies for Buffer::perGroup), then the JIT's own scratch:
//          Newton for n > 1 unknowns (u, r0 (maxN·8 each), J (maxN²·8), M (doubles)) and the pointer arrays of wide
//          kernel calls. Written by generated code.
//   aux    param patterns, global engine-source patterns/ramps, sleep flags, meter flag, zeros, constant patterns
//          (PX.7: last, so a constant added moves nothing else; generated code reaches them through table slots,
//          kAuxSlotTag). Read-only for generated
//          code (the host writes params/sources before the stage calls).
//   state  the global state arena, then one voice-state block per voice group (graph::StateLayout offsets).
//   tab    the pointer table: kernel and helper function pointers, resources, special-op records.

#include <cstddef>
#include <cstdint>
#include <memory>
#include <unordered_map>
#include <vector>

#include "pq/core/result.h"
#include "pq/engine/image_host.h"
#include "pq/engine/interpreter.h"
#include "pq/engine/program_image.h"
#include "pq/graph/schedule.h"
#include "runtime.h"

namespace pq::jit::detail {

using engine::host::isPatternOperand;  // shared with codegen
using engine::host::lanesOfOperand;

// The generated function of one stage. RT-safe (generated code: no allocation, locks, syscalls or exceptions).
// vstate1 / group1: a pair function's second group (null / 0 otherwise); lane: the scalar baseline's voice lane;
// ramp: non-zero runs the block in the stage's ramp mode (TX.smooth-fix1, ImageHost::run; 0 for pair functions).
// rec (SW.J6): the function's relocation record in the image's records (codegen.cpp "Relocation record").
using StageFn = void (*)(float* buf, const float* aux, std::byte* gstate, std::byte* vstate, std::byte* vstate1,
                         float* const* ext, const void* const* tab, uint32_t frames, uint32_t group, uint32_t group1,
                         uint32_t lane, uint32_t ramp, const uint32_t* rec) noexcept;

// Kernel calls with at most this many inputs and outputs keep their KernelArgs pointer arrays on the stage
// function's stack; wider ones (a mux over many inputs) use HostLayout::callOff, so no frame needs stack probes.
inline constexpr uint32_t kStackCallOperands = 64;

// What codegen addresses (offsets in floats into buf / aux): the host's layout plus the JIT's scratch and table slots.
struct HostLayout {
  uint32_t maxBlock = 0;
  uint32_t groups = 1;                       // voice groups with state
  std::vector<uint32_t> bufOff, bufSize;     // per Schedule::buffers entry (perGroup: groups copies, bufSize apart)
  uint32_t solveOff = 0;                     // Newton scratch (n > 1): u, r0 (maxN·8 each), J (maxN²·8), M (doubles)
  uint32_t maxSolveN = 0;
  uint32_t callOff = 0, callPtrs = 0;        // pointer arrays of wide kernel calls (callPtrs pointers; 0: none)
  uint32_t paramOff = 0, constOff = 0;
  uint32_t sleepOff = 0;                     // aux: the sleep segments' flag words (T1.x-silence, image_host.h)
  // DQ.1a (graph/schedule.h "Voice cones"): aux: the voice cones' flag words; per stage, the host pointer-table slot of
  // its ImageHost::ConeRecord (kNone: no cone runs in it: none, sleep off, or a pair function's stage).
  uint32_t coneOff = 0;
  std::vector<uint32_t> coneSlot;
  uint32_t meterOff = 0;                     // buf: per region (cycles, timings) as two uint64: the cost meter (T4.5)
  uint32_t meterFlagOff = 0;                 // aux: non-zero while the block is metered (T4.5)
  // T1b.x-perf (Q126): buf: one word, non-zero when this block's params, curves and tempo equal the previous block's (written by
  // JitImage::process from ImageHost::paramsChanged): the memo Control regions (codegen.h) are then skipped, their
  // buffers still hold the values.
  uint32_t memoOff = 0;
  // TX.smooth-fix1: pointer-table slots of the ramp side table's global part and of its first voice block, and the
  // voice blocks' stride (bytes): a param_ramp state is addressed there, not in the state arenas.
  uint32_t sideSlotGlobal = 0, sideSlotVoice = 0, sideVoiceStride = 0;
  std::vector<uint32_t> opInfo;             // per op: pointer-table slot of its resource / info record, or kNone
  // Pairs (T1b.2, codegen.h): per stage, whether it gets a two-group function; per buffer, the float offset of the
  // second group's copy of a pairable stage's own voice value (kNone: none); per op, the second group's record slot
  // (reducers).
  std::vector<uint8_t> pairable;
  std::vector<uint32_t> altOff;
  std::vector<uint32_t> opInfoB;
  // SM.14: pointer-table slots of the host's run records (ImageHost::runCtx / runCtxB: the group's occupied lanes,
  // KernelArgs::laneMask of the readsLanes kernels); kNone when no voice op reads them.
  uint32_t runSlot = 0xFFFFFFFFu, runSlotB = 0xFFFFFFFFu;
  // CX.3 (graph/schedule.h "Pass-through outputs"): per buffer, the index of its pointer slot pair (kNone: an ordinary
  // buffer); the slots (two 8-byte pointers per buffer: halves 0 and 1) start at float offset aliasOff of buf.
  std::vector<uint32_t> aliasSlot;
  uint32_t aliasOff = 0;
};

// Whether buffer b is written in stage k by a voice-lane op (not a reducer's global accumulator) or as a solve
// unknown: the stage's own voice values, which a pair function keeps per group (HostLayout::altOff).
std::vector<uint8_t> stageLocalBuffers(const graph::Schedule& s, uint32_t stage);

// PX.7: a pointer-table slot added by code generation whose value has this bit set is not a pointer but an offset in
// floats into the image's aux block (a part function's constant patterns): image-independent in the code's slot list
// and disk entry, resolved for each image (Compiler: attach).
inline constexpr uint64_t kAuxSlotTag = uint64_t{1} << 63;
// SW.J6: ... or, with this bit (and not kAuxSlotTag), the index of a host slot (buildHost's: this image's records and
// resources), copied into the function's own slot range for each image (Compiler: attach).
inline constexpr uint64_t kHostSlotTag = uint64_t{1} << 62;

// Pointer table under construction: one slot per distinct pointer.
class PtrTable {
public:
  uint32_t slot(const void* p) {
    auto it = index_.find(p);
    if (it != index_.end()) return it->second;
    const auto s = static_cast<uint32_t>(ptrs_.size());
    ptrs_.push_back(p);
    index_.emplace(p, s);
    return s;
  }
  std::vector<const void*>& ptrs() noexcept { return ptrs_; }

private:
  std::vector<const void*> ptrs_;
  std::unordered_map<const void*, uint32_t> index_;
};

class JitImage final : public engine::ProgramImage, public RtHeapObject {  // PF.4b: on the RT heap
public:
  JitImage() = default;
  ~JitImage() override;
  JitImage(const JitImage&) = delete;
  JitImage& operator=(const JitImage&) = delete;

  void process(engine::ProcessContext& ctx) noexcept override;  // RT-safe
  const graph::StateLayout& stateLayout() const noexcept override { return host_.stateLayout(); }
  const engine::ImageInterface& io() const noexcept override { return host_.io(); }
  engine::StateArena stateArena() noexcept override { return host_.stateArena(); }
  uint64_t rejectedBlocks() const noexcept override { return host_.rejectedBlocks(); }
  const engine::SleepStats* sleepStats() const noexcept override { return &host_.sleepStats(); }
  void stateReset() noexcept override { host_.stateReset(); }  // MX.19, RT-safe
  bool movesIdle() const noexcept override { return host_.movesIdle(); }  // CP.7, RT-safe
  void advanceIdle(uint32_t frames) noexcept override { host_.advanceIdle(frames); }  // CP.7, RT-safe
  bool curvesMoved() const noexcept override { return host_.curvesMoved(); }  // RT-safe
  bool bindInspect(const engine::InspectBinding& b) override { return host_.bindInspect(b); }
  const engine::CostMeter* boundMeter() const noexcept override { return host_.boundMeter(); }

  // ---- built by buildHost() / Compiler ----
  engine::host::ImageHost host_;
  HostLayout layout_;
  // PF.4b: on the RT heap, with the host's tables.
  RtTable<StageFn> fns_{rtHeap()};      // per Schedule::stages entry (set by the Compiler)
  RtTable<StageFn> pairFns_{rtHeap()};  // per stage: the two-group function, or null (T1b.2)
  bool scalarLanes_ = false;            // the scalar baseline: voice stages run once per lane
  RtTable<const void*> tab_{rtHeap()};
  // SW.J6: the functions' relocation records (codegen.cpp), and per stage where its function's / pair function's starts.
  RtTable<uint32_t> recs_{rtHeap()};
  RtTable<uint32_t> stageRec_{rtHeap()}, pairRec_{rtHeap()};
  // Releases the machine code (set by the Compiler; runs in the destructor, off the audio thread).
  std::shared_ptr<void> codeOwner_;
};

// Builds the shared host (validation, memory, state, params, engine sources, outputs, special-op records,
// resources) with the JIT's scratch, checks that every kernel the generated code calls exists, and fills the layout
// and pointer-table slots codegen needs. The stage functions are filled in by the Compiler. Not RT-safe.
Result<std::unique_ptr<JitImage>> buildHost(const graph::Schedule& s, uint32_t maxBlockFrames, uint32_t maxVoiceGroups,
                                            const engine::Resources* resources, bool pairs, PtrTable& tab,
                                            engine::SleepMode sleep = engine::SleepMode::On);

// After the stage functions are in (T1b.2): tells the host which voice stages have a pair function (and where the
// second group's outputs are). Not RT-safe.
void finishPairs(JitImage& img, const graph::Schedule& s);

}  // namespace pq::jit::detail
