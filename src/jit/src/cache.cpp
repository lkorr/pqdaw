// The compile cache's key, executable identity, disk entries and eviction (cache.h, pq/jit/cache.h).

#include "cache.h"

#include <llvm/Config/llvm-config.h>
#include <llvm/Support/xxhash.h>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstring>
#include <mutex>
#include <system_error>
#include <thread>
#include <type_traits>

#include "pq/jit/cache.h"
#include "pq/jit/compiler.h"  // startBinaryIdentity

#ifndef PQ_JIT_PIPELINE
#error "PQ_JIT_PIPELINE: a hash of what compiles IR to objects (src/jit/CMakeLists.txt)"
#endif

namespace pq::jit {

std::filesystem::path defaultCacheDir() {
#ifdef _WIN32
  wchar_t buf[MAX_PATH];
  const DWORD n = GetEnvironmentVariableW(L"LOCALAPPDATA", buf, MAX_PATH);
  if (n == 0 || n >= MAX_PATH) return {};
  std::filesystem::path dir = std::filesystem::path(buf) / L"pqdaw" / L"jit-cache";
  std::error_code ec;
  std::filesystem::create_directories(dir, ec);
  if (ec && !std::filesystem::is_directory(dir, ec)) return {};
  return dir;
#else
  return {};
#endif
}

}  // namespace pq::jit

namespace pq::jit::detail {

namespace g = pq::graph;

// Entry format: bump kFormat whenever the payload layout or the meaning of a key field changes.
constexpr char kMagic[8] = {'P', 'Q', 'J', 'I', 'T', 'C', 'C', 'H'};
constexpr uint32_t kFormat = 10;  // 2: pair functions (T1b.2); 3: no ramp-mode functions (PF.3); 4: objects (PF.4);
                                 // 5: KernelArgs::laneMask (SM.14); 6: chainedOps (OP.5); 7: params by kind only (SW.3);
                                 // 8: one object per stage code, with its stage key and the codes it calls (PX.5);
                                 // 9: relocation records, host slots in the functions' ranges (SW.J6);
                                 // 10: the stage codes by key, their objects in files of their own (OPT G3)
constexpr char kStageMagic[8] = {'P', 'Q', 'J', 'I', 'T', 'S', 'T', 'G'};
constexpr uint32_t kStageFormat = 1;  // of a .pqstage file, and of stageKey
constexpr uint32_t kHeaderBytes = 64;
constexpr uint64_t kMaxPayload = uint64_t{256} << 20;
constexpr const wchar_t* kExt = L".pqjit";
constexpr const wchar_t* kStageExt = L".pqstage";
constexpr const wchar_t* kTmpExt = L".tmp";

std::string Key::hex() const {
  static constexpr char d[] = "0123456789abcdef";
  std::string s(32, '0');
  for (int i = 0; i < 16; ++i) {
    s[static_cast<size_t>(15 - i)] = d[(hi >> (4 * i)) & 15];
    s[static_cast<size_t>(31 - i)] = d[(lo >> (4 * i)) & 15];
  }
  return s;
}

Key hashBytes(const void* data, size_t n) noexcept {
  const llvm::XXH128_hash_t h = llvm::xxh3_128bits(static_cast<const uint8_t*>(data), n);
  return {h.low64, h.high64};
}

namespace {

// A flat little-endian byte stream of the fields that are hashed (struct bytes would include padding).
class Stream {
public:
  template <class T>
  void put(T v) {
    static_assert(std::is_trivially_copyable_v<T>);
    if constexpr (std::is_enum_v<T>) {
      put(static_cast<std::underlying_type_t<T>>(v));
    } else {
      const size_t at = b_.size();
      b_.resize(at + sizeof(T));
      std::memcpy(b_.data() + at, &v, sizeof(T));
    }
  }
  void put(bool v) { put(static_cast<uint8_t>(v)); }
  void putBytes(const void* p, size_t n) {
    put(static_cast<uint64_t>(n));
    const size_t at = b_.size();
    b_.resize(at + n);
    if (n) std::memcpy(b_.data() + at, p, n);
  }
  void putStr(std::string_view s) { putBytes(s.data(), s.size()); }
  template <class T>
  void putU32s(const std::vector<T>& v) {
    put(static_cast<uint64_t>(v.size()));
    for (const T& x : v) put(static_cast<uint32_t>(x));
  }
  void reserve(size_t n) { b_.reserve(n); }
  const std::vector<uint8_t>& bytes() const noexcept { return b_; }

private:
  std::vector<uint8_t> b_;
};

void putOperand(Stream& h, const g::Operand& o) {
  h.put(o.kind);
  h.put(o.index);
}

}  // namespace

// A field added to any of these structs must be added to codegenDigest below (or the comment must say why code
// generation cannot read it): a key that misses a field codegen reads gives wrong cache hits. The sizes make the
// compiler stop here when a struct changes (MSVC x64 layout).
static_assert(sizeof(g::Stage) == 24, "graph::Stage changed: update codegenDigest");
static_assert(sizeof(g::Region) == 36, "graph::Region changed: update codegenDigest");
static_assert(sizeof(g::Op) == 36, "graph::Op changed: update codegenDigest");
static_assert(sizeof(g::Operand) == 8, "graph::Operand changed: update codegenDigest");
static_assert(sizeof(g::SolveBlock) == 36, "graph::SolveBlock changed: update codegenDigest");
static_assert(sizeof(g::SolveUnknown) == 28, "graph::SolveUnknown changed: update codegenDigest");
static_assert(sizeof(g::SolveEquation) == 24, "graph::SolveEquation changed: update codegenDigest");
static_assert(sizeof(g::Buffer) == 4, "graph::Buffer changed: update codegenDigest");
// T5.4: External::clip is not hashed: the generated code reads every external through the host's pointer table, which
// the host builds from the requesting schedule (the slot never reaches the code), so units differing only in their clip
// slot share their JIT code.
static_assert(sizeof(g::External) == 24, "graph::External changed: update codegenDigest");
static_assert(sizeof(g::ConstValue) == 8, "graph::ConstValue changed: update codegenDigest");
static_assert(sizeof(g::ParamSlot) == 40, "graph::ParamSlot changed: update codegenDigest");
static_assert(sizeof(g::OutputRef) == 24, "graph::OutputRef changed: update codegenDigest");
static_assert(sizeof(g::StateTag) == 8, "graph::StateTag changed: update codegenDigest");
// TMM.2: StateInit::voiceGroup is not hashed: schedules always hold 0, the host sets it per voice group when it
// initialises the state, and the generated code never reads it (the kernels that do are called).
static_assert(sizeof(dsp::StateInit) == 40, "dsp::StateInit changed: update codegenDigest");
static_assert(sizeof(g::StateEntry) == 80, "graph::StateEntry changed: update codegenDigest");
static_assert(sizeof(g::StateLayout) == 48, "graph::StateLayout changed: update codegenDigest");
static_assert(sizeof(g::Schedule) == 720 + sizeof(g::SleepPlan) + sizeof(g::VoiceConePlan), "graph::Schedule changed: update codegenDigest");
static_assert(sizeof(g::VoiceConePlan) == 96, "graph::VoiceConePlan changed: update codegenDigest");  // DQ.1a
static_assert(sizeof(g::VoiceConeRegion) == 12, "graph::VoiceConeRegion changed: update codegenDigest");
static_assert(sizeof(g::LoopBound) == 8, "graph::LoopBound changed: update codegenDigest");  // FD.1b
static_assert(sizeof(g::Branch) == 12, "graph::Branch changed: update codegenDigest");  // TX.uniform-branch
static_assert(sizeof(g::Ramp) == 24, "graph::Ramp changed: update codegenDigest");
static_assert(sizeof(g::ProbeRef) == 28, "graph::ProbeRef changed: update codegenDigest");
static_assert(sizeof(g::SleepPlan) == 200, "graph::SleepPlan changed: update codegenDigest");
static_assert(sizeof(g::RegionSleep) == 12, "graph::RegionSleep changed: update codegenDigest");
static_assert(sizeof(HostLayout) == 272, "HostLayout changed: update codegenDigest");  // (memoOff fills padding; SM.14 runSlot)
static_assert(sizeof(g::RampStage) == 24, "graph::RampStage changed: update codegenDigest");

Key codegenDigest(const g::Schedule& s, const HostLayout& L, uint32_t hostSlots) {
  Stream h;
  h.reserve(64 + s.ops.size() * 40 + s.operands.size() * 5 + s.state.entries.size() * 40 + L.opInfo.size() * 4);
  h.put(s.stages.size());
  for (const g::Stage& x : s.stages) {
    h.put(x.poly), h.put(x.index), h.put(x.firstRegion), h.put(x.numRegions), h.put(x.firstOp), h.put(x.numOps);
  }
  h.put(s.regions.size());
  for (const g::Region& x : s.regions) {
    h.put(x.kind), h.put(x.poly), h.put(x.stage), h.put(x.firstOp), h.put(x.numOps), h.put(x.subBlock);
    h.put(x.factor);  // TMM.6: the loops run frames · factor
    h.put(x.firstSolve), h.put(x.numSolves);
    h.put(x.firstBound), h.put(x.numBounds);  // FD.1b
  }
  h.put(s.loopBounds.size());
  for (const g::LoopBound& x : s.loopBounds) h.put(x.op), h.put(x.bias);
  h.put(s.ops.size());
  for (const g::Op& x : s.ops) {  // not `node` (an identity)
    h.put(x.kind), h.put(x.lanes), h.put(x.kernel), h.put(x.atom), h.put(x.numIn), h.put(x.numOut), h.put(x.channel);
    // PF.1: whether the op has a resource, not which (its per-instance slot: meta frame table, curve, tuning table).
    // Code generation reads only `resource != kNone` (codegen.cpp pure-unit check); the resource itself reaches the
    // code through its pointer-table slot (L.opInfo, hashed below, which keeps the ops' aliasing pattern), so units
    // that differ only in which resources they read share one code (64 tracks of one instrument: one compile).
    h.put(x.splMask), h.put(x.firstOperand), h.put(x.state), h.put(uint32_t(x.resource != g::kNone)), h.put(x.valueKind);
  }
  h.put(s.operands.size());
  for (const g::Operand& x : s.operands) putOperand(h, x);
  h.put(s.solves.size());
  for (const g::SolveBlock& x : s.solves) {  // not `solve` (an identity)
    h.put(x.iterations), h.put(x.region), h.put(x.firstOp), h.put(x.numOps), h.put(x.firstUnknown);
    h.put(x.numUnknowns), h.put(x.firstEquation), h.put(x.numEquations);
  }
  h.put(s.unknowns.size());
  for (const g::SolveUnknown& x : s.unknowns) {
    h.put(x.channel);
    putOperand(h, x.value);
    putOperand(h, x.init);
    h.put(x.state);
  }
  h.put(s.equations.size());
  for (const g::SolveEquation& x : s.equations) {
    h.put(x.channel);
    putOperand(h, x.lhs);
    putOperand(h, x.rhs);
  }
  h.put(s.buffers.size());
  for (const g::Buffer& x : s.buffers) h.put(x.cls), h.put(x.lanes), h.put(x.perGroup), h.put(x.factor);
  h.put(s.externals.size());
  for (const g::External& x : s.externals) {
    h.put(x.source), h.put(x.index), h.put(x.atom), h.put(x.channel), h.put(x.rate), h.put(x.poly);
  }
  // Constants: code generation reads a constant's value only through an operand (as an immediate); one no operand
  // refers to (e.g. a clipPlayer's `clip` slot, which only names the external) is the host's (aux) and is left out, so
  // units that differ only there share their code (T5.x-perf-audio: 64 audio tracks, one JIT code instead of 64).
  std::vector<uint8_t> constRead(s.constants.size(), 0);
  auto markConst = [&](const g::Operand& o) {
    if (o.kind == g::Operand::Kind::Const && o.index < constRead.size()) constRead[o.index] = 1;
  };
  for (const g::Operand& o : s.operands) markConst(o);
  for (const g::SolveUnknown& x : s.unknowns) markConst(x.value), markConst(x.init);
  for (const g::SolveEquation& x : s.equations) markConst(x.lhs), markConst(x.rhs);
  for (const g::OutputRef& x : s.outputs) markConst(x.value);
  for (const g::ProbeRef& x : s.probes) markConst(x.value);
  h.put(s.constants.size());
  for (size_t i = 0; i < s.constants.size(); ++i) {
    const g::ConstValue& x = s.constants[i];
    h.put(constRead[i]);
    if (constRead[i]) h.put(x.value), h.put(x.kind);  // the bits (−0, NaN payloads)
  }
  h.put(s.params.size());
  // Params: only the kind (a bool param's pattern is a lane mask). SW-B-07: the code loads every param's pattern from
  // aux memory; its default and its clamp are the host's (ImageHost fills and clamps from the requesting schedule), so
  // units that differ only in defaults or ranges (a cable amount, a value block's knob) share their code.
  for (const g::ParamSlot& x : s.params) h.put(x.kind);  // not `key` / `node` / `defaultValue` / the range
  h.put(s.outputs.size());
  for (const g::OutputRef& x : s.outputs) {
    h.put(x.isExport), h.put(x.channel);
    putOperand(h, x.value);
    h.put(x.poly), h.put(x.stage);
  }
  // T4.5: probed values are stored by the generated code (store elimination treats them like outputs).
  h.put(s.probes.size());
  for (const g::ProbeRef& x : s.probes) {
    putOperand(h, x.value);
    h.put(x.poly), h.put(x.stage);
  }
  // State: the layout codegen addresses, and what the host initialises it from, except the identities (the state key
  // and the noise seed, which is mixed with it): the host builds those from the image's own schedule.
  h.put(s.state.entries.size());
  for (const g::StateEntry& x : s.state.entries) {
    h.put(x.channel), h.put(x.arena), h.put(x.tag.kernel), h.put(x.tag.lanes), h.put(x.tag.factor), h.put(x.tag.extra), h.put(x.offset);
    h.put(x.side);  // TX.smooth-fix1
    h.put(x.size), h.put(x.init.sampleRate), h.put(x.init.lanes), h.put(x.init.maxDelayFrames), h.put(x.init.z1Init);
    h.put(x.init.windowFrames), h.put(x.init.windowOp);  // DY.1 (also in tag.extra; hashed as what the host reads)
  }
  h.put(s.state.globalBytes), h.put(s.state.voiceBytes), h.put(s.sampleRate);
  h.put(s.state.sideGlobalBytes), h.put(s.state.sideVoiceBytes);  // TX.smooth-fix1
  // The sleep plan (T1.x-silence): which regions are guarded by which segment's flag, and what they fill. Sources,
  // states and params are the host's (not code).
  h.put(s.sleep.regions.size());
  for (const g::RegionSleep& x : s.sleep.regions) h.put(x.segment), h.put(x.firstFill), h.put(x.numFills);
  h.putU32s(s.sleep.fills);
  // DQ.1a: the voice cones (which voice regions are behind which cone's flag, what they fill; conditions and states are
  // the host's), their flag words and the stages' decide records.
  h.put(s.cones.regions.size());
  for (const g::VoiceConeRegion& x : s.cones.regions) h.put(x.cone), h.put(x.firstFill), h.put(x.numFills);
  h.putU32s(s.cones.fills);
  h.put(L.coneOff);
  h.putU32s(L.coneSlot);
  // TX.smooth: the ramps and which op inputs read them (codegen emits the ramp-mode copies and selects from them).
  h.put(s.ramps.size());
  for (const g::Ramp& x : s.ramps) {
    h.put(x.op);
    putOperand(h, x.source);
    putOperand(h, x.out);
    h.put(x.staticSource);
  }
  h.putU32s(s.rampOf);
  // TX.smooth-fix1: which stages have ramps and whether they check some (codegen emits their ramp modes, checks).
  h.put(s.rampStages.size());
  for (const g::RampStage& x : s.rampStages) h.put(x.ramps), h.put(x.checked);
  // TX.vca-knob2: the memo regions' param-mask runs.
  h.put(s.memoMask.size());
  for (const uint64_t m : s.memoMask) h.put(m);
  // TX.uniform-branch: the branches and guards (codegen branches around the guarded ops).
  h.put(s.branches.size());
  for (const g::Branch& x : s.branches) h.put(x.op), h.put(x.region), h.put(x.parent);
  h.putU32s(s.guardOf);
  // JF.1: the watched taps (codegen branches around the calls that feed them).
  h.putU32s(s.watches);
  h.putU32s(s.passOps);  // CX.3
  h.putU32s(L.aliasSlot);
  h.put(L.aliasOff);
  h.put(s.watchOf.size());
  for (const uint64_t m : s.watchOf) h.put(m);
  h.put(L.sideSlotGlobal), h.put(L.sideSlotVoice), h.put(L.sideVoiceStride);
  h.put(L.sleepOff);
  h.put(L.meterOff), h.put(L.meterFlagOff);  // T4.5
  // Schedule::warnings, insertedDelays and rewritten are diagnostics and names: not read by code generation.
  h.put(L.maxBlock), h.put(L.groups);
  h.putU32s(L.bufOff);
  h.putU32s(L.bufSize);
  h.put(L.solveOff), h.put(L.maxSolveN), h.put(L.callOff), h.put(L.callPtrs), h.put(L.paramOff), h.put(L.constOff);
  h.put(L.memoOff);
  h.putU32s(L.opInfo);
  h.putU32s(L.pairable);
  h.putU32s(L.altOff);
  h.putU32s(L.opInfoB);
  h.put(L.runSlot), h.put(L.runSlotB);  // SM.14
  h.put(hostSlots);
  return hashBytes(h.bytes().data(), h.bytes().size());
}

Key cacheKey(const Key& digest, const KeyOptions& o, const Key& binary) {
  Stream h;
  h.putBytes(kMagic, sizeof kMagic);
  h.put(kFormat);
  h.putStr(LLVM_VERSION_STRING);
  h.put(binary.lo), h.put(binary.hi);
  h.putStr(o.cpu);
  h.putStr(o.features);
  h.put(o.codeGenLevel), h.put(o.optLevel), h.put(o.contract), h.put(o.voiceCode), h.put(o.loopSlices);
  h.put(digest.lo), h.put(digest.hi);
  return hashBytes(h.bytes().data(), h.bytes().size());
}

Key stageKey(const Key& ir, const KeyOptions& o) {
  Stream h;
  h.putBytes(kStageMagic, sizeof kStageMagic);
  h.put(kStageFormat);
  h.putStr(LLVM_VERSION_STRING);
  h.put(static_cast<uint64_t>(PQ_JIT_PIPELINE));
#ifdef _MSC_FULL_VER
  h.put(static_cast<uint32_t>(_MSC_FULL_VER));
#endif
  h.putStr(o.cpu);
  h.putStr(o.features);
  h.put(o.codeGenLevel), h.put(o.optLevel), h.put(o.contract), h.put(o.voiceCode);
  h.put(ir.lo), h.put(ir.hi);
  return hashBytes(h.bytes().data(), h.bytes().size());
}

// ---- The executable's identity ---------------------------------------------------------------------------------

#ifdef _WIN32

namespace {

std::wstring moduleFileName(HMODULE m) {
  std::wstring name(MAX_PATH, L'\0');
  for (;;) {
    const DWORD n = GetModuleFileNameW(m, name.data(), static_cast<DWORD>(name.size()));
    if (n == 0) return {};
    if (n < name.size()) {
      name.resize(n);
      return name;
    }
    name.resize(name.size() * 2);
  }
}

BinaryIdentity computeIdentity() {
  const auto t0 = std::chrono::steady_clock::now();
  BinaryIdentity id;
  HMODULE m = nullptr;
  if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                          reinterpret_cast<LPCWSTR>(&binaryIdentity), &m))
    return id;
  const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(m);
  if (dos->e_magic != IMAGE_DOS_SIGNATURE) return id;
  const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(reinterpret_cast<const uint8_t*>(m) + dos->e_lfanew);
  if (nt->Signature != IMAGE_NT_SIGNATURE) return id;
  const std::wstring path = moduleFileName(m);
  if (path.empty()) return id;
  // The file as linked (the mapped image has relocations applied, which differ per run under ASLR).
  HANDLE f = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                         FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
  if (f == INVALID_HANDLE_VALUE) return id;
  LARGE_INTEGER size{};
  bool ok = GetFileSizeEx(f, &size) && size.QuadPart > 0;
  if (ok) {
    HANDLE map = CreateFileMappingW(f, nullptr, PAGE_READONLY, 0, 0, nullptr);
    if (map != nullptr) {
      const void* view = MapViewOfFile(map, FILE_MAP_READ, 0, 0, 0);
      if (view != nullptr) {
        id.hash = hashBytes(view, static_cast<size_t>(size.QuadPart));
        UnmapViewOfFile(view);
      } else {
        ok = false;
      }
      CloseHandle(map);
    } else {
      ok = false;
    }
  }
  CloseHandle(f);
  if (!ok) return id;
  id.base = reinterpret_cast<uintptr_t>(m);
  id.size = nt->OptionalHeader.SizeOfImage;
  id.ok = true;
  id.hashMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
  return id;
}

}  // namespace

const BinaryIdentity& binaryIdentity() {
  static const BinaryIdentity id = computeIdentity();
  return id;
}

}  // namespace pq::jit::detail

namespace pq::jit {

uint64_t binaryHash() noexcept {
  const detail::BinaryIdentity& id = detail::binaryIdentity();
  return id.ok ? id.hash.lo ^ (id.hash.hi * 0x9E3779B97F4A7C15ull) : 0;
}

// The function-local static in binaryIdentity() makes a compile that asks while the thread hashes wait for that one
// computation (never a second). The thread is joined at exit (the hash takes milliseconds).
void startBinaryIdentity() noexcept {
  static std::once_flag once;
  std::call_once(once, [] {
    struct Warmer {
      std::thread t;
      ~Warmer() {
        if (t.joinable()) t.join();
      }
    };
    static Warmer w;
    try {
      w.t = std::thread([] { (void)detail::binaryIdentity(); });
    } catch (...) {  // no thread: the first compile hashes
    }
  });
}

}  // namespace pq::jit

namespace pq::jit::detail {

// ---- Disk entries ----------------------------------------------------------------------------------------------

namespace {

void putHeader(uint8_t* h, const char* magic, uint32_t format, const Key& key, uint64_t payloadBytes, const Key& payloadHash) {
  std::memset(h, 0, kHeaderBytes);
  std::memcpy(h, magic, 8);
  std::memcpy(h + 8, &format, 4);
  std::memcpy(h + 12, &kHeaderBytes, 4);
  std::memcpy(h + 16, &key.lo, 8);
  std::memcpy(h + 24, &key.hi, 8);
  std::memcpy(h + 32, &payloadBytes, 8);
  std::memcpy(h + 40, &payloadHash.lo, 8);
  std::memcpy(h + 48, &payloadHash.hi, 8);
}

// Bounds-checked reader of a payload.
class Reader {
public:
  Reader(const uint8_t* p, size_t n) : p_(p), n_(n) {}
  template <class T>
  bool get(T& v) {
    static_assert(std::is_trivially_copyable_v<T>);
    if (n_ - at_ < sizeof(T)) return false;
    std::memcpy(&v, p_ + at_, sizeof(T));
    at_ += sizeof(T);
    return true;
  }
  bool bytes(size_t n, const uint8_t*& out) {
    if (n_ - at_ < n) return false;
    out = p_ + at_;
    at_ += n;
    return true;
  }
  bool done() const noexcept { return at_ == n_; }

private:
  const uint8_t* p_;
  size_t n_, at_ = 0;
};

bool parsePayload(const uint8_t* p, size_t n, Entry& e) {
  Reader r(p, n);
  uint32_t stages = 0;
  if (!r.get(stages) || stages > (1u << 20)) return false;
  e.stageFunctions.assign(stages, {});
  for (std::string& name : e.stageFunctions) {
    uint32_t len = 0;
    const uint8_t* b = nullptr;
    if (!r.get(len) || len == 0 || len > 4096 || !r.bytes(len, b)) return false;
    name.assign(reinterpret_cast<const char*>(b), len);
  }
  e.pairFunctions.assign(stages, {});
  for (std::string& name : e.pairFunctions) {  // empty: no pair function for that stage
    uint32_t len = 0;
    const uint8_t* b = nullptr;
    if (!r.get(len) || len > 4096 || !r.bytes(len, b)) return false;
    name.assign(reinterpret_cast<const char*>(b), len);
  }
  uint32_t fns = 0;
  if (!r.get(e.hostSlots) || !r.get(fns) || fns > (1u << 20)) return false;
  e.fnOffsets.assign(fns, 0);
  for (uint64_t& off : e.fnOffsets)
    if (!r.get(off)) return false;
  uint32_t recs = 0;
  if (!r.get(recs) || recs > (1u << 24)) return false;
  e.records.assign(recs, 0);
  for (uint32_t& v : e.records)
    if (!r.get(v)) return false;
  e.stageRecords.assign(stages, 0);
  e.pairRecords.assign(stages, 0);
  for (std::vector<uint32_t>* at : {&e.stageRecords, &e.pairRecords})
    for (uint32_t& v : *at)
      if (!r.get(v) || (v >= recs && recs > 0)) return false;
  uint8_t probes = 0;
  if (!r.get(e.irHash.lo) || !r.get(e.irHash.hi) || !r.get(e.objectBytes) || !r.get(e.irInstructions) ||
      !r.get(e.inlinedOps) || !r.get(e.calledOps) || !r.get(e.chainedOps) || !r.get(probes) || probes > 1)
    return false;
  e.stackProbes = probes != 0;
  // A schedule without stages has no code; a split module has one stage code per part (PF.4).
  uint32_t objects = 0;
  if (!r.get(objects) || (objects == 0) != (stages == 0) || objects > (1u << 16)) return false;
  e.objectKeys.assign(objects, {});
  for (Key& k : e.objectKeys)
    if (!r.get(k.lo) || !r.get(k.hi)) return false;
  return r.done();
}

bool parseStage(const uint8_t* p, size_t n, StageFile& c) {
  Reader r(p, n);
  uint32_t deps = 0;
  if (!r.get(c.irInstructions) || !r.get(deps) || deps > (1u << 16)) return false;
  c.deps.assign(deps, {});
  for (Key& k : c.deps)
    if (!r.get(k.lo) || !r.get(k.hi)) return false;
  uint64_t len = 0;
  const uint8_t* obj = nullptr;
  if (!r.get(len) || len == 0 || len > kMaxPayload || !r.bytes(static_cast<size_t>(len), obj)) return false;
  c.object.assign(obj, obj + len);
  return r.done();
}

std::vector<uint8_t> payloadOf(const Entry& e) {
  Stream s;
  s.reserve(1024 + e.fnOffsets.size() * 8 + e.records.size() * 4 + e.objectKeys.size() * 16);
  s.put(static_cast<uint32_t>(e.stageFunctions.size()));
  for (const std::string& name : e.stageFunctions) {
    s.put(static_cast<uint32_t>(name.size()));
    for (char c : name) s.put(c);
  }
  for (size_t k = 0; k < e.stageFunctions.size(); ++k) {
    const std::string none;
    const std::string& name = k < e.pairFunctions.size() ? e.pairFunctions[k] : none;
    s.put(static_cast<uint32_t>(name.size()));
    for (char c : name) s.put(c);
  }
  s.put(e.hostSlots);
  s.put(static_cast<uint32_t>(e.fnOffsets.size()));
  for (uint64_t off : e.fnOffsets) s.put(off);
  s.put(static_cast<uint32_t>(e.records.size()));
  for (uint32_t v : e.records) s.put(v);
  for (size_t k = 0; k < e.stageFunctions.size(); ++k) s.put(k < e.stageRecords.size() ? e.stageRecords[k] : 0u);
  for (size_t k = 0; k < e.stageFunctions.size(); ++k) s.put(k < e.pairRecords.size() ? e.pairRecords[k] : 0u);
  s.put(e.irHash.lo), s.put(e.irHash.hi), s.put(e.objectBytes), s.put(e.irInstructions), s.put(e.inlinedOps);
  s.put(e.calledOps), s.put(e.chainedOps), s.put(static_cast<uint8_t>(e.stackProbes));
  s.put(static_cast<uint32_t>(e.objectKeys.size()));
  for (const Key& k : e.objectKeys) s.put(k.lo), s.put(k.hi);
  return s.bytes();
}

bool readAll(HANDLE f, uint8_t* p, size_t n) {
  while (n > 0) {
    DWORD got = 0;
    const DWORD want = static_cast<DWORD>(std::min<size_t>(n, size_t{1} << 30));
    if (!ReadFile(f, p, want, &got, nullptr) || got == 0) return false;
    p += got;
    n -= got;
  }
  return true;
}

bool writeAll(HANDLE f, const uint8_t* p, size_t n) {
  while (n > 0) {
    DWORD put = 0;
    const DWORD want = static_cast<DWORD>(std::min<size_t>(n, size_t{1} << 30));
    if (!WriteFile(f, p, want, &put, nullptr) || put == 0) return false;
    p += put;
    n -= put;
  }
  return true;
}

uint64_t fileTimeOf(const FILETIME& t) noexcept { return (uint64_t{t.dwHighDateTime} << 32) | t.dwLowDateTime; }

// Reads the file `path` of this magic, format and key and gives its payload to `parse` once its length and hash are right.
template <class Parse>
ReadResult readFile(const std::filesystem::path& path, const char* magic, uint32_t wantFormat, const Key& key, bool writable,
                    Parse&& parse) {
  HANDLE f = CreateFileW(path.c_str(), GENERIC_READ | (writable ? FILE_WRITE_ATTRIBUTES : 0),
                         FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                         FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
  if (f == INVALID_HANDLE_VALUE) return ReadResult::Miss;
  bool valid = false;
  LARGE_INTEGER size{};
  if (GetFileSizeEx(f, &size) && size.QuadPart >= kHeaderBytes &&
      static_cast<uint64_t>(size.QuadPart) <= kHeaderBytes + kMaxPayload) {
    std::vector<uint8_t> buf(static_cast<size_t>(size.QuadPart));
    if (readAll(f, buf.data(), buf.size())) {
      const uint8_t* h = buf.data();
      uint32_t format = 0, headerBytes = 0;
      Key k, ph;
      uint64_t payload = 0;
      std::memcpy(&format, h + 8, 4);
      std::memcpy(&headerBytes, h + 12, 4);
      std::memcpy(&k.lo, h + 16, 8);
      std::memcpy(&k.hi, h + 24, 8);
      std::memcpy(&payload, h + 32, 8);
      std::memcpy(&ph.lo, h + 40, 8);
      std::memcpy(&ph.hi, h + 48, 8);
      valid = std::memcmp(h, magic, 8) == 0 && format == wantFormat && headerBytes == kHeaderBytes && k == key &&
              payload == buf.size() - kHeaderBytes && hashBytes(h + kHeaderBytes, static_cast<size_t>(payload)) == ph &&
              parse(h + kHeaderBytes, static_cast<size_t>(payload));
    }
  }
  if (valid && writable) {  // least recently used: a hit counts as a use
    FILETIME now;
    GetSystemTimeAsFileTime(&now);
    SetFileTime(f, nullptr, nullptr, &now);
  }
  CloseHandle(f);
  if (valid) return ReadResult::Hit;
  if (writable) DeleteFileW(path.c_str());  // a reader still holding it keeps reading (FILE_SHARE_DELETE)
  return ReadResult::Rejected;
}

// Writes a file of `dir` atomically (temporary file + rename). Returns the bytes written, 0 on failure.
uint64_t writeFile(const std::filesystem::path& dir, const std::filesystem::path& target, const char* magic, uint32_t format,
                   const Key& key, const std::vector<uint8_t>& payload) {
  std::error_code ec;
  std::filesystem::create_directories(dir, ec);
  if (payload.size() > kMaxPayload) return 0;
  uint8_t header[kHeaderBytes];
  putHeader(header, magic, format, key, payload.size(), hashBytes(payload.data(), payload.size()));
  // A name no other writer uses (process, thread, counter), in the same directory so the rename is atomic.
  static std::atomic<uint64_t> counter{0};
  std::filesystem::path tmp = dir / (key.hex() + "." + std::to_string(GetCurrentProcessId()) + "." +
                                     std::to_string(GetCurrentThreadId()) + "." + std::to_string(counter++));
  tmp += kTmpExt;
  HANDLE f = CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (f == INVALID_HANDLE_VALUE) return 0;
  const bool wrote = writeAll(f, header, kHeaderBytes) && writeAll(f, payload.data(), payload.size());
  CloseHandle(f);
  if (!wrote || !MoveFileExW(tmp.c_str(), target.c_str(), MOVEFILE_REPLACE_EXISTING)) {
    DeleteFileW(tmp.c_str());
    return 0;
  }
  return kHeaderBytes + payload.size();
}

}  // namespace

std::filesystem::path entryPath(const std::filesystem::path& dir, const Key& key) {
  std::filesystem::path p = dir / key.hex();
  p += kExt;
  return p;
}

std::filesystem::path stagePath(const std::filesystem::path& dir, const Key& key) {
  std::filesystem::path p = dir / key.hex();
  p += kStageExt;
  return p;
}

ReadResult readEntry(const std::filesystem::path& dir, const Key& key, bool writable, Entry& out) {
  const ReadResult r = readFile(entryPath(dir, key), kMagic, kFormat, key, writable,
                                [&](const uint8_t* p, size_t n) { return parsePayload(p, n, out); });
  if (r != ReadResult::Hit) out = Entry{};
  return r;
}

ReadResult readStage(const std::filesystem::path& dir, const Key& key, bool writable, StageFile& out) {
  const ReadResult r = readFile(stagePath(dir, key), kStageMagic, kStageFormat, key, writable,
                                [&](const uint8_t* p, size_t n) { return parseStage(p, n, out); });
  if (r != ReadResult::Hit) out = StageFile{};
  return r;
}

uint64_t writeEntry(const std::filesystem::path& dir, const Key& key, const Entry& e) {
  return writeFile(dir, entryPath(dir, key), kMagic, kFormat, key, payloadOf(e));
}

StageWrite writeStage(const std::filesystem::path& dir, const Key& key, uint32_t irInstructions, const std::vector<Key>& deps,
                      const std::vector<uint8_t>& object) {
  const std::filesystem::path path = stagePath(dir, key);
  const uint64_t whole = kHeaderBytes + 4 + 4 + deps.size() * 16 + 8 + object.size();
  const auto there = [&] {  // (one key, one content) then it is a use
    HANDLE f = CreateFileW(path.c_str(), FILE_READ_ATTRIBUTES | FILE_WRITE_ATTRIBUTES,
                           FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL,
                           nullptr);
    if (f == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER size{};
    const bool full = GetFileSizeEx(f, &size) && static_cast<uint64_t>(size.QuadPart) == whole;
    if (full) {
      FILETIME now;
      GetSystemTimeAsFileTime(&now);
      SetFileTime(f, nullptr, nullptr, &now);
    }
    CloseHandle(f);
    return full;
  };
  if (there()) return {true, 0};
  Stream s;
  s.reserve(static_cast<size_t>(whole));
  s.put(irInstructions);
  s.put(static_cast<uint32_t>(deps.size()));
  for (const Key& k : deps) s.put(k.lo), s.put(k.hi);
  s.putBytes(object.data(), object.size());  // (its length first, u64)
  const uint64_t bytes = writeFile(dir, path, kStageMagic, kStageFormat, key, s.bytes());
  return {bytes > 0 || there(), bytes};  // (another unit's compile may have written it meanwhile)
}

namespace {

struct DirFile {
  std::filesystem::path path;
  uint64_t bytes = 0, written = 0;
  bool tmp = false;
};

std::vector<DirFile> listDir(const std::filesystem::path& dir) {
  std::vector<DirFile> files;
  WIN32_FIND_DATAW fd;
  HANDLE h = FindFirstFileExW((dir / L"*").c_str(), FindExInfoBasic, &fd, FindExSearchNameMatch, nullptr,
                              FIND_FIRST_EX_LARGE_FETCH);
  if (h == INVALID_HANDLE_VALUE) return files;
  do {
    if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
    const std::wstring name = fd.cFileName;
    const auto ends = [&](const wchar_t* ext) {
      const size_t n = std::wcslen(ext);
      return name.size() > n && name.compare(name.size() - n, n, ext) == 0;
    };
    const bool tmp = ends(kTmpExt);
    if (!tmp && !ends(kExt) && !ends(kStageExt)) continue;  // not ours
    files.push_back({dir / name, (uint64_t{fd.nFileSizeHigh} << 32) | fd.nFileSizeLow, fileTimeOf(fd.ftLastWriteTime), tmp});
  } while (FindNextFileW(h, &fd));
  FindClose(h);
  return files;
}

}  // namespace

uint64_t directoryBytes(const std::filesystem::path& dir) {
  uint64_t total = 0;
  for (const DirFile& f : listDir(dir))
    if (!f.tmp) total += f.bytes;
  return total;
}

EvictResult evict(const std::filesystem::path& dir, uint64_t maxBytes) {
  EvictResult r;
  std::vector<DirFile> files = listDir(dir);
  FILETIME nowFt;
  GetSystemTimeAsFileTime(&nowFt);
  const uint64_t now = fileTimeOf(nowFt);
  constexpr uint64_t kHour = uint64_t{36000000000};  // 100 ns units
  std::vector<DirFile> entries;
  for (DirFile& f : files) {
    if (f.tmp) {
      if (now > f.written + kHour) DeleteFileW(f.path.c_str());  // abandoned by a crashed writer
      continue;
    }
    r.bytes += f.bytes;
    entries.push_back(std::move(f));
  }
  if (r.bytes <= maxBytes) return r;
  std::sort(entries.begin(), entries.end(), [](const DirFile& a, const DirFile& b) { return a.written < b.written; });
  const uint64_t target = maxBytes / 4 * 3;
  for (const DirFile& f : entries) {
    if (r.bytes <= target) break;
    if (DeleteFileW(f.path.c_str())) {
      r.bytes -= f.bytes;
      ++r.evictedFiles;
      r.evictedBytes += f.bytes;
    }
  }
  return r;
}

#else  // no disk cache off Windows (pqdaw is Windows-only for now): every lookup misses, nothing is stored

const BinaryIdentity& binaryIdentity() {
  static const BinaryIdentity id;
  return id;
}

}  // namespace pq::jit::detail
namespace pq::jit {
void startBinaryIdentity() noexcept {}  // nothing to hash off Windows
uint64_t binaryHash() noexcept { return 0; }
}  // namespace pq::jit
namespace pq::jit::detail {
std::filesystem::path entryPath(const std::filesystem::path& dir, const Key& key) { return dir / (key.hex() + ".pqjit"); }
ReadResult readEntry(const std::filesystem::path&, const Key&, bool, Entry&) { return ReadResult::Miss; }
uint64_t writeEntry(const std::filesystem::path&, const Key&, const Entry&) { return 0; }
std::filesystem::path stagePath(const std::filesystem::path& dir, const Key& key) { return dir / (key.hex() + ".pqstage"); }
ReadResult readStage(const std::filesystem::path&, const Key&, bool, StageFile&) { return ReadResult::Miss; }
StageWrite writeStage(const std::filesystem::path&, const Key&, uint32_t, const std::vector<Key>&, const std::vector<uint8_t>&) {
  return {};
}
EvictResult evict(const std::filesystem::path&, uint64_t) { return {}; }
uint64_t directoryBytes(const std::filesystem::path&) { return 0; }

#endif

}  // namespace pq::jit::detail
