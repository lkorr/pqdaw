#pragma once

// VP.6: the renderer's per-slot keyed-mutex submit info for shared textures (pq/ui/renderer.h "SHARED TEXTURES").
// Plain Vulkan types only (the Win32 structure is built in renderer_shared.cpp, the one file that sees vulkan_win32.h).

#include <vulkan/vulkan.h>

#include <array>
#include <cstdint>
#include <vector>

#include "pq/ui/renderer.h"

namespace pq::ui {

struct Renderer::SharedSync {
  struct Slot {
    std::vector<VkDeviceMemory> memory;
    std::vector<uint64_t> acquireKeys, releaseKeys;
    std::vector<uint32_t> timeouts;
    // VkWin32KeyedMutexAcquireReleaseInfoKHR, stored as bytes (its type lives in vulkan_win32.h).
    alignas(8) std::array<uint8_t, 96> info{};
    bool active = false;
  };
  std::array<Slot, Renderer::kMaxFramesInFlight> slots;
};

}  // namespace pq::ui
