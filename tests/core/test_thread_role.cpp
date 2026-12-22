// BR22.F (ticket 2026-12-21_22-52-29; pq/core/thread_role.h): the order of the priorities, and that a role is taken.
#include <doctest/doctest.h>

#include <thread>

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include "pq/core/thread_role.h"

using namespace pq;

TEST_CASE("BR22.F thread roles: a display thread runs above ordinary work, a stream above it, both below the audio") {
  CHECK(threadRolePriority(ThreadRole::Display) > THREAD_PRIORITY_NORMAL);
  CHECK(threadRolePriority(ThreadRole::Stream) > threadRolePriority(ThreadRole::Display));
  CHECK(threadRolePriority(ThreadRole::Stream) < THREAD_PRIORITY_TIME_CRITICAL);
  for (const ThreadRole role : {ThreadRole::Display, ThreadRole::Stream}) {
    int got = 0;
    std::thread([&] {
      setThreadRole(role);
      got = GetThreadPriority(GetCurrentThread());
    }).join();
    CHECK(got == threadRolePriority(role));
  }
}
