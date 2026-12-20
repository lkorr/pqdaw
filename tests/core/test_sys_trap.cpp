// SW.B4: the lock / wait / syscall / raw-heap trap (pq_sys_trap, pq/core/alloc_trap.h).
#include <doctest/doctest.h>

#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include "pq/core/alloc_trap.h"
#include "pq/core/rt_scope.h"

namespace {

using pq::alloc_trap::ExpectViolations;
using pq::alloc_trap::Op;

void* volatile gSink = nullptr;

// Runs f inside an RtScope; returns the violations and the API name of the last one.
template <class F>
std::pair<uint64_t, std::string> trapped(F&& f) {
  ExpectViolations expect;
  {
    pq::RtScope rt;
    f();
  }
  std::string api = expect.count() != 0 && expect.last().api != nullptr ? expect.last().api : "";
  return {expect.count(), api};
}

}  // namespace

TEST_CASE("sys trap: locks, waits, file and heap calls inside an RtScope are each caught, by name") {
  REQUIRE(pq::alloc_trap::callsTrapped());
  SRWLOCK lock = SRWLOCK_INIT;
  auto r = trapped([&] { AcquireSRWLockExclusive(&lock); });
  ReleaseSRWLockExclusive(&lock);
  CHECK(r.first == 1);
  CHECK(r.second == "AcquireSRWLockExclusive");

  CRITICAL_SECTION cs;
  InitializeCriticalSection(&cs);
  r = trapped([&] { EnterCriticalSection(&cs); });
  LeaveCriticalSection(&cs);
  DeleteCriticalSection(&cs);
  CHECK(r.first == 1);
  CHECK(r.second == "EnterCriticalSection");

  std::mutex m;  // the STL's mutex is an SRW lock underneath (static CRT: through this image's imports)
  r = trapped([&] { m.lock(); });
  m.unlock();
  CHECK(r.first >= 1);

  r = trapped([] { Sleep(0); });
  CHECK(r.second == "Sleep");
  HANDLE ev = CreateEventW(nullptr, TRUE, TRUE, nullptr);
  r = trapped([&] { (void)WaitForSingleObject(ev, 0); });
  CHECK(r.second == "WaitForSingleObject");
  r = trapped([&] { SetEvent(ev); });
  CHECK(r.second == "SetEvent");
  CloseHandle(ev);

  r = trapped([] {
    HANDLE f = CreateFileW(L"NUL", GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
    if (f != INVALID_HANDLE_VALUE) CloseHandle(f);
  });
  CHECK(r.first >= 1);

  // malloc / free (not interposable with /MT; the operator-new trap misses them) reach HeapAlloc / HeapFree.
  r = trapped([] { gSink = std::malloc(64); });
  CHECK(r.second == "HeapAlloc");
  r = trapped([] { std::free(gSink); });
  CHECK(r.second == "HeapFree");
  r = trapped([] {
    void* p = VirtualAlloc(nullptr, 4096, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    gSink = p;
  });
  CHECK(r.second == "VirtualAlloc");
  VirtualFree(gSink, 0, MEM_RELEASE);
}

TEST_CASE("sys trap: one report for an operator-new allocation, none outside a scope or under RtTrapSuspend") {
  ExpectViolations expect;
  {
    pq::RtScope rt;
    int* p = new int(1);  // reported once (Op::New), not again for the HeapAlloc under it
    gSink = p;
    delete p;  // likewise once (Op::Delete)
  }
  CHECK(expect.count() == 2);
  CHECK(expect.last().op == Op::Delete);

  ExpectViolations none;
  SRWLOCK lock = SRWLOCK_INIT;
  AcquireSRWLockExclusive(&lock);
  ReleaseSRWLockExclusive(&lock);
  Sleep(0);
  gSink = std::malloc(8);
  std::free(gSink);
  {
    pq::RtScope rt;
    pq::RtTrapSuspend suspended;  // a hosted plugin's process call
    AcquireSRWLockExclusive(&lock);
    ReleaseSRWLockExclusive(&lock);
    gSink = std::malloc(8);
    std::free(gSink);
  }
  {
    pq::RtScope rt;
    // The documented exception (CLAUDE.md rule 2): not hooked.
    LONG word = 0;
    WakeByAddressSingle(&word);
    LARGE_INTEGER t;
    QueryPerformanceCounter(&t);
  }
  CHECK(none.count() == 0);
}

TEST_CASE("sys trap: the first offending call site is recorded with its caller and described") {
  SRWLOCK lock = SRWLOCK_INIT;
  pq::alloc_trap::Violation v;
  {
    ExpectViolations expect;
    {
      pq::RtScope rt;
      AcquireSRWLockShared(&lock);
    }
    ReleaseSRWLockShared(&lock);
    REQUIRE(expect.count() == 1);
    v = expect.last();
  }
  CHECK(v.op == Op::Call);
  CHECK(v.frames[0] != nullptr);
  CHECK(pq::alloc_trap::callViolationCount() >= 1);
  pq::alloc_trap::Violation first;
  CHECK(pq::alloc_trap::firstCallViolation(first));
  CHECK(first.op == Op::Call);
  char msg[1024];
  pq::alloc_trap::describe(v, msg, sizeof msg);
  MESSAGE(msg);
  CHECK(std::strstr(msg, "AcquireSRWLockShared") != nullptr);
  // The call site: symbolised where the image has a PDB (dev), else module + offset (check / release link no PDB).
  CHECK((std::strstr(msg, "test_sys_trap") != nullptr || std::strstr(msg, "pq_tests_core.exe+0x") != nullptr));
}
