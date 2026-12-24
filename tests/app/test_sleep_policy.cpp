// AF.3, CP.11: which track falls asleep next (pq/app/sleep_policy.h), with a clock of the test's own; and what the renders may
// take of the disk (freeze_service.h "Sleeping tracks' folder").
#include <doctest/doctest.h>

#include <optional>
#include <vector>

#include "pq/app/sleep_policy.h"
#include "pq/media/sample_pool.h"

using pq::app::SleepEnd;
using pq::app::SleepPolicy;
using Track = SleepPolicy::Track;

namespace {
Track track(uint32_t id, float cost) { return {.id = id, .cost = cost, .saves = cost, .may = true}; }
std::optional<uint32_t> one(uint32_t id) { return id; }
// A stereo recording at 48 kHz: of `seconds`, `laps` times rendered.
Track recording(uint32_t id, float cost, double seconds, uint32_t laps) {
  Track t = track(id, cost);
  t.render = laps * seconds;
  t.bytes = pq::media::PoolConfig{}.playingBytes(static_cast<uint64_t>(seconds * 48000.0), 2);
  return t;
}
}  // namespace

TEST_CASE("CP.11 policy: muted 3 s from 0.15 %, a heard track from 0.3 % once it has played for 30 s") {
  SleepPolicy p;
  std::vector<Track> t{track(1, 0.14f), track(2, 0.29f), track(3, 0.3f)};
  t[0].unheard = t[0].muted = true;
  CHECK_FALSE(p.next(0.0, -1.0, t));
  CHECK_FALSE(p.next(5000.0, -1.0, t));  // stopped: that is no time it plays
  p.play(29.9);
  CHECK_FALSE(p.next(5030.0, -1.0, t));
  p.play(0.1);
  CHECK(p.next(5031.0, -1.0, t) == one(3));
  t[2].may = false;
  CHECK_FALSE(p.next(5040.0, -1.0, t));
  t[0].cost = 0.15f;
  CHECK(p.next(5040.0, -1.0, t) == one(1));
  p.touch(1, 5057.0, false);
  CHECK_FALSE(p.next(5059.9, -1.0, t));
  CHECK(p.next(5060.0, -1.0, t) == one(1));  // (muted: whether it plays or not)
  p.trackPercent = 0.4f;  // the muted ones follow it
  CHECK_FALSE(p.next(5060.0, -1.0, t));
  // Touched, it has to play for as long again.
  p.trackPercent = 0.3f;
  t[0].may = false, t[2].may = true;
  p.touch(3, 5060.0, false);
  p.play(29.0);
  CHECK_FALSE(p.next(5089.0, -1.0, t));
  p.play(1.0);
  CHECK(p.next(5090.0, -1.0, t) == one(3));
}

TEST_CASE("CP.11 policy: what a recording takes says how dear the track must be and how long it plays first") {
  struct Row {
    const char* what;
    double seconds;  // recorded
    uint32_t laps;
    double megabytes, percent, after;
  };
  // Stereo at 48 kHz; from 87 s on it is streamed. (A song needs no second lap.)
  const Row rows[] = {{"a loop of 3.3 s", 3.3, 3, 1.27, 0.30, 30.0},
                      {"a loop of 3.3 s that took 8 laps", 3.3, 8, 1.27, 0.30, 39.6},
                      {"a loop of 30 s", 30.0, 3, 11.5, 0.72, 135.0},
                      {"a loop of 80 s", 80.0, 3, 30.7, 1.92, 360.0},
                      {"a loop of 90 s", 90.0, 3, 2.6, 0.30, 405.0},
                      {"a song of 4 min", 240.0, 1, 2.6, 0.30, 360.0}};
  for (const Row& r : rows) {
    CAPTURE(r.what);
    const auto rec = [&](float cost) { return std::vector<Track>{recording(1, cost, r.seconds, r.laps)}; };
    CHECK(static_cast<double>(rec(1.0f)[0].bytes) / 1e6 == doctest::Approx(r.megabytes).epsilon(0.02));
    SleepPolicy p;
    CHECK_FALSE(p.next(0.0, -1.0, rec(50.0f)));
    p.play(r.after - 0.1);
    CHECK_FALSE(p.next(1.0, -1.0, rec(50.0f)));  // however dear it is
    p.play(0.2);
    CHECK_FALSE(p.next(2.0, -1.0, rec(static_cast<float>(r.percent) - 0.01f)));
    CHECK(p.next(2.0, -1.0, rec(static_cast<float>(r.percent) + 0.01f)) == one(1));
  }
  // Its render still holds (it was only looked at): nothing to pay back.
  std::vector<Track> t{recording(1, 5.0f, 30.0, 3)};
  t[0].render = 0.0;
  SleepPolicy p;
  (void)p.next(0.0, -1.0, t);
  p.play(30.0);
  CHECK(p.next(30.0, -1.0, t) == one(1));
  // Muted: 3 s for any length, but the memory has its price as well.
  t[0] = recording(1, 0.7f, 30.0, 2);
  t[0].unheard = t[0].muted = true;
  p.clear();
  (void)p.next(100.0, -1.0, t);
  CHECK_FALSE(p.next(103.0, -1.0, t));
  t[0].cost = 0.73f;
  CHECK(p.next(103.0, -1.0, t) == one(1));
}

TEST_CASE("CP.11 policy: a project's recordings take 64 MB at most, a busy one's 256, the most CPU per byte first") {
  SleepPolicy p;
  std::vector<Track> t{recording(1, 4.0f, 80.0, 3), recording(2, 3.0f, 80.0, 3), recording(3, 2.9f, 80.0, 3), recording(4, 1.0f, 3.3, 3)};
  (void)p.next(0.0, -1.0, t);
  p.play(1000.0);
  CHECK(p.next(1000.0, -1.0, t) == one(4));                  // 1.3 MB for 1 %: before 31 MB for 4 %
  CHECK(p.due() == std::vector<uint32_t>{1, 2, 4});          // 62.7 MB
  t[3].asked = true;
  CHECK(p.next(1001.0, -1.0, t) == one(1));
  t[0].asked = true;
  CHECK(p.next(1002.0, -1.0, t) == one(2));
  t[1].asked = true;
  CHECK_FALSE(p.next(1003.0, -1.0, t));
  CHECK(p.due().empty());
  // One goes: there is room again.
  t[0].asked = t[0].may = false;
  CHECK(p.next(1004.0, -1.0, t) == one(3));
  t[0].asked = t[0].may = true;
  CHECK(p.next(1005.0, 60.0, t) == one(3));                  // a busy project
  // Eight of 80 s are 246 MB, a ninth would be too much; what they cost for a byte orders them there as well.
  t = {recording(10, 1.0f, 3.3, 3)};
  for (uint32_t id = 1; id <= 9; ++id) t.push_back(recording(id, 10.0f - static_cast<float>(id), 80.0, 3));
  p.clear();
  (void)p.next(2000.0, 90.0, t);
  std::vector<uint32_t> order;
  while (const std::optional<uint32_t> id = p.next(2015.0, 90.0, t)) {
    CHECK(p.due() == std::vector<uint32_t>{*id});  // (only the next one)
    order.push_back(*id);
    for (Track& x : t)
      if (x.id == *id) x.asked = true, x.saves = 0.0f;  // (the load stays: only the memory ends it)
  }
  CHECK(order == std::vector<uint32_t>{10, 1, 2, 3, 4, 5, 6, 7, 8});
  CHECK(p.busy());
}

TEST_CASE("CP.11 policy: a track somebody works on waits longer after every edit that wakes it; a sleep worth its render ends that") {
  SleepPolicy p;
  std::vector<Track> t{recording(1, 5.0f, 10.0, 3)};  // 30 s of audio: 45 s
  double now = 0.0;
  auto due = [&] {  // how long it has to play from here on
    for (double w = 0.0; w < 5000.0; w += 1.0, now += 1.0, p.play(1.0))
      if (p.next(now, -1.0, t)) return w;
    return -1.0;
  };
  CHECK(due() == 45.0);
  for (const double wait : {45.0, 90.0, 180.0, 360.0, 360.0}) {  // the first one is nothing yet
    p.slept(1, now);
    now += 20.0;
    p.ended(1, now, SleepEnd::Edited);
    CHECK(due() == wait);
  }
  p.ended(1, now, SleepEnd::Edited);  // while it was being rendered
  CHECK(due() == 360.0);
  // 59 s asleep are not enough to forget it.
  p.slept(1, now);
  now += 59.0;
  p.ended(1, now, SleepEnd::Edited);
  CHECK(due() == 360.0);
  // A minute asleep, longer than the 30 s it was rendered for: forgotten.
  p.slept(1, now);
  now += 60.0;
  p.ended(1, now, SleepEnd::Edited);
  CHECK(due() == 45.0);
  // Where the render took longer than a minute the sleep has to as well.
  t[0] = recording(1, 5.0f, 240.0, 1);
  p.clear();
  CHECK(due() == 360.0);
  p.slept(1, now), now += 100.0, p.ended(1, now, SleepEnd::Edited);
  CHECK(due() == 360.0);
  p.slept(1, now), now += 239.0, p.ended(1, now, SleepEnd::Edited);
  CHECK(due() == 720.0);
  p.slept(1, now), now += 240.0, p.ended(1, now, SleepEnd::Edited);
  CHECK(due() == 360.0);
  // Muted the same: 3 s, 6, 12, 24.
  t[0] = track(1, 5.0f);
  t[0].unheard = t[0].muted = true;
  p.clear();
  CHECK(due() == 3.0);
  for (const double wait : {3.0, 6.0, 12.0, 24.0, 24.0}) {
    p.ended(1, now, SleepEnd::Edited);
    CHECK(due() == wait);
  }
}

TEST_CASE("CP.11 policy: another loop begins the time anew, and is no reason to wait longer") {
  SleepPolicy p;
  const std::vector<Track> t{track(1, 5.0f)};
  (void)p.next(0.0, -1.0, t);
  p.play(30.0);
  CHECK(p.next(30.0, -1.0, t) == one(1));
  p.slept(1, 31.0);
  p.restart(1, 35.0);  // (woken 4 s after it fell asleep: by the track's own fault it would be 2 min)
  p.play(29.0);
  CHECK_FALSE(p.next(64.0, -1.0, t));
  p.play(1.0);
  CHECK(p.next(65.0, -1.0, t) == one(1));
}

TEST_CASE("CP.6 policy: the wait begins with the mute, however long the track was left alone; a solo's is 20 s") {
  SleepPolicy p;
  std::vector<Track> t{track(1, 1.0f)};
  t[0].may = false;  // (heard: chance, a free LFO)
  for (double at = 0.0; at < 100.0; at += 1.0, p.play(1.0)) CHECK_FALSE(p.next(at, -1.0, t));
  t[0].may = true;
  t[0].unheard = t[0].muted = true;
  for (const double at : {100.0, 101.0, 102.9}) CHECK_FALSE(p.next(at, -1.0, t));
  CHECK(p.next(103.0, -1.0, t) == one(1));
  // Muted for two seconds, again and again: never due.
  for (double at = 110.0; at < 140.0; at += 1.0) {
    t[0].may = t[0].unheard = t[0].muted = static_cast<int>(at) % 4 < 2;
    CHECK_FALSE(p.next(at, -1.0, t));
  }
  t[0].may = t[0].unheard = t[0].muted = false;
  CHECK_FALSE(p.next(200.0, -1.0, t));
  t[0].may = t[0].unheard = true;  // another track is soloed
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
  std::vector<Track> t{track(1, 3.0f), track(2, 9.0f), track(3, 0.25f), track(4, 5.0f)};
  t[3].may = false;
  CHECK_FALSE(p.next(0.0, -1.0, t));
  CHECK(p.due().empty());
  p.play(30.0);
  CHECK(p.next(120.0, -1.0, t) == one(2));
  CHECK(p.due() == std::vector<uint32_t>{1, 2});
  t[1].asked = true;  // it is being rendered
  CHECK(p.next(121.0, -1.0, t) == one(1));
  CHECK(p.due() == std::vector<uint32_t>{1});
  p.touch(1, 122.0, false);
  CHECK_FALSE(p.next(123.0, -1.0, t));
  CHECK(p.due().empty());
  CHECK(p.next(140.0, 60.0, t) == one(1));  // busy: 15 s
  t[2].cost = 0.29f;
  CHECK(p.next(141.0, 60.0, t) == one(1));
  CHECK(p.due() == std::vector<uint32_t>{1});
}

TEST_CASE("AF.5 policy: a muted track is due 3 s after the mute, also beside a dearer one, and no more once it is heard") {
  SleepPolicy p;
  std::vector<Track> t{track(1, 9.0f), track(2, 0.2f)};
  CHECK_FALSE(p.next(0.0, -1.0, t));
  p.play(30.0);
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
  p.play(30.0);
  CHECK(p.next(130.0, -1.0, t) == one(1));
  (void)p.next(131.0, -1.0, {});
  CHECK_FALSE(p.next(132.0, -1.0, t));
}
