// T0.7-fix1: partial redraw. Damage rect bookkeeping (CPU); and on the GPU (offscreen, headless): partial frames
// into a persistent target must give exactly the image a full redraw of the final state gives, after many random
// damage sequences, for raw draw lists, a retained static layer under an animated overlay, and a widget tree
// painted with the damage as clip. Plus the playhead's measured share of shaded pixels.

#include <doctest/doctest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <memory>
#include <string>
#include <vector>

#include "pq/ui/damage.h"
#include "pq/ui/draw_list.h"
#include "pq/ui/gpu.h"
#include "pq/ui/image.h"
#include "pq/ui/lines.h"
#include "pq/ui/offscreen.h"
#include "pq/ui/overlay.h"
#include "pq/ui/renderer.h"
#include "pq/ui/scenes.h"
#include "pq/ui/test_driver.h"
#include "pq/ui/text.h"
#include "pq/ui/widget.h"

using namespace pq::ui;

namespace {

bool disjoint(std::span<const ClipRect> rs) {
  for (size_t i = 0; i < rs.size(); ++i)
    for (size_t j = i + 1; j < rs.size(); ++j) {
      const ClipRect& a = rs[i];
      const ClipRect& b = rs[j];
      if (a.x0 < b.x1 && b.x0 < a.x1 && a.y0 < b.y1 && b.y0 < a.y1) return false;
    }
  return true;
}

bool covers(std::span<const ClipRect> rs, int32_t x, int32_t y) {
  for (const ClipRect& r : rs)
    if (x >= r.x0 && x < r.x1 && y >= r.y0 && y < r.y1) return true;
  return false;
}

// xorshift32: deterministic sequences (no library RNG in tests whose failures must reproduce).
struct Rng {
  uint32_t s;
  explicit Rng(uint32_t seed) : s(seed ? seed : 1u) {}
  uint32_t next() noexcept {
    s ^= s << 13;
    s ^= s >> 17;
    s ^= s << 5;
    return s;
  }
  int below(int n) noexcept { return static_cast<int>(next() % static_cast<uint32_t>(n)); }
  float uni(float a, float b) noexcept { return a + (b - a) * static_cast<float>(next() >> 8) * (1.0f / 16777216.0f); }
  bool chance(int percent) noexcept { return below(100) < percent; }
};

}  // namespace

TEST_CASE("damage: rects are whole pixels, disjoint, and cover everything reported") {
  Rng rng(12345);
  for (int round = 0; round < 200; ++round) {
    Damage d;
    std::vector<Rect> reported;
    const int n = 1 + rng.below(20);
    for (int i = 0; i < n; ++i) {
      const float x = rng.uni(-20, 300), y = rng.uni(-20, 200);
      const Rect r{x, y, x + rng.uni(0.2f, 80), y + rng.uni(0.2f, 60)};
      reported.push_back(r);
      d.add(r);
    }
    REQUIRE(d.needsFrame());
    CHECK_FALSE(d.full());
    CHECK(d.rects().size() <= Damage::kMaxRects);
    CHECK(disjoint(d.rects()));
    // Every pixel any reported rect touches is inside a damage rect.
    bool ok = true;
    for (const Rect& r : reported)
      for (int32_t y = static_cast<int32_t>(std::floor(r.y0)); y < static_cast<int32_t>(std::ceil(r.y1)); ++y)
        for (int32_t x = static_cast<int32_t>(std::floor(r.x0)); x < static_cast<int32_t>(std::ceil(r.x1)); ++x)
          ok = ok && covers(d.rects(), x, y);
    CHECK(ok);
    int64_t area = 0;
    for (const ClipRect& r : d.rects()) area += Damage::area(r);
    CHECK(d.area() == area);
  }
}

TEST_CASE("damage: overlapping and exactly tiling rects merge; separate ones stay separate") {
  Damage d;
  d.add(Rect{10, 0, 12, 100});  // a 2 px playhead column ...
  d.add(Rect{12, 0, 14, 100});  // ... and its next position: one 4 px column
  REQUIRE(d.rects().size() == 1);
  CHECK(d.rects()[0] == ClipRect{10, 0, 14, 100});
  d.add(Rect{200, 0, 202, 100});  // far away: its own rect (not the 192 px bounding box)
  CHECK(d.rects().size() == 2);
  CHECK(d.area() == 4 * 100 + 2 * 100);
  // A thin row through both (SW.P6): merging would paint 30 100 px for 897 (more than Damage::kCutWaste for nothing)
  // — the row is cut round them, each pixel still in exactly one rect.
  d.add(Rect{0.5f, 50.25f, 300.5f, 50.75f});
  CHECK(disjoint(d.rects()));
  CHECK(d.area() == 4 * 100 + 2 * 100 + 301 - 4 - 2);
  for (int x = 0; x < 301; ++x) CHECK(covers(d.rects(), x, 50));
  {  // An overlap whose box adds little merges (one rect, one paint pass).
    Damage o;
    o.add(Rect{10, 0, 14, 100});
    o.add(Rect{12, 0, 16, 110});
    REQUIRE(o.rects().size() == 1);
    CHECK(o.rects()[0] == ClipRect{10, 0, 16, 110});
  }
  d.addAll();
  CHECK(d.full());
  CHECK(d.rects().empty());
  d.clear();
  CHECK_FALSE(d.needsFrame());
  // More than kMaxRects separate rects fold into kMaxRects without losing coverage.
  for (int i = 0; i < 20; ++i) d.add(Rect{static_cast<float>(i * 10), 0, static_cast<float>(i * 10 + 2), 2});
  CHECK(d.rects().size() <= Damage::kMaxRects);
  CHECK(disjoint(d.rects()));
  for (int i = 0; i < 20; ++i) CHECK(covers(d.rects(), i * 10 + 1, 1));
}

namespace {

// Device, a 3-slot renderer (so the retained layers rotate through real frame slots) and the scene textures.
struct Gpu {
  std::unique_ptr<GpuContext> ctx;
  std::unique_ptr<Renderer> renderer;
  SceneTextures textures;
};

Gpu& gpu() {
  static Gpu g = [] {
    Gpu out;
    GpuOptions o;
    o.validation = true;  // used when the Khronos validation layer is installed
    auto ctx = GpuContext::create(o);
    REQUIRE_MESSAGE(ctx.ok(), (ctx.ok() ? "" : ctx.error().message));
    out.ctx = std::move(*ctx);
    auto r = Renderer::create(*out.ctx, OffscreenTarget::kFormat, 3);
    REQUIRE(r.ok());
    out.renderer = std::move(*r);
    auto t = createSceneTextures(*out.renderer);
    REQUIRE(t.ok());
    out.textures = *t;
    return out;
  }();
  return g;
}

std::unique_ptr<OffscreenTarget> makeTarget(uint32_t w, uint32_t h, uint32_t frames = 1) {
  auto t = OffscreenTarget::create(*gpu().ctx, w, h, frames);
  REQUIRE(t.ok());
  return std::move(*t);
}

Image readBack(OffscreenTarget& t) {
  auto img = t.read();
  REQUIRE(img.ok());
  return std::move(*img);
}

// Exact equality (every channel of every pixel).
void requireIdentical(const Image& partial, const Image& full, const std::string& what) {
  const ImageDiff d = compareImages(partial, full, 0);
  REQUIRE(d.sameSize);
  if (d.pixelsOverTolerance != 0) {
    (void)writePng(what + ".partial.png", partial);
    (void)writePng(what + ".full.png", full);
  }
  CHECK_MESSAGE(d.pixelsOverTolerance == 0, what << ": " << d.pixelsOverTolerance << " px differ (max channel diff " << d.maxChannelDiff << ")");
}

FrameDesc fullFrame(std::span<const DrawLayer> layers) {
  FrameDesc f;
  f.layers = layers;
  f.clear = kSceneClearColor;
  return f;
}

FrameDesc partialFrame(std::span<const DrawLayer> layers, std::span<const ClipRect> damage) {
  FrameDesc f = fullFrame(layers);
  f.full = false;
  f.damage = damage;
  return f;
}

// --- random draw-list scene ---------------------------------------------------------------------------------
enum class Kind : uint8_t { Rect, Rounded, Blob, Ring, Text, Image, Trace, Count };

struct Item {
  Kind kind;
  Rect r;  // the item paints only inside r (it pushes r as its clip)
  Rgba col;
  float phase;
};

Item randomItem(Rng& rng, float W, float H) {
  Item it;
  it.kind = static_cast<Kind>(rng.below(static_cast<int>(Kind::Count)));
  const float w = rng.uni(6, W * 0.4f), h = rng.uni(6, H * 0.4f);
  const float x = rng.uni(-w * 0.3f, W - w * 0.7f), y = rng.uni(-h * 0.3f, H - h * 0.7f);
  // Fractional edges on purpose: AA ramps and outward-rounded clips/damage must agree.
  it.r = {x, y, x + w, y + h};
  it.col = rgba(static_cast<uint32_t>(rng.below(256)), static_cast<uint32_t>(rng.below(256)), static_cast<uint32_t>(rng.below(256)),
                static_cast<uint32_t>(40 + rng.below(216)));
  it.phase = rng.uni(0, 6.28f);
  return it;
}

void drawItem(DrawList& dl, const Item& it) {
  const SceneTextures& tex = gpu().textures;
  const Rect& r = it.r;
  dl.pushClip(r);
  switch (it.kind) {
    case Kind::Rect: dl.addRectFilled({std::round(r.x0), std::round(r.y0), std::round(r.x1), std::round(r.y1)}, it.col); break;
    case Kind::Rounded: dl.addRoundedRectFilled({r.x0 + 0.5f, r.y0 + 0.5f, r.x1 - 0.5f, r.y1 - 0.5f}, 6.0f, it.col); break;
    case Kind::Blob:
      dl.setBlend(BlendMode::Additive);
      dl.addBlob({0.5f * (r.x0 + r.x1), 0.5f * (r.y0 + r.y1)}, 0.6f * std::max(r.width(), r.height()), it.col);
      dl.setBlend(BlendMode::Alpha);
      break;
    case Kind::Ring:
      dl.addCircleStroke({0.5f * (r.x0 + r.x1), 0.5f * (r.y0 + r.y1)}, 0.45f * std::min(r.width(), r.height()), it.col, 2.5f);
      break;
    case Kind::Text: tex.text->draw(dl, tex.fonts.body, {r.x0 + 2, r.y0 + 0.5f * r.height() + 4}, "Partial ≈ full 3/2", it.col); break;
    case Kind::Image: dl.addImage(tex.checker, r, {0, 0}, {1, 1}, withAlpha(it.col, 255)); break;
    case Kind::Trace: {
      std::vector<Vec2> pts;
      for (float x = r.x0; x <= r.x1; x += 2.0f)
        pts.push_back({x, 0.5f * (r.y0 + r.y1) + 0.4f * r.height() * std::sin(it.phase + (x - r.x0) * 0.07f)});
      if (pts.size() >= 2) scopeTrace(dl, pts, it.col, 1.4f, 0.35f);
      break;
    }
    case Kind::Count: break;
  }
  dl.popClip();
}

bool intersects(const Rect& r, std::span<const ClipRect> rs) {
  for (const ClipRect& c : rs)
    if (r.x0 < static_cast<float>(c.x1) && static_cast<float>(c.x0) < r.x1 && r.y0 < static_cast<float>(c.y1) &&
        static_cast<float>(c.y0) < r.y1)
      return true;
  return false;
}

}  // namespace

TEST_CASE("partial redraw: 100 random damage sequences of a draw-list scene equal a full redraw") {
  constexpr uint32_t W = 320, H = 200;
  Rng rng(0xC0FFEEu);
  std::vector<Item> items;
  for (int i = 0; i < 40; ++i) items.push_back(randomItem(rng, W, H));
  auto partialTarget = makeTarget(W, H);
  auto fullTarget = makeTarget(W, H);
  Renderer& renderer = *gpu().renderer;
  DrawList dl;
  auto build = [&](std::span<const ClipRect> cull) {
    gpu().textures.text->beginFrame();
    dl.reset(W, H);
    for (const Item& it : items)
      if (cull.empty() || intersects(it.r, cull)) drawItem(dl, it);
  };
  const DrawLayer layer{&dl, kTransientLayer, 0};
  build({});
  REQUIRE(partialTarget->draw(renderer, fullFrame({&layer, 1})).ok());

  uint64_t partialFrames = 0, culledFrames = 0, multiRectFrames = 0, damagedPx = 0, retainedFrames = 0, retainedVersion = 0;
  for (int seq = 0; seq < 100; ++seq) {
    const int steps = 1 + rng.below(8);
    for (int s = 0; s < steps; ++s) {
      Damage dmg;
      const int changes = 1 + rng.below(4);
      for (int c = 0; c < changes; ++c) {
        const int op = rng.below(6);
        const size_t i = static_cast<size_t>(rng.below(static_cast<int>(items.size())));
        if (op == 0 && items.size() > 4) {  // remove
          dmg.add(items[i].r);
          items.erase(items.begin() + static_cast<ptrdiff_t>(i));
        } else if (op == 1) {  // add on top
          items.push_back(randomItem(rng, W, H));
          dmg.add(items.back().r);
        } else if (op == 2) {  // raise to the top
          dmg.add(items[i].r);
          Item it = items[i];
          items.erase(items.begin() + static_cast<ptrdiff_t>(i));
          items.push_back(it);
        } else if (op == 3) {  // recolour
          items[i].col = randomItem(rng, W, H).col;
          dmg.add(items[i].r);
        } else {  // move / resize (sometimes by a fraction of a pixel)
          dmg.add(items[i].r);
          const float dx = rng.chance(30) ? rng.uni(-1, 1) : rng.uni(-40, 40), dy = rng.chance(30) ? rng.uni(-1, 1) : rng.uni(-30, 30);
          items[i].r = {items[i].r.x0 + dx, items[i].r.y0 + dy, items[i].r.x1 + dx + rng.uni(-3, 3), items[i].r.y1 + dy + rng.uni(-3, 3)};
          if (items[i].r.x1 < items[i].r.x0 + 2) items[i].r.x1 = items[i].r.x0 + 2;
          if (items[i].r.y1 < items[i].r.y0 + 2) items[i].r.y1 = items[i].r.y0 + 2;
          dmg.add(items[i].r);
        }
      }
      if (rng.chance(20)) dmg.add(Rect{rng.uni(0, W), rng.uni(0, H), rng.uni(0, W) + 3, rng.uni(0, H) + 3});  // spurious
      REQUIRE(disjoint(dmg.rects()));
      // Half of the frames carry only what touches the damage (as widget paint does); the rest the whole scene.
      // A third of the frames (unculled) go through a retained layer, whose draws are cut to the index runs
      // that reach the damage.
      const bool cull = rng.chance(50);
      const bool retain = !cull && rng.chance(66);
      build(cull ? dmg.rects() : std::span<const ClipRect>{});
      const DrawLayer retained{&dl, 2, ++retainedVersion};
      REQUIRE(partialTarget->draw(renderer, partialFrame({retain ? &retained : &layer, 1}, dmg.rects())).ok());
      ++partialFrames;
      retainedFrames += retain ? 1 : 0;
      culledFrames += cull ? 1 : 0;
      multiRectFrames += dmg.rects().size() > 1 ? 1 : 0;
      damagedPx += static_cast<uint64_t>(dmg.area());
    }
    build({});
    REQUIRE(fullTarget->draw(renderer, fullFrame({&layer, 1})).ok());
    requireIdentical(readBack(*partialTarget), readBack(*fullTarget), "partial-drawlist-seq" + std::to_string(seq));
  }
  MESSAGE(partialFrames << " partial frames (" << culledFrames << " culled, " << retainedFrames << " retained, " << multiRectFrames << " with several rects), mean damage "
                        << (100.0 * static_cast<double>(damagedPx) / static_cast<double>(partialFrames) / (W * H)) << " % of the target");
  CHECK(gpu().ctx->validationErrorCount() == 0);
}

TEST_CASE("OPT D5: a partial frame holds a command against the damage rect of the one before it, and against no more once one has all of it") {
  constexpr uint32_t W = 160, H = 160;
  Renderer& renderer = *gpu().renderer;
  std::vector<ClipRect> rects;
  for (int32_t y = 0; y < 4; ++y)
    for (int32_t x = 0; x < 4; ++x) rects.push_back({40 * x + 5, 40 * y + 5, 40 * x + 25, 40 * y + 25});
  DrawList dl;
  const auto build = [&](Rgba col) {  // as the tree paints: rect by rect, ten commands in each; one below them that reaches all
    dl.reset(W, H);
    dl.addRectFilled({0, 0, 160, 160}, rgba(20, 30, 40));
    for (const ClipRect& r : rects)
      for (int32_t k = 0; k < 10; ++k) {
        const Rect part{static_cast<float>(r.x0 + 2 * k), static_cast<float>(r.y0), static_cast<float>(r.x0 + 2 * k + 1), static_cast<float>(r.y1)};
        dl.pushClip(part);
        dl.addRectFilled(part, col);
        dl.popClip();
      }
  };
  auto partialTarget = makeTarget(W, H);
  auto fullTarget = makeTarget(W, H);
  const DrawLayer layer{&dl, kTransientLayer, 0};
  build(rgba(200, 0, 0));
  REQUIRE(partialTarget->draw(renderer, fullFrame({&layer, 1})).ok());
  build(rgba(0, 200, 100));
  REQUIRE(dl.commands().size() == 161);
  const Renderer::Stats before = renderer.stats();
  REQUIRE(partialTarget->draw(renderer, partialFrame({&layer, 1}, rects)).ok());
  const Renderer::Stats after = renderer.stats();
  CHECK(after.commands - before.commands == 161);
  CHECK(after.draws - before.draws == 16 + 160);
  CHECK(after.clipTests - before.clipTests == 16 + 16 * (10 + 1));  // (it was 161 * 16: the first in a rect looks at the last one's too)
  CHECK(after.vertices - before.vertices == dl.vertices().size());
  CHECK(after.indices - before.indices == dl.indices().size());
  REQUIRE(fullTarget->draw(renderer, fullFrame({&layer, 1})).ok());
  requireIdentical(readBack(*partialTarget), readBack(*fullTarget), "partial-damage-rect-order");
}

namespace {
double gFrameClock = 0.0;
}  // namespace

TEST_CASE("OPT D7: the frames' GPU buffers start again smaller once they were far too large for seconds, after a rest, and draw on") {
  auto r = Renderer::create(*gpu().ctx, OffscreenTarget::kFormat, 1);
  REQUIRE(r.ok());
  Renderer& renderer = **r;
  gFrameClock = 100.0;
  renderer.setClockForTest([]() noexcept { return gFrameClock; });
  auto target = makeTarget(16, 16);
  DrawList dl;
  const auto frame = [&](uint32_t quads, double after) {
    gFrameClock += after;
    dl.reset(16, 16);
    for (uint32_t i = 0; i < quads; ++i) dl.addRectFilled({0, 0, 4, 4}, rgba(10, 200, 30));
    REQUIRE(target->draw(renderer, dl, rgba(0, 0, 0)).ok());
  };
  constexpr VkDeviceSize MB = VkDeviceSize(1) << 20;
  frame(104'000, 0.0);  // 416k vertices, 624k indices
  CHECK(renderer.drawBufferBytes() == (8 + 4) * MB);
  for (int i = 0; i < 600; ++i) frame(3, 1.0 / 60.0);
  CHECK(renderer.drawBufferBytes() == (8 + 4) * MB);  // ten seconds, but of an animation
  frame(3, 1.0);
  CHECK(renderer.drawBufferBytes() == (4 + 4) * MB);
  const Image img = readBack(*target);
  CHECK(img.pixel(1, 1)[1] == 200);
  CHECK(img.pixel(8, 8)[1] == 0);
  frame(25'000, 1.0);  // an ordinary large frame fits
  frame(3, 10.0);
  CHECK(renderer.drawBufferBytes() == (4 + 4) * MB);
}

TEST_CASE("partial redraw: a playhead over a retained `lines` layer equals the full scene (100 random sequences)") {
  constexpr uint32_t W = kDefaultSceneWidth, H = kDefaultSceneHeight;
  Renderer& renderer = *gpu().renderer;
  const SceneTextures& tex = gpu().textures;
  auto partialTarget = makeTarget(W, H, 3);  // three frames in flight: each slot keeps its own retained copy
  auto fullTarget = makeTarget(W, H);
  DrawList staticLayer, overlay, full;
  staticLayer.reset(W, H);
  REQUIRE(buildSceneStatic(kPlayheadScene, staticLayer, tex));
  uint64_t version = 1;
  Rng rng(777);
  double t = 0.0;
  overlay.reset(W, H);
  REQUIRE(buildSceneOverlay(kPlayheadScene, overlay, tex, t));
  DrawLayer layers[2] = {{&staticLayer, 0, version}, {&overlay, kTransientLayer, 0}};
  REQUIRE(partialTarget->submit(renderer, fullFrame(layers)).ok());
  ClipRect last = playheadRect(W, H, t);
  const uint64_t retainedBefore = renderer.stats().retainedUploads;
  uint64_t frames = 0;
  for (int seq = 0; seq < 100; ++seq) {
    const int steps = 1 + rng.below(6);
    for (int s = 0; s < steps; ++s) {
      // Mostly small steps (a frame of playback), sometimes a jump (locate), sometimes no movement at all.
      t += rng.chance(15) ? rng.uni(0, 4) : rng.chance(10) ? 0.0 : rng.uni(0.002f, 0.03f);
      const ClipRect now = playheadRect(W, H, t);
      Damage dmg;
      if (!(now == last)) {
        dmg.addPixels(last);
        dmg.addPixels(now);
      }
      overlay.reset(W, H);
      buildSceneOverlay(kPlayheadScene, overlay, tex, t);
      REQUIRE(partialTarget->submit(renderer, partialFrame(layers, dmg.rects())).ok());
      last = now;
      ++frames;
    }
    REQUIRE(partialTarget->finish().ok());  // the renderer's frame slots are shared by both targets
    full.reset(W, H);
    REQUIRE(buildScene(kPlayheadScene, full, tex, t));
    const DrawLayer fl{&full, kTransientLayer, 0};
    REQUIRE(fullTarget->draw(renderer, fullFrame({&fl, 1})).ok());
    requireIdentical(readBack(*partialTarget), readBack(*fullTarget), "partial-playhead-seq" + std::to_string(seq));
  }
  // The static layer went to the GPU once per frame slot, never again while only the playhead moved.
  CHECK(renderer.stats().retainedUploads - retainedBefore <= 2);
  MESSAGE(frames << " partial playhead frames; retained uploads after the first frame: " << (renderer.stats().retainedUploads - retainedBefore));

  // A new static version is uploaded again (per slot) and drawn.
  staticLayer.reset(W, H);
  REQUIRE(buildScene("lines", staticLayer, tex, 1.25));  // a different static frame
  layers[0].version = ++version;
  const uint64_t before = renderer.stats().retainedUploads;
  for (int i = 0; i < 3; ++i) REQUIRE(partialTarget->submit(renderer, fullFrame(layers)).ok());
  CHECK(renderer.stats().retainedUploads - before == 3);
  REQUIRE(partialTarget->finish().ok());
  full.reset(W, H);
  buildScene("lines", full, tex, 1.25);
  buildSceneOverlay(kPlayheadScene, full, tex, t);
  const DrawLayer fl{&full, kTransientLayer, 0};
  REQUIRE(fullTarget->draw(renderer, fullFrame({&fl, 1})).ok());
  requireIdentical(readBack(*partialTarget), readBack(*fullTarget), "partial-playhead-newstatic");
  CHECK(gpu().ctx->validationErrorCount() == 0);
}

TEST_CASE("partial redraw: a 2 px playhead over `lines` shades <= 2 % of the pixels per frame") {
  constexpr uint32_t W = kDefaultSceneWidth, H = kDefaultSceneHeight;
  if (!gpu().ctx->pipelineStatistics() && gpu().ctx->timestampPeriodNs() == 0.0f) {
    MESSAGE("no pipeline statistics or timestamps on this device: not measurable");
    return;
  }
  Renderer& renderer = *gpu().renderer;
  const SceneTextures& tex = gpu().textures;
  auto target = makeTarget(W, H);
  REQUIRE(target->enableProfiling().ok());
  DrawList staticLayer, overlay, full;
  staticLayer.reset(W, H);
  buildSceneStatic(kPlayheadScene, staticLayer, tex);
  DrawLayer layers[2] = {{&staticLayer, 1, 1}, {&overlay, kTransientLayer, 0}};
  double t = 0.0;
  overlay.reset(W, H);
  buildSceneOverlay(kPlayheadScene, overlay, tex, t);
  REQUIRE(target->draw(renderer, fullFrame(layers)).ok());
  ClipRect last = playheadRect(W, H, t);
  std::vector<double> partialFrags, partialMs, fullFrags, fullMs, damage;
  for (int i = 0; i < 60; ++i) {
    t += 1.0 / 144.0;  // 144 Hz playback: the playhead moves ~1.4 px per frame
    const ClipRect now = playheadRect(W, H, t);
    Damage dmg;
    dmg.addPixels(last);
    dmg.addPixels(now);
    last = now;
    overlay.reset(W, H);
    buildSceneOverlay(kPlayheadScene, overlay, tex, t);
    REQUIRE(target->draw(renderer, partialFrame(layers, dmg.rects())).ok());
    auto st = target->lastFrameStats();
    REQUIRE(st.ok());
    if (st->hasFragments) partialFrags.push_back(static_cast<double>(st->fragments));
    if (st->hasTimes) partialMs.push_back(st->drawMs);
    damage.push_back(static_cast<double>(dmg.area()));
    // The same frame through the full path (rebuild everything into one transient list, clear, draw).
    full.reset(W, H);
    buildScene(kPlayheadScene, full, tex, t);
    const DrawLayer fl{&full, kTransientLayer, 0};
    REQUIRE(target->draw(renderer, fullFrame({&fl, 1})).ok());
    st = target->lastFrameStats();
    REQUIRE(st.ok());
    if (st->hasFragments) fullFrags.push_back(static_cast<double>(st->fragments));
    if (st->hasTimes) fullMs.push_back(st->drawMs);
  }
  auto median = [](std::vector<double> v) {
    std::sort(v.begin(), v.end());
    return v.empty() ? 0.0 : v[v.size() / 2];
  };
  const double pixels = static_cast<double>(W) * H;
  const double maxDamage = *std::max_element(damage.begin(), damage.end());
  MESSAGE("damage per frame: max " << maxDamage << " px = " << 100.0 * maxDamage / pixels << " % of the target");
  CHECK(maxDamage <= 0.02 * pixels);
  if (!partialFrags.empty()) {
    const double worst = *std::max_element(partialFrags.begin(), partialFrags.end());
    MESSAGE("fragment-shader invocations per frame: partial median " << median(partialFrags) << " (worst " << worst << " = "
                                                                      << 100.0 * worst / pixels << " % of the pixels), full median "
                                                                      << median(fullFrags) << " (" << 100.0 * median(fullFrags) / pixels << " %)");
    CHECK(worst <= 0.02 * pixels);
  }
  if (!partialMs.empty())
    MESSAGE("GPU draw time (back to back): partial median " << median(partialMs) << " ms, full median " << median(fullMs) << " ms");
  CHECK(gpu().ctx->validationErrorCount() == 0);
}

// PL.1: lights go over the picture that is shown and never into the one that is kept.
TEST_CASE("lights (PL.1): over the finished picture in the frame that brings them, with and without damage; the next frame without is as if they had not been") {
  constexpr uint32_t W = 96, H = 64;
  auto lit = makeTarget(W, H, 2), plain = makeTarget(W, H, 2);
  DrawList ground, patch, light, none;
  for (DrawList* dl : {&ground, &patch, &light, &none}) dl->reset(W, H);
  ground.addRectFilled({0, 0, 96, 64}, rgba(40, 60, 80));
  patch.addRectFilled({10, 10, 30, 30}, rgba(200, 40, 40));
  light.setBlend(BlendMode::Additive);
  light.addRectFilled({20, 20, 60, 40}, rgba(100, 100, 100));
  const DrawLayer g{&ground, kTransientLayer, 0}, p{&patch, kTransientLayer, 0}, n{&none, kTransientLayer, 0};
  const ClipRect hurt{10, 10, 30, 30};
  const auto both = [&](FrameDesc f, const DrawList* lights) {
    REQUIRE(plain->draw(*gpu().renderer, f).ok());
    f.lights = lights;
    REQUIRE(lit->draw(*gpu().renderer, f).ok());
  };
  const auto at = [](const Image& im, uint32_t x, uint32_t y) { return std::array<int, 3>{im.rgba[4 * (y * im.width + x)], im.rgba[4 * (y * im.width + x) + 1], im.rgba[4 * (y * im.width + x) + 2]}; };
  using C = std::array<int, 3>;
  both(fullFrame({&g, 1}), &light);
  Image a = readBack(*lit);
  CHECK(at(a, 5, 5) == C{40, 60, 80});
  CHECK(at(a, 50, 30) == C{140, 160, 180});
  both(partialFrame({&n, 1}, {}), &light);  // nothing painted: the same light once, not twice
  requireIdentical(readBack(*lit), a, "lights-again");
  both(partialFrame({&p, 1}, {&hurt, 1}), &light);
  CHECK(at(readBack(*lit), 25, 25) == C{255, 140, 140});
  both(partialFrame({&n, 1}, {}), &none);  // an empty list: none
  requireIdentical(readBack(*lit), readBack(*plain), "lights-gone");
  CHECK(at(readBack(*lit), 25, 25) == C{200, 40, 40});
  CHECK(gpu().ctx->validationErrorCount() == 0);
}

namespace {
struct Glow : Widget {
  using Widget::Widget;
  int painted = 0;
  std::vector<IRect> parts;
  void paint(PaintContext&) override { ++painted; }
  void paintLights(PaintContext& ctx) override {
    parts.push_back(ctx.clip);
    ctx.dl.addRectFilled(rect().toRect(), rgba(80, 80, 80));
  }
};
}  // namespace

TEST_CASE("lights (PL.1): a widget's are drawn without it being painted, only where nothing lies over it, and not when it is hidden or gone") {
  TestDriver d(400, 300);
  Widget& root = d.setRoot<Widget>();
  root.setLayout(LayoutKind::Stack);
  Glow& glow = root.add<Glow>("glow");
  OverlayLayer& layer = root.add<OverlayLayer>("overlay");
  d.tree().layoutNow();
  d.step();
  const auto drawn = [&] {
    glow.parts.clear();
    DrawList dl;
    dl.reset(400, 300);
    return d.tree().paintLights(dl, *d.tree().resources(), 0.0);
  };
  const auto area = [&] {
    int64_t a = 0;
    for (const IRect& r : glow.parts) a += int64_t{r.w} * r.h;
    return a;
  };
  CHECK_FALSE(drawn());  // not asked for
  glow.setLights(true);
  CHECK(d.tree().needsPaint());
  d.step();
  const int painted = glow.painted;
  CHECK(drawn());
  CHECK(area() == 400 * 300);
  d.tree().lightsChanged();
  CHECK(d.tree().needsPaint());               // a frame is due …
  CHECK(d.tree().damage().rects().empty());   // … and nothing is painted for it
  CHECK_FALSE(d.tree().damage().full());
  d.step();
  CHECK_FALSE(d.tree().needsPaint());
  CHECK(glow.painted <= painted + 1);  // (the driver's own step paints all)
  // A window over it: not under that, and the layer it stands in hides nothing.
  auto w = std::make_unique<FloatingWindow>("w", "w", 60.0f, 40.0f);
  w->setGeometry({100.0f, 50.0f, 120.0f, 100.0f});
  FloatingWindow& win = static_cast<FloatingWindow&>(layer.open(std::move(w), FloatingWindow::floatingOptions({100.0f, 50.0f, 120.0f, 100.0f}, 1.0f)));
  d.step();
  CHECK(drawn());
  CHECK(area() == 400 * 300 - int64_t{win.rect().w} * win.rect().h);
  for (const IRect& r : glow.parts) CHECK(intersect(r, win.rect()).empty());
  win.setFilled(true);
  d.step();
  CHECK_FALSE(drawn());
  layer.close(win);
  d.step();
  CHECK(drawn());
  glow.setVisible(false);
  CHECK_FALSE(drawn());
  glow.setVisible(true);
  d.tree().layoutNow();
  CHECK(drawn());
  const std::unique_ptr<Widget> gone = root.removeChild(glow);
  CHECK_FALSE(drawn());
}

TEST_CASE("partial redraw: a partial frame needs a previous frame; an empty damage list changes nothing") {
  Renderer& renderer = *gpu().renderer;
  auto target = makeTarget(64, 32);
  DrawList dl;
  dl.reset(64, 32);
  dl.addRectFilled({0, 0, 64, 32}, rgba(200, 10, 10));
  const DrawLayer layer{&dl, kTransientLayer, 0};
  const ClipRect r{4, 4, 8, 8};
  CHECK_FALSE(target->draw(renderer, partialFrame({&layer, 1}, {&r, 1})).ok());
  REQUIRE(target->draw(renderer, fullFrame({&layer, 1})).ok());
  const Image before = readBack(*target);
  dl.reset(64, 32);
  dl.addRectFilled({0, 0, 64, 32}, rgba(10, 200, 10));
  REQUIRE(target->draw(renderer, partialFrame({&layer, 1}, {})).ok());
  requireIdentical(readBack(*target), before, "partial-empty");
  // Only the damaged pixels take the new colour; damage outside the target is clipped away.
  const ClipRect rs[2] = {{4, 4, 8, 8}, {60, 28, 90, 90}};
  REQUIRE(target->draw(renderer, partialFrame({&layer, 1}, rs)).ok());
  const Image after = readBack(*target);
  CHECK(after.pixel(5, 5)[1] == 200);
  CHECK(after.pixel(63, 31)[1] == 200);
  CHECK(after.pixel(8, 8)[0] == 200);
  CHECK(after.pixel(59, 31)[0] == 200);
}

namespace {

// A widget that paints only inside its rect (the partial-redraw contract): a fill, an AA inset, an additive
// glow and a label, all under its own clip.
class Box : public Widget {
public:
  Box(std::string name, Rgba col, std::string label = {}) : Widget(std::move(name)), col_(col), label_(std::move(label)) {}
  void setColor(Rgba c) {
    col_ = c;
    markDirty();
  }
  void paint(PaintContext& ctx) override {
    const Rect r = rect().toRect();
    ctx.dl.pushClip(r);
    ctx.dl.addRectFilled(r, col_);
    ctx.dl.addRoundedRectFilled({r.x0 + 3.5f, r.y0 + 2.5f, r.x1 - 3.5f, r.y1 - 2.5f}, 4.0f, withAlpha(rgba(255, 255, 255), 40));
    ctx.dl.setBlend(BlendMode::Additive);
    ctx.dl.addBlob({r.x1 - 6.0f, r.y0 + 6.0f}, 9.0f, withAlpha(col_, 120));
    ctx.dl.setBlend(BlendMode::Alpha);
    if (!label_.empty() && ctx.res.text && ctx.res.fonts)
      ctx.res.text->draw(ctx.dl, ctx.res.fonts->body, {r.x0 + 6.0f, r.y0 + 15.0f}, label_, rgba(240, 240, 245));
    ctx.dl.popClip();
  }

private:
  Rgba col_;
  std::string label_;
};

// A box with a drop shadow outside its rect (like T3.2's popups), declared with setVisualOverflow.
class ShadowBox : public Box {
public:
  using Box::Box;
  explicit ShadowBox(std::string name, Rgba col) : Box(std::move(name), col) { setVisualOverflow({1, 1, 1, 3}); }
  void paint(PaintContext& ctx) override {
    const Rect r = rect().toRect();
    ctx.dl.addRoundedRectFilled({r.x0 - 1.0f, r.y0 + 1.0f, r.x1 + 1.0f, r.y1 + 3.0f}, 3.0f, rgba(0, 0, 0, 110));
    Box::paint(ctx);
  }
};

// Virtualised content: a large grid that paints only the cells inside PaintContext::clip.
class Grid : public Widget {
public:
  explicit Grid(std::string name) : Widget(std::move(name)) {}
  ISize contentExtent(ISize) const override { return {40 * kCell, 60 * kCell}; }
  void setSeed(uint32_t s) {
    seed_ = s;
    markDirty();
  }
  void paint(PaintContext& ctx) override {
    const IRect r = rect();
    const IRect vis = intersect(r, ctx.clip);
    if (vis.empty()) return;
    ctx.dl.pushClip(vis.toRect());
    const int32_t c0 = (vis.x - r.x) / kCell, c1 = (vis.right() - 1 - r.x) / kCell;
    const int32_t r0 = (vis.y - r.y) / kCell, r1 = (vis.bottom() - 1 - r.y) / kCell;
    for (int32_t row = r0; row <= r1; ++row)
      for (int32_t col = c0; col <= c1; ++col) {
        const uint32_t h = (static_cast<uint32_t>(row) * 73856093u) ^ (static_cast<uint32_t>(col) * 19349663u) ^ seed_;
        const float x = static_cast<float>(r.x + col * kCell), y = static_cast<float>(r.y + row * kCell);
        ctx.dl.addRoundedRectFilled({x + 1.5f, y + 1.5f, x + kCell - 1.5f, y + kCell - 1.5f}, 3.0f,
                                    rgba(40 + (h & 127), 40 + ((h >> 8) & 127), 60 + ((h >> 16) & 127)));
      }
    ctx.dl.popClip();
  }

private:
  static constexpr int32_t kCell = 18;
  uint32_t seed_ = 1;
};

}  // namespace

namespace {
// Its children at fixed rects, from its own top left.
class At final : public Widget {
public:
  At() { setLayout(LayoutKind::Custom); }
  std::vector<IRect> places;
  void arrange(LayoutPass& pass) override {
    for (size_t i = 0; i < childCount(); ++i) {
      const IRect& r = places[i];
      pass.place(child(i), {rect().x + r.x, rect().y + r.y, r.w, r.h});
    }
  }
};
}  // namespace

TEST_CASE("AQ.9: the part of a widget that is on screen: clipped by the ancestors that clip and by the window, nothing while "
          "it is hidden or the window shows no frames; damagePart damages that part") {
  TestDriver d(300, 200);
  UiTree& tree = d.tree();
  At& root = d.setRoot<At>();
  At& view = root.add<At>();
  root.places = {{50, 20, 100, 80}};
  view.setClipChildren(true);
  Widget& w = view.add<Widget>();
  view.places = {{-30, 10, 200, 40}};
  tree.layoutNow();
  REQUIRE(w.rect() == IRect{20, 30, 200, 40});
  CHECK(tree.shownPart(w, w.rect()) == IRect{50, 30, 100, 40});
  const auto damaged = [&](const IRect& r) {
    tree.damage().clear();
    tree.damagePart(w, r);
    return tree.damage().area();
  };
  CHECK(damaged(w.rect()) == 100 * 40);
  CHECK(damaged({0, 35, 60, 10}) == 10 * 10);  // (what is left of the view is not shown)
  CHECK(damaged({160, 35, 20, 10}) == 0);
  // Not clipped by a parent that does not clip, but by the window.
  view.setClipChildren(false);
  root.places = {{150, 20, 100, 80}};
  root.invalidateLayout();
  tree.layoutNow();
  REQUIRE(w.rect() == IRect{120, 30, 200, 40});
  CHECK(tree.shownPart(w, w.rect()) == IRect{120, 30, 180, 40});
  // Hidden, by itself or by an ancestor (its own flag still says visible).
  view.setVisible(false);
  tree.layoutNow();
  CHECK(w.visible());
  CHECK(tree.shownPart(w, {120, 30, 180, 40}).empty());
  CHECK(damaged({120, 30, 180, 40}) == 0);
  view.setVisible(true);
  tree.layoutNow();
  CHECK_FALSE(tree.shownPart(w, w.rect()).empty());
  // A window that shows no frames (minimised): nothing is on screen, nothing is damaged; all of it once it is back.
  tree.damage().clear();
  tree.setPresented(false);
  CHECK(tree.shownPart(w, w.rect()).empty());
  w.markDirty();
  CHECK_FALSE(tree.damage().needsFrame());
  tree.setPresented(true);
  CHECK(tree.damage().full());
  CHECK_FALSE(tree.shownPart(w, w.rect()).empty());
}

TEST_CASE("AU1225: under a floating window that lies over all of it a widget is not on screen: no damage, not painted; uncovered it is "
          "painted, however that came about") {
  TestDriver d(300, 200);
  REQUIRE(d.enableGpu().ok());
  UiTree& tree = d.tree();
  Widget& root = d.setRoot<Widget>();
  root.setLayout(LayoutKind::Stack);
  At& view = root.add<At>();
  Glow& w = view.add<Glow>("w");
  Glow& corner = view.add<Glow>("corner");
  view.places = {{120, 80, 40, 20}, {100, 60, 2, 2}};
  OverlayLayer& layer = root.add<OverlayLayer>("overlay");
  const auto open = [&](const char* name, FloatingWindow::Geometry g) -> FloatingWindow& {
    auto win = std::make_unique<FloatingWindow>(name, name, 40.0f, 40.0f);
    win->setGeometry(g);
    return static_cast<FloatingWindow&>(layer.open(std::move(win), FloatingWindow::floatingOptions(g, 1.0f)));
  };
  d.step();
  const auto damaged = [&](Widget& x) {
    tree.damage().clear();
    x.markDirty();
    return tree.damage().needsFrame();
  };
  CHECK(damaged(w));

  FloatingWindow& a = open("a", {100.0f, 60.0f, 100.0f, 100.0f});
  d.step();
  REQUIRE(a.rect() == IRect{100, 60, 100, 100});
  CHECK(tree.shownPart(w, w.rect()).empty());
  CHECK_FALSE(damaged(w));
  CHECK(damaged(corner));                                                // its corner is round
  CHECK(tree.shownPart(w, {90, 80, 40, 20}) == IRect{90, 80, 40, 20});  // it reaches out: all of the part
  CHECK(damaged(a.closeButton()));                                       // what is in the window is seen
  CHECK(damaged(a));

  // The window alone is painted, not what lies under it.
  d.step();
  int painted = w.painted;
  a.markDirty();
  tree.damage().clear();
  tree.damagePart(a, w.rect());
  REQUIRE(d.step());
  CHECK(w.painted == painted);

  const auto uncovered = [&](auto&& by) {
    d.step();
    REQUIRE(tree.shownPart(w, w.rect()).empty());
    w.markDirty();
    REQUIRE_FALSE(tree.damage().needsFrame());
    painted = w.painted;
    by();
    REQUIRE(d.step());
    CHECK(w.painted > painted);
    CHECK_FALSE(tree.shownPart(w, w.rect()).empty());
  };
  uncovered([&] { a.setGeometry({180.0f, 60.0f, 100.0f, 100.0f}); });  // moved
  a.setFilled(true);
  uncovered([&] { a.setFilled(false); });  // as large as the layer, and back
  a.setGeometry({100.0f, 60.0f, 100.0f, 100.0f});
  uncovered([&] { a.setVisible(false); });
  a.setVisible(true);
  uncovered([&] { layer.close(a); });

  // Filled: up to the corners. Two of them: the upper one is seen, raised the other.
  FloatingWindow& b = open("b", {10.0f, 10.0f, 60.0f, 60.0f});
  FloatingWindow& c = open("c", {20.0f, 20.0f, 60.0f, 60.0f});
  d.step();
  b.setFilled(true);
  d.step();
  CHECK_FALSE(damaged(corner));
  CHECK_FALSE(damaged(view));
  CHECK_FALSE(damaged(c));
  CHECK(damaged(b));
  tree.damage().clear();
  layer.raise(c);
  CHECK(tree.damage().needsFrame());
  CHECK(damaged(c));
  c.setFilled(true);
  d.step();
  CHECK_FALSE(damaged(b));
  // A child that goes down under what it hid: that is painted.
  tree.damage().clear();
  layer.moveChild(c, 0);
  CHECK(tree.damage().needsFrame());

  // A menu hides nothing: it does not count.
  layer.closeAll();
  d.step();
  auto p = std::make_unique<Popover>("p");
  p->setWidth(Length::fixed(200)).setHeight(Length::fixed(150));
  OverlayOptions o;
  o.anchor = {60, 30, 0, 0};
  o.placement = Placement::Free;
  layer.open(std::move(p), o);
  d.step();
  CHECK(damaged(w));
}

TEST_CASE("lights (PL.1, AU1225): not over the widget's own children") {
  TestDriver d(400, 300);
  At& root = d.setRoot<At>();
  Glow& glow = root.add<Glow>("glow");
  glow.setLayout(LayoutKind::Stack);
  root.places = {{0, 0, 400, 300}};
  Widget& field = glow.add<Widget>("field");
  field.setWidth(Length::fixed(50)).setHeight(Length::fixed(20));
  d.step();
  REQUIRE(field.rect().w == 50);
  REQUIRE(field.rect().h == 20);
  glow.setLights(true);
  DrawList dl;
  dl.reset(400, 300);
  CHECK(d.tree().paintLights(dl, d.resources(), 0.0));
  int64_t area = 0;
  for (const IRect& r : glow.parts) {
    area += int64_t{r.w} * r.h;
    CHECK(intersect(r, field.rect()).empty());
  }
  CHECK(area == 400 * 300 - 50 * 20);
}

TEST_CASE("partial redraw: a widget tree painted with the damage as clip equals a full repaint (100 random sequences)") {
  constexpr uint32_t W = 480, H = 320;
  Renderer& renderer = *gpu().renderer;
  const SceneTextures& tex = gpu().textures;
  PaintResources res;
  res.text = tex.text.get();
  res.fonts = &tex.fonts;

  UiTree tree;
  tree.setViewport(W, H);
  Widget& root = tree.emplaceRoot<Widget>();
  root.setLayout(LayoutKind::Column).setGap(2);
  Widget& header = root.add<Widget>("header");
  header.setLayout(LayoutKind::Row).setHeight(Length::fixed(26)).setGap(2);
  std::vector<Box*> boxes;
  for (int i = 0; i < 6; ++i)
    boxes.push_back(&header.add<Box>("h" + std::to_string(i), rgba(60 + 20 * i, 70, 90), i % 2 ? "Track" : ""));
  for (int i = 0; i < 2; ++i) boxes.push_back(&header.add<ShadowBox>("s" + std::to_string(i), rgba(120, 90, 160)));
  for (Box* b : boxes) b->setWidth(Length::fixed(60));
  auto& split = root.add<Splitter>("split", Splitter::Axis::Horizontal, 160.0f);
  split.setLimits(40, 400, 40);
  Widget& left = split.add<Widget>("left");
  left.setLayout(LayoutKind::Column).setGap(1);
  for (int i = 0; i < 8; ++i) {
    Box& b = left.add<Box>("l" + std::to_string(i), rgba(90, 50 + 15 * i, 70), "Device " + std::to_string(i));
    b.setHeight(Length::fixed(22));
    boxes.push_back(&b);
  }
  auto& scroll = split.add<ScrollView>("scroll");
  Grid& grid = scroll.add<Grid>("grid");
  Widget& footer = root.add<Widget>("footer");
  footer.setLayout(LayoutKind::Row).setHeight(Length::fixed(24));
  for (int i = 0; i < 4; ++i) boxes.push_back(&footer.add<Box>("f" + std::to_string(i), rgba(50, 60 + 25 * i, 60), "Clip"));

  auto partialTarget = makeTarget(W, H);
  auto fullTarget = makeTarget(W, H);
  DrawList dl;
  const DrawLayer layer{&dl, kTransientLayer, 0};
  double now = 0.0;
  // First frame: full.
  tree.update(now);
  tex.text->beginFrame();
  dl.reset(W, H);
  tree.paint(dl, res, now);
  REQUIRE(partialTarget->draw(renderer, fullFrame({&layer, 1})).ok());

  Rng rng(4242);
  uint64_t frames = 0, fullFrames = 0, painted = 0, paintedFull = 0;
  for (int seq = 0; seq < 100; ++seq) {
    const int steps = 1 + rng.below(6);
    for (int s = 0; s < steps; ++s) {
      const int changes = 1 + rng.below(3);
      for (int c = 0; c < changes; ++c) {
        Box& b = *boxes[static_cast<size_t>(rng.below(static_cast<int>(boxes.size())))];
        switch (rng.below(6)) {
          case 0: b.setColor(rgba(static_cast<uint32_t>(rng.below(256)), static_cast<uint32_t>(rng.below(256)), 90)); break;
          case 1: b.setVisible(!b.visible()); break;
          case 2:
            if (b.parent() == &left) {
              b.setHeight(Length::fixed(static_cast<float>(14 + rng.below(24))));
            } else {
              b.setWidth(Length::fixed(static_cast<float>(30 + rng.below(80))));
            }
            break;
          case 3: split.setPosition(static_cast<float>(60 + rng.below(300))); break;
          case 4: scroll.scrollTo(rng.below(600), rng.below(900)); break;
          default: grid.setSeed(rng.next()); break;
        }
      }
      now += 1.0 / 144.0;
      tree.update(now);  // layout: moved widgets damage their old and new rects
      tex.text->beginFrame();
      dl.reset(W, H);
      const Damage& d = tree.damage();
      if (!d.needsFrame()) continue;
      if (d.full()) {
        tree.paint(dl, res, now);
        REQUIRE(partialTarget->draw(renderer, fullFrame({&layer, 1})).ok());
        ++fullFrames;
        continue;
      }
      ClipRect rects[Damage::kMaxRects];
      uint32_t n = 0;
      ClipRect box{INT32_MAX, INT32_MAX, INT32_MIN, INT32_MIN};
      for (const ClipRect& r : d.rects()) {
        rects[n++] = r;
        box = Damage::unite(box, r);
      }
      // Odd sequences paint once per damage rect (the window loop since T3.x-fix-paint), even ones the rects'
      // bounding box (the single-region overload): both must equal a full repaint.
      if (seq % 2) {
        IRect regions[Damage::kMaxRects];
        int64_t area = 0;
        const uint32_t m = tree.damageRects(regions, area);
        REQUIRE(m == n);
        tree.paint(dl, res, now, std::span<const IRect>(regions, m));
      } else {
        tree.paint(dl, res, now, {box.x0, box.y0, box.x1 - box.x0, box.y1 - box.y0});
      }
      painted += tree.stats().widgetsPainted;
      REQUIRE(partialTarget->draw(renderer, partialFrame({&layer, 1}, {rects, n})).ok());
      ++frames;
    }
    // Reference: a full repaint of the final state on a fresh clear.
    tex.text->beginFrame();
    dl.reset(W, H);
    tree.paint(dl, res, now);
    paintedFull += tree.stats().widgetsPainted;
    REQUIRE(fullTarget->draw(renderer, fullFrame({&layer, 1})).ok());
    requireIdentical(readBack(*partialTarget), readBack(*fullTarget), "partial-widgets-seq" + std::to_string(seq));
  }
  REQUIRE(frames > 0);
  MESSAGE(frames << " partial frames (" << fullFrames << " full), widgets painted per partial frame "
                 << static_cast<double>(painted) / static_cast<double>(frames) << " vs " << static_cast<double>(paintedFull) / 100.0
                 << " in a full repaint");
  CHECK(gpu().ctx->validationErrorCount() == 0);
}

TEST_CASE("partial redraw: the T3.2 control gallery under random input equals a full repaint (100 random sequences)") {
  uint32_t W = 0, H = 0;
  sceneDefaultSize("widgets", W, H);
  Renderer& renderer = *gpu().renderer;
  const SceneTextures& tex = gpu().textures;
  const PaintResources res = paintResources(tex);
  UiTree tree;
  tree.setViewport(W, H, tex.scale);
  tree.setResources(&res);
  buildWidgetsGallery(tree);  // opens a context menu + submenu, a popover and a tooltip (drop shadows)

  auto partialTarget = makeTarget(W, H);
  auto fullTarget = makeTarget(W, H);
  DrawList dl;
  const DrawLayer layer{&dl, kTransientLayer, 0};
  double now = 0.0;
  tree.update(now);
  tex.text->beginFrame();
  dl.reset(W, H);
  tree.paint(dl, res, now);
  REQUIRE(partialTarget->draw(renderer, fullFrame({&layer, 1})).ok());

  Rng rng(2026);
  auto pointer = [&](PointerType type, Vec2 p, PointerButton b = PointerButton::None) {
    PointerEvent e;
    e.type = type;
    e.pos = p;
    e.button = b;
    e.clickCount = b == PointerButton::None ? 0 : 1;
    if (type == PointerType::Wheel) e.wheel = {0, rng.chance(50) ? 1.0f : -1.0f};
    tree.dispatchPointer(e);
  };
  auto key = [&](Key k) {
    KeyEvent e;
    e.key = k;
    tree.dispatchKey(e);
    e.down = false;
    tree.dispatchKey(e);
  };
  const Key keys[] = {key::kTab, key::kEscape, key::kUp, key::kDown, key::kLeft, key::kRight, key::kReturn, key::kSpace};
  uint64_t frames = 0, fullFrames = 0, events = 0;
  for (int seq = 0; seq < 100; ++seq) {
    const int steps = 1 + rng.below(6);
    for (int s = 0; s < steps; ++s) {
      const int n = 1 + rng.below(3);
      for (int i = 0; i < n; ++i, ++events) {
        const Vec2 p{rng.uni(0, static_cast<float>(W)), rng.uni(0, static_cast<float>(H))};
        switch (rng.below(7)) {
          case 0:
          case 1: pointer(PointerType::Move, p); break;
          case 2:
            pointer(PointerType::Move, p);
            pointer(PointerType::Down, p, PointerButton::Left);
            pointer(PointerType::Up, p, PointerButton::Left);
            break;
          case 3: {  // drag (faders, knobs, scrollbars, drag boxes)
            pointer(PointerType::Move, p);
            pointer(PointerType::Down, p, PointerButton::Left);
            const Vec2 q{p.x + rng.uni(-60, 60), p.y + rng.uni(-60, 60)};
            pointer(PointerType::Move, q);
            pointer(PointerType::Up, q, PointerButton::Left);
            break;
          }
          case 4: pointer(PointerType::Wheel, p); break;
          case 5:
            pointer(PointerType::Down, p, PointerButton::Right);
            pointer(PointerType::Up, p, PointerButton::Right);
            break;
          default: key(keys[rng.below(static_cast<int>(std::size(keys)))]); break;
        }
      }
      // Sometimes long enough for hover tooltips and caret blinks to fire.
      now += rng.chance(25) ? static_cast<double>(rng.uni(0.3f, 1.2f)) : 1.0 / 144.0;
      tree.update(now);
      if (!tree.needsPaint()) continue;
      tex.text->beginFrame();
      dl.reset(W, H);
      const Damage& d = tree.damage();
      if (d.full()) {
        tree.paint(dl, res, now);
        REQUIRE(partialTarget->draw(renderer, fullFrame({&layer, 1})).ok());
        ++fullFrames;
        continue;
      }
      ClipRect rects[Damage::kMaxRects];
      uint32_t nr = 0;
      ClipRect box{INT32_MAX, INT32_MAX, INT32_MIN, INT32_MIN};
      for (const ClipRect& r : d.rects()) {
        rects[nr++] = r;
        box = Damage::unite(box, r);
      }
      if (seq % 2) {  // per damage rect (the window loop), else the bounding box
        IRect regions[Damage::kMaxRects];
        int64_t area = 0;
        const uint32_t m = tree.damageRects(regions, area);
        tree.paint(dl, res, now, std::span<const IRect>(regions, m));
      } else {
        tree.paint(dl, res, now, {box.x0, box.y0, box.x1 - box.x0, box.y1 - box.y0});
      }
      REQUIRE(partialTarget->draw(renderer, partialFrame({&layer, 1}, {rects, nr})).ok());
      ++frames;
    }
    tex.text->beginFrame();
    dl.reset(W, H);
    tree.paint(dl, res, now);
    REQUIRE(fullTarget->draw(renderer, fullFrame({&layer, 1})).ok());
    requireIdentical(readBack(*partialTarget), readBack(*fullTarget), "partial-gallery-seq" + std::to_string(seq));
  }
  MESSAGE(events << " random input events, " << frames << " partial frames, " << fullFrames << " full");
  CHECK(frames > 0);
  CHECK(gpu().ctx->validationErrorCount() == 0);
}
