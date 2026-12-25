// LOD.1: the picture atlas's bookkeeping: slots never touch, room comes back, the frame's jobs never read what they write.
#include <doctest/doctest.h>

#include <random>
#include <vector>

#include "pq/ui/picture_atlas.h"

using namespace pq;
using ui::PictureAtlas;

namespace {
const ui::DrawList& recording() {
  static ui::DrawList dl = [] {
    ui::DrawList d;
    d.reset(2048, 2048);
    d.addRectFilled({2, 2, 60, 40}, 0xFF8040FFu);
    return d;
  }();
  return dl;
}
void endFrame(PictureAtlas& a) { a.clearJobs(), a.beginFrame(); }
// Two slots of one page keep a gutter between them.
bool apart(const PictureAtlas::Slot& a, const PictureAtlas::Slot& b) {
  const uint32_t g = ui::kPictureAlign;
  return a.page != b.page || a.x + a.w + g <= b.x || b.x + b.w + g <= a.x || a.y + a.h + g <= b.y || b.y + b.h + g <= a.y;
}
}  // namespace

TEST_CASE("picture atlas: slots are aligned, keep their gutters and come back when released") {
  PictureAtlas a(2, 512, 1024);
  std::mt19937 rng(7);
  std::vector<PictureAtlas::Picture> held;
  int made = 0;
  for (int step = 0; step < 3000; ++step) {
    if (held.size() > 40 || (!held.empty() && rng() % 3 == 0)) {
      const size_t i = rng() % held.size();
      a.release(held[i]);
      held[i] = held.back(), held.pop_back();
    } else {
      const uint32_t level = rng() % 4;
      const PictureAtlas::Picture p = a.draw(recording(), 20 + rng() % 380, 20 + rng() % 300, level);
      if (a.valid(p)) held.push_back(p), ++made;
    }
    std::erase_if(held, [&](auto p) { return !a.valid(p); });  // evicted
    if (step % 5 == 0) {
      for (const auto p : held) {
        const PictureAtlas::Slot& s = a.slot(p);
        REQUIRE(s.x % ui::kPictureAlign == 0);
        REQUIRE(s.y % ui::kPictureAlign == 0);
        REQUIRE(s.x >= ui::kPictureAlign);
        REQUIRE(s.y >= ui::kPictureAlign);
        REQUIRE(s.x + s.w + ui::kPictureAlign <= a.pageSize());
        REQUIRE(s.y + s.h + ui::kPictureAlign <= a.pageSize());
      }
      for (size_t i = 0; i < held.size(); ++i)
        for (size_t j = i + 1; j < held.size(); ++j) REQUIRE(apart(a.slot(held[i]), a.slot(held[j])));
      endFrame(a);
    }
  }
  CHECK(made > 800);
  CHECK(a.stats().live == held.size());
  CHECK(a.pageCount() <= 2);
  for (const auto p : held) a.release(p);
  endFrame(a);
  CHECK(a.stats().live == 0);
  // Everything back: one picture as large as a page fits again.
  CHECK(a.valid(a.draw(recording(), a.maxSide(), a.maxSide(), 0)));
}

TEST_CASE("picture atlas: only what this frame has not used is evicted, the oldest first") {
  PictureAtlas a(1, 256, 1024);  // room for a few 100 x 100
  std::vector<PictureAtlas::Picture> p;
  for (int i = 0; i < 4; ++i) {
    p.push_back(a.draw(recording(), 100, 100, 0));
    REQUIRE(a.valid(p.back()));
    endFrame(a);
  }
  a.touch(p[0]), a.touch(p[2]), a.touch(p[3]);
  const auto q = a.draw(recording(), 100, 100, 0);
  CHECK(a.valid(q));
  CHECK_FALSE(a.valid(p[1]));
  CHECK(a.valid(p[0]));
  // Everything is in use now: none, and nothing is lost.
  CHECK_FALSE(a.valid(a.draw(recording(), 100, 100, 0)));
  CHECK_FALSE(a.scratchFull());
  CHECK(a.valid(q));
  CHECK(a.valid(p[2]));
  CHECK(a.stats().failures == 1);
}

TEST_CASE("picture atlas: a full scratch says so and has room again after the frame") {
  PictureAtlas a(3, 1024, 512);
  int n = 0;
  while (a.valid(a.draw(recording(), 200, 120, 1))) ++n;
  CHECK(n == 8);  // 208 x 128 each: 2 beside each other, 4 rows
  CHECK(a.scratchFull());
  CHECK(a.stores().size() == static_cast<size_t>(n));
  for (size_t i = 0; i < a.stores().size(); ++i)
    for (size_t j = i + 1; j < a.stores().size(); ++j) {
      const auto &s = a.stores()[i], &t = a.stores()[j];
      CHECK((s.x + s.w <= t.x || t.x + t.w <= s.x || s.y + s.h <= t.y || t.y + t.h <= s.y));
      CHECK(s.x % (ui::kPictureAlign << s.level) == 0);
      CHECK(s.x + s.w <= 512);
      CHECK(s.y + s.h <= 512);
    }
  endFrame(a);
  CHECK(a.valid(a.draw(recording(), 200, 120, 1)));
}

TEST_CASE("picture atlas: what a move reads is not handed out before the frame's jobs are done") {
  PictureAtlas a(1, 256, 1024);
  const auto big = a.draw(recording(), 224, 100, 0);
  CHECK_FALSE(a.valid(a.shrink(big, 2)));  // drawn this frame: not in its page yet
  endFrame(a);
  const auto small = a.shrink(big, 3);
  REQUIRE(a.valid(small));
  const PictureAtlas::Slot from = a.slot(big);
  a.release(big);
  CHECK_FALSE(a.valid(big));
  REQUIRE(a.moves().size() == 1);
  CHECK(a.moves()[0].from.x == from.x);
  for (int i = 0; i < 12; ++i) {
    const auto p = a.draw(recording(), 60, 40, 0);
    if (a.valid(p)) CHECK(apart(a.slot(p), from));
  }
  endFrame(a);
  // Released with its job still queued: the job goes too.
  const auto gone = a.draw(recording(), 60, 40, 0);
  if (a.valid(gone)) {
    a.release(gone);
    CHECK(a.stores().empty());
  }
}

TEST_CASE("picture atlas: closed, it has no pictures and takes no more") {
  PictureAtlas a(1, 256, 1024);
  const auto p = a.draw(recording(), 60, 40, 0), q = a.draw(recording(), 60, 40, 1);
  a.release(q);
  a.close();
  CHECK_FALSE(a.valid(p));
  CHECK_FALSE(a.hasJobs());
  CHECK(a.masters().empty());
  CHECK_FALSE(a.valid(a.draw(recording(), 60, 40, 0)));
  CHECK_FALSE(a.scratchFull());  // (nothing to wait for)
  a.release(p);
  a.beginFrame();
  CHECK(a.stats().live == 0);
}
