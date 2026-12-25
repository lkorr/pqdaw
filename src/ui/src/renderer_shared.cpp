// VP.6: shared textures (pq/ui/renderer.h "SHARED TEXTURES"): a D3D11 texture imported through
// VK_KHR_external_memory_win32 (an NT handle of D3D11_TEXTURE type, a dedicated allocation), copied on the GPU into a
// sampled mip-mapped image whenever the writer says it wrote one, under the texture's keyed mutex
// (VK_KHR_win32_keyed_mutex: the frame's submit acquires key 1, releases key 0).

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
// (after windows.h)
#include <vulkan/vulkan.h>
#include <vulkan/vulkan_win32.h>
#include <vk_mem_alloc.h>

#include <algorithm>
#include <cstring>

#include "pq/ui/renderer.h"
#include "renderer_shared.h"

namespace pq::ui {

static_assert(sizeof(VkWin32KeyedMutexAcquireReleaseInfoKHR) <= sizeof(Renderer::SharedSync::Slot::info));

bool Renderer::sharedTexturesSupported() const noexcept { return gpu_ != nullptr && gpu_->win32Interop(); }

Result<TextureId> Renderer::importSharedTexture(void* ntHandle, uint32_t width, uint32_t height) {
  if (!sharedTexturesSupported()) return Error{ErrorCode::Unsupported, "importSharedTexture: no Win32 interop on this device", {}};
  if (ntHandle == nullptr || width == 0 || height == 0)
    return Error{ErrorCode::InvalidArgument, "importSharedTexture: no handle or an empty size", {}};
  const VkDevice dev = gpu_->device();
  auto getProps = reinterpret_cast<PFN_vkGetMemoryWin32HandlePropertiesKHR>(vkGetDeviceProcAddr(dev, "vkGetMemoryWin32HandlePropertiesKHR"));
  if (getProps == nullptr) return Error{ErrorCode::Unsupported, "importSharedTexture: vkGetMemoryWin32HandlePropertiesKHR missing", {}};
  uint32_t id = 0;
  if (!freeIds_.empty()) {
    id = freeIds_.back();
  } else if (nextTextureId_ < kFirstPictureTexture) {
    id = nextTextureId_;
  } else {
    return Error{ErrorCode::Overflow, "importSharedTexture: texture table full", {}};
  }
  Texture& t = textures_[id];
  constexpr VkFormat kFormat = VK_FORMAT_B8G8R8A8_UNORM;  // DXGI_FORMAT_B8G8R8A8_UNORM

  // The imported image: the D3D11 texture's memory.
  VkExternalMemoryImageCreateInfo emi{VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO};
  emi.handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D11_TEXTURE_BIT;
  VkImageCreateInfo ici{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
  ici.pNext = &emi;
  ici.imageType = VK_IMAGE_TYPE_2D;
  ici.format = kFormat;
  ici.extent = {width, height, 1};
  ici.mipLevels = 1;
  ici.arrayLayers = 1;
  ici.samples = VK_SAMPLE_COUNT_1_BIT;
  ici.tiling = VK_IMAGE_TILING_OPTIMAL;
  ici.usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
  ici.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
  if (VkResult e = vkCreateImage(dev, &ici, nullptr, &t.src); e != VK_SUCCESS) return vkError("vkCreateImage(shared)", e);
  auto fail = [&](Error err) -> Result<TextureId> {
    destroyImage(t);
    return err;
  };
  VkMemoryRequirements req{};
  vkGetImageMemoryRequirements(dev, t.src, &req);
  VkMemoryWin32HandlePropertiesKHR hp{VK_STRUCTURE_TYPE_MEMORY_WIN32_HANDLE_PROPERTIES_KHR};
  if (VkResult e = getProps(dev, VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D11_TEXTURE_BIT, static_cast<HANDLE>(ntHandle), &hp); e != VK_SUCCESS)
    return fail(vkError("vkGetMemoryWin32HandlePropertiesKHR", e));
  VkPhysicalDeviceMemoryProperties mp{};
  vkGetPhysicalDeviceMemoryProperties(gpu_->physicalDevice(), &mp);
  const uint32_t bits = req.memoryTypeBits & (hp.memoryTypeBits != 0 ? hp.memoryTypeBits : ~0u);
  uint32_t type = UINT32_MAX;
  for (uint32_t i = 0; i < mp.memoryTypeCount && type == UINT32_MAX; ++i)
    if ((bits & (1u << i)) && (mp.memoryTypes[i].propertyFlags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT)) type = i;
  for (uint32_t i = 0; i < mp.memoryTypeCount && type == UINT32_MAX; ++i)
    if (bits & (1u << i)) type = i;
  if (type == UINT32_MAX) return fail(Error{ErrorCode::Unsupported, "importSharedTexture: no memory type for the handle", {}});
  VkMemoryDedicatedAllocateInfo ded{VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO};
  ded.image = t.src;
  VkImportMemoryWin32HandleInfoKHR imp{VK_STRUCTURE_TYPE_IMPORT_MEMORY_WIN32_HANDLE_INFO_KHR};
  imp.pNext = &ded;
  imp.handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D11_TEXTURE_BIT;
  imp.handle = static_cast<HANDLE>(ntHandle);
  VkMemoryAllocateInfo mai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
  mai.pNext = &imp;
  mai.allocationSize = req.size;
  mai.memoryTypeIndex = type;
  if (VkResult e = vkAllocateMemory(dev, &mai, nullptr, &t.srcMemory); e != VK_SUCCESS) return fail(vkError("vkAllocateMemory(shared)", e));
  if (VkResult e = vkBindImageMemory(dev, t.src, t.srcMemory, 0); e != VK_SUCCESS) return fail(vkError("vkBindImageMemory(shared)", e));

  // The sampled image: a full mip chain, filled by the frames after each write.
  uint32_t mips = 1;
  for (uint32_t m = std::max(width, height); m > 1; m >>= 1) ++mips;
  VkImageCreateInfo dci{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
  dci.imageType = VK_IMAGE_TYPE_2D;
  dci.format = kFormat;
  dci.extent = {width, height, 1};
  dci.mipLevels = mips;
  dci.arrayLayers = 1;
  dci.samples = VK_SAMPLE_COUNT_1_BIT;
  dci.tiling = VK_IMAGE_TILING_OPTIMAL;
  dci.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
  VmaAllocationCreateInfo aci{};
  aci.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE;
  if (VkResult e = vmaCreateImage(gpu_->allocator(), &dci, &aci, &t.image, &t.alloc, nullptr); e != VK_SUCCESS)
    return fail(vkError("vmaCreateImage(shared mips)", e));
  t.width = width;
  t.height = height;
  t.bytesPerTexel = 4;
  t.mips = mips;
  t.shared = true;
  t.initialized = false;
  VkImageViewCreateInfo vci{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
  vci.image = t.image;
  vci.viewType = VK_IMAGE_VIEW_TYPE_2D;
  vci.format = kFormat;
  // A captured window's alpha is not coverage (GDI leaves it 0): opaque.
  vci.components = {VK_COMPONENT_SWIZZLE_IDENTITY, VK_COMPONENT_SWIZZLE_IDENTITY, VK_COMPONENT_SWIZZLE_IDENTITY, VK_COMPONENT_SWIZZLE_ONE};
  vci.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, mips, 0, 1};
  if (VkResult e = vkCreateImageView(dev, &vci, nullptr, &t.view); e != VK_SUCCESS) return fail(vkError("vkCreateImageView(shared)", e));
  if (!t.set) {
    VkDescriptorSetAllocateInfo dai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    dai.descriptorPool = descPool_;
    dai.descriptorSetCount = 1;
    dai.pSetLayouts = &setLayout_;
    if (VkResult e = vkAllocateDescriptorSets(dev, &dai, &t.set); e != VK_SUCCESS) return fail(vkError("vkAllocateDescriptorSets", e));
  }
  VkDescriptorImageInfo dii{samplers_[2], t.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
  VkWriteDescriptorSet wds{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
  wds.dstSet = t.set;
  wds.descriptorCount = 1;
  wds.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
  wds.pImageInfo = &dii;
  vkUpdateDescriptorSets(dev, 1, &wds, 0, nullptr);

  // Once, at import (not per frame): the imported image into GENERAL (its layout between frames, while the external
  // queue owns it) and the sampled image cleared to transparent, so a frame before the first write samples nothing.
  const VkImage src = t.src, dst = t.image;
  const uint32_t family = gpu_->queueFamily();
  const Status st = gpu_->submitAndWait([&](VkCommandBuffer cb) {
    VkImageMemoryBarrier2 b[2]{{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2}, {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2}};
    b[0].srcStageMask = b[0].dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    b[0].oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    b[0].newLayout = VK_IMAGE_LAYOUT_GENERAL;
    b[0].srcQueueFamilyIndex = family;
    b[0].dstQueueFamilyIndex = VK_QUEUE_FAMILY_EXTERNAL;  // released to the writer
    b[0].image = src;
    b[0].subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    b[1].srcStageMask = VK_PIPELINE_STAGE_2_NONE;
    b[1].dstStageMask = VK_PIPELINE_STAGE_2_CLEAR_BIT;
    b[1].dstAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
    b[1].oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    b[1].newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    b[1].srcQueueFamilyIndex = b[1].dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b[1].image = dst;
    b[1].subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, mips, 0, 1};
    VkDependencyInfo di{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    di.imageMemoryBarrierCount = 2;
    di.pImageMemoryBarriers = b;
    vkCmdPipelineBarrier2(cb, &di);
    const VkClearColorValue zero{};
    const VkImageSubresourceRange all{VK_IMAGE_ASPECT_COLOR_BIT, 0, mips, 0, 1};
    vkCmdClearColorImage(cb, dst, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &zero, 1, &all);
    VkImageMemoryBarrier2 r{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2};
    r.srcStageMask = VK_PIPELINE_STAGE_2_CLEAR_BIT;
    r.srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
    r.dstStageMask = VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT;
    r.dstAccessMask = VK_ACCESS_2_SHADER_SAMPLED_READ_BIT;
    r.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    r.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    r.srcQueueFamilyIndex = r.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    r.image = dst;
    r.subresourceRange = all;
    VkDependencyInfo rd{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    rd.imageMemoryBarrierCount = 1;
    rd.pImageMemoryBarriers = &r;
    vkCmdPipelineBarrier2(cb, &rd);
  });
  if (!st) return fail(st.error());
  t.initialized = true;
  if (!freeIds_.empty()) {
    freeIds_.pop_back();
  } else {
    ++nextTextureId_;
  }
  t.state = TexState::Live;
  ++liveTextures_;
  return static_cast<TextureId>(id);
}

Status Renderer::sharedTextureWritten(TextureId id) {
  if (id < kFirstUserTexture || id >= kMaxTextures || textures_[id].state != TexState::Live || !textures_[id].shared)
    return Error{ErrorCode::InvalidArgument, "sharedTextureWritten: not a live shared texture", {}};
  if (std::find(sharedWritten_.begin(), sharedWritten_.end(), uint32_t(id)) == sharedWritten_.end()) sharedWritten_.push_back(id);
  return Ok{};
}

void Renderer::bindShared(uint32_t slot) {
  SharedSync::Slot& s = sharedSync_->slots[slot];
  s.active = false;
  slotShared_[slot].clear();
  if (sharedWritten_.empty()) return;
  slotShared_[slot].swap(sharedWritten_);
  s.memory.clear();
  s.acquireKeys.clear();
  s.releaseKeys.clear();
  s.timeouts.clear();
  for (uint32_t id : slotShared_[slot]) {
    s.memory.push_back(textures_[id].srcMemory);
    s.acquireKeys.push_back(1);
    s.releaseKeys.push_back(0);
    s.timeouts.push_back(1000);  // ms: the writer released key 1 before saying so; this never waits in practice
  }
  VkWin32KeyedMutexAcquireReleaseInfoKHR info{VK_STRUCTURE_TYPE_WIN32_KEYED_MUTEX_ACQUIRE_RELEASE_INFO_KHR};
  info.acquireCount = static_cast<uint32_t>(s.memory.size());
  info.pAcquireSyncs = s.memory.data();
  info.pAcquireKeys = s.acquireKeys.data();
  info.pAcquireTimeouts = s.timeouts.data();
  info.releaseCount = info.acquireCount;
  info.pReleaseSyncs = s.memory.data();
  info.pReleaseKeys = s.releaseKeys.data();
  std::memcpy(s.info.data(), &info, sizeof info);
  s.active = true;
}

const void* Renderer::submitChain(uint32_t slot) const noexcept {
  if (slot >= framesInFlight_ || !sharedSync_) return nullptr;
  const SharedSync::Slot& s = sharedSync_->slots[slot];
  return s.active ? s.info.data() : nullptr;
}

void Renderer::recordShared(VkCommandBuffer cb, uint32_t slot) noexcept {
  const std::vector<uint32_t>& ids = slotShared_[slot];
  if (ids.empty()) return;
  const uint32_t family = gpu_->queueFamily();
  for (uint32_t id : ids) {
    Texture& t = textures_[id];
    if (!t.shared || !t.src || !t.image) continue;
    const int32_t w = static_cast<int32_t>(t.width), h = static_cast<int32_t>(t.height);
    // Acquire the imported image from the external queue; every mip of the sampled image to TRANSFER_DST (earlier
    // frames may still sample it: write-after-read).
    VkImageMemoryBarrier2 b[2]{{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2}, {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2}};
    b[0].srcStageMask = VK_PIPELINE_STAGE_2_NONE;
    b[0].dstStageMask = VK_PIPELINE_STAGE_2_COPY_BIT;
    b[0].dstAccessMask = VK_ACCESS_2_TRANSFER_READ_BIT;
    b[0].oldLayout = VK_IMAGE_LAYOUT_GENERAL;
    b[0].newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    b[0].srcQueueFamilyIndex = VK_QUEUE_FAMILY_EXTERNAL;
    b[0].dstQueueFamilyIndex = family;
    b[0].image = t.src;
    b[0].subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    b[1].srcStageMask = VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT;
    b[1].dstStageMask = VK_PIPELINE_STAGE_2_COPY_BIT;
    b[1].dstAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
    b[1].oldLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    b[1].newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    b[1].srcQueueFamilyIndex = b[1].dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b[1].image = t.image;
    b[1].subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, t.mips, 0, 1};
    VkDependencyInfo di{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    di.imageMemoryBarrierCount = 2;
    di.pImageMemoryBarriers = b;
    vkCmdPipelineBarrier2(cb, &di);
    VkImageCopy cp{};
    cp.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    cp.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    cp.extent = {t.width, t.height, 1};
    vkCmdCopyImage(cb, t.src, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, t.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &cp);
    // The mip chain: level i − 1 (now a source) halved into level i.
    int32_t mw = w, mh = h;
    for (uint32_t i = 1; i < t.mips; ++i) {
      VkImageMemoryBarrier2 m{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2};
      m.srcStageMask = VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT;
      m.srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
      m.dstStageMask = VK_PIPELINE_STAGE_2_BLIT_BIT;
      m.dstAccessMask = VK_ACCESS_2_TRANSFER_READ_BIT;
      m.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
      m.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
      m.srcQueueFamilyIndex = m.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
      m.image = t.image;
      m.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, i - 1, 1, 0, 1};
      VkDependencyInfo md{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
      md.imageMemoryBarrierCount = 1;
      md.pImageMemoryBarriers = &m;
      vkCmdPipelineBarrier2(cb, &md);
      const int32_t nw = std::max(1, mw / 2), nh = std::max(1, mh / 2);
      VkImageBlit bl{};
      bl.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, i - 1, 0, 1};
      bl.srcOffsets[1] = {mw, mh, 1};
      bl.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, i, 0, 1};
      bl.dstOffsets[1] = {nw, nh, 1};
      vkCmdBlitImage(cb, t.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, t.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &bl,
                     VK_FILTER_LINEAR);
      mw = nw;
      mh = nh;
    }
    // Every level to SHADER_READ (the last one is still TRANSFER_DST); the imported image back to the writer.
    VkImageMemoryBarrier2 e[3]{{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2}, {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2},
                               {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2}};
    uint32_t n = 0;
    if (t.mips > 1) {
      VkImageMemoryBarrier2& a = e[n++];
      a.srcStageMask = VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT;
      a.srcAccessMask = VK_ACCESS_2_TRANSFER_READ_BIT;
      a.dstStageMask = VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT;
      a.dstAccessMask = VK_ACCESS_2_SHADER_SAMPLED_READ_BIT;
      a.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
      a.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
      a.srcQueueFamilyIndex = a.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
      a.image = t.image;
      a.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, t.mips - 1, 0, 1};
    }
    {
      VkImageMemoryBarrier2& a = e[n++];
      a.srcStageMask = VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT;
      a.srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
      a.dstStageMask = VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT;
      a.dstAccessMask = VK_ACCESS_2_SHADER_SAMPLED_READ_BIT;
      a.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
      a.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
      a.srcQueueFamilyIndex = a.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
      a.image = t.image;
      a.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, t.mips - 1, 1, 0, 1};
    }
    {
      VkImageMemoryBarrier2& a = e[n++];
      a.srcStageMask = VK_PIPELINE_STAGE_2_COPY_BIT;
      a.srcAccessMask = VK_ACCESS_2_NONE;
      a.dstStageMask = VK_PIPELINE_STAGE_2_NONE;
      a.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
      a.newLayout = VK_IMAGE_LAYOUT_GENERAL;
      a.srcQueueFamilyIndex = family;
      a.dstQueueFamilyIndex = VK_QUEUE_FAMILY_EXTERNAL;
      a.image = t.src;
      a.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    }
    VkDependencyInfo ed{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    ed.imageMemoryBarrierCount = n;
    ed.pImageMemoryBarriers = e;
    vkCmdPipelineBarrier2(cb, &ed);
    t.initialized = true;
    ++sharedCopies_;
  }
}

}  // namespace pq::ui
