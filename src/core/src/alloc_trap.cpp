#include "pq/core/alloc_trap.h"

#include "pq/core/alloc_fill.h"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <malloc.h>

#include <windows.h>
// dbghelp.h needs windows.h first.
#include <dbghelp.h>

namespace pq {
namespace detail {
thread_local uint32_t tRtDepth = 0;
}  // namespace detail

namespace alloc_trap {
namespace {

std::atomic<bool> gInstalled{false};
std::atomic<uint64_t> gViolations{0};
std::atomic<Handler> gHandler{nullptr};
// SW.B4: Op::Call bookkeeping.
std::atomic<uint32_t> gCallsTrapped{0};
std::atomic<uint64_t> gCallViolations{0};
std::atomic<bool> gFirstCallTaken{false};
std::atomic<bool> gFirstCallReady{false};
Violation gFirstCall{};
SRWLOCK gSymLock = SRWLOCK_INIT;  // DbgHelp is single-threaded (failure paths only)
// Innermost ExpectViolations on this thread (constant-initialised: safe inside operator new).
thread_local ExpectViolations* tExpect = nullptr;

// Prints the calling thread's stack. Runs only on the way to abort(), so it may allocate and lock.
void printStackTrace() noexcept {
  void* frames[62];
  const USHORT n = CaptureStackBackTrace(2, 62, frames, nullptr);
  HANDLE process = GetCurrentProcess();
  SymSetOptions(SYMOPT_UNDNAME | SYMOPT_DEFERRED_LOADS | SYMOPT_LOAD_LINES);
  const bool haveSyms = SymInitialize(process, nullptr, TRUE) != FALSE;

  alignas(SYMBOL_INFO) char symBuf[sizeof(SYMBOL_INFO) + 256];
  std::fprintf(stderr, "stack trace (%u frames):\n", static_cast<unsigned>(n));
  for (USHORT i = 0; i < n; ++i) {
    const auto addr = reinterpret_cast<DWORD64>(frames[i]);
    auto* sym = reinterpret_cast<SYMBOL_INFO*>(symBuf);
    sym->SizeOfStruct = sizeof(SYMBOL_INFO);
    sym->MaxNameLen = 255;
    DWORD64 symDisp = 0;
    if (haveSyms && SymFromAddr(process, addr, &symDisp, sym)) {
      IMAGEHLP_LINE64 line{};
      line.SizeOfStruct = sizeof(line);
      DWORD lineDisp = 0;
      if (SymGetLineFromAddr64(process, addr, &lineDisp, &line))
        std::fprintf(stderr, "  #%-2u 0x%016llx %s+0x%llx  %s:%lu\n", static_cast<unsigned>(i),
                     static_cast<unsigned long long>(addr), sym->Name,
                     static_cast<unsigned long long>(symDisp), line.FileName, line.LineNumber);
      else
        std::fprintf(stderr, "  #%-2u 0x%016llx %s+0x%llx\n", static_cast<unsigned>(i),
                     static_cast<unsigned long long>(addr), sym->Name,
                     static_cast<unsigned long long>(symDisp));
    } else {
      std::fprintf(stderr, "  #%-2u 0x%016llx\n", static_cast<unsigned>(i),
                   static_cast<unsigned long long>(addr));
    }
  }
  if (haveSyms) SymCleanup(process);
}

void defaultHandler(const Violation& v) noexcept {
  char msg[256];
  describe(v, msg, sizeof msg);
  std::fprintf(stderr, "pqdaw: FATAL: %s\n", msg);
  printStackTrace();
  std::fflush(stderr);
  std::abort();
}

}  // namespace

bool installed() noexcept { return gInstalled.load(std::memory_order_acquire); }

Handler setHandler(Handler h) noexcept { return gHandler.exchange(h, std::memory_order_acq_rel); }

uint64_t violationCount() noexcept { return gViolations.load(std::memory_order_relaxed); }

uint64_t callViolationCount() noexcept { return gCallViolations.load(std::memory_order_relaxed); }

bool firstCallViolation(Violation& out) noexcept {
  if (!gFirstCallReady.load(std::memory_order_acquire)) return false;
  out = gFirstCall;
  return true;
}

bool callsTrapped() noexcept { return gCallsTrapped.load(std::memory_order_acquire) != 0; }

namespace {
// "name+0xoff (file:line)" or "module+0xoff" for one address. Failure path only (DbgHelp, a lock).
int symbolise(void* addr, char* buf, std::size_t n) noexcept {
  const auto a = reinterpret_cast<DWORD64>(addr);
  AcquireSRWLockExclusive(&gSymLock);
  constinit static bool symsReady = false;
  HANDLE process = GetCurrentProcess();
  if (!symsReady) {
    SymSetOptions(SYMOPT_UNDNAME | SYMOPT_DEFERRED_LOADS | SYMOPT_LOAD_LINES);
    symsReady = SymInitialize(process, nullptr, TRUE) != FALSE;
  }
  int w = 0;
  alignas(SYMBOL_INFO) char symBuf[sizeof(SYMBOL_INFO) + 256];
  auto* sym = reinterpret_cast<SYMBOL_INFO*>(symBuf);
  sym->SizeOfStruct = sizeof(SYMBOL_INFO);
  sym->MaxNameLen = 255;
  DWORD64 disp = 0;
  if (symsReady && SymFromAddr(process, a, &disp, sym)) {
    IMAGEHLP_LINE64 line{};
    line.SizeOfStruct = sizeof(line);
    DWORD lineDisp = 0;
    if (SymGetLineFromAddr64(process, a, &lineDisp, &line)) {
      const char* file = std::strrchr(line.FileName, '\\');
      w = std::snprintf(buf, n, "%s+0x%llx (%s:%lu)", sym->Name, static_cast<unsigned long long>(disp),
                        file != nullptr ? file + 1 : line.FileName, line.LineNumber);
    } else {
      w = std::snprintf(buf, n, "%s+0x%llx", sym->Name, static_cast<unsigned long long>(disp));
    }
  } else {
    HMODULE mod = nullptr;
    char name[MAX_PATH] = "?";
    if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           static_cast<LPCSTR>(addr), &mod))
      GetModuleFileNameA(mod, name, MAX_PATH);
    const char* base = std::strrchr(name, '\\');
    w = std::snprintf(buf, n, "%s+0x%llx", base != nullptr ? base + 1 : name,
                      static_cast<unsigned long long>(a - reinterpret_cast<DWORD64>(mod)));
  }
  ReleaseSRWLockExclusive(&gSymLock);
  return w < 0 ? 0 : w;
}
}  // namespace

void describe(const Violation& v, char* buf, std::size_t n) noexcept {
  if (n == 0) return;
  if (v.op == Op::Call) {
    int w = std::snprintf(buf, n, "call to %s inside RtScope on thread %u, from ", v.api != nullptr ? v.api : "?",
                          v.threadId);
    for (int i = 0; i < Violation::kFrames && v.frames[i] != nullptr && w >= 0 && static_cast<std::size_t>(w) + 8 < n;
         ++i) {
      if (i != 0) w += std::snprintf(buf + w, n - static_cast<std::size_t>(w), " <- ");
      w += symbolise(v.frames[i], buf + w, n - static_cast<std::size_t>(w));
    }
    return;
  }
  if (v.op == Op::New)
    std::snprintf(buf, n, "heap allocation of %zu bytes (align %zu) inside RtScope on thread %u", v.size,
                  v.align, v.threadId);
  else
    std::snprintf(buf, n, "heap free of %p (size %zu, align %zu) inside RtScope on thread %u", v.ptr, v.size,
                  v.align, v.threadId);
}

ExpectViolations::ExpectViolations() noexcept : outer_(tExpect) { tExpect = this; }

ExpectViolations::~ExpectViolations() noexcept { tExpect = outer_; }

void reportViolation(const Violation& v) noexcept {
  // Suspend the trap so the handler (doctest, stderr, DbgHelp) may allocate; restore afterwards.
  const uint32_t depth = pq::detail::tRtDepth;
  pq::detail::tRtDepth = 0;
  gViolations.fetch_add(1, std::memory_order_relaxed);
  if (v.op == Op::Call) {
    gCallViolations.fetch_add(1, std::memory_order_relaxed);
    if (!gFirstCallTaken.exchange(true, std::memory_order_acq_rel)) {
      gFirstCall = v;
      gFirstCallReady.store(true, std::memory_order_release);
    }
    // PQ_SYS_TRAP=verbose: every call violation on stderr, also the ones an ExpectViolations counts (diagnosis).
    // lint-static-ok: the violation-report path (test builds), trap suspended above; a lock here is harmless
    static const bool verbose = [] {
      char flag[16] = {};
      return GetEnvironmentVariableA("PQ_SYS_TRAP", flag, sizeof flag) != 0 && std::strcmp(flag, "verbose") == 0;
    }();
    if (verbose) {
      char msg[1024];
      describe(v, msg, sizeof msg);
      std::fprintf(stderr, "pq sys trap: %s\n", msg);
    }
  }
  if (ExpectViolations* e = tExpect) {
    ++e->count_;
    if (v.op != Op::Call) ++e->allocations_;
    e->last_ = v;
  } else {
    const Handler h = gHandler.load(std::memory_order_acquire);
    (h ? h : &defaultHandler)(v);
  }
  pq::detail::tRtDepth = depth;
}

// ---- PoisonFrees -------------------------------------------------------------------------------------------------
namespace {
struct Quarantined {
  void* p;
  std::size_t align;
};
std::atomic<bool> gPoison{false};
std::atomic<uint64_t> gPoisoned{0};
std::atomic<std::size_t> gQuarantineCount{0};
// Static storage: the quarantine itself must not allocate (it runs inside operator delete).
Quarantined gQuarantine[PoisonFrees::kQuarantineBlocks];
// AQ.22 (pq/core/alloc_fill.h).
std::atomic<bool> gFillFreed{false}, gFillNew{false};
constexpr std::size_t kFillBytes = std::size_t{1} << 20;
constexpr unsigned char kNewByte = 0xCD;
}  // namespace

void fillFreed(bool on) noexcept { gFillFreed.store(on, std::memory_order_relaxed); }
void fillNew(bool on) noexcept { gFillNew.store(on, std::memory_order_relaxed); }

PoisonFrees::PoisonFrees() noexcept {
  gPoisoned.store(0, std::memory_order_relaxed);
  gQuarantineCount.store(0, std::memory_order_relaxed);
  gPoison.store(true, std::memory_order_release);
}

PoisonFrees::~PoisonFrees() noexcept {
  gPoison.store(false, std::memory_order_release);
  const std::size_t count = gQuarantineCount.load(std::memory_order_acquire);
  const std::size_t n = count < kQuarantineBlocks ? count : kQuarantineBlocks;
  for (std::size_t i = 0; i < n; ++i) {
    if (gQuarantine[i].align == 0) std::free(gQuarantine[i].p);
    else _aligned_free(gQuarantine[i].p);
  }
  gQuarantineCount.store(0, std::memory_order_relaxed);
}

uint64_t PoisonFrees::poisoned() noexcept { return gPoisoned.load(std::memory_order_relaxed); }

namespace detail {
void markInstalled() noexcept { gInstalled.store(true, std::memory_order_release); }
void markCallsTrapped(uint32_t patched) noexcept { gCallsTrapped.store(patched, std::memory_order_release); }

void* filledNew(void* p, std::size_t size) noexcept {
  if (p != nullptr && gFillNew.load(std::memory_order_relaxed)) std::memset(p, kNewByte, std::min(size, kFillBytes));
  return p;
}

bool poisonFree(void* p, std::size_t size, std::size_t align) noexcept {
  const bool keep = gPoison.load(std::memory_order_acquire);
  if (!keep && !gFillFreed.load(std::memory_order_relaxed)) return false;
  const std::size_t bytes = size != 0 ? size : align == 0 ? _msize(p) : _aligned_msize(p, align, 0);
  if (!keep) {
    std::memset(p, PoisonFrees::kPoisonByte, std::min(bytes, kFillBytes));
    return false;
  }
  std::memset(p, PoisonFrees::kPoisonByte, bytes);
  gPoisoned.fetch_add(1, std::memory_order_relaxed);
  const std::size_t slot = gQuarantineCount.fetch_add(1, std::memory_order_acq_rel);
  if (slot >= PoisonFrees::kQuarantineBlocks) return false;  // full: poisoned, then freed by the caller
  gQuarantine[slot] = Quarantined{p, align};
  return true;
}
}  // namespace detail

}  // namespace alloc_trap
}  // namespace pq
