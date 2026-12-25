#pragma once

// LOD.1: the renderer's side of PictureAtlas (pq/ui/picture_atlas.h): its page images and scratch, and the frame's picture jobs. Private to
// pq_ui; taken by Renderer::upload, recorded by Renderer::recordTransfers.

#include <vulkan/vulkan.h>

#include <array>
#include <cstdint>
#include <vector>

#include "pq/ui/renderer.h"

namespace pq::ui {

struct Renderer::PicturesGpu {
  explicit PicturesGpu(Renderer& renderer) noexcept : r(renderer) {}
  ~PicturesGpu();
  Status create(uint32_t scratchSize);
  void retire(uint32_t slot) noexcept;               // Renderer::retireSlot's part
  Status bind(uint32_t slot, const PictureAtlas& a);  // Renderer::upload's part: the atlas's jobs become the slot's
  void record(VkCommandBuffer cb, uint32_t slot) noexcept;

  struct Slot {
    Buffer vertices, indices;  // the masters': the slot's own, so a frame in flight keeps what it draws
    uint64_t usedAt = 0;       // the frame serial they last held something
    std::vector<DrawCmd> cmds;
    std::vector<PictureAtlas::Store> stores;
    std::vector<PictureAtlas::Move> moves;
  };
  struct Plain {
    VkImage image = VK_NULL_HANDLE;
    VmaAllocation_T* alloc = nullptr;
  };

  // One of each for all frames: a frame's jobs run after those of the frame before it (the barriers here), on the one queue.
  Plain scratch;                            // every master of a frame at level 0, their halvings below
  VkImageView scratchView = VK_NULL_HANDLE;  // level 0
  uint32_t scratchSize = 0, scratchLevels = 0;
  Plain blank;  // one transparent texel, stretched over a slot to clear it at every level (no pass, no view a level)
  bool blankReady = false;
  VkSampler sampler = VK_NULL_HANDLE;
  // BlendMode::Additive into a master: colour is added, alpha stays. Light beyond a face's plate then still only adds to whatever the picture
  // is drawn over (dst = src + dst · (1 − 0)); with the frame's pipeline it would cover it as well.
  VkPipeline glow = VK_NULL_HANDLE;
  uint32_t pages = 0;  // made so far (textures_[picturePageTexture(i)]; Live from their first clear on)
  std::array<Slot, kMaxFramesInFlight> slots;

private:
  Status image(Plain& p, uint32_t size, uint32_t levels, VkImageUsageFlags usage, const char* what);
  Status page(uint32_t index, uint32_t size);
  void barrier(VkImage im, uint32_t level, uint32_t count, VkPipelineStageFlags2 srcStage, VkAccessFlags2 srcAccess, VkPipelineStageFlags2 dstStage,
               VkAccessFlags2 dstAccess, VkImageLayout from, VkImageLayout to);
  void flush(VkCommandBuffer cb);  // the barriers since the last flush, as one
  void firstUse(VkCommandBuffer cb);
  void drawMasters(VkCommandBuffer cb, const Slot& s);
  void halve(VkCommandBuffer cb, const Slot& s);
  Renderer& r;
  std::vector<VkImageMemoryBarrier2> barriers_;
  std::vector<VkImageBlit> blits_;
  std::vector<VkImageCopy> copies_;
};

}  // namespace pq::ui
