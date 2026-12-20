// Lock / wait / syscall / raw-heap trap (SW.B4, pq/core/alloc_trap.h). Built as the OBJECT library pq_sys_trap, linked
// into test executables only (cmake/PqModule.cmake pq_add_test): never into an app.
//
// At static initialisation it patches the main image's import address table: each Win32 entry point in kHooks that
// the image imports (from any DLL name: kernel32, the api-ms-win-* sets) is redirected to a hook that, inside an
// RtScope, reports an Op::Call violation (the API's name and the caller's return addresses) through
// alloc_trap::reportViolation, then forwards to the original. Outside an RtScope a hook costs one thread-local load and
// a branch. pqdaw links everything statically (/MT, LLVM, the modules), so the main image holds every pqdaw call site:
// the CRT's malloc / free / fopen / mutex reach these imports too.
//
// Not hooked: WakeByAddressSingle (AudioWorkers::run's documented syscall, CLAUDE.md rule 2), QueryPerformanceCounter /
// GetTickCount (user-mode clocks), GetLastError / SetLastError / TLS (no kernel transition).
// PQ_SYS_TRAP=0 in the environment skips the patching (diagnosis of the trap itself).

#include <intrin.h>

#include <cstdint>
#include <cstring>

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include "pq/core/alloc_trap.h"

namespace {

__declspec(noinline) void reportCall(const char* api) noexcept {
  pq::alloc_trap::Violation v;
  v.op = pq::alloc_trap::Op::Call;
  v.api = api;
  v.threadId = static_cast<uint32_t>(GetCurrentThreadId());
  // Frame 0 is this function, 1 the hook, 2 the call site of the API.
  CaptureStackBackTrace(2, pq::alloc_trap::Violation::kFrames, v.frames, nullptr);
  const DWORD err = GetLastError();
  pq::alloc_trap::reportViolation(v);
  SetLastError(err);
}

// One hook per entry point: Orig_<name> holds the original, Hook_<name> has its exact signature.
#define PQ_HOOK(ret, name, params, args)                                  \
  decltype(&::name) Orig_##name = nullptr;                                \
  ret WINAPI Hook_##name params {                                         \
    if (pq::detail::tRtDepth != 0) [[unlikely]] reportCall(#name);         \
    return Orig_##name args;                                              \
  }

// Locks.
PQ_HOOK(VOID, AcquireSRWLockExclusive, (PSRWLOCK l), (l))
PQ_HOOK(VOID, AcquireSRWLockShared, (PSRWLOCK l), (l))
PQ_HOOK(BOOLEAN, TryAcquireSRWLockExclusive, (PSRWLOCK l), (l))
PQ_HOOK(BOOLEAN, TryAcquireSRWLockShared, (PSRWLOCK l), (l))
PQ_HOOK(VOID, EnterCriticalSection, (LPCRITICAL_SECTION c), (c))
PQ_HOOK(BOOL, TryEnterCriticalSection, (LPCRITICAL_SECTION c), (c))
// Waits and sleeps.
PQ_HOOK(DWORD, WaitForSingleObject, (HANDLE h, DWORD ms), (h, ms))
PQ_HOOK(DWORD, WaitForSingleObjectEx, (HANDLE h, DWORD ms, BOOL a), (h, ms, a))
PQ_HOOK(DWORD, WaitForMultipleObjects, (DWORD n, const HANDLE* h, BOOL all, DWORD ms), (n, h, all, ms))
PQ_HOOK(DWORD, WaitForMultipleObjectsEx, (DWORD n, const HANDLE* h, BOOL all, DWORD ms, BOOL a), (n, h, all, ms, a))
PQ_HOOK(BOOL, SleepConditionVariableSRW, (PCONDITION_VARIABLE cv, PSRWLOCK l, DWORD ms, ULONG f), (cv, l, ms, f))
PQ_HOOK(BOOL, SleepConditionVariableCS, (PCONDITION_VARIABLE cv, PCRITICAL_SECTION c, DWORD ms), (cv, c, ms))
PQ_HOOK(VOID, Sleep, (DWORD ms), (ms))
PQ_HOOK(DWORD, SleepEx, (DWORD ms, BOOL a), (ms, a))
PQ_HOOK(BOOL, SwitchToThread, (), ())
PQ_HOOK(BOOL, WaitOnAddress, (volatile VOID* a, PVOID c, SIZE_T n, DWORD ms), (a, c, n, ms))
// Wakes and signals (kernel transitions).
PQ_HOOK(VOID, WakeByAddressAll, (PVOID a), (a))
PQ_HOOK(VOID, WakeConditionVariable, (PCONDITION_VARIABLE cv), (cv))
PQ_HOOK(VOID, WakeAllConditionVariable, (PCONDITION_VARIABLE cv), (cv))
PQ_HOOK(BOOL, SetEvent, (HANDLE h), (h))
PQ_HOOK(BOOL, ResetEvent, (HANDLE h), (h))
PQ_HOOK(BOOL, ReleaseSemaphore, (HANDLE h, LONG n, LPLONG prev), (h, n, prev))
PQ_HOOK(BOOL, ReleaseMutex, (HANDLE h), (h))
// Files and handles.
PQ_HOOK(HANDLE, CreateFileW, (LPCWSTR f, DWORD acc, DWORD share, LPSECURITY_ATTRIBUTES sa, DWORD disp, DWORD fl, HANDLE t),
        (f, acc, share, sa, disp, fl, t))
PQ_HOOK(HANDLE, CreateFileA, (LPCSTR f, DWORD acc, DWORD share, LPSECURITY_ATTRIBUTES sa, DWORD disp, DWORD fl, HANDLE t),
        (f, acc, share, sa, disp, fl, t))
PQ_HOOK(BOOL, ReadFile, (HANDLE h, LPVOID b, DWORD n, LPDWORD got, LPOVERLAPPED o), (h, b, n, got, o))
PQ_HOOK(BOOL, WriteFile, (HANDLE h, LPCVOID b, DWORD n, LPDWORD put, LPOVERLAPPED o), (h, b, n, put, o))
PQ_HOOK(BOOL, FlushFileBuffers, (HANDLE h), (h))
PQ_HOOK(BOOL, CloseHandle, (HANDLE h), (h))
PQ_HOOK(VOID, OutputDebugStringA, (LPCSTR s), (s))
PQ_HOOK(VOID, OutputDebugStringW, (LPCWSTR s), (s))
// Heap and virtual memory (malloc / free / _aligned_malloc reach HeapAlloc / HeapFree / HeapReAlloc).
PQ_HOOK(LPVOID, HeapAlloc, (HANDLE h, DWORD f, SIZE_T n), (h, f, n))
PQ_HOOK(LPVOID, HeapReAlloc, (HANDLE h, DWORD f, LPVOID p, SIZE_T n), (h, f, p, n))
PQ_HOOK(BOOL, HeapFree, (HANDLE h, DWORD f, LPVOID p), (h, f, p))
PQ_HOOK(LPVOID, VirtualAlloc, (LPVOID a, SIZE_T n, DWORD t, DWORD p), (a, n, t, p))
PQ_HOOK(BOOL, VirtualFree, (LPVOID a, SIZE_T n, DWORD t), (a, n, t))
PQ_HOOK(BOOL, VirtualProtect, (LPVOID a, SIZE_T n, DWORD p, PDWORD old), (a, n, p, old))
// Threads.
PQ_HOOK(HANDLE, CreateThread,
        (LPSECURITY_ATTRIBUTES sa, SIZE_T st, LPTHREAD_START_ROUTINE fn, LPVOID arg, DWORD fl, LPDWORD id),
        (sa, st, fn, arg, fl, id))
#undef PQ_HOOK

struct HookEntry {
  const char* name;
  void* hook;
  void** orig;
};

#define PQ_ENTRY(name) {#name, reinterpret_cast<void*>(&Hook_##name), reinterpret_cast<void**>(&Orig_##name)}
const HookEntry kHooks[] = {
    PQ_ENTRY(AcquireSRWLockExclusive), PQ_ENTRY(AcquireSRWLockShared), PQ_ENTRY(TryAcquireSRWLockExclusive),
    PQ_ENTRY(TryAcquireSRWLockShared), PQ_ENTRY(EnterCriticalSection), PQ_ENTRY(TryEnterCriticalSection),
    PQ_ENTRY(WaitForSingleObject), PQ_ENTRY(WaitForSingleObjectEx), PQ_ENTRY(WaitForMultipleObjects),
    PQ_ENTRY(WaitForMultipleObjectsEx), PQ_ENTRY(SleepConditionVariableSRW), PQ_ENTRY(SleepConditionVariableCS),
    PQ_ENTRY(Sleep), PQ_ENTRY(SleepEx), PQ_ENTRY(SwitchToThread), PQ_ENTRY(WaitOnAddress), PQ_ENTRY(WakeByAddressAll),
    PQ_ENTRY(WakeConditionVariable), PQ_ENTRY(WakeAllConditionVariable), PQ_ENTRY(SetEvent), PQ_ENTRY(ResetEvent),
    PQ_ENTRY(ReleaseSemaphore), PQ_ENTRY(ReleaseMutex), PQ_ENTRY(CreateFileW), PQ_ENTRY(CreateFileA),
    PQ_ENTRY(ReadFile), PQ_ENTRY(WriteFile), PQ_ENTRY(FlushFileBuffers), PQ_ENTRY(CloseHandle),
    PQ_ENTRY(OutputDebugStringA), PQ_ENTRY(OutputDebugStringW), PQ_ENTRY(HeapAlloc), PQ_ENTRY(HeapReAlloc),
    PQ_ENTRY(HeapFree), PQ_ENTRY(VirtualAlloc), PQ_ENTRY(VirtualFree), PQ_ENTRY(VirtualProtect),
    PQ_ENTRY(CreateThread),
};
#undef PQ_ENTRY

// Patches every named import of `mod` that kHooks lists. Returns the number of entries patched.
uint32_t patchImports(HMODULE mod) noexcept {
  auto* base = reinterpret_cast<BYTE*>(mod);
  const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
  if (dos->e_magic != IMAGE_DOS_SIGNATURE) return 0;
  const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(base + dos->e_lfanew);
  const IMAGE_DATA_DIRECTORY& dir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
  if (dir.VirtualAddress == 0) return 0;
  uint32_t patched = 0;
  for (auto* d = reinterpret_cast<const IMAGE_IMPORT_DESCRIPTOR*>(base + dir.VirtualAddress); d->Name != 0; ++d) {
    if (d->OriginalFirstThunk == 0) continue;  // no name table (bound by ordinal only)
    const auto* names = reinterpret_cast<const IMAGE_THUNK_DATA*>(base + d->OriginalFirstThunk);
    auto* iat = reinterpret_cast<IMAGE_THUNK_DATA*>(base + d->FirstThunk);
    for (size_t i = 0; names[i].u1.AddressOfData != 0; ++i) {
      if (IMAGE_SNAP_BY_ORDINAL(names[i].u1.Ordinal)) continue;
      const auto* ibn = reinterpret_cast<const IMAGE_IMPORT_BY_NAME*>(base + names[i].u1.AddressOfData);
      for (const HookEntry& h : kHooks) {
        if (std::strcmp(reinterpret_cast<const char*>(ibn->Name), h.name) != 0) continue;
        void** slot = reinterpret_cast<void**>(&iat[i].u1.Function);
        DWORD old = 0;
        if (!VirtualProtect(slot, sizeof(void*), PAGE_READWRITE, &old)) break;
        if (*h.orig == nullptr) *h.orig = *slot;
        *slot = h.hook;
        VirtualProtect(slot, sizeof(void*), old, &old);
        ++patched;
        break;
      }
    }
  }
  return patched;
}

uint32_t install() noexcept {
  char flag[8] = {};
  if (GetEnvironmentVariableA("PQ_SYS_TRAP", flag, sizeof flag) != 0 && flag[0] == '0') return 0;
  const uint32_t n = patchImports(GetModuleHandleW(nullptr));
  pq::alloc_trap::detail::markCallsTrapped(n);
  return n;
}

[[maybe_unused]] const uint32_t kPatched = install();

}  // namespace
