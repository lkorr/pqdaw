// LOD.1: pictures through the real renderer (offscreen, validation layer on where it is installed): what a page shows against a CPU reference,
// slots, moves, refreshes, frames in flight, light, and what it costs when nobody asks.
#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <memory>
#include <vector>

#include "picture_gpu.h"
#include "pq/ui/face_painter.h"
#include "pq/ui/gpu.h"
#include "pq/ui/image.h"
#include "pq/ui/lines.h"
#include "pq/ui/offscreen.h"
#include "pq/ui/picture_atlas.h"
#include "pq/ui/renderer.h"
#include "pq/ui/scene_textures.h"

using namespace pq;
using namespace pq::ui;
using Picture = PictureAtlas::Picture;

namespace {

constexpr Rgba kGround = rgba(40, 32, 22);

GpuContext& context() {
  static std::unique_ptr<GpuContext> ctx = [] {
    GpuOptions o;
    o.validation = true;  // used when the Khronos validation layer is installed
    auto c = GpuContext::create(o);
    REQUIRE_MESSAGE(c.ok(), (c.ok() ? "" : c.error().message));
    MESSAGE("GPU: " << (*c)->deviceName() << std::string((*c)->validationEnabled() ? " (validation on)" : " (no validation layer)"));
    return std::move(*c);
  }();
  return *ctx;
}
struct Rig {
  std::unique_ptr<Renderer> renderer;
  std::unique_ptr<OffscreenTarget> target;
  uint32_t w, h;
  DrawList dl;
  explicit Rig(uint32_t W, uint32_t H, uint32_t frames = 1) : w(W), h(H) {
    auto r = Renderer::create(context(), OffscreenTarget::kFormat, frames);
    REQUIRE_MESSAGE(r.ok(), (r.ok() ? "" : r.error().message));
    renderer = std::move(*r);
    auto t = OffscreenTarget::create(context(), W, H, frames);
    REQUIRE(t.ok());
    target = std::move(*t);
    begin();
  }
  PictureAtlas& atlas() { return *renderer->pictures(); }
  void begin() { dl.reset(w, h), dl.setBlend(BlendMode::Premultiplied); }
  void frame(Rgba clear = kGround) {
    REQUIRE(target->draw(*renderer, dl, clear).ok());
    begin();
  }
  Image read() {
    auto i = target->read();
    REQUIRE(i.ok());
    return std::move(*i);
  }
  // [0, pw) x [0, ph) in texels of the picture's own size, drawn over `r`.
  void quad(Picture p, const Rect& r, float pw, float ph) {
    REQUIRE(atlas().valid(p));
    const PictureAtlas::Slot& s = atlas().slot(p);
    const float k = atlas().uvScale(), x = static_cast<float>(s.x), y = static_cast<float>(s.y);
    dl.addImage(picturePageTexture(s.page), r, {x * k, y * k}, {(x + pw) * k, (y + ph) * k});
  }
};
DrawList solid(float w, float h, Rgba c) {
  DrawList d;
  d.reset(2048, 2048);
  d.addRectFilled({0, 0, w, h}, c);
  return d;
}
bool near(const uint8_t* p, Rgba c, int tol) {
  auto d = [](int a, int b) { return a > b ? a - b : b - a; };
  return d(p[0], redOf(c)) <= tol && d(p[1], greenOf(c)) <= tol && d(p[2], blueOf(c)) <= tol;
}
test::Pic toPic(const Image& i) {
  test::Pic p(static_cast<int>(i.width), static_cast<int>(i.height));
  for (int y = 0; y < p.h; ++y)
    for (int x = 0; x < p.w; ++x)
      for (int k = 0; k < 4; ++k) p.at(x, y).v[k] = i.pixel(static_cast<uint32_t>(x), static_cast<uint32_t>(y))[k];
  return p;
}
uint32_t validationErrors() { return context().validationErrorCount(); }

}  // namespace

TEST_CASE("pictures: a renderer nobody asks for a picture makes nothing for them") {
  Rig g(32, 32, 2);
  for (int i = 0; i < 4; ++i) g.dl.addRectFilled({2, 2, 9, 9}, rgba(255, 0, 0)), g.frame();
  CHECK(g.renderer->picturesGpuBytes() == 0);
  (void)g.atlas();  // the cache alone: still nothing on the GPU
  for (int i = 0; i < 4; ++i) g.frame();
  CHECK(g.renderer->picturesGpuBytes() == 0);
  CHECK(g.renderer->stats().pictureFrames == 0);
  // A page that has no image draws nothing (not the sprites every unknown id falls back to).
  g.dl.addImage(picturePageTexture(0), {0, 0, 32, 32}, {0, 0}, {1, 1});
  g.frame();
  const Image i = g.read();
  CHECK(near(i.pixel(16, 16), kGround, 0));
  static_assert(kFirstPictureTexture + kMaxPicturePages == kFirstTileTexture);
  static_assert(isPicturePageTexture(picturePageTexture(0)) && isPicturePageTexture(picturePageTexture(3)));
  static_assert(!isPicturePageTexture(kFirstTileTexture) && !isPicturePageTexture(kFirstPictureTexture - 1) && !isPicturePageTexture(kAtlasTexture));
}

TEST_CASE("pictures: a master drawn, halved and sampled at 1.0, 0.5, 0.25 and 0.12 is the CPU reference") {
  // The reference: the recording read back as the frame's own pipelines draw it on transparent black, halved by the mean of four in 8 bits,
  // sampled between two levels with the bias. Bounds, of 255, over the picture's pixels: 0.5 on average, 6 at the worst (a sampler may work with
  // 8 bits of fraction, or fewer between levels).
  constexpr uint32_t W = 400, H = 260;  // 200 x 130 units at 2 px
  Rig g(W, H);
  auto tex = createSceneTextures(*g.renderer);
  REQUIRE(tex.ok());
  DrawList rec;
  rec.reset(W, H);
  rec.addRoundedRectFilled({16, 16, W - 16, H - 16}, 8, rgba(14, 24, 32));
  rec.addRoundedRectStroke({16, 16, W - 16, H - 16}, 8, rgba(64, 80, 94), 2);
  FacePainter p(rec, {{0, 0}, 2.0f});
  p.setText(tex->text.get());
  p.text({60, 26}, "Frequency", 11, rgba(200, 200, 190));
  p.text({150, 26}, "1.00 kHz", 11, rgba(255, 190, 80));
  for (int i = 0; i < 5; ++i) rec.addArcStroke({60.0f + 64.0f * static_cast<float>(i), 200}, 20, 2.4f, 2.4f + static_cast<float>(i), rgba(255, 192, 80), 4);
  Vec2 q[64];
  for (int i = 0; i < 64; ++i) q[i] = {30.0f + 5.3f * static_cast<float>(i), 115.0f + 40.0f * std::sin(static_cast<float>(i) * 0.3f)};
  smoothPolyline(rec, q, 64, rgba(144, 240, 176, 200), 3);
  rec.addRectFilled({16, 100, 80, 101}, rgba(255, 255, 255, 128));

  g.dl.setBlend(BlendMode::Alpha);
  g.dl.appendTransformed(rec, {0, 0}, 1);
  g.frame(0);
  std::vector<test::Pic> chain{toPic(g.read())};
  // (Padded with transparent texels, as the slot's gutter is.)
  test::Pic padded(static_cast<int>(W) + 112, static_cast<int>(H) + 124);  // 512 x 384, the picture 32 in
  for (int y = 0; y < static_cast<int>(H); ++y)
    for (int x = 0; x < static_cast<int>(W); ++x) padded.at(x + 32, y + 32) = chain[0].at(x, y);
  chain[0] = std::move(padded);
  while (chain.size() < 6) chain.push_back(test::halve(chain.back()));

  Picture pic[4];
  const float scales[4] = {1.0f, 0.5f, 0.25f, 0.12f};
  for (uint32_t i = 0; i < 4; ++i) {  // each stored from the level it is first sampled at
    pic[i] = g.atlas().draw(rec, W, H, i);
    REQUIRE(g.atlas().valid(pic[i]));
  }
  for (uint32_t i = 0; i < 4; ++i) {
    const float s = scales[i], x0 = 10.3f, y0 = 7.6f, w = 200 * s, h = 130 * s, k = 1.0f / static_cast<float>(1u << i);
    g.quad(pic[i], {x0, y0, x0 + w, y0 + h}, W * k, H * k);
    g.frame();
    const Image got = g.read();
    double sum = 0, n = 0;
    float worst = 0;
    for (int y = 8; y < static_cast<int>(y0 + h); ++y)
      for (int x = 11; x < static_cast<int>(x0 + w); ++x) {
        const float u = (static_cast<float>(x) + 0.5f - x0) / s * 2 + 32, v = (static_cast<float>(y) + 0.5f - y0) / s * 2 + 32;
        const test::Px4 c = test::trilinear(chain, u, v, std::log2(2.0f / s) + kPictureBias);
        const float ground[3] = {40, 32, 22};
        for (int ch = 0; ch < 3; ++ch) {
          const float want = c.v[ch] + ground[ch] * (1 - c.v[3] / 255), d = std::abs(want - static_cast<float>(got.pixel(static_cast<uint32_t>(x), static_cast<uint32_t>(y))[ch]));
          sum += d, n += 1, worst = std::max(worst, d);
        }
      }
    MESSAGE("at " << s << ": mean " << sum / n << ", worst " << worst << " of 255");
    CHECK(sum / n < 0.5);
    CHECK(worst <= 6);
  }
  CHECK(g.renderer->stats().pictureFrames == 1);
  CHECK(g.renderer->stats().pictureStores == 4);
  CHECK(validationErrors() == 0);
}

TEST_CASE("pictures: slots do not bleed into each other at any level, nor what lay there before") {
  Rig g(256, 256);
  const Rgba colours[4] = {rgba(255, 0, 0), rgba(0, 255, 0), rgba(0, 0, 255), rgba(255, 255, 255)};
  std::vector<Picture> p;
  std::vector<std::pair<uint32_t, uint32_t>> size;
  // Two rounds: the second one lands in the room of the first, with other sizes and colours.
  for (uint32_t round = 0; round < 2; ++round) {
    for (Picture x : p) g.atlas().release(x);
    p.clear(), size.clear();
    g.frame();
    for (uint32_t i = 0; i < 60; ++i) {
      const uint32_t w = 40 + (i * 37 + round * 13) % 90, h = 24 + (i * 23 + round * 7) % 60;
      p.push_back(g.atlas().draw(solid(static_cast<float>(w), static_cast<float>(h), colours[(i + round) % 4]), w, h, 0));
      REQUIRE(g.atlas().valid(p.back()));
      size.emplace_back(w, h);
    }
    for (const float s : {1.0f, 0.5f, 0.25f, 0.125f}) {
      for (uint32_t i = 0; i < 60; i += 7) {
        const auto [w, h] = size[i];
        // The whole slot and its half of the gutter: only its own colour and the ground may show, in any mixture.
        const float gx = 4, W = static_cast<float>(w), H = static_cast<float>(h);
        const PictureAtlas::Slot at = g.atlas().slot(p[i]);
        const float k = g.atlas().uvScale(), x = static_cast<float>(at.x), y = static_cast<float>(at.y);
        g.dl.addImage(picturePageTexture(at.page), {20, 20, 20 + (W + 2 * gx) * s, 20 + (H + 2 * gx) * s}, {(x - gx) * k, (y - gx) * k}, {(x + W + gx) * k, (y + H + gx) * k});
        g.frame(0xFF000000u);
        const Image im = g.read();
        const Rgba c = colours[(i + round) % 4];
        int wrong = 0, seen = 0;
        for (uint32_t py = 20; py < 20 + static_cast<uint32_t>((H + 8) * s); ++py)
          for (uint32_t px = 20; px < 20 + static_cast<uint32_t>((W + 8) * s); ++px) {
            const uint8_t* q = im.pixel(px, py);
            for (int ch = 0; ch < 3; ++ch) wrong += (c >> (8 * ch) & 255) == 0 && q[ch] > 0;
            seen += std::max({q[0], q[1], q[2]}) > 200;
          }
        CAPTURE(s);
        CAPTURE(i);
        CHECK(wrong == 0);
        CHECK(seen > 0);
      }
    }
  }
  CHECK(g.atlas().pageCount() == 1);
  CHECK(validationErrors() == 0);
}

TEST_CASE("pictures: moved to a smaller slot by the GPU, a picture is what drawing it there gives") {
  Rig g(128, 128);
  DrawList rec;
  rec.reset(360, 260);
  for (int i = 0; i < 9; ++i) rec.addCircleFilled({20.0f + 40.0f * static_cast<float>(i), 30.0f + 25.0f * static_cast<float>(i)}, 6.0f + 3.0f * static_cast<float>(i), rgba(40 + 20 * i, 250 - 22 * i, 120, 255 - 15 * i));
  for (uint32_t by = 1; by < kPictureLevels; ++by) {
    const Picture whole = g.atlas().draw(rec, 360, 260, 0), direct = g.atlas().draw(rec, 360, 260, by);
    g.frame();
    const Picture moved = g.atlas().shrink(whole, by);
    REQUIRE(g.atlas().valid(moved));
    g.atlas().release(whole);
    // Taken in the same frame as others are drawn into free room, and shown in it.
    const Picture other = g.atlas().draw(solid(300, 200, rgba(255, 0, 255)), 300, 200, 0);
    REQUIRE(g.atlas().valid(other));
    for (uint32_t k = 0; k < kPictureLevels; ++k) {
      const float f = 1.0f / static_cast<float>(1u << by), s = f / static_cast<float>(1u << k) * 0.9f;
      Image im[2];
      int n = 0;
      for (const Picture p : {moved, direct}) {
        g.quad(p, {3.4f, 2.7f, 3.4f + 360 * s, 2.7f + 260 * s}, 360 * f, 260 * f);
        g.frame();
        im[n++] = g.read();
      }
      CAPTURE(by);
      CAPTURE(k);
      const ImageDiff d = compareImages(im[0], im[1], 1);  // (a halving more or less on the way: the same operations, so the same texels)
      CHECK(d.maxChannelDiff <= 1);
    }
    g.atlas().release(moved), g.atlas().release(direct), g.atlas().release(other);
    g.frame();
  }
  CHECK(g.renderer->stats().pictureMoves == 3);
  CHECK(validationErrors() == 0);
}

TEST_CASE("pictures: many refreshed in one frame and shown in the same one, with three frames in flight") {
  Rig g(256, 64, 3);
  std::vector<Picture> p(40);
  for (int f = 0; f < 60; ++f) {
    for (uint32_t i = 0; i < p.size(); ++i) {
      g.atlas().release(p[i]);
      const Rgba c = rgba(static_cast<int>((f * 4 + i) % 256), static_cast<int>((i * 6) % 256), 200);
      p[i] = g.atlas().draw(solid(96, 64, c), 96, 64, 2);
      REQUIRE(g.atlas().valid(p[i]));
      const float x = static_cast<float>(i % 20) * 12.0f, y = static_cast<float>(i / 20) * 12.0f;
      g.quad(p[i], {x, y, x + 10, y + 10}, 24, 16);
    }
    REQUIRE(g.target->submit(*g.renderer, g.dl, kGround).ok());  // (no wait: the next frame writes pages this one may still sample)
    g.begin();
    if (f % 7 != 6) continue;
    const Image im = g.read();
    for (uint32_t i = 0; i < p.size(); ++i) {
      CAPTURE(f);
      CAPTURE(i);
      CHECK(near(im.pixel(i % 20 * 12 + 5, i / 20 * 12 + 5), rgba(static_cast<int>((static_cast<uint32_t>(f) * 4 + i) % 256), static_cast<int>((i * 6) % 256), 200), 1));
    }
  }
  CHECK(g.renderer->stats().pictureStores == 60 * 40);
  CHECK(g.atlas().pageCount() == 1);
  // Idle: nothing recorded, nothing copied, and what is there stays.
  const Renderer::Stats before = g.renderer->stats();
  for (int f = 0; f < 10; ++f) g.quad(p[3], {0, 0, 20, 20}, 24, 16), g.frame();
  const Image im = g.read();
  CHECK(near(im.pixel(10, 10), rgba((59 * 4 + 3) % 256, 18, 200), 1));
  CHECK(g.renderer->stats().pictureFrames == before.pictureFrames);
  CHECK(g.renderer->stats().pictureBytesUploaded == before.pictureBytesUploaded);
  CHECK(validationErrors() == 0);
}

TEST_CASE("pictures: full pages give up the oldest, memory stays at the bound, large buffers go again") {
  Rig g(64, 64, 2);
  PictureAtlas& a = g.atlas();
  const uint32_t big = 1000;
  std::vector<Picture> p;
  const Rgba c[3] = {rgba(250, 10, 10), rgba(10, 250, 10), rgba(10, 10, 250)};
  int stale = 0;
  for (uint32_t i = 0; i < 30; ++i) {
    p.push_back(a.draw(solid(1000, 1000, c[i % 3]), big, big, 0));
    REQUIRE(a.valid(p.back()));
    g.quad(p.back(), {0, 0, 64, 64}, 1000, 1000);
    if (i > 4) g.quad(p[i - 4], {0, 0, 32, 64}, 1000, 1000);  // one from before, still there
    g.frame();
    const Image im = g.read();
    CHECK(near(im.pixel(48, 32), c[i % 3], 1));
    if (i > 4) CHECK(near(im.pixel(16, 32), c[(i - 4) % 3], 1));
  }
  for (const Picture x : p) stale += !a.valid(x);
  CHECK(stale >= 18);  // 4 to a page, 3 pages
  CHECK(a.pageCount() == 3);
  const VkDeviceSize bound = 4 * a.pageBytes() + (VkDeviceSize(8) << 20);  // 3 pages, the scratch (a page with all its levels), buffers, alignment
  CHECK(g.renderer->picturesGpuBytes() >= 3 * a.pageBytes());
  CHECK(g.renderer->picturesGpuBytes() <= bound);
  // One frame with a master of 3 MB of vertices; 700 frames later its buffers are gone.
  DrawList heavy;
  heavy.reset(2048, 2048);
  for (int i = 0; i < 40000; ++i) heavy.addRectFilled({0, 0, 8, 8}, c[1]);
  const VkDeviceSize idle = g.renderer->picturesGpuBytes();
  REQUIRE(a.valid(a.draw(heavy, 64, 64, 0)));
  g.frame();
  CHECK(g.renderer->picturesGpuBytes() > idle + (VkDeviceSize(3) << 20));
  for (int i = 0; i < 700; ++i) REQUIRE(g.target->submit(*g.renderer, g.dl, kGround).ok());
  CHECK(g.renderer->picturesGpuBytes() <= idle);
  CHECK(validationErrors() == 0);
}

TEST_CASE("pictures: light beyond the plate only adds, as it does without a picture") {
  Rig g(128, 128);
  DrawList rec;
  rec.reset(128, 128);
  rec.addRectFilled({32, 32, 96, 96}, rgba(20, 30, 40));
  rec.addRectFilled({40, 104, 88, 112}, rgba(200, 100, 50, 128));  // (half covering, light over it too)
  rec.setBlend(BlendMode::Additive);
  rec.addBlob({96, 96}, 30, rgba(120, 90, 30, 200));
  rec.setBlend(BlendMode::Alpha);
  g.dl.setBlend(BlendMode::Alpha);
  g.dl.appendTransformed(rec, {0, 0}, 1);
  g.frame();
  const Image want = g.read();
  const Picture p = g.atlas().draw(rec, 128, 128, 0);
  g.quad(p, {0, 0, 128, 128}, 128, 128);  // (1 : 1: level 0 alone, the bias goes below it)
  g.frame();
  const Image got = g.read();
  const ImageDiff d = compareImages(want, got, 2);
  MESSAGE("worst " << int(d.maxChannelDiff) << " of 255");
  CHECK(d.maxChannelDiff <= 2);
  CHECK(got.pixel(110, 100)[0] > 40 + 20);  // there is light on the ground
  CHECK(validationErrors() == 0);
}

TEST_CASE("pictures: a master may show textures of this frame and older pictures") {
  Rig g(64, 64);
  const Picture inner = g.atlas().draw(solid(64, 64, rgba(0, 200, 100)), 64, 64, 0);
  Image white;
  white.width = white.height = 4;
  white.rgba.assign(64, 255);
  auto old = g.renderer->createTexture(white, TextureFilter::Nearest);
  REQUIRE(old.ok());
  g.frame();
  auto tex = g.renderer->createTexture(white, TextureFilter::Nearest);  // (its texels go up with the same frame)
  REQUIRE(tex.ok());
  DrawList rec;
  rec.reset(128, 64);
  rec.addImage(*tex, {0, 0, 64, 32}, {0, 0}, {1, 1}, rgba(255, 0, 0));
  rec.addImage(*old, {0, 32, 64, 64}, {0, 0}, {1, 1}, rgba(0, 0, 255));
  rec.setBlend(BlendMode::Premultiplied);
  const PictureAtlas::Slot at = g.atlas().slot(inner);
  const float k = g.atlas().uvScale(), x = static_cast<float>(at.x), y = static_cast<float>(at.y);
  rec.addImage(picturePageTexture(at.page), {64, 0, 128, 64}, {x * k, y * k}, {(x + 64) * k, (y + 64) * k});
  const Picture outer = g.atlas().draw(rec, 128, 64, 1);
  g.quad(outer, {0, 0, 64, 32}, 64, 32);
  g.frame();
  const Image im = g.read();
  CHECK(near(im.pixel(16, 8), rgba(255, 0, 0), 1));
  CHECK(near(im.pixel(16, 24), rgba(0, 0, 255), 1));
  CHECK(near(im.pixel(48, 16), rgba(0, 200, 100), 1));
  // Kept, not looked up again: the textures may go once the frame is drawn.
  REQUIRE(g.renderer->destroyTexture(*tex).ok());
  REQUIRE(g.renderer->destroyTexture(*old).ok());
  for (int f = 0; f < 4; ++f) g.quad(outer, {0, 0, 64, 32}, 64, 32), g.frame();
  CHECK(near(g.read().pixel(16, 24), rgba(0, 0, 255), 1));
  CHECK(validationErrors() == 0);
}

TEST_CASE("pictures: texture ids never meet the pages, with the table full") {
  Rig g(32, 32);
  Image one;
  one.width = one.height = 1;
  one.rgba = {9, 9, 9, 255};
  const Picture p = g.atlas().draw(solid(32, 32, rgba(1, 200, 3)), 32, 32, 0);
  uint32_t n = 0;
  TextureId top = 0;
  for (;; ++n) {
    auto t = g.renderer->createTexture(one, TextureFilter::Nearest);
    if (!t.ok()) break;
    top = std::max(top, *t);
    REQUIRE(n < Renderer::kMaxTextures);
  }
  CHECK(n == Renderer::kMaxUserTextures);
  CHECK(top == kFirstPictureTexture - 1);
  CHECK_FALSE(g.renderer->destroyTexture(picturePageTexture(0)).ok());
  CHECK_FALSE(g.renderer->updateTexture(picturePageTexture(0), {0, 0, 1, 1}, one.rgba).ok());
  g.quad(p, {0, 0, 32, 32}, 32, 32);
  g.frame();
  CHECK(near(g.read().pixel(16, 16), rgba(1, 200, 3), 1));
  CHECK(validationErrors() == 0);
}

TEST_CASE("pictures: the renderer goes with work asked for, and with work on the GPU") {
  std::shared_ptr<PictureAtlas> kept;
  {  // asked for, no frame ever drawn
    Rig g(16, 16);
    kept = g.renderer->pictures();
    REQUIRE(kept->valid(kept->draw(solid(100, 100, kGround), 100, 100, 0)));
  }
  CHECK(kept->closed());
  CHECK_FALSE(kept->hasJobs());
  CHECK_FALSE(kept->valid(kept->draw(solid(100, 100, kGround), 100, 100, 0)));
  Picture p;
  {  // submitted and not waited for, more asked for since
    Rig g(64, 64, 3);
    kept = g.renderer->pictures();
    for (int f = 0; f < 3; ++f) {
      for (int i = 0; i < 20; ++i) p = kept->draw(solid(300, 200, kGround), 300, 200, 1);
      g.quad(p, {0, 0, 64, 64}, 150, 100);
      REQUIRE(g.target->submit(*g.renderer, g.dl, kGround).ok());
      g.begin();
    }
    p = kept->draw(solid(300, 200, kGround), 300, 200, 1);
    REQUIRE(kept->valid(p));
    g.renderer.reset();  // before the target that submitted its frames
    CHECK_FALSE(kept->valid(p));
    REQUIRE(g.target->finish().ok());
  }
  CHECK(validationErrors() == 0);
}
