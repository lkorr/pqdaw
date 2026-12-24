// SW.8: the app's parallel startup (T0.7-fix6) creates the Vulkan instance on a worker while SDL creates the window.
// SDL must not touch Vulkan meanwhile: an SDL_WINDOW_VULKAN window makes SDL load the loader and enumerate instance
// extensions (every implicit layer runs) on the window's thread, and RivaTuner's layer crashed when two threads were
// in it at once (about 1 start in 40). The window is a plain one; the swapchain's surface comes from its HWND.

#include <doctest/doctest.h>

#include <SDL3/SDL_hints.h>
#include <SDL3/SDL_vulkan.h>

#include <cstdlib>
#include <memory>
#include <optional>
#include <thread>

#include "pq/ui/draw_list.h"
#include "pq/ui/gpu.h"
#include "pq/ui/renderer.h"
#include "pq/ui/window.h"

using namespace pq::ui;

TEST_CASE("window: SDL never loads Vulkan; the instance is made beside it and presents to its HWND (SW.8)") {
  for (int round = 0; round < 3; ++round) {
    GpuOptions go;
    go.instanceExtensions = Window::instanceExtensions();
    go.swapchain = true;
    std::optional<pq::Result<std::unique_ptr<GpuContext>>> gpu;
    std::thread worker([&] { gpu.emplace(GpuContext::create(go)); });  // as openWindowApp does
    WindowOptions wo;
    wo.hidden = true;
    wo.width = 320;
    wo.height = 200;
    auto window = Window::create(wo);
    worker.join();
    if (!window) {
      MESSAGE("no display: " << window.error().message);
      return;
    }
    REQUIRE_MESSAGE(gpu->ok(), (gpu->ok() ? "" : gpu->error().message));
    // The loader was never loaded through SDL: no other thread ran Vulkan's layers while the worker created the instance.
    CHECK(SDL_Vulkan_GetVkGetInstanceProcAddr() == nullptr);
    auto sc = Swapchain::create(***gpu, **window, 2);
    REQUIRE_MESSAGE(sc.ok(), (sc.ok() ? "" : sc.error().message));
    CHECK(SDL_Vulkan_GetVkGetInstanceProcAddr() == nullptr);
  }
}

// BR25.D (ticket 2026-12-23_23-31-30): SDL's own rule takes two presses 32 px apart for a double click.
TEST_CASE("window: two clicks are a double click only as near each other as Windows says, not 32 px apart") {
  WindowOptions wo;
  wo.hidden = true;
  wo.width = 320;
  wo.height = 200;
  auto window = Window::create(wo);
  if (!window) {
    MESSAGE("no display: " << window.error().message);
    return;
  }
  const char* radius = SDL_GetHint(SDL_HINT_MOUSE_DOUBLE_CLICK_RADIUS);
  REQUIRE(radius != nullptr);
  CHECK(std::atoi(radius) >= 4);
  CHECK(std::atoi(radius) <= 16);
}

// PX.0: with profiling on, every presented frame's GPU time is summed exactly once as its slot is read back (one or two
// frames late, never waited for), also when a frame begins on a slot whose results were already counted.
TEST_CASE("window: the swapchain sums each profiled frame's GPU time once (PX.0)") {
  GpuOptions go;
  go.instanceExtensions = Window::instanceExtensions();
  go.swapchain = true;
  WindowOptions wo;
  wo.hidden = true;
  wo.width = 320;
  wo.height = 200;
  auto window = Window::create(wo);
  if (!window) {
    MESSAGE("no display: " << window.error().message);
    return;
  }
  auto gpu = GpuContext::create(go);
  REQUIRE_MESSAGE(gpu.ok(), (gpu.ok() ? "" : gpu.error().message));
  auto sc = Swapchain::create(**gpu, **window, 2);
  REQUIRE_MESSAGE(sc.ok(), (sc.ok() ? "" : sc.error().message));
  auto renderer = Renderer::create(**gpu, (*sc)->format(), 2, RendererOptions{});
  REQUIRE_MESSAGE(renderer.ok(), (renderer.ok() ? "" : renderer.error().message));
  if ((*gpu)->timestampPeriodNs() <= 0.0f) {
    MESSAGE("the queue has no timestamps");
    return;
  }
  REQUIRE((*sc)->setProfiling(true).ok());
  CHECK((*sc)->profiling());
  DrawList dl;
  constexpr uint32_t kFrames = 12;
  uint32_t presented = 0;
  for (uint32_t i = 0; i < kFrames; ++i) {
    VkExtent2D ext{};
    auto st = (*sc)->beginFrame(ext);
    REQUIRE(st.ok());
    if (*st != Swapchain::FrameStatus::Ready) continue;
    dl.reset(ext.width, ext.height);
    dl.addRectFilled({10, 10, 100, 50}, rgba(200, 100, 50));
    pq::Status ended = (*sc)->endFrame(**renderer, dl, rgba(0, 0, 0));
    REQUIRE_MESSAGE(ended.ok(), (ended.ok() ? "" : ended.error().message));
    ++presented;
  }
  if (presented < 4) {
    MESSAGE("a hidden window presented only " << presented << " frames");
    return;
  }
  // Each beginFrame reads the slot it waits for: every frame but the last two (still in flight) is counted, once.
  const GpuTimeTotals t = (*sc)->gpuTotals();
  CHECK(t.frames == presented - 2);
  CHECK(t.drawMs > 0.0);
  CHECK(t.drawMs + t.copyMs < 1000.0 * static_cast<double>(t.frames));
  // Profiling off: nothing more is counted.
  REQUIRE((*sc)->setProfiling(false).ok());
  for (uint32_t i = 0; i < 4; ++i) {
    VkExtent2D ext{};
    auto st = (*sc)->beginFrame(ext);
    REQUIRE(st.ok());
    if (*st != Swapchain::FrameStatus::Ready) continue;
    dl.reset(ext.width, ext.height);
    REQUIRE((*sc)->endFrame(**renderer, dl, rgba(0, 0, 0)).ok());
  }
  CHECK((*sc)->gpuTotals().frames == t.frames);
  vkDeviceWaitIdle((*gpu)->device());
}
