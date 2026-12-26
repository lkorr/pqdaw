// T0.7-fix6: the renderer's Vulkan pipeline cache. A blob from a previous renderer on the same device is reused;
// a blob whose header names another device or driver (vendor, device id, pipelineCacheUUID), a truncated header or
// garbage is ignored (empty cache), and the renderer still works.

#include <doctest/doctest.h>

#include <cstdlib>
#include <cstring>
#include <memory>
#include <vector>

#include "pq/ui/draw_list.h"
#include "pq/ui/gpu.h"
#include "pq/ui/offscreen.h"
#include "pq/ui/renderer.h"

using namespace pq::ui;

namespace {

// A context with its renderer, and a picture from it: a ground, a ring and a triangle with soft edges, `other` for another one.
struct Own {
  std::unique_ptr<GpuContext> ctx;
  std::unique_ptr<Renderer> renderer;
  Own() {
    GpuOptions o;
    o.validation = true;
    auto g = GpuContext::create(o);
    REQUIRE_MESSAGE(g.ok(), (g.ok() ? "" : g.error().message));
    ctx = std::move(*g);
    auto r = Renderer::create(*ctx, OffscreenTarget::kFormat, 1);
    REQUIRE(r.ok());
    renderer = std::move(*r);
  }
  Image picture(bool other = false) {
    auto target = OffscreenTarget::create(*ctx, 64, 64);
    REQUIRE(target.ok());
    DrawList dl;
    dl.reset(64, 64);
    dl.addRectFilled({0, 0, 64, 64}, other ? rgba(200, 40, 10) : rgba(10, 200, 30));
    dl.addCircleStroke({other ? 20.0f : 40.0f, 30.0f}, 17.3f, rgba(255, 255, 255, 180), 3.0f);
    dl.addTriangleFilled({4, 4}, {30, 9}, {other ? 50.0f : 11.0f, 58}, rgba(20, 60, 220, 140));
    REQUIRE((*target)->draw(*renderer, dl, rgba(0, 0, 0)).ok());
    auto img = (*target)->read();
    REQUIRE(img.ok());
    return std::move(*img);
  }
};

}  // namespace

TEST_CASE("OPT D6: the first buffer of a context takes a block of 8 MB from the driver, not 32") {
  Own own;
  const GpuContext::MemoryStats before = own.ctx->memoryStats();
  (void)own.picture();
  const GpuContext::MemoryStats after = own.ctx->memoryStats();
  MESSAGE("GPU memory: " << after.bytes << " bytes in blocks of " << after.blockBytes << " (before the picture " << before.bytes << " in "
                         << before.blockBytes << ")");
  CHECK(after.bytes > 0);
  CHECK(after.blockBytes >= after.bytes);
  // The atlas page, the picture, its readback, its vertices: at most four memory types, each with its first block.
  CHECK(after.blockBytes <= 4 * (uint64_t(8) << 20));
}

TEST_CASE("gpu: a test program's contexts share one device and nothing else, and it outlives them: no picture depends on the ones before it") {
  const char* share = std::getenv("PQ_VK_SHARE_DEVICE");
  REQUIRE(share != nullptr);  // (tests/doctest_main.cpp)
  if (share[0] != '1') {
    MESSAGE("PQ_VK_SHARE_DEVICE is off: each context has a device of its own");
    return;
  }
  auto first = std::make_unique<Own>();
  const VkDevice device = first->ctx->device();
  const VkInstance instance = first->ctx->instance();
  const Image was = first->picture();
  {
    Own second;
    CHECK(second.ctx->device() == device);
    CHECK(second.ctx->instance() == instance);
    CHECK(second.ctx->queue() == first->ctx->queue());
    CHECK(second.ctx->deviceName() == first->ctx->deviceName());
    CHECK(second.ctx->validationEnabled() == first->ctx->validationEnabled());
    CHECK(second.ctx->allocator() != first->ctx->allocator());
    // What the one has allocated and waited for is not the other's.
    const GpuContext::MemoryStats mine = first->ctx->memoryStats();
    const uint64_t waited = first->ctx->blockingSubmits();
    CHECK(second.picture(true).rgba != was.rgba);
    CHECK(first->ctx->memoryStats().allocations == mine.allocations);
    CHECK(first->ctx->blockingSubmits() == waited);
  }
  // One that goes leaves the device to the others, and the next one draws the same picture.
  CHECK(first->picture().rgba == was.rgba);
  CHECK(first->ctx->validationErrorCount() == 0);
  first.reset();
  Own third;
  CHECK(third.ctx->device() == device);
  CHECK(third.picture().rgba == was.rgba);
  CHECK(third.ctx->validationErrorCount() == 0);
}

TEST_CASE("render: the pipeline cache is reused on the same device and ignored when foreign or corrupt") {
  GpuOptions o;
  o.validation = true;
  auto gpu = GpuContext::create(o);
  REQUIRE_MESSAGE(gpu.ok(), (gpu.ok() ? "" : gpu.error().message));
  VkPhysicalDeviceProperties props{};
  vkGetPhysicalDeviceProperties((*gpu)->physicalDevice(), &props);

  std::vector<uint8_t> blob;
  {
    auto r = Renderer::create(**gpu, OffscreenTarget::kFormat, 1);
    REQUIRE(r.ok());
    CHECK_FALSE((*r)->pipelineCacheReused());
    blob = (*r)->pipelineCacheData();
  }
  REQUIRE(blob.size() >= 32);
  CHECK(Renderer::pipelineCacheCompatible(blob, props));

  auto drawsSomething = [&](Renderer& r) {
    auto target = OffscreenTarget::create(**gpu, 8, 8);
    REQUIRE(target.ok());
    DrawList dl;
    dl.reset(8, 8);
    dl.addRectFilled({0, 0, 8, 8}, rgba(10, 200, 30));
    REQUIRE((*target)->draw(r, dl, rgba(0, 0, 0)).ok());
    auto img = (*target)->read();
    REQUIRE(img.ok());
    CHECK(img->pixel(4, 4)[1] == 200);
  };
  {
    RendererOptions ro;
    ro.pipelineCache = blob;
    auto r = Renderer::create(**gpu, OffscreenTarget::kFormat, 1, ro);
    REQUIRE(r.ok());
    CHECK((*r)->pipelineCacheReused());
    drawsSomething(**r);
  }
  // Another driver (UUID), another device id, a truncated header, garbage: all ignored.
  std::vector<std::vector<uint8_t>> bad;
  bad.push_back(blob);
  bad.back()[16] ^= 0xFF;  // pipelineCacheUUID
  bad.push_back(blob);
  bad.back()[12] ^= 0x01;  // deviceID
  bad.push_back(std::vector<uint8_t>(blob.begin(), blob.begin() + 20));
  bad.push_back(std::vector<uint8_t>(4096, 0xAB));
  bad.push_back({});
  for (const auto& b : bad) {
    CHECK_FALSE(Renderer::pipelineCacheCompatible(b, props));
    RendererOptions ro;
    ro.pipelineCache = b;
    auto r = Renderer::create(**gpu, OffscreenTarget::kFormat, 1, ro);
    REQUIRE(r.ok());
    CHECK_FALSE((*r)->pipelineCacheReused());
    drawsSomething(**r);
  }
  CHECK((*gpu)->validationErrorCount() == 0);
}
