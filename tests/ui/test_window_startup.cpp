// SW.8: the app's parallel startup (T0.7-fix6) creates the Vulkan instance on a worker while SDL creates the window.
// SDL must not touch Vulkan meanwhile: an SDL_WINDOW_VULKAN window makes SDL load the loader and enumerate instance
// extensions (every implicit layer runs) on the window's thread, and RivaTuner's layer crashed when two threads were
// in it at once (about 1 start in 40). The window is a plain one; the swapchain's surface comes from its HWND.

#include <doctest/doctest.h>

#include <SDL3/SDL_vulkan.h>

#include <memory>
#include <optional>
#include <thread>

#include "pq/ui/gpu.h"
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
