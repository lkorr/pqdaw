// PF.9b: the resident working-set floor (pq/app/resident_memory.h): the sizing (working set + headroom, rounded,
// capped by RAM), the re-sizing rules (raised only when the working set grew past the floor — a trimmed process sits
// at it, so pressure never ratchets it — lowered with hysteresis), ResidentMemory over a fake OS (start, throttled
// ticks, release back to soft limits, a refusal logged once and retried later) and over the real process (the hard
// flag set and cleared). AudioOutput's use of it: test_audio_manager.cpp.
#include <doctest/doctest.h>

#include <vector>

#include "pq/app/resident_memory.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

using namespace pq::app;

namespace {

constexpr uint64_t MB = kResidentMiB;
constexpr uint64_t GB = 1024 * MB;

struct FakeOs final : WorkingSetApi {
  uint64_t ws = 300 * MB, ram = 16 * GB;
  uint64_t min = 200 * 1024, max = 1380 * 1024;
  bool hard = false;
  uint32_t refuse = 0;  // the error setHardMinimum returns (0: accepts)
  int samples = 0, sets = 0;
  bool sample(uint64_t& w, uint64_t& r) override {
    ++samples;
    w = ws;
    r = ram;
    return true;
  }
  uint32_t setHardMinimum(uint64_t lo, uint64_t hi) override {
    ++sets;
    if (refuse != 0) return refuse;
    min = lo;
    max = hi;
    hard = true;
    return 0;
  }
  uint32_t setSoft(uint64_t lo, uint64_t hi) override {
    min = lo;
    max = hi;
    hard = false;
    return 0;
  }
  bool limits(uint64_t& lo, uint64_t& hi, bool& h) override {
    lo = min;
    hi = max;
    h = hard;
    return true;
  }
};

}  // namespace

TEST_CASE("PF.9b sizing: working set + max(64 MB, 1/8), 16 MB steps, capped at min(1 GiB, RAM / 8)") {
  CHECK(residentHeadroom(100 * MB) == 64 * MB);
  CHECK(residentHeadroom(800 * MB) == 100 * MB);
  // A fresh run (≈ 275 MB): 275 + 64 = 339 → 352 MB.
  CHECK(residentTarget(275 * MB, 16 * GB) == 352 * MB);
  CHECK(residentTarget(256 * MB, 16 * GB) == 320 * MB);  // exact steps stay
  // The ticket's peak (609 MB): 609 + 76 = 685.1 → 688 MB.
  CHECK(residentTarget(609 * MB, 16 * GB) == 688 * MB);
  // Caps: 1 GiB on big machines, RAM / 8 on small ones, half the cap when the RAM is unknown.
  CHECK(residentCap(32 * GB) == GB);
  CHECK(residentCap(8 * GB) == GB);
  CHECK(residentCap(4 * GB) == 512 * MB);
  CHECK(residentCap(0) == 512 * MB);
  CHECK(residentTarget(1500 * MB, 64 * GB) == GB);
  CHECK(residentTarget(600 * MB, 4 * GB) == 512 * MB);
  CHECK(residentTarget(1, 16 * GB) == 80 * MB);  // a tiny process still gets the headroom (rounded up)
}

TEST_CASE("PF.9b re-sizing: raised past the floor only, never by pressure; lowered with hysteresis; held under the cap") {
  const uint64_t ram = 16 * GB;
  const uint64_t m0 = residentNext(0, 300 * MB, ram);
  CHECK(m0 == 368 * MB);  // 300 + 64 → 368
  CHECK(residentNext(m0, 300 * MB, ram) == m0);   // unchanged
  CHECK(residentNext(m0, 360 * MB, ram) == m0);   // growing into the headroom: no syscall
  CHECK(residentNext(m0, m0, ram) == m0);         // trimmed to the floor (memory pressure): held, no ratchet
  CHECK(residentNext(m0, 500 * MB, ram) == 576 * MB);  // the project grew past it: 500 + 64 → 576
  // Shrinking: kept until working set + 2 × headroom is below it.
  CHECK(residentNext(576 * MB, 450 * MB, ram) == 576 * MB);
  CHECK(residentNext(576 * MB, 440 * MB, ram) == 512 * MB);  // 440 + 128 < 576: 440 + 64 → 512
  // At the cap: a bigger working set changes nothing (no syscall every check).
  CHECK(residentNext(GB, 1500 * MB, ram) == GB);
  // Less RAM than before (a cap below the floor held): down to the cap.
  CHECK(residentNext(GB, 900 * MB, 4 * GB) == 512 * MB);
}

TEST_CASE("PF.9b ResidentMemory: a hard minimum from the stream's start, re-sized at most once a second, released to "
          "soft limits; a refusal is reported, the stream unprotected, retried after 30 s") {
  FakeOs os;
  ResidentMemory r(os);
  CHECK_FALSE(r.state().active);
  r.tick(0.0);  // no stream: nothing
  CHECK(os.samples == 0);
  r.start(10.0);
  CHECK(os.hard);
  CHECK(os.min == 368 * MB);
  CHECK(os.max >= 2 * os.min);  // the soft maximum above it (never below the working set: no trim)
  CHECK(r.state().active);
  CHECK(r.state().minimum == 368 * MB);
  CHECK(r.state().resizes == 1);
  // Throttled: the control thread ticks every 200 ms, the working set is read once a second.
  os.ws = 700 * MB;
  r.tick(10.2);
  r.tick(10.9);
  CHECK(os.samples == 1);
  CHECK(os.min == 368 * MB);
  r.tick(11.0);  // grew past the floor (a compile swapped in a larger engine): raised
  CHECK(os.samples == 2);
  CHECK(os.min == 800 * MB);  // 700 + 87.5 → 800
  CHECK(r.state().resizes == 2);
  const int sets = os.sets;
  os.ws = 800 * MB;  // trimmed to the floor: held
  r.tick(12.0);
  CHECK(os.sets == sets);
  // Stop: soft again, the original minimum back, the maximum not lowered.
  r.release();
  CHECK_FALSE(os.hard);
  CHECK(os.min == 200 * 1024);
  CHECK(os.max >= 1600 * MB);
  CHECK_FALSE(r.state().active);
  CHECK(r.state().minimum == 0);
  r.tick(20.0);  // stopped: no checks
  CHECK(os.samples == 3);
  r.release();  // twice: nothing
  // A refusal (no privilege): reported, not held, retried after kResidentRetrySeconds (not every second).
  os.refuse = ERROR_PRIVILEGE_NOT_HELD;
  os.ws = 300 * MB;
  r.start(30.0);
  CHECK(r.state().active);
  CHECK(r.state().minimum == 0);
  CHECK(r.state().error == ERROR_PRIVILEGE_NOT_HELD);
  CHECK_FALSE(os.hard);
  const int tries = os.sets;
  r.tick(31.0);
  r.tick(45.0);
  CHECK(os.sets == tries);
  os.refuse = 0;
  r.tick(30.0 + kResidentRetrySeconds);
  CHECK(os.sets == tries + 1);
  CHECK(os.hard);
  CHECK(r.state().minimum == 368 * MB);
  CHECK(r.state().error == 0);
  r.release();
  CHECK_FALSE(os.hard);
}

TEST_CASE("PF.9b the real process: a hard minimum above the working set is set, then released to soft limits") {
  SIZE_T lo0 = 0, hi0 = 0;
  DWORD f0 = 0;
  REQUIRE(GetProcessWorkingSetSizeEx(GetCurrentProcess(), &lo0, &hi0, &f0));
  REQUIRE((f0 & QUOTA_LIMITS_HARDWS_MIN_ENABLE) == 0);
  ResidentMemory r(osWorkingSet());
  r.start(0.0);
  const ResidentMemory::State st = r.state();
  MESSAGE("hard minimum " << st.minimum / MB << " MB, error " << st.error);
  REQUIRE(st.error == 0);  // SeIncreaseWorkingSetPrivilege is a standard user's (enabled by osWorkingSet)
  SIZE_T lo = 0, hi = 0;
  DWORD f = 0;
  REQUIRE(GetProcessWorkingSetSizeEx(GetCurrentProcess(), &lo, &hi, &f));
  CHECK((f & QUOTA_LIMITS_HARDWS_MIN_ENABLE) != 0);
  CHECK(lo == st.minimum);
  CHECK(st.minimum >= 64 * MB);
  r.release();
  REQUIRE(GetProcessWorkingSetSizeEx(GetCurrentProcess(), &lo, &hi, &f));
  CHECK((f & QUOTA_LIMITS_HARDWS_MIN_ENABLE) == 0);
  CHECK(lo == lo0);
}
