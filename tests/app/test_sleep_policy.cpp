// AF.3: which track falls asleep next (pq/app/sleep_policy.h), with a clock of the test's own; and what the renders may
// take of the disk (freeze_service.h "Sleeping tracks' folder").
#include <doctest/doctest.h>

#include <optional>
#include <vector>

#include "pq/app/sleep_policy.h"

using pq::app::SleepEnd;
using pq::app::SleepPolicy;
using Track = SleepPolicy::Track;

namespace {
Track track(uint32_t id, float cost) { return {.id = id, .cost = cost, .saves = cost, .may = true}; }
std::optional<uint32_t> one(uint32_t id) { return id; }
}  // namespace

TEST_CASE("AF.3 policy: muted 20 s from 0.5 %, any track 2 min from 2 %") {
  SleepPolicy p;
  std::vector<Track> t{track(1, 0.49f), track(2, 1.99f), track(3, 2.0f)};
  t[0].unheard = true;
  CHECK_FALSE(p.next(0.0, -1.0, t));
  CHECK_FALSE(p.next(119.9, -1.0, t));
  CHECK(p.next(120.0, -1.0, t) == one(3));
  t[2].may = false;
  CHECK_FALSE(p.next(500.0, -1.0, t));
  t[0].cost = 0.5f;
  CHECK(p.next(500.0, -1.0, t) == one(1));
  p.touch(1, 500.0, false);
  CHECK_FALSE(p.next(519.9, -1.0, t));
  CHECK(p.next(520.0, -1.0, t) == one(1));
  p.trackPercent = 4.0f;  // the muted ones follow it
  CHECK_FALSE(p.next(520.0, -1.0, t));
}

TEST_CASE("AF.3 policy: a busy project: from 40 %, the dearest first, until under 30 %; no way back and forth") {
  SleepPolicy p;
  std::vector<Track> t{track(1, 5.0f), track(2, 9.0f), track(3, 7.0f), track(4, 0.1f), track(5, 1.0f)};
  t[4].may = false;
  CHECK_FALSE(p.next(0.0, 45.0, t));  // seen for the first time
  CHECK_FALSE(p.next(14.9, 45.0, t));
  CHECK(p.next(15.0, 45.0, t) == one(2));
  t[1].asked = true;                      // 36 run
  CHECK(p.next(16.0, 45.0, t) == one(3));
  t[2].asked = true;                      // 29 run
  for (double at = 17.0; at < 100.0; at += 1.0) CHECK_FALSE(p.next(at, 45.0, t));
  CHECK(p.busy());
  // One is touched: it wakes, 38 run; asleep again 15 s later although 38 is under 40.
  t[1].asked = false;
  p.slept(2, 17.0);
  p.ended(2, 100.0, SleepEnd::Woken);
  t[0].may = false;
  CHECK_FALSE(p.next(114.0, 45.0, t));
  CHECK(p.next(115.0, 45.0, t) == one(2));
  // The project got lighter: between 30 and 40 it stays busy, under 30 it is not, and is again only over 40.
  (void)p.next(116.0, 31.0, t);
  CHECK(p.busy());
  (void)p.next(117.0, 29.9, t);
  CHECK_FALSE(p.busy());
  CHECK_FALSE(p.next(118.0, 39.9, t));
  CHECK_FALSE(p.busy());
  CHECK(p.next(119.0, 40.1, t) == one(2));
  CHECK_FALSE(p.next(119.5, -1.0, t));  // no reading of the load: only the other rules
}

TEST_CASE("AF.3 policy: a failure or a short sleep waits longer each time; an edit or a long sleep forgets it") {
  SleepPolicy p;
  const std::vector<Track> t{track(1, 50.0f)};
  auto dueAfter = [&](double from) {
    for (double w = 0.0; w < 5000.0; w += 1.0)
      if (p.next(from + w, 90.0, t)) return w;
    return -1.0;
  };
  double now = 0.0;
  CHECK(dueAfter(now) == 15.0);
  now = 100.0;
  for (const double wait : {120.0, 240.0, 480.0, 960.0, 1920.0, 1920.0}) {
    p.ended(1, now, SleepEnd::Failed);
    CHECK(dueAfter(now) == wait);
    now += 4000.0;
  }
  p.touch(1, now, false);  // looking at it changes nothing about why it failed
  p.ended(1, now, SleepEnd::Failed);
  CHECK(dueAfter(now) == 1920.0);
  now += 10.0;
  p.touch(1, now, true);
  CHECK(dueAfter(now) == 15.0);
  // Woken 59 s after it fell asleep, twice; then after 60.
  now += 100.0;
  for (const double wait : {120.0, 240.0}) {
    p.slept(1, now);
    now += 59.0;
    p.ended(1, now, SleepEnd::Woken);
    CHECK(dueAfter(now) == wait);
    now += wait;
  }
  p.slept(1, now);
  now += 60.0;
  p.ended(1, now, SleepEnd::Woken);
  CHECK(dueAfter(now) == 15.0);
  p.slept(1, now);
  p.ended(1, now + 1.0, SleepEnd::Edited);  // the song is being worked on: no punishment for that
  CHECK(dueAfter(now + 1.0) == 15.0);
}

TEST_CASE("AF.3 policy: a track that went is forgotten; the same id later starts anew") {
  SleepPolicy p;
  const std::vector<Track> t{track(1, 5.0f)};
  (void)p.next(0.0, -1.0, t);
  CHECK(p.next(130.0, -1.0, t) == one(1));
  (void)p.next(131.0, -1.0, {});
  CHECK_FALSE(p.next(132.0, -1.0, t));
}
