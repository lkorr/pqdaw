#pragma once

// VS.0: the renderer's terrain passes (pq/ui/terrain.h): height fields drawn into textures of the texture table ahead of
// the frame that samples them. Private to pq_ui; recorded by Renderer::recordTransfers.

#include <vulkan/vulkan.h>

#include <array>
#include <cstdint>
#include <vector>

#include "pq/ui/renderer.h"
#include "pq/ui/terrain.h"

namespace pq::ui {

struct Renderer::TerrainGpu {
  explicit TerrainGpu(Renderer& renderer) noexcept : r(renderer) {}
  ~TerrainGpu();
  Status create();
  Status queue(const TerrainPass& p);  // Renderer::queueTerrain
  void drop(TextureId id) noexcept;    // a texture is destroyed: the queued passes that use it go
  void retire(uint32_t slot) noexcept;  // Renderer::retireSlot's part
  Status bind(uint32_t slot);           // Renderer::upload's part: the queued passes become the slot's
  void record(VkCommandBuffer cb, uint32_t slot) noexcept;  // Renderer::recordTransfers' last part

  // A multisampled colour + depth pair, shared by every pass (they run one after another): [0] 8 samples, [1] 4.
  struct Target {
    VkImage color = VK_NULL_HANDLE, depth = VK_NULL_HANDLE;
    VmaAllocation_T *colorAlloc = nullptr, *depthAlloc = nullptr;
    VkImageView colorView = VK_NULL_HANDLE, depthView = VK_NULL_HANDLE;
    uint32_t w = 0, h = 0;
    uint64_t usedAt = 0;                                     // the frame serial of its last pass
    std::array<uint64_t, kMaxFramesInFlight> retireAfter{};  // (a replaced one: freed as a destroyed texture is)
  };
  struct Pass {
    TerrainPass d;  // (its rows, looks and curves are the vectors')
    std::vector<TerrainRow> rows;
    std::vector<TerrainRowLook> looks;
    std::vector<TerrainCurve> curves;
    std::vector<TerrainRow> ribs;
    uint32_t which = 0;  // the target, or kDirect
  };
  struct Slot {
    VkDescriptorPool pool = VK_NULL_HANDLE;
    Buffer buffer;             // every pass: its view (uniform), its rows (storage)
    std::vector<Pass> passes;  // (kept allocated: count says how many are this frame's)
    std::vector<VkDescriptorSet> sets;
    uint32_t count = 0;
  };
  enum Kind : uint32_t { Surface, Line, Sheet, Front, kKinds };

  VkDescriptorSetLayout setLayout = VK_NULL_HANDLE;
  VkPipelineLayout layout = VK_NULL_HANDLE;
  // VS.10: a terrain seen from the front is drawn into its own texture, one sample a pixel, without a depth: it smooths its edges itself.
  static constexpr uint32_t kDirect = 2;
  VkSampleCountFlagBits samples[3] = {VK_SAMPLE_COUNT_8_BIT, VK_SAMPLE_COUNT_4_BIT, VK_SAMPLE_COUNT_1_BIT};
  VkPipeline pipelines[3][kKinds] = {};  // (Front: of kDirect only)
  VkDeviceSize align = 256;  // of a uniform / storage range in the slot's buffer
  Target targets[2];
  std::vector<Target> retiring;
  std::vector<Pass> queued;  // asked for since the last upload
  uint32_t queuedCount = 0;
  std::array<Slot, kMaxFramesInFlight> slots;

private:
  Status pipelinesFor(uint32_t which);
  Status targetFor(uint32_t which, uint32_t w, uint32_t h);
  void retireTarget(uint32_t which) noexcept;
  void destroy(const Target& t) noexcept;
  Renderer& r;
};

}  // namespace pq::ui
