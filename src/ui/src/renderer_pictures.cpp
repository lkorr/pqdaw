// LOD.1: pictures (pq/ui/picture_atlas.h) on the GPU. Everything runs in the frame's own command buffer, ahead of its render pass:
//
//   first use     pages, the blank texel   UNDEFINED → cleared → SHADER_READ_ONLY (the blank one: TRANSFER_SRC for good)
//   masters       scratch level 0          UNDEFINED → COLOR_ATTACHMENT, cleared, drawn as a frame is (same shader, UNORM, straight alpha in,
//                                          premultiplied out; light: `glow`) → TRANSFER_SRC
//   halvings      scratch level l          UNDEFINED → TRANSFER_DST, a 2 : 1 linear blit of level l − 1 (exactly the mean of four) → TRANSFER_SRC
//   pages         the ones touched         SHADER_READ_ONLY → GENERAL: slots cleared, moves (page to page), stores (scratch to page) →
//                                          SHADER_READ_ONLY
//
// Frames in flight: pages and scratch are shared. Earlier frames may still sample a page (their fragment stage is waited for: write after read)
// or read the scratch (their transfers are). What an earlier frame draws is safe because it was submitted earlier on the same queue.

#include "renderer_pictures.h"

#include <vk_mem_alloc.h>

#include <algorithm>
#include <bit>
#include <cstring>

namespace pq::ui {

namespace {
constexpr VkPipelineStageFlags2 kTransfer = VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT;
constexpr VkPipelineStageFlags2 kColour = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT;
constexpr VkPipelineStageFlags2 kFragment = VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT;
constexpr VkAccessFlags2 kRead = VK_ACCESS_2_TRANSFER_READ_BIT, kWrite = VK_ACCESS_2_TRANSFER_WRITE_BIT;
// Masters' buffers beyond this size go again when no picture was drawn for kIdleFrames frames (opening a large project draws hundreds).
constexpr VkDeviceSize kKeepBytes = VkDeviceSize(1) << 20;
constexpr uint64_t kIdleFrames = 600;

VkOffset3D at(uint32_t x, uint32_t y) noexcept { return {static_cast<int32_t>(x), static_cast<int32_t>(y), 0}; }
VkOffset3D end(uint32_t x, uint32_t y) noexcept { return {static_cast<int32_t>(x), static_cast<int32_t>(y), 1}; }
VkImageSubresourceLayers layer(uint32_t level) noexcept { return {VK_IMAGE_ASPECT_COLOR_BIT, level, 0, 1}; }

// What was written so far in this step is there for the next one (pages in GENERAL).
void transferDone(VkCommandBuffer cb) noexcept {
  VkMemoryBarrier2 mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER_2};
  mb.srcStageMask = mb.dstStageMask = kTransfer;
  mb.srcAccessMask = kWrite;
  mb.dstAccessMask = kRead | kWrite;
  VkDependencyInfo di{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
  di.memoryBarrierCount = 1;
  di.pMemoryBarriers = &mb;
  vkCmdPipelineBarrier2(cb, &di);
}
}  // namespace

// --- objects ---------------------------------------------------------------------------------------------------------------------------------

Renderer::PicturesGpu::~PicturesGpu() {  // (the device is idle: ~Renderer; the pages are the texture table's)
  const VkDevice dev = r.gpu_->device();
  if (scratchView) vkDestroyImageView(dev, scratchView, nullptr);
  for (Plain* p : {&scratch, &blank})
    if (p->image) vmaDestroyImage(r.gpu_->allocator(), p->image, p->alloc);
  if (sampler) vkDestroySampler(dev, sampler, nullptr);
  if (glow) vkDestroyPipeline(dev, glow, nullptr);
  for (Slot& s : slots) r.destroyBuffer(s.vertices), r.destroyBuffer(s.indices);
}

Status Renderer::PicturesGpu::image(Plain& p, uint32_t size, uint32_t levels, VkImageUsageFlags usage, const char* what) {
  VkImageCreateInfo ici{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
  ici.imageType = VK_IMAGE_TYPE_2D;
  ici.format = r.colorFormat_;
  ici.extent = {size, size, 1};
  ici.mipLevels = levels;
  ici.arrayLayers = 1;
  ici.samples = VK_SAMPLE_COUNT_1_BIT;
  ici.tiling = VK_IMAGE_TILING_OPTIMAL;
  ici.usage = usage | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
  VmaAllocationCreateInfo aci{};
  aci.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE;
  if (VkResult e = vmaCreateImage(r.gpu_->allocator(), &ici, &aci, &p.image, &p.alloc, nullptr); e != VK_SUCCESS) return vkError(what, e);
  return Ok{};
}

Status Renderer::PicturesGpu::create(uint32_t size) {
  const VkDevice dev = r.gpu_->device();
  // Required of RGBA8 and BGRA8 (all a window or an offscreen target takes today); asked for because a window may fall back to another format.
  VkFormatProperties fp{};
  vkGetPhysicalDeviceFormatProperties(r.gpu_->physicalDevice(), r.colorFormat_, &fp);
  constexpr VkFormatFeatureFlags kNeed = VK_FORMAT_FEATURE_BLIT_SRC_BIT | VK_FORMAT_FEATURE_BLIT_DST_BIT | VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BLEND_BIT |
                                         VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT;
  if ((fp.optimalTilingFeatures & kNeed) != kNeed) return Error{ErrorCode::Unsupported, "pictures: the target's format cannot be blitted", {}};

  scratchSize = size;
  scratchLevels = static_cast<uint32_t>(std::bit_width(size));
  if (Status s = image(scratch, size, scratchLevels, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT, "vmaCreateImage(picture scratch)"); !s) return s;
  if (Status s = image(blank, 1, 1, 0, "vmaCreateImage(blank)"); !s) return s;
  VkImageViewCreateInfo vci{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
  vci.image = scratch.image;
  vci.viewType = VK_IMAGE_VIEW_TYPE_2D;
  vci.format = r.colorFormat_;
  vci.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
  if (VkResult e = vkCreateImageView(dev, &vci, nullptr, &scratchView); e != VK_SUCCESS) return vkError("vkCreateImageView(picture scratch)", e);

  VkSamplerCreateInfo sci{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
  sci.magFilter = sci.minFilter = VK_FILTER_LINEAR;
  sci.mipmapMode = VK_SAMPLER_MIPMAP_MODE_LINEAR;
  sci.addressModeU = sci.addressModeV = sci.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
  sci.mipLodBias = kPictureBias;
  sci.maxLod = VK_LOD_CLAMP_NONE;
  if (VkResult e = vkCreateSampler(dev, &sci, nullptr, &sampler); e != VK_SUCCESS) return vkError("vkCreateSampler(pictures)", e);
  return r.createPipelines(&glow);
}

Status Renderer::PicturesGpu::page(uint32_t index, uint32_t size) {
  Texture& t = r.textures_[picturePageTexture(index)];
  Plain p;
  if (Status s = image(p, size, kPictureLevels, VK_IMAGE_USAGE_SAMPLED_BIT, "vmaCreateImage(picture page)"); !s) return s;
  t.image = p.image, t.alloc = p.alloc;
  t.width = t.height = size;
  t.bytesPerTexel = 4;
  t.mips = kPictureLevels;
  t.target = true;
  t.initialized = false;
  const VkDevice dev = r.gpu_->device();
  auto fail = [&](Status s) {
    r.destroyImage(t);
    return s;
  };
  VkImageViewCreateInfo vci{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
  vci.image = t.image;
  vci.viewType = VK_IMAGE_VIEW_TYPE_2D;
  vci.format = r.colorFormat_;
  vci.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, kPictureLevels, 0, 1};
  if (VkResult e = vkCreateImageView(dev, &vci, nullptr, &t.view); e != VK_SUCCESS) return fail(vkError("vkCreateImageView(picture page)", e));
  if (!t.set) {
    VkDescriptorSetAllocateInfo dai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    dai.descriptorPool = r.descPool_;
    dai.descriptorSetCount = 1;
    dai.pSetLayouts = &r.setLayout_;
    if (VkResult e = vkAllocateDescriptorSets(dev, &dai, &t.set); e != VK_SUCCESS) return fail(vkError("vkAllocateDescriptorSets(picture page)", e));
  }
  VkDescriptorImageInfo dii{sampler, t.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
  VkWriteDescriptorSet wds{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
  wds.dstSet = t.set;
  wds.descriptorCount = 1;
  wds.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
  wds.pImageInfo = &dii;
  vkUpdateDescriptorSets(dev, 1, &wds, 0, nullptr);
  return Ok{};
}

// --- a frame's jobs: upload ------------------------------------------------------------------------------------------------------------------

const std::shared_ptr<PictureAtlas>& Renderer::pictures() {
  if (!pictures_) pictures_ = std::make_shared<PictureAtlas>();
  return pictures_;
}

void Renderer::bindPictures(uint32_t slot) {
  if (!pictures_) return;
  if (pictures_->hasJobs()) {
    Status s = Ok{};
    if (!picturesGpu_) {
      picturesGpu_ = std::make_unique<PicturesGpu>(*this);
      s = picturesGpu_->create(pictures_->scratchSize());
    }
    if (s) s = picturesGpu_->bind(slot, *pictures_);
    if (!s) pictures_->close();  // (the frame itself goes on; what it drew from a page that never came is left out by record())
  }
  pictures_->clearJobs();
  pictures_->beginFrame();
}

void Renderer::PicturesGpu::retire(uint32_t slot) noexcept {
  Slot& s = slots[slot];
  s.cmds.clear(), s.stores.clear(), s.moves.clear();
  if (s.vertices.size + s.indices.size > kKeepBytes && r.serial_ - s.usedAt > kIdleFrames) r.destroyBuffer(s.vertices), r.destroyBuffer(s.indices);
}

Status Renderer::PicturesGpu::bind(uint32_t slot, const PictureAtlas& a) {
  for (; pages < a.pageCount(); ++pages)
    if (Status s = page(pages, a.pageSize()); !s) return s;
  Slot& s = slots[slot];
  const DrawList& m = a.masters();
  const auto v = m.vertices();
  const auto i = m.indices();
  if (!a.stores().empty() && !i.empty()) {
    if (Status e = r.ensureBuffer(s.vertices, v.size_bytes(), VK_BUFFER_USAGE_VERTEX_BUFFER_BIT); !e) return e;
    if (Status e = r.ensureBuffer(s.indices, i.size_bytes(), VK_BUFFER_USAGE_INDEX_BUFFER_BIT); !e) return e;
    std::memcpy(s.vertices.mapped, v.data(), v.size_bytes());
    std::memcpy(s.indices.mapped, i.data(), i.size_bytes());
    vmaFlushAllocation(r.gpu_->allocator(), s.vertices.alloc, 0, v.size_bytes());
    vmaFlushAllocation(r.gpu_->allocator(), s.indices.alloc, 0, i.size_bytes());
    s.usedAt = r.serial_;
    s.cmds.assign(m.commands().begin(), m.commands().end());
    r.stats_.pictureBytesUploaded += v.size_bytes() + i.size_bytes();
  }
  s.stores.assign(a.stores().begin(), a.stores().end());
  s.moves.assign(a.moves().begin(), a.moves().end());
  return Ok{};
}

// --- a frame's jobs: recordTransfers ---------------------------------------------------------------------------------------------------------

void Renderer::PicturesGpu::barrier(VkImage im, uint32_t level, uint32_t count, VkPipelineStageFlags2 srcStage, VkAccessFlags2 srcAccess,
                                    VkPipelineStageFlags2 dstStage, VkAccessFlags2 dstAccess, VkImageLayout from, VkImageLayout to) {
  VkImageMemoryBarrier2 b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2};
  b.srcStageMask = srcStage;
  b.srcAccessMask = srcAccess;
  b.dstStageMask = dstStage;
  b.dstAccessMask = dstAccess;
  b.oldLayout = from;
  b.newLayout = to;
  b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
  b.image = im;
  b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, level, count, 0, 1};
  barriers_.push_back(b);
}

void Renderer::PicturesGpu::flush(VkCommandBuffer cb) {
  if (barriers_.empty()) return;
  VkDependencyInfo di{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
  di.imageMemoryBarrierCount = static_cast<uint32_t>(barriers_.size());
  di.pImageMemoryBarriers = barriers_.data();
  vkCmdPipelineBarrier2(cb, &di);
  barriers_.clear();
}

// Pages (and the blank texel) not used yet: transparent, and readable, because a master or the frame may sample them.
void Renderer::PicturesGpu::firstUse(VkCommandBuffer cb) {
  const VkClearColorValue zero{};
  auto fresh = [&](uint32_t p) { return !r.textures_[picturePageTexture(p)].initialized; };
  for (uint32_t p = 0; p < pages; ++p)
    if (fresh(p))
      barrier(r.textures_[picturePageTexture(p)].image, 0, kPictureLevels, VK_PIPELINE_STAGE_2_NONE, VK_ACCESS_2_NONE, kTransfer, kWrite,
              VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
  if (!blankReady)
    barrier(blank.image, 0, 1, VK_PIPELINE_STAGE_2_NONE, VK_ACCESS_2_NONE, kTransfer, kWrite, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
  if (barriers_.empty()) return;
  flush(cb);
  for (uint32_t p = 0; p < pages; ++p) {
    if (!fresh(p)) continue;
    Texture& t = r.textures_[picturePageTexture(p)];
    const VkImageSubresourceRange all{VK_IMAGE_ASPECT_COLOR_BIT, 0, kPictureLevels, 0, 1};
    vkCmdClearColorImage(cb, t.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &zero, 1, &all);
    barrier(t.image, 0, kPictureLevels, kTransfer, kWrite, kFragment, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
            VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    t.initialized = true;
    t.state = TexState::Live;
  }
  if (!blankReady) {
    const VkImageSubresourceRange all{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    vkCmdClearColorImage(cb, blank.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &zero, 1, &all);
    barrier(blank.image, 0, 1, kTransfer, kWrite, kTransfer, kRead, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    blankReady = true;
  }
  flush(cb);
}

void Renderer::PicturesGpu::drawMasters(VkCommandBuffer cb, const Slot& s) {
  // The scratch's contents go: only its part in use is cleared. (Its last frame's halvings and copies are waited for.)
  barrier(scratch.image, 0, 1, kColour | kTransfer, VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT | kWrite, kColour,
          VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
  flush(cb);
  uint32_t w = 0, h = 0;
  for (const PictureAtlas::Store& st : s.stores) w = std::max(w, st.x + st.w), h = std::max(h, st.y + st.h);
  VkRenderingAttachmentInfo ca{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
  ca.imageView = scratchView;
  ca.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
  ca.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
  ca.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
  VkRenderingInfo ri{VK_STRUCTURE_TYPE_RENDERING_INFO};
  ri.renderArea = {{0, 0}, {w, h}};
  ri.layerCount = 1;
  ri.colorAttachmentCount = 1;
  ri.pColorAttachments = &ca;
  vkCmdBeginRendering(cb, &ri);
  if (!s.cmds.empty()) {
    const auto size = static_cast<float>(scratchSize);
    const VkViewport vp{0.0f, 0.0f, size, size, 0.0f, 1.0f};
    vkCmdSetViewport(cb, 0, 1, &vp);
    const float pc[4] = {2.0f / size, 2.0f / size, -1.0f, -1.0f};  // PushConstants: scale, translate
    vkCmdPushConstants(cb, r.layout_, VK_SHADER_STAGE_VERTEX_BIT, 0, sizeof pc, pc);
    const VkDeviceSize zero = 0;
    vkCmdBindVertexBuffers(cb, 0, 1, &s.vertices.buffer, &zero);
    vkCmdBindIndexBuffer(cb, s.indices.buffer, 0, VK_INDEX_TYPE_UINT32);
    VkPipeline boundPipe = VK_NULL_HANDLE;
    VkDescriptorSet boundSet = VK_NULL_HANDLE;
    for (const DrawCmd& c : s.cmds) {
      // (Inside the render area: a master whose picture was given up again within the frame may lie outside it.)
      const int32_t x0 = std::max(c.clip.x0, 0), y0 = std::max(c.clip.y0, 0), x1 = std::min(c.clip.x1, static_cast<int32_t>(w)),
                    y1 = std::min(c.clip.y1, static_cast<int32_t>(h));
      if (c.idxCount == 0 || x1 <= x0 || y1 <= y0) continue;
      const bool there = c.texture < kMaxTextures && r.textures_[c.texture].state != TexState::Free;
      if (!there && isPicturePageTexture(c.texture)) continue;
      const VkPipeline pipe = c.blend == BlendMode::Additive ? glow : r.pipelines_[static_cast<uint32_t>(c.blend)];
      if (pipe != boundPipe) vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, boundPipe = pipe);
      const VkDescriptorSet set = r.textures_[there ? c.texture : kAtlasTexture].set;  // (as record() does)
      if (set != boundSet) {
        boundSet = set;
        vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, r.layout_, 0, 1, &set, 0, nullptr);
      }
      const VkRect2D sc{{x0, y0}, {static_cast<uint32_t>(x1 - x0), static_cast<uint32_t>(y1 - y0)}};
      vkCmdSetScissor(cb, 0, 1, &sc);
      vkCmdDrawIndexed(cb, c.idxCount, 1, c.idxOffset, 0, 0);
    }
  }
  vkCmdEndRendering(cb);
}

// Leaves every level a store copies in TRANSFER_SRC.
void Renderer::PicturesGpu::halve(VkCommandBuffer cb, const Slot& s) {
  uint32_t last = 0;
  for (const PictureAtlas::Store& st : s.stores) last = std::max(last, st.level + kPictureLevels - 1);
  last = std::min(last, scratchLevels - 1);  // (the atlas gives no level beyond: scratchPlace)
  barrier(scratch.image, 0, 1, kColour, VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT, kTransfer, kRead, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
          VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
  if (last > 0) barrier(scratch.image, 1, last, kTransfer, kWrite, kTransfer, kWrite, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
  flush(cb);
  for (uint32_t l = 1; l <= last; ++l) {
    blits_.clear();
    for (const PictureAtlas::Store& st : s.stores) {
      if (l > st.level + kPictureLevels - 1) continue;
      VkImageBlit b{};
      b.srcSubresource = layer(l - 1), b.dstSubresource = layer(l);
      b.srcOffsets[0] = at(st.x >> (l - 1), st.y >> (l - 1)), b.srcOffsets[1] = end((st.x + st.w) >> (l - 1), (st.y + st.h) >> (l - 1));
      b.dstOffsets[0] = at(st.x >> l, st.y >> l), b.dstOffsets[1] = end((st.x + st.w) >> l, (st.y + st.h) >> l);
      blits_.push_back(b);
    }
    vkCmdBlitImage(cb, scratch.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, scratch.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                   static_cast<uint32_t>(blits_.size()), blits_.data(), VK_FILTER_LINEAR);
    barrier(scratch.image, l, 1, kTransfer, kWrite, kTransfer, kRead, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    flush(cb);
  }
}

// UI thread's frame path: no allocation once the vectors have grown, no waits.
void Renderer::PicturesGpu::record(VkCommandBuffer cb, uint32_t slot) noexcept {
  const Slot& s = slots[slot];
  if (s.stores.empty() && s.moves.empty()) return;
  firstUse(cb);
  if (!s.stores.empty()) {
    drawMasters(cb, s);
    halve(cb, s);
  }

  uint32_t touched = 0;  // a bit a page
  for (const PictureAtlas::Store& st : s.stores) touched |= 1u << st.to.page;
  for (const PictureAtlas::Move& m : s.moves) touched |= 1u << m.to.page | 1u << m.from.page;
  auto image = [&](uint32_t p) { return r.textures_[picturePageTexture(p)].image; };
  auto eachPage = [&](auto&& f) {
    for (uint32_t p = 0; p < pages; ++p)
      if (touched & 1u << p) f(p);
  };
  eachPage([&](uint32_t p) {
    barrier(image(p), 0, kPictureLevels, kFragment, VK_ACCESS_2_NONE, kTransfer, kRead | kWrite, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
            VK_IMAGE_LAYOUT_GENERAL);
  });
  flush(cb);

  // The new slots, transparent with the gutter round them.
  eachPage([&](uint32_t p) {
    blits_.clear();
    auto clear = [&](const PictureAtlas::Slot& at0) {
      if (at0.page != p) return;
      for (uint32_t k = 0; k < kPictureLevels; ++k) {
        VkImageBlit b{};
        b.srcSubresource = layer(0), b.dstSubresource = layer(k);
        b.srcOffsets[1] = end(1, 1);
        b.dstOffsets[0] = at((at0.x - kPictureAlign) >> k, (at0.y - kPictureAlign) >> k);
        b.dstOffsets[1] = end((at0.x + at0.w + kPictureAlign) >> k, (at0.y + at0.h + kPictureAlign) >> k);
        blits_.push_back(b);
      }
    };
    for (const PictureAtlas::Store& st : s.stores) clear(st.to);
    for (const PictureAtlas::Move& m : s.moves) clear(m.to);
    if (!blits_.empty())
      vkCmdBlitImage(cb, blank.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, image(p), VK_IMAGE_LAYOUT_GENERAL, static_cast<uint32_t>(blits_.size()),
                     blits_.data(), VK_FILTER_NEAREST);
  });
  transferDone(cb);

  // Moves: the levels the source has ...
  if (!s.moves.empty()) {
    eachPage([&](uint32_t from) {
      eachPage([&](uint32_t to) {
        copies_.clear();
        for (const PictureAtlas::Move& m : s.moves) {
          if (m.from.page != from || m.to.page != to) continue;
          for (uint32_t k = 0; m.by + k < kPictureLevels; ++k) {
            const uint32_t l = m.by + k;
            VkImageCopy c{};
            c.srcSubresource = layer(l), c.dstSubresource = layer(k);
            c.srcOffset = at(m.from.x >> l, m.from.y >> l), c.dstOffset = at(m.to.x >> k, m.to.y >> k);
            c.extent = {m.from.w >> l, m.from.h >> l, 1};
            copies_.push_back(c);
          }
        }
        if (!copies_.empty())
          vkCmdCopyImage(cb, image(from), VK_IMAGE_LAYOUT_GENERAL, image(to), VK_IMAGE_LAYOUT_GENERAL, static_cast<uint32_t>(copies_.size()), copies_.data());
      });
    });
    // ... and the rest halved from the last of them.
    for (uint32_t k = 1; k < kPictureLevels; ++k) {
      if (std::none_of(s.moves.begin(), s.moves.end(), [&](const PictureAtlas::Move& m) { return m.by + k >= kPictureLevels; })) continue;
      transferDone(cb);
      eachPage([&](uint32_t p) {
        blits_.clear();
        for (const PictureAtlas::Move& m : s.moves) {
          if (m.to.page != p || m.by + k < kPictureLevels) continue;
          const uint32_t x1 = m.to.x + m.to.w, y1 = m.to.y + m.to.h;
          VkImageBlit b{};
          b.srcSubresource = layer(k - 1), b.dstSubresource = layer(k);
          b.srcOffsets[0] = at(m.to.x >> (k - 1), m.to.y >> (k - 1)), b.srcOffsets[1] = end(x1 >> (k - 1), y1 >> (k - 1));
          b.dstOffsets[0] = at(m.to.x >> k, m.to.y >> k), b.dstOffsets[1] = end(x1 >> k, y1 >> k);
          blits_.push_back(b);
        }
        if (!blits_.empty())
          vkCmdBlitImage(cb, image(p), VK_IMAGE_LAYOUT_GENERAL, image(p), VK_IMAGE_LAYOUT_GENERAL, static_cast<uint32_t>(blits_.size()), blits_.data(),
                         VK_FILTER_LINEAR);
      });
    }
  }

  // Stores (texels no move reads or writes).
  if (!s.stores.empty())
    eachPage([&](uint32_t p) {
      copies_.clear();
      for (const PictureAtlas::Store& st : s.stores) {
        if (st.to.page != p) continue;
        for (uint32_t k = 0; k < kPictureLevels; ++k) {
          const uint32_t l = st.level + k;
          VkImageCopy c{};
          c.srcSubresource = layer(l), c.dstSubresource = layer(k);
          c.srcOffset = at(st.x >> l, st.y >> l), c.dstOffset = at(st.to.x >> k, st.to.y >> k);
          c.extent = {st.w >> l, st.h >> l, 1};
          copies_.push_back(c);
        }
      }
      if (!copies_.empty())
        vkCmdCopyImage(cb, scratch.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, image(p), VK_IMAGE_LAYOUT_GENERAL, static_cast<uint32_t>(copies_.size()),
                       copies_.data());
    });

  eachPage([&](uint32_t p) {
    barrier(image(p), 0, kPictureLevels, kTransfer, kWrite, kFragment, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT, VK_IMAGE_LAYOUT_GENERAL,
            VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
  });
  flush(cb);
  ++r.stats_.pictureFrames;
  r.stats_.pictureStores += s.stores.size();
  r.stats_.pictureMoves += s.moves.size();
}

VkDeviceSize Renderer::picturesGpuBytes() const noexcept {
  if (!picturesGpu_) return 0;
  VkDeviceSize total = 0;
  auto add = [&](VmaAllocation_T* a) {
    if (!a) return;
    VmaAllocationInfo info{};
    vmaGetAllocationInfo(gpu_->allocator(), a, &info);
    total += info.size;
  };
  add(picturesGpu_->scratch.alloc), add(picturesGpu_->blank.alloc);
  for (uint32_t p = 0; p < picturesGpu_->pages; ++p) add(textures_[picturePageTexture(p)].alloc);
  for (const PicturesGpu::Slot& s : picturesGpu_->slots) add(s.vertices.alloc), add(s.indices.alloc);
  return total;
}

}  // namespace pq::ui
