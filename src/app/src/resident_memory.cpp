#include "pq/app/resident_memory.h"

#include <algorithm>
#include <cstdio>

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <psapi.h>

namespace pq::app {

uint64_t residentHeadroom(uint64_t workingSet) noexcept { return std::max(kResidentMinHeadroom, workingSet / 8); }

uint64_t residentCap(uint64_t physicalRam) noexcept {
  if (physicalRam == 0) return kResidentCapBytes / 2;
  return std::min(kResidentCapBytes, physicalRam / kResidentRamFraction / kResidentStep * kResidentStep);
}

uint64_t residentTarget(uint64_t workingSet, uint64_t physicalRam) noexcept {
  const uint64_t want = (workingSet + residentHeadroom(workingSet) + kResidentStep - 1) / kResidentStep * kResidentStep;
  return std::min(want, residentCap(physicalRam));
}

uint64_t residentNext(uint64_t current, uint64_t workingSet, uint64_t physicalRam) noexcept {
  const uint64_t target = residentTarget(workingSet, physicalRam);
  if (current == 0) return target;
  // Grown past the floor: the process really uses more (a trimmed process sits at its minimum, never above it).
  if (workingSet > current) return std::max(current, target);
  // Shrunk well below it (hysteresis: 2 × headroom), or the cap moved under it.
  if (workingSet + 2 * residentHeadroom(workingSet) < current || current > residentCap(physicalRam)) return target;
  return current;
}

namespace {

const char* errorName(uint32_t e) {
  switch (e) {
    case ERROR_PRIVILEGE_NOT_HELD: return "the privilege to raise the working set is not held";
    case ERROR_NO_SYSTEM_RESOURCES: return "not enough free memory to guarantee it";
    case ERROR_WORKING_SET_QUOTA: return "over the working-set quota";
    case ERROR_INVALID_PARAMETER: return "refused (invalid parameter)";
    case ERROR_ACCESS_DENIED: return "access denied";
    default: return "refused";
  }
}

class OsWorkingSet final : public WorkingSetApi {
public:
  bool sample(uint64_t& workingSet, uint64_t& physicalRam) override {
    PROCESS_MEMORY_COUNTERS pm{};
    pm.cb = sizeof pm;
    if (!GetProcessMemoryInfo(GetCurrentProcess(), &pm, sizeof pm)) return false;
    workingSet = pm.WorkingSetSize;
    MEMORYSTATUSEX ms{};
    ms.dwLength = sizeof ms;
    physicalRam = GlobalMemoryStatusEx(&ms) ? ms.ullTotalPhys : 0;
    return true;
  }
  uint32_t setHardMinimum(uint64_t min, uint64_t max) override {
    if (!privilegeTried_) {  // SeIncreaseWorkingSetPrivilege: held by Users by default, but disabled in the token
      privilegeTried_ = true;
      enablePrivilege();
    }
    return set(min, max, QUOTA_LIMITS_HARDWS_MIN_ENABLE | QUOTA_LIMITS_HARDWS_MAX_DISABLE);
  }
  uint32_t setSoft(uint64_t min, uint64_t max) override {
    return set(min, max, QUOTA_LIMITS_HARDWS_MIN_DISABLE | QUOTA_LIMITS_HARDWS_MAX_DISABLE);
  }
  bool limits(uint64_t& min, uint64_t& max, bool& hardMin) override {
    SIZE_T lo = 0, hi = 0;
    DWORD flags = 0;
    if (!GetProcessWorkingSetSizeEx(GetCurrentProcess(), &lo, &hi, &flags)) return false;
    min = lo;
    max = hi;
    hardMin = (flags & QUOTA_LIMITS_HARDWS_MIN_ENABLE) != 0;
    return true;
  }

private:
  static uint32_t set(uint64_t min, uint64_t max, DWORD flags) {
    if (SetProcessWorkingSetSizeEx(GetCurrentProcess(), static_cast<SIZE_T>(min), static_cast<SIZE_T>(max), flags)) return 0;
    const DWORD e = GetLastError();
    return e != 0 ? e : ERROR_INVALID_PARAMETER;
  }
  static void enablePrivilege() {
    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_ADJUST_PRIVILEGES | TOKEN_QUERY, &token)) return;
    TOKEN_PRIVILEGES tp{};
    tp.PrivilegeCount = 1;
    tp.Privileges[0].Attributes = SE_PRIVILEGE_ENABLED;
    if (LookupPrivilegeValueW(nullptr, L"SeIncreaseWorkingSetPrivilege", &tp.Privileges[0].Luid))
      (void)AdjustTokenPrivileges(token, FALSE, &tp, 0, nullptr, nullptr);
    CloseHandle(token);
  }
  bool privilegeTried_ = false;
};

}  // namespace

WorkingSetApi& osWorkingSet() {
  static OsWorkingSet os;  // stateless but for the one-time privilege attempt (control thread)
  return os;
}

void ResidentMemory::start(double now) {
  active_ = true;
  activeOut_.store(true, std::memory_order_relaxed);
  nextCheck_ = now;  // sized at once
  tick(now);
}

void ResidentMemory::tick(double now) {
  if (!active_ || now < nextCheck_) return;
  nextCheck_ = now + kResidentCheckSeconds;
  uint64_t ws = 0, ram = 0;
  if (!api_.sample(ws, ram)) return;
  const uint64_t current = minimum_.load(std::memory_order_relaxed);
  const uint64_t target = residentNext(current, ws, ram);
  if (target != current) apply(target, now);
}

void ResidentMemory::apply(uint64_t target, double now) {
  if (!haveOriginal_) {
    bool hard = false;
    if (!api_.limits(origMin_, origMax_, hard) || hard) origMin_ = origMax_ = 0;  // unknown: the OS defaults
    haveOriginal_ = true;
  }
  const uint64_t max = std::max(origMax_, 2 * target);
  const uint32_t e = api_.setHardMinimum(target, max);
  error_.store(e, std::memory_order_relaxed);
  if (e != 0) {
    if (!logged_) {
      logged_ = true;
      std::fprintf(stderr, "pqdaw: audio: could not keep %llu MB resident while the stream runs (error %lu: %s); "
                           "running without (retried every %.0f s)\n",
                   static_cast<unsigned long long>(target / kResidentMiB), static_cast<unsigned long>(e), errorName(e),
                   kResidentRetrySeconds);
    }
    nextCheck_ = now + kResidentRetrySeconds;
    return;
  }
  minimum_.store(target, std::memory_order_relaxed);
  resizes_.fetch_add(1, std::memory_order_relaxed);
}

void ResidentMemory::release() {
  if (!active_) return;
  active_ = false;
  activeOut_.store(false, std::memory_order_relaxed);
  const uint64_t held = minimum_.load(std::memory_order_relaxed);
  if (held == 0) return;
  // The soft limits again. The maximum stays where we put it: lowering it below the working set could trim now.
  const uint64_t min = origMin_ != 0 ? origMin_ : 200 * 1024;  // Windows' default minimum working set (≈ 50 pages)
  const uint64_t max = std::max(origMax_, 2 * held);
  if (const uint32_t e = api_.setSoft(min, max); e != 0) {
    std::fprintf(stderr, "pqdaw: audio: releasing the resident minimum failed (error %lu)\n", static_cast<unsigned long>(e));
    return;  // still held (harmless until the next stream's start re-sizes it)
  }
  minimum_.store(0, std::memory_order_relaxed);
  error_.store(0, std::memory_order_relaxed);
}

ResidentMemory::State ResidentMemory::state() const noexcept {
  State s;
  s.active = activeOut_.load(std::memory_order_relaxed);
  s.minimum = minimum_.load(std::memory_order_relaxed);
  s.resizes = resizes_.load(std::memory_order_relaxed);
  s.error = error_.load(std::memory_order_relaxed);
  return s;
}

}  // namespace pq::app
