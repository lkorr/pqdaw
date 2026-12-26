#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <vector>

#include "pq/ui/atlas.h"
#include "pq/ui/draw_list.h"

using namespace pq::ui;

TEST_CASE("draw list: vertex layout is ImDrawVert-compatible") {
  CHECK(sizeof(Vertex) == 20);
  CHECK(offsetof(Vertex, pos) == 0);
  CHECK(offsetof(Vertex, uv) == 8);
  CHECK(offsetof(Vertex, col) == 16);
  // IM_COL32 byte order: R in the low byte, so bytes in memory are R, G, B, A (VK_FORMAT_R8G8B8A8_UNORM).
  const Rgba c = rgba(1, 2, 3, 4);
  const auto* b = reinterpret_cast<const uint8_t*>(&c);
  CHECK(b[0] == 1);
  CHECK(b[1] == 2);
  CHECK(b[2] == 3);
  CHECK(b[3] == 4);
  CHECK(hex(0x78BEFF) == rgba(120, 190, 255, 255));
}

TEST_CASE("draw list: filled rect is one quad sampling the white texel") {
  DrawList dl;
  dl.reset(100, 50);
  dl.addRectFilled({10, 20, 30, 40}, rgba(255, 0, 0));
  REQUIRE(dl.vertices().size() == 4);
  REQUIRE(dl.indices().size() == 6);
  REQUIRE(dl.commands().size() == 1);
  const DrawCmd& c = dl.commands()[0];
  CHECK(c.idxOffset == 0);
  CHECK(c.idxCount == 6);
  CHECK(c.texture == kAtlasTexture);
  CHECK(c.blend == BlendMode::Alpha);
  CHECK(c.clip == ClipRect{0, 0, 100, 50});
  const Vec2 white = baseAtlasUv().white;
  for (const Vertex& v : dl.vertices()) {
    CHECK(v.uv.x == white.x);
    CHECK(v.uv.y == white.y);
    CHECK(v.col == rgba(255, 0, 0));
  }
  CHECK(dl.vertices()[0].pos.x == 10);
  CHECK(dl.vertices()[2].pos.y == 40);

  dl.addRectFilled({5, 5, 5, 9}, rgba(0, 0, 0));  // empty: ignored
  CHECK(dl.vertices().size() == 4);
}

TEST_CASE("draw list: commands split only on state changes") {
  DrawList dl;
  dl.reset(64, 64);
  dl.addRectFilled({0, 0, 1, 1}, 0xFFFFFFFFu);
  dl.addRectFilled({1, 1, 2, 2}, 0xFFFFFFFFu);
  CHECK(dl.commands().size() == 1);

  dl.setBlend(BlendMode::Additive);
  dl.addBlob({10, 10}, 5, 0xFFFFFFFFu);
  dl.addBlob({20, 10}, 5, 0xFFFFFFFFu);
  REQUIRE(dl.commands().size() == 2);
  CHECK(dl.commands()[1].blend == BlendMode::Additive);
  CHECK(dl.commands()[1].idxOffset == 12);
  CHECK(dl.commands()[1].idxCount == 12);

  // A state flip with nothing drawn in between does not leave an empty command behind.
  dl.setBlend(BlendMode::Alpha);
  dl.setTexture(7);
  dl.setTexture(kAtlasTexture);
  dl.setBlend(BlendMode::Additive);
  dl.addBlob({30, 10}, 5, 0xFFFFFFFFu);
  CHECK(dl.commands().size() == 2);

  dl.setBlend(BlendMode::Alpha);
  dl.pushClip({8, 8, 16.5f, 16.5f});
  dl.addRectFilled({0, 0, 64, 64}, 0xFFFFFFFFu);
  dl.popClip();
  REQUIRE(dl.commands().size() == 3);
  CHECK(dl.commands()[2].clip == ClipRect{8, 8, 17, 17});

  // Every index lands inside its command's range and the ranges tile the index buffer.
  uint32_t next = 0;
  for (const DrawCmd& c : dl.commands()) {
    CHECK(c.idxOffset == next);
    next += c.idxCount;
  }
  CHECK(next == dl.indices().size());
  for (uint32_t i : dl.indices()) CHECK(i < dl.vertices().size());
}

TEST_CASE("draw list: images switch texture for the quad and restore it") {
  DrawList dl;
  dl.reset(64, 64);
  constexpr TextureId kImage = kFirstUserTexture + 2;
  dl.addRectFilled({0, 0, 4, 4}, 0xFFFFFFFFu);
  dl.addImage(kImage, {0, 0, 8, 8}, {0, 0}, {1, 1});
  dl.addImage(kImage, {8, 0, 16, 8}, {0, 0}, {1, 1});
  dl.addRectFilled({0, 0, 4, 4}, 0xFFFFFFFFu);
  REQUIRE(dl.commands().size() == 3);
  CHECK(dl.commands()[1].texture == kImage);
  CHECK(dl.commands()[1].idxCount == 12);  // consecutive images on one texture merge
  CHECK(dl.commands()[2].texture == kAtlasTexture);
  CHECK(dl.texture() == kAtlasTexture);
  const Vertex& v = dl.vertices()[5];  // second vertex of the first image: (x1, y0) with uv (1, 0)
  CHECK(v.pos.x == 8);
  CHECK(v.uv.x == 1);
  CHECK(v.uv.y == 0);
}

TEST_CASE("draw list: clip stack intersects and stays balanced past its depth limit") {
  DrawList dl;
  dl.reset(100, 100);
  dl.pushClip({10, 10, 90, 90});
  dl.pushClip({50, -20, 200, 60});
  CHECK(dl.clip() == ClipRect{50, 10, 90, 60});
  dl.pushClip({0, 70, 10, 80});  // disjoint: empty clip, never negative size
  CHECK(dl.clip().x1 >= dl.clip().x0);
  CHECK(dl.clip().y1 >= dl.clip().y0);
  dl.popClip();
  dl.popClip();
  CHECK(dl.clip() == ClipRect{10, 10, 90, 90});
  dl.popClip();
  CHECK(dl.clip() == ClipRect{0, 0, 100, 100});
}

TEST_CASE("draw list: low-level prim writer (PQ Meter port target)") {
  DrawList dl;
  dl.reset(32, 32);
  dl.addRectFilled({0, 0, 1, 1}, 0xFFFFFFFFu);
  dl.primReserve(3, 3);
  const uint32_t base = dl.vtxCurrentIdx();
  CHECK(base == 4);
  dl.primWriteVtx({0, 0}, dl.whiteUv(), 1);
  dl.primWriteVtx({1, 0}, dl.whiteUv(), 2);
  dl.primWriteVtx({0, 1}, dl.whiteUv(), 3);
  dl.primWriteIdx(base);
  dl.primWriteIdx(base + 1);
  dl.primWriteIdx(base + 2);
  CHECK(dl.vtxCurrentIdx() == 7);
  CHECK(dl.vertices().size() == 7);
  CHECK(dl.indices().size() == 9);
  CHECK(dl.commands().size() == 1);
  CHECK(dl.indices()[8] == 6);
  CHECK(dl.vertices()[6].col == 3u);
}

TEST_CASE("draw list: rounded rect geometry") {
  DrawList dl;
  dl.reset(400, 400);
  const Rect r{10.25f, 20.5f, 110.25f, 70.5f};
  const float radius = 12.0f;
  dl.addRoundedRectFilled(r, radius, rgba(10, 20, 30, 200));
  const uint32_t seg = DrawList::cornerSegments(radius);
  const uint32_t n = 4 * (seg + 1);  // outline points
  REQUIRE(dl.vertices().size() == 2 * n);
  CHECK(dl.indices().size() == 3 * (n - 2) + 6 * n);
  for (uint32_t i = 0; i < n; ++i) {
    const Vertex& in = dl.vertices()[2 * i];
    const Vertex& out = dl.vertices()[2 * i + 1];
    CHECK(in.col == rgba(10, 20, 30, 200));
    CHECK(alphaOf(out.col) == 0);
    CHECK((out.col & 0xFFFFFFu) == (in.col & 0xFFFFFFu));
    // Inner ring 0.5 px inside the shape, outer ring 0.5 px outside (≤ 0.5·√2 at the corners).
    CHECK(in.pos.x >= r.x0 + 0.49f);
    CHECK(in.pos.x <= r.x1 - 0.49f);
    CHECK(in.pos.y >= r.y0 + 0.49f);
    CHECK(in.pos.y <= r.y1 - 0.49f);
    CHECK(out.pos.x >= r.x0 - 0.71f);
    CHECK(out.pos.x <= r.x1 + 0.71f);
    CHECK(out.pos.y >= r.y0 - 0.71f);
    CHECK(out.pos.y <= r.y1 + 0.71f);
  }
  // The straight top edge sits exactly 0.5 px inside / outside.
  bool sawTop = false;
  for (uint32_t i = 0; i < n; ++i) {
    const Vertex& in = dl.vertices()[2 * i];
    if (std::fabs(in.pos.y - (r.y0 + 0.5f)) < 1e-4f && in.pos.x > r.x0 + radius - 0.01f && in.pos.x < r.x1 - radius + 0.01f) {
      sawTop = true;
      CHECK(dl.vertices()[2 * i + 1].pos.y == doctest::Approx(r.y0 - 0.5f));
    }
  }
  CHECK(sawTop);
}

TEST_CASE("draw list: rounded rect radius clamps to a pill, zero radius is an AA rect") {
  DrawList dl;
  dl.reset(400, 400);
  dl.addRoundedRectFilled({0, 0, 100, 20}, 50.0f, 0xFFFFFFFFu);  // radius clamps to 10
  const uint32_t seg = DrawList::cornerSegments(10.0f);
  // Left/right sides have zero length on a pill: their duplicate endpoints are dropped.
  CHECK(dl.vertices().size() == 2 * (4 * (seg + 1) - 2));
  for (const Vertex& v : dl.vertices()) {
    CHECK(v.pos.y >= -0.71f);
    CHECK(v.pos.y <= 20.71f);
  }
  dl.reset(400, 400);
  dl.addRoundedRectFilled({0.5f, 0.5f, 10.5f, 10.5f}, 0.0f, 0xFFFFFFFFu);
  CHECK(dl.vertices().size() == 8);
  CHECK(dl.indices().size() == 6 + 24);
}

TEST_CASE("draw list: vertical gradient colours follow y") {
  DrawList dl;
  dl.reset(200, 200);
  const Rgba top = rgba(255, 0, 0), bottom = rgba(0, 0, 255, 0);
  dl.addRoundedRectGradientV({0, 0, 100, 100}, 8.0f, top, bottom);
  float minY = 1e9f, maxY = -1e9f;
  Rgba atMin = 0, atMax = 0;
  for (uint32_t i = 0; i < dl.vertices().size(); i += 2) {
    const Vertex& v = dl.vertices()[i];
    if (v.pos.y < minY) {
      minY = v.pos.y;
      atMin = v.col;
    }
    if (v.pos.y > maxY) {
      maxY = v.pos.y;
      atMax = v.col;
    }
  }
  CHECK(atMin == top);
  CHECK(atMax == bottom);
}

TEST_CASE("draw list: corner segment count tracks radius") {
  CHECK(DrawList::cornerSegments(0.1f) == 1);
  uint32_t prev = 1;
  for (float r = 1.0f; r < 2000.0f; r *= 1.5f) {
    const uint32_t s = DrawList::cornerSegments(r);
    CHECK(s >= prev);
    CHECK(s <= 64);
    // Chord sag of one segment stays ≤ 0.2 px (until the 64 cap).
    const float theta = (3.14159265f * 0.5f) / static_cast<float>(s);
    if (s < 64) CHECK(r * (1.0f - std::cos(theta * 0.5f)) <= 0.2001f);
    prev = s;
  }
}

TEST_CASE("draw list: blob uses the atlas sprite rect") {
  DrawList dl;
  dl.reset(100, 100);
  dl.addBlob({50, 50}, 10, rgba(1, 2, 3, 4));
  REQUIRE(dl.vertices().size() == 4);
  const Rect uv = baseAtlasUv().blob;
  CHECK(dl.vertices()[0].pos.x == 40);
  CHECK(dl.vertices()[0].uv.x == uv.x0);
  CHECK(dl.vertices()[2].pos.y == 60);
  CHECK(dl.vertices()[2].uv.y == uv.y1);
}

TEST_CASE("draw list: reset keeps capacity (steady-state frames do not reallocate)") {
  DrawList dl;
  auto build = [&] {
    dl.reset(800, 600);
    for (int i = 0; i < 2000; ++i) {
      const float x = static_cast<float>(i % 40) * 20.0f, y = static_cast<float>(i / 40) * 12.0f;
      dl.addRoundedRectFilled({x, y, x + 18, y + 10}, 3, 0xFF00FF00u);
    }
  };
  build();
  const Vertex* v = dl.vertices().data();
  const uint32_t* idx = dl.indices().data();
  const size_t nv = dl.vertices().size();
  build();
  CHECK(dl.vertices().data() == v);
  CHECK(dl.indices().data() == idx);
  CHECK(dl.vertices().size() == nv);
}

TEST_CASE("OPT D7: a list that was far too large for seconds starts again smaller, after a rest only, and an ordinary frame then grows nothing") {
  DrawList dl;
  double now = 100.0;
  const auto frame = [&](uint32_t quads, double after) {
    now += after;
    dl.reset(64, 64, now);
    for (uint32_t i = 0; i < quads; ++i) dl.addRectFilled({0, 0, 4, 4}, 0xFFFFFFFFu);
  };
  constexpr uint32_t kSpike = 104'000, kOrdinary = 25'000;  // 416k vertices (a large song zoomed out), 100k
  frame(kSpike, 0.0);
  const uint64_t large = dl.capacityBytes();
  CHECK(large > 2 * KeptSize::kKeepBytes);
  // 20 s of an animation with little in it: kept, however small its frames are.
  for (int i = 0; i < 1200; ++i) frame(100, 1.0 / 60.0);
  CHECK(dl.capacityBytes() == large);
  // A rest, but a large frame a moment ago: kept.
  frame(kSpike, 1.0 / 60.0);
  frame(100, 1.0);
  frame(100, 1.0);
  CHECK(dl.capacityBytes() == large);
  // Long enough: given back at the first frame after a rest.
  frame(100, 10.0);
  const uint64_t small = dl.capacityBytes();
  CHECK(small + 6'000'000 < large);  // 10.5 MB of vertices are 4.2
  // Not to and fro: an ordinary frame fits what was left, and nothing goes again.
  frame(kOrdinary, 1.0);
  const Vertex* at = dl.vertices().data();
  for (int i = 0; i < 20; ++i) frame(i % 2 != 0 ? kOrdinary : 100, 10.0);
  CHECK(dl.vertices().data() == at);
  CHECK(dl.capacityBytes() == small);
}

TEST_CASE("draw list: the shared sprites merge with any glyph atlas page, never with user textures") {
  DrawList dl;
  dl.reset(64, 64);
  // fill → text on page 1 → fill → text on page 1: one command, adopting page 1.
  dl.addRectFilled({0, 0, 4, 4}, 0xFFFFFFFFu);
  dl.setTexture(atlasPageTexture(1));
  dl.addRectFilled({4, 0, 8, 4}, 0xFFFFFFFFu);  // stands in for glyph quads
  dl.setTexture(kAtlasTexture);
  dl.addRectFilled({8, 0, 12, 4}, 0xFFFFFFFFu);
  dl.setTexture(atlasPageTexture(1));
  dl.addRectFilled({12, 0, 16, 4}, 0xFFFFFFFFu);
  REQUIRE(dl.commands().size() == 1);
  CHECK(dl.commands()[0].texture == atlasPageTexture(1));
  CHECK(dl.commands()[0].idxCount == 24);
  // Another page needs its own command; fills after it join it.
  dl.setTexture(atlasPageTexture(2));
  dl.addRectFilled({0, 4, 4, 8}, 0xFFFFFFFFu);
  dl.setTexture(kAtlasTexture);
  dl.addRectFilled({4, 4, 8, 8}, 0xFFFFFFFFu);
  REQUIRE(dl.commands().size() == 2);
  CHECK(dl.commands()[1].texture == atlasPageTexture(2));
  CHECK(dl.commands()[1].idxCount == 12);
  // A user texture always splits.
  dl.addImage(kFirstUserTexture, {0, 8, 8, 16}, {0, 0}, {1, 1});
  dl.addRectFilled({8, 8, 12, 12}, 0xFFFFFFFFu);
  REQUIRE(dl.commands().size() == 4);
  CHECK(dl.commands()[2].texture == kFirstUserTexture);
  CHECK(dl.commands()[3].texture == kAtlasTexture);
  CHECK(isAtlasPageTexture(atlasPageTexture(0)));
  CHECK(isAtlasPageTexture(atlasPageTexture(kMaxAtlasPages - 1)));
  CHECK_FALSE(isAtlasPageTexture(kAtlasTexture));
  CHECK_FALSE(isAtlasPageTexture(kFirstUserTexture));
}

// OPT D4: a damage pass that reaches only a part of a recording gets the vertices of that part, one that reaches none gets none, and
// what it draws is what it drew.
TEST_CASE("OPT D4: a recording appended under a clip brings only the vertices its shown commands use") {
  DrawList rec;
  rec.reset(100, 100);
  constexpr uint32_t kParts = 5;
  for (uint32_t i = 0; i < kParts; ++i) {  // rows of 20 px, each its own clip: 4 vertices a quad, i + 1 quads
    const float y = 20.0f * static_cast<float>(i);
    rec.pushClip({0, y, 100, y + 20});
    for (uint32_t k = 0; k <= i; ++k) rec.addRectFilled({static_cast<float>(k), y, static_cast<float>(k) + 1, y + 5}, rgba(i, k, 7));
    rec.popClip();
  }
  REQUIRE(rec.commands().size() == kParts);
  const auto append = [&](DrawList& dl, bool recorded, const Rect& clip) {
    dl.reset(200, 200);
    dl.addRectFilled({0, 0, 1, 1}, rgba(9, 9, 9));
    dl.pushClip(clip);
    if (recorded) dl.appendRecorded(rec.vertices(), rec.indices(), rec.commands());
    else dl.appendTransformed(rec, {0, 0}, 1.0f);
    dl.popClip();
  };
  for (const bool recorded : {false, true}) {
    CAPTURE(recorded);
    DrawList dl;
    append(dl, recorded, {0, 0, 200, 200});
    CHECK(dl.vertices().size() == 4 * (1 + 15));  // all of it
    append(dl, recorded, {150, 0, 200, 200});
    CHECK(dl.vertices().size() == 4);  // beside it: nothing
    CHECK(dl.commands().size() == 1);
    append(dl, recorded, {0, 25, 200, 55});  // rows 1 and 2: 2 + 3 quads
    REQUIRE(dl.vertices().size() == 4 * (1 + 5));
    REQUIRE(dl.commands().size() == 3);
    for (uint32_t c = 1; c <= 2; ++c) {
      const DrawCmd &a = dl.commands()[c], &b = rec.commands()[c];
      REQUIRE(a.idxCount == b.idxCount);
      for (uint32_t k = 0; k < a.idxCount; ++k) {
        REQUIRE(dl.indices()[a.idxOffset + k] < dl.vertices().size());
        const Vertex &x = dl.vertices()[dl.indices()[a.idxOffset + k]], &y = rec.vertices()[rec.indices()[b.idxOffset + k]];
        CHECK(x.pos.x == y.pos.x);
        CHECK(x.pos.y == y.pos.y);
        CHECK(x.col == y.col);
      }
    }
    CHECK(dl.commands()[1].clip == ClipRect{0, 25, 100, 40});
    CHECK(dl.commands()[2].clip == ClipRect{0, 40, 100, 55});
  }
}

// SW.P7: a recording (another list's output copied out) appended as it is draws what painting it here draws: the same
// vertices and indices (rebased), each command's clip cut to the current clip.
TEST_CASE("draw list: appendRecorded replays a recording as painting it directly") {
  const auto paint = [](DrawList& dl) {
    dl.addRectFilled({10, 20, 30, 40}, rgba(255, 0, 0));
    dl.pushClip({0, 0, 50, 45});
    dl.addCircleFilled({40, 30}, 6.0f, rgba(0, 255, 0));
    dl.popClip();
    dl.setBlend(BlendMode::Additive);
    dl.addBlob({70, 10}, 5.0f, rgba(0, 0, 255));
    dl.setBlend(BlendMode::Alpha);
  };
  DrawList rec;
  rec.reset(100, 50);
  paint(rec);
  const std::vector<Vertex> v(rec.vertices().begin(), rec.vertices().end());
  const std::vector<uint32_t> idx(rec.indices().begin(), rec.indices().end());
  const std::vector<DrawCmd> cmds(rec.commands().begin(), rec.commands().end());
  DrawList direct, replayed;
  for (DrawList* dl : {&direct, &replayed}) {
    dl->reset(100, 50);
    dl->addRectFilled({0, 0, 5, 5}, rgba(9, 9, 9));  // something before it (the indices rebase)
    dl->pushClip({0, 0, 60, 50});                    // a damage pass's clip
  }
  paint(direct);
  replayed.appendRecorded(v, idx, cmds);
  CHECK(replayed.clip() == direct.clip());  // (the current clip and state are kept)
  CHECK(replayed.blend() == BlendMode::Alpha);
  REQUIRE(replayed.vertices().size() == direct.vertices().size());
  for (size_t i = 0; i < direct.vertices().size(); ++i) {
    CHECK(replayed.vertices()[i].pos.x == direct.vertices()[i].pos.x);
    CHECK(replayed.vertices()[i].pos.y == direct.vertices()[i].pos.y);
    CHECK(replayed.vertices()[i].col == direct.vertices()[i].col);
  }
  // Command by command: the recorded clips (the whole target, the circle's own) cut to the pass's as painting here does.
  REQUIRE(replayed.commands().size() == direct.commands().size());
  for (size_t c = 0; c < replayed.commands().size(); ++c) {
    const DrawCmd& a = replayed.commands()[c];
    const DrawCmd& b = direct.commands()[c];
    CHECK(a.clip == b.clip);
    CHECK(a.blend == b.blend);
    CHECK(a.idxCount == b.idxCount);
    for (uint32_t k = 0; k < a.idxCount; ++k) CHECK(replayed.indices()[a.idxOffset + k] == direct.indices()[b.idxOffset + k]);
  }
}

TEST_CASE("atlas: white block and blob sprite") {
  const CoverageImage a = buildBaseAtlas();
  REQUIRE(a.width == kAtlasWidth);
  REQUIRE(a.height == kAtlasHeight);
  REQUIRE(a.texels.size() == kAtlasPageBytes);  // 8-bit coverage: a quarter of the old RGBA page
  for (uint32_t y = 0; y < 4; ++y)
    for (uint32_t x = 0; x < 4; ++x) CHECK(*a.at(x, y) == 255);
  const AtlasUv uv = baseAtlasUv();
  CHECK(uv.white.x * kAtlasWidth == doctest::Approx(2.0f));
  // Blob: opaque-ish centre, zero rim, monotone falloff along a radius.
  const uint32_t bx = static_cast<uint32_t>(uv.blob.x0 * kAtlasWidth);
  const uint32_t c = kAtlasBlobSize / 2;
  CHECK(*a.at(bx + c, c) > 240);
  CHECK(*a.at(bx, c) <= 1);
  CHECK(*a.at(bx, 0) == 0);
  for (uint32_t x = c; x + 1 < kAtlasBlobSize; ++x) CHECK(*a.at(bx + x + 1, c) <= *a.at(bx + x, c));
}
