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

TEST_CASE("AF.3 policy: muted 3 s from 0.5 % (CP.6), any track 2 min from 2 %") {
  SleepPolicy p;
  std::vector<Track> t{track(1, 0.49f), track(2, 1.99f), track(3, 2.0f)};
  t[0].unheard = t[0].muted = true;
  CHECK_FALSE(p.next(0.0, -1.0, t));
  CHECK_FALSE(p.next(119.9, -1.0, t));
  CHECK(p.next(120.0, -1.0, t) == one(3));
  t[2].may = false;
  CHECK_FALSE(p.next(500.0, -1.0, t));
  t[0].cost = 0.5f;
  CHECK(p.next(500.0, -1.0, t) == one(1));
  p.touch(1, 517.0, false);
  CHECK_FALSE(p.next(519.9, -1.0, t));
  CHECK(p.next(520.0, -1.0, t) == one(1));
  p.trackPercent = 4.0f;  // the muted ones follow it
  CHECK_FALSE(p.next(520.0, -1.0, t));
}

TEST_CASE("CP.6 policy: the wait begins with the mute, however long the track was left alone; a solo's is 20 s") {
  SleepPolicy p;
  std::vector<Track> t{track(1, 1.0f)};
  for (double at = 0.0; at < 100.0; at += 1.0) CHECK_FALSE(p.next(at, -1.0, t));
  t[0].unheard = t[0].muted = true;
  for (const double at : {100.0, 101.0, 102.9}) CHECK_FALSE(p.next(at, -1.0, t));
  CHECK(p.next(103.0, -1.0, t) == one(1));
  // Muted for two seconds, again and again: never due.
  for (double at = 110.0; at < 140.0; at += 1.0) {
    t[0].unheard = t[0].muted = static_cast<int>(at) % 4 < 2;
    CHECK_FALSE(p.next(at, -1.0, t));
  }
  t[0].unheard = t[0].muted = false;
  CHECK_FALSE(p.next(200.0, -1.0, t));
  t[0].unheard = true;  // another track is soloed
  CHECK_FALSE(p.next(201.0, -1.0, t));
  CHECK_FALSE(p.next(220.9, -1.0, t));
  CHECK(p.next(221.0, -1.0, t) == one(1));
}

TEST_CASE("CP.6 policy: heard again: after a finished render no wait but the mute's; an unfinished one doubles it, 2 min at most") {
  SleepPolicy p;
  std::vector<Track> t{track(1, 1.0f)};
  double now = 0.0;
  // Mutes the track and says when it is due.
  auto muted = [&] {
    t[0].unheard = t[0].muted = false;
    (void)p.next(now, -1.0, t);
    t[0].unheard = t[0].muted = true;
    for (double w = 0.0; w < 5000.0; w += 1.0)
      if (p.next(now + w, -1.0, t)) return w;
    return -1.0;
  };
  CHECK(muted() == 3.0);
  for (const double wait : {3.0, 6.0, 12.0, 24.0, 48.0, 96.0, 120.0, 120.0}) {
    now += 1000.0;
    p.ended(1, now, SleepEnd::Heard);  // it never slept
    CHECK(muted() == wait);
  }
  now += 1000.0;
  p.touch(1, now, true);  // an edit forgets that
  p.ended(1, now, SleepEnd::Heard);
  CHECK(muted() == 3.0);
  now += 1000.0;
  p.slept(1, now);
  for (int k = 0; k < 5; ++k) {
    now += 5.0;  // unmuted soon after it fell asleep: no back-off, the render is there
    p.ended(1, now, SleepEnd::Heard);
    CHECK(muted() == 3.0);
    p.slept(1, now + 3.0);
  }
}

TEST_CASE("AF.5 policy: every track whose turn has come is due, the next one among them; of a busy project only the next one") {
  SleepPolicy p;
  std::vector<Track> t{track(1, 3.0f), track(2, 9.0f), track(3, 1.0f), track(4, 5.0f)};
  t[3].may = false;
  CHECK_FALSE(p.next(0.0, -1.0, t));
  CHECK(p.due().empty());
  CHECK(p.next(120.0, -1.0, t) == one(2));
  CHECK(p.due() == std::vector<uint32_t>{1, 2});
  t[1].asked = true;  // it is being rendered
  CHECK(p.next(121.0, -1.0, t) == one(1));
  CHECK(p.due() == std::vector<uint32_t>{1});
  p.touch(1, 122.0, false);
  CHECK_FALSE(p.next(123.0, -1.0, t));
  CHECK(p.due().empty());
  CHECK(p.next(140.0, 60.0, t) == one(1));  // busy: 15 s
  t[2].cost = 1.5f;
  CHECK(p.next(141.0, 60.0, t) == one(1));
  CHECK(p.due() == std::vector<uint32_t>{1});
}

TEST_CASE("AF.5 policy: a muted track is due 3 s after the mute, also beside a dearer one, and no more once it is heard") {
  SleepPolicy p;
  std::vector<Track> t{track(1, 9.0f), track(2, 1.0f)};
  CHECK_FALSE(p.next(0.0, -1.0, t));
  CHECK(p.next(130.0, -1.0, t) == one(1));
  CHECK(p.due() == std::vector<uint32_t>{1});
  t[1].unheard = t[1].muted = true;
  (void)p.next(131.0, -1.0, t);
  (void)p.next(133.9, -1.0, t);
  CHECK(p.due() == std::vector<uint32_t>{1});  // (no dots yet)
  CHECK(p.next(134.0, -1.0, t) == one(1));
  CHECK(p.due() == std::vector<uint32_t>{1, 2});
  t[1].unheard = t[1].muted = false;
  (void)p.next(135.0, -1.0, t);
  CHECK(p.due() == std::vector<uint32_t>{1});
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
