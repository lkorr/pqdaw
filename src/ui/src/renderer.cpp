#include "pq/ui/renderer.h"

#include <vk_mem_alloc.h>

#include "renderer_pictures.h"
#include "renderer_shared.h"
#include "renderer_terrain.h"

#include <algorithm>
#include <cstring>

namespace pq::ui {

namespace {

// SPIR-V compiled from src/ui/shaders at build time (glslc -mfmt=c).
const uint32_t kVertSpv[] =
#include "ui.vert.spv.inc"
    ;
const uint32_t kFragSpv[] =
#include "ui.frag.spv.inc"
    ;

struct PushConstants {
  float scale[2];
  float translate[2];
};

VkShaderModule makeModule(VkDevice dev, const uint32_t* code, size_t bytes, VkResult& r) {
  VkShaderModuleCreateInfo ci{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
  ci.codeSize = bytes;
  ci.pCode = code;
  VkShaderModule m = VK_NULL_HANDLE;
  r = vkCreateShaderModule(dev, &ci, nullptr, &m);
  return m;
}

constexpr VkDeviceSize kStagingAlign = 16;  // ≥ any texel size; also a friendly copy offset alignment
// Free chunks kept for reuse beyond this many are destroyed on release (a burst does not pin memory).
constexpr size_t kMaxFreeChunks = Renderer::kMaxFramesInFlight + 1;

bool overlaps(uint32_t ax, uint32_t ay, uint32_t aw, uint32_t ah, uint32_t bx, uint32_t by, uint32_t bw, uint32_t bh) noexcept {
  return ax < bx + bw && bx < ax + aw && ay < by + bh && by < ay + ah;
}
bool contains(uint32_t ax, uint32_t ay, uint32_t aw, uint32_t ah, uint32_t bx, uint32_t by, uint32_t bw, uint32_t bh) noexcept {
  return bx >= ax && by >= ay && bx + bw <= ax + aw && by + bh <= ay + ah;
}

}  // namespace

bool Renderer::pipelineCacheCompatible(std::span<const uint8_t> blob, const VkPhysicalDeviceProperties& device) noexcept {
  // VkPipelineCacheHeaderVersionOne: headerSize, headerVersion, vendorID, deviceID (4 × uint32), pipelineCacheUUID.
  constexpr size_t kHeader = 16 + VK_UUID_SIZE;
  if (blob.size() < kHeader) return false;
  uint32_t h[4];
  std::memcpy(h, blob.data(), sizeof h);
  return h[0] >= kHeader && h[0] <= blob.size() && h[1] == VK_PIPELINE_CACHE_HEADER_VERSION_ONE && h[2] == device.vendorID &&
         h[3] == device.deviceID && std::memcmp(blob.data() + 16, device.pipelineCacheUUID, VK_UUID_SIZE) == 0;
}

std::vector<uint8_t> Renderer::pipelineCacheData() const {
  std::vector<uint8_t> out;
  if (!pipelineCache_) return out;
  size_t n = 0;
  if (vkGetPipelineCacheData(gpu_->device(), pipelineCache_, &n, nullptr) != VK_SUCCESS || n == 0) return out;
  out.resize(n);
  if (vkGetPipelineCacheData(gpu_->device(), pipelineCache_, &n, out.data()) != VK_SUCCESS) out.clear();
  out.resize(std::min(out.size(), n));
  return out;
}

Result<std::unique_ptr<Renderer>> Renderer::create(GpuContext& gpu, VkFormat colorFormat, uint32_t framesInFlight,
                                                   const RendererOptions& options) {
  if (framesInFlight == 0 || framesInFlight > kMaxFramesInFlight)
    return Error{ErrorCode::InvalidArgument, "Renderer: framesInFlight must be 1..3", {}};
  std::unique_ptr<Renderer> r(new Renderer());
  r->gpu_ = &gpu;
  r->colorFormat_ = colorFormat;
  r->framesInFlight_ = framesInFlight;
  const VkDevice dev = gpu.device();

  VkDescriptorSetLayoutBinding binding{};
  binding.binding = 0;
  binding.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
  binding.descriptorCount = 1;
  binding.stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
  VkDescriptorSetLayoutCreateInfo slci{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
  slci.bindingCount = 1;
  slci.pBindings = &binding;
  if (VkResult e = vkCreateDescriptorSetLayout(dev, &slci, nullptr, &r->setLayout_); e != VK_SUCCESS)
    return vkError("vkCreateDescriptorSetLayout", e);

  // One set per table slot, allocated on the slot's first use and rewritten when the slot is reused.
  VkDescriptorPoolSize ps{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, kMaxTextures};
  VkDescriptorPoolCreateInfo dpci{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
  dpci.maxSets = kMaxTextures;
  dpci.poolSizeCount = 1;
  dpci.pPoolSizes = &ps;
  if (VkResult e = vkCreateDescriptorPool(dev, &dpci, nullptr, &r->descPool_); e != VK_SUCCESS)
    return vkError("vkCreateDescriptorPool", e);

  VkPushConstantRange pcr{VK_SHADER_STAGE_VERTEX_BIT, 0, sizeof(PushConstants)};
  VkPipelineLayoutCreateInfo plci{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
  plci.setLayoutCount = 1;
  plci.pSetLayouts = &r->setLayout_;
  plci.pushConstantRangeCount = 1;
  plci.pPushConstantRanges = &pcr;
  if (VkResult e = vkCreatePipelineLayout(dev, &plci, nullptr, &r->layout_); e != VK_SUCCESS)
    return vkError("vkCreatePipelineLayout", e);

  for (int i = 0; i < 2; ++i) {
    VkSamplerCreateInfo sci{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    sci.magFilter = sci.minFilter = i == 0 ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
    sci.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
    sci.addressModeU = sci.addressModeV = sci.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    sci.maxLod = 0.0f;
    if (VkResult e = vkCreateSampler(dev, &sci, nullptr, &r->samplers_[i]); e != VK_SUCCESS) return vkError("vkCreateSampler", e);
  }
  {  // VP.6: shared textures (a plugin editor at any zoom): linear between mip levels, the whole chain
    VkSamplerCreateInfo sci{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    sci.magFilter = sci.minFilter = VK_FILTER_LINEAR;
    sci.mipmapMode = VK_SAMPLER_MIPMAP_MODE_LINEAR;
    sci.addressModeU = sci.addressModeV = sci.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    sci.maxLod = VK_LOD_CLAMP_NONE;
    if (VkResult e = vkCreateSampler(dev, &sci, nullptr, &r->samplers_[2]); e != VK_SUCCESS) return vkError("vkCreateSampler", e);
  }
  r->sharedSync_ = std::make_unique<SharedSync>();

  // The pipeline cache (T0.7-fix6): creating the pipelines is a shader compile unless the driver finds them in it.
  {
    VkPhysicalDeviceProperties props{};
    vkGetPhysicalDeviceProperties(gpu.physicalDevice(), &props);
    VkPipelineCacheCreateInfo pcci{VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO};
    if (pipelineCacheCompatible(options.pipelineCache, props)) {
      pcci.initialDataSize = options.pipelineCache.size();
      pcci.pInitialData = options.pipelineCache.data();
      r->pipelineCacheReused_ = true;
    }
    if (vkCreatePipelineCache(dev, &pcci, nullptr, &r->pipelineCache_) != VK_SUCCESS) {
      r->pipelineCacheReused_ = false;
      pcci.initialDataSize = 0;
      pcci.pInitialData = nullptr;
      if (vkCreatePipelineCache(dev, &pcci, nullptr, &r->pipelineCache_) != VK_SUCCESS) r->pipelineCache_ = VK_NULL_HANDLE;
    }
  }
  if (Status s = r->createPipelines(); !s) return std::move(s).error();

  // Page 0 exists from the start (it backs kAtlasTexture); its texels go up with the first frame's transfers.
  if (options.atlas) {
    r->atlas_ = options.atlas;  // possibly being filled on another thread: its pages get images at upload()
  } else {
    r->atlas_ = std::make_shared<Atlas>();
    if (Status s = r->ensureAtlasPages(); !s) return std::move(s).error();
  }
  r->tiles_ = std::make_shared<TileAtlas>();  // pages (and their GPU images) open on first use
  r->images_ = std::make_shared<TexturePool>(r.get());  // TX.spectrogram: widget-owned textures
  return r;
}


Status Renderer::createPipelines(VkPipeline* masterGlow) {
  const VkDevice dev = gpu_->device();
  VkResult e = VK_SUCCESS;
  VkShaderModule vs = makeModule(dev, kVertSpv, sizeof(kVertSpv), e);
  if (e != VK_SUCCESS) return vkError("vkCreateShaderModule(vert)", e);
  VkShaderModule fs = makeModule(dev, kFragSpv, sizeof(kFragSpv), e);
  if (e != VK_SUCCESS) {
    vkDestroyShaderModule(dev, vs, nullptr);
    return vkError("vkCreateShaderModule(frag)", e);
  }

  VkPipelineShaderStageCreateInfo stages[2]{};
  stages[0].sType = stages[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
  stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
  stages[0].module = vs;
  stages[0].pName = "main";
  stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
  stages[1].module = fs;
  stages[1].pName = "main";

  VkVertexInputBindingDescription vb{0, sizeof(Vertex), VK_VERTEX_INPUT_RATE_VERTEX};
  VkVertexInputAttributeDescription attrs[3] = {
      {0, 0, VK_FORMAT_R32G32_SFLOAT, static_cast<uint32_t>(offsetof(Vertex, pos))},
      {1, 0, VK_FORMAT_R32G32_SFLOAT, static_cast<uint32_t>(offsetof(Vertex, uv))},
      {2, 0, VK_FORMAT_R8G8B8A8_UNORM, static_cast<uint32_t>(offsetof(Vertex, col))},
  };
  VkPipelineVertexInputStateCreateInfo vi{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
  vi.vertexBindingDescriptionCount = 1;
  vi.pVertexBindingDescriptions = &vb;
  vi.vertexAttributeDescriptionCount = 3;
  vi.pVertexAttributeDescriptions = attrs;

  VkPipelineInputAssemblyStateCreateInfo ia{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
  ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
  VkPipelineViewportStateCreateInfo vp{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
  vp.viewportCount = 1;
  vp.scissorCount = 1;
  VkPipelineRasterizationStateCreateInfo rs{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
  rs.polygonMode = VK_POLYGON_MODE_FILL;
  rs.cullMode = VK_CULL_MODE_NONE;  // 2D geometry is emitted with either winding
  rs.lineWidth = 1.0f;
  VkPipelineMultisampleStateCreateInfo ms{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
  ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;  // AA is geometric (SPEC §11): no MSAA
  VkPipelineDepthStencilStateCreateInfo ds{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
  const VkDynamicState dyn[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
  VkPipelineDynamicStateCreateInfo dy{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
  dy.dynamicStateCount = 2;
  dy.pDynamicStates = dyn;
  VkPipelineRenderingCreateInfo rci{VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO};
  rci.colorAttachmentCount = 1;
  rci.pColorAttachmentFormats = &colorFormat_;

  Status status = Ok{};
  for (uint32_t mode = 0; mode < kBlendModeCount; ++mode) {
    if (masterGlow && static_cast<BlendMode>(mode) != BlendMode::Additive) continue;
    // Straight-alpha blending as in ImGui / PQ Meter. Alpha channel: srcA + dstA·(1−srcA) in both modes, so
    // an opaque target stays opaque (PQ Meter face.cpp blendAdditive uses the same alpha factors).
    VkPipelineColorBlendAttachmentState att{};
    att.blendEnable = VK_TRUE;
    att.srcColorBlendFactor = static_cast<BlendMode>(mode) == BlendMode::Premultiplied ? VK_BLEND_FACTOR_ONE : VK_BLEND_FACTOR_SRC_ALPHA;
    att.dstColorBlendFactor =
        static_cast<BlendMode>(mode) == BlendMode::Additive ? VK_BLEND_FACTOR_ONE : VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
    att.colorBlendOp = VK_BLEND_OP_ADD;
    att.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
    att.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
    if (masterGlow) att.srcAlphaBlendFactor = VK_BLEND_FACTOR_ZERO, att.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
    att.alphaBlendOp = VK_BLEND_OP_ADD;
    att.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
    VkPipelineColorBlendStateCreateInfo cb{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
    cb.attachmentCount = 1;
    cb.pAttachments = &att;

    VkGraphicsPipelineCreateInfo gp{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
    gp.pNext = &rci;
    gp.stageCount = 2;
    gp.pStages = stages;
    gp.pVertexInputState = &vi;
    gp.pInputAssemblyState = &ia;
    gp.pViewportState = &vp;
    gp.pRasterizationState = &rs;
    gp.pMultisampleState = &ms;
    gp.pDepthStencilState = &ds;
    gp.pColorBlendState = &cb;
    gp.pDynamicState = &dy;
    gp.layout = layout_;
    if (VkResult pe = vkCreateGraphicsPipelines(dev, pipelineCache_, 1, &gp, nullptr, masterGlow ? masterGlow : &pipelines_[mode]); pe != VK_SUCCESS) {
      status = vkError("vkCreateGraphicsPipelines", pe);
      break;
    }
  }
  vkDestroyShaderModule(dev, vs, nullptr);
  vkDestroyShaderModule(dev, fs, nullptr);
  return status;
}

Renderer::~Renderer() {
  if (images_) images_->renderer_ = nullptr;  // widgets still holding the pool: their calls become no-ops
  if (pictures_) pictures_->close();
  if (!gpu_) return;
  const VkDevice dev = gpu_->device();
  vkDeviceWaitIdle(dev);
  terrain_.reset();
  picturesGpu_.reset();
  for (uint32_t i = 1; i < kMaxTextures; ++i) destroyImage(textures_[i]);  // slot 0 aliases page 0's set
  for (Chunk& c : chunks_)
    if (c.buffer) vmaDestroyBuffer(gpu_->allocator(), c.buffer, c.alloc);
  for (Buffer& b : vertexBuffers_) destroyBuffer(b);
  for (Buffer& b : indexBuffers_) destroyBuffer(b);
  for (Retained& r : retained_) {
    for (Buffer& b : r.vertices) destroyBuffer(b);
    for (Buffer& b : r.indices) destroyBuffer(b);
  }
  for (VkPipeline p : pipelines_)
    if (p) vkDestroyPipeline(dev, p, nullptr);
  for (VkSampler s : samplers_)
    if (s) vkDestroySampler(dev, s, nullptr);
  if (pipelineCache_) vkDestroyPipelineCache(dev, pipelineCache_, nullptr);
  if (layout_) vkDestroyPipelineLayout(dev, layout_, nullptr);
  if (descPool_) vkDestroyDescriptorPool(dev, descPool_, nullptr);  // frees the sets
  if (setLayout_) vkDestroyDescriptorSetLayout(dev, setLayout_, nullptr);
}

Status Renderer::createImage(Texture& t, uint32_t w, uint32_t h, TexKind kind, TextureFilter filter) {
  const VkDevice dev = gpu_->device();
  const bool coverage = kind == TexKind::Coverage;
  const VkFormat format = coverage ? VK_FORMAT_R8_UNORM : kind == TexKind::Levels ? VK_FORMAT_R32_SFLOAT : VK_FORMAT_R8G8B8A8_UNORM;
  VkImageCreateInfo ici{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
  ici.imageType = VK_IMAGE_TYPE_2D;
  ici.format = format;
  ici.extent = {w, h, 1};
  ici.mipLevels = 1;
  ici.arrayLayers = 1;
  ici.samples = VK_SAMPLE_COUNT_1_BIT;
  ici.tiling = VK_IMAGE_TILING_OPTIMAL;
  ici.usage = VK_IMAGE_USAGE_SAMPLED_BIT | static_cast<VkImageUsageFlags>(kind == TexKind::Target ? VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT : VK_IMAGE_USAGE_TRANSFER_DST_BIT);
  VmaAllocationCreateInfo aci{};
  aci.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE;
  if (VkResult e = vmaCreateImage(gpu_->allocator(), &ici, &aci, &t.image, &t.alloc, nullptr); e != VK_SUCCESS)
    return vkError("vmaCreateImage(texture)", e);
  t.width = w;
  t.height = h;
  t.bytesPerTexel = coverage ? 1 : 4;
  t.target = kind == TexKind::Target;
  t.readers = VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT | (kind == TexKind::Levels ? VK_PIPELINE_STAGE_2_VERTEX_SHADER_BIT : VK_PIPELINE_STAGE_2_NONE);
  t.initialized = false;

  VkImageViewCreateInfo vci{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
  vci.image = t.image;
  vci.viewType = VK_IMAGE_VIEW_TYPE_2D;
  vci.format = format;
  // Coverage pages read as (1, 1, 1, coverage): the shader's vertex colour × texel is unchanged from the RGBA
  // page (white texels, coverage in alpha), so glyphs and sprites need no pipeline or shader variant.
  if (coverage) vci.components = {VK_COMPONENT_SWIZZLE_ONE, VK_COMPONENT_SWIZZLE_ONE, VK_COMPONENT_SWIZZLE_ONE, VK_COMPONENT_SWIZZLE_R};
  vci.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
  if (VkResult e = vkCreateImageView(dev, &vci, nullptr, &t.view); e != VK_SUCCESS) {
    destroyImage(t);
    return vkError("vkCreateImageView", e);
  }
  if (!t.set) {
    VkDescriptorSetAllocateInfo dai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    dai.descriptorPool = descPool_;
    dai.descriptorSetCount = 1;
    dai.pSetLayouts = &setLayout_;
    if (VkResult e = vkAllocateDescriptorSets(dev, &dai, &t.set); e != VK_SUCCESS) {
      destroyImage(t);
      return vkError("vkAllocateDescriptorSets", e);
    }
  }
  // The set is free to rewrite: a slot is only reused after every frame that bound it has finished.
  VkDescriptorImageInfo dii{samplers_[filter == TextureFilter::Linear ? 0 : 1], t.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
  VkWriteDescriptorSet wds{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
  wds.dstSet = t.set;
  wds.descriptorCount = 1;
  wds.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
  wds.pImageInfo = &dii;
  vkUpdateDescriptorSets(dev, 1, &wds, 0, nullptr);
  return Ok{};
}

void Renderer::destroyImage(Texture& t) noexcept {
  if (t.src) vkDestroyImage(gpu_->device(), t.src, nullptr);  // VP.6: a shared texture's imported image and memory
  if (t.srcMemory) vkFreeMemory(gpu_->device(), t.srcMemory, nullptr);
  t.src = VK_NULL_HANDLE;
  t.srcMemory = VK_NULL_HANDLE;
  t.shared = false;
  t.mips = 1;
  if (t.view) vkDestroyImageView(gpu_->device(), t.view, nullptr);
  if (t.image) vmaDestroyImage(gpu_->allocator(), t.image, t.alloc);
  t.view = VK_NULL_HANDLE;
  t.image = VK_NULL_HANDLE;
  t.alloc = nullptr;
  t.initialized = false;
}

uint8_t* Renderer::stage(VkDeviceSize bytes, VkBuffer& buffer, VkDeviceSize& offset) {
  if (!openChunks_.empty()) {
    Chunk& c = chunks_[openChunks_.back()];
    const VkDeviceSize at = (c.used + kStagingAlign - 1) & ~(kStagingAlign - 1);
    if (at + bytes <= c.size) {
      c.used = at + bytes;
      buffer = c.buffer;
      offset = at;
      return c.mapped + at;
    }
  }
  // Next chunk: a free one that is large enough, else a new one (a hole in chunks_ if there is one).
  uint32_t index = UINT32_MAX;
  for (size_t i = 0; i < freeChunks_.size(); ++i)
    if (chunks_[freeChunks_[i]].size >= bytes) {
      index = freeChunks_[i];
      freeChunks_.erase(freeChunks_.begin() + static_cast<ptrdiff_t>(i));
      break;
    }
  if (index == UINT32_MAX) {
    Chunk c;
    VkBufferCreateInfo bci{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    bci.size = std::max(kStagingChunkBytes, bytes);
    bci.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
    VmaAllocationCreateInfo aci{};
    aci.usage = VMA_MEMORY_USAGE_AUTO_PREFER_HOST;
    aci.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT;
    VmaAllocationInfo info{};
    if (vmaCreateBuffer(gpu_->allocator(), &bci, &aci, &c.buffer, &c.alloc, &info) != VK_SUCCESS) return nullptr;
    c.mapped = static_cast<uint8_t*>(info.pMappedData);
    c.size = bci.size;
    for (uint32_t i = 0; i < chunks_.size() && index == UINT32_MAX; ++i)
      if (!chunks_[i].buffer) index = i;
    if (index == UINT32_MAX) {
      index = static_cast<uint32_t>(chunks_.size());
      chunks_.push_back(c);
    } else {
      chunks_[index] = c;
    }
    ++stats_.stagingChunks;
    stats_.stagingBytes += c.size;
  }
  openChunks_.push_back(index);
  Chunk& c = chunks_[index];
  c.used = bytes;
  buffer = c.buffer;
  offset = 0;
  return c.mapped;
}

void Renderer::releaseChunk(uint32_t index) noexcept {
  Chunk& c = chunks_[index];
  c.used = 0;
  if (c.size > kStagingChunkBytes || freeChunks_.size() >= kMaxFreeChunks) {
    --stats_.stagingChunks;
    stats_.stagingBytes -= c.size;
    vmaDestroyBuffer(gpu_->allocator(), c.buffer, c.alloc);
    c = Chunk{};
    return;
  }
  freeChunks_.push_back(index);
}

void Renderer::queueCopy(const Copy& in) {
  Copy c = in;
  // Copies within one frame run unordered unless a barrier separates them. A queued copy that the new one
  // covers is dropped (its texels would be overwritten anyway); one that only overlaps forces the new copy
  // into a later batch. Disjoint copies (a spectrogram's columns, glyph rects) share batch 0.
  for (size_t i = 0; i < queued_.size();) {
    const Copy& q = queued_[i];
    if (q.tex == c.tex && overlaps(q.x, q.y, q.w, q.h, c.x, c.y, c.w, c.h)) {
      if (contains(c.x, c.y, c.w, c.h, q.x, q.y, q.w, q.h) && q.batch <= c.batch) {
        queued_.erase(queued_.begin() + static_cast<ptrdiff_t>(i));
        continue;
      }
      c.batch = std::max(c.batch, q.batch + 1);
    }
    ++i;
  }
  queued_.push_back(c);
}

uint32_t Renderer::nextId() const noexcept {
  if (!freeIds_.empty()) return freeIds_.back();
  return nextTextureId_ < kFirstPictureTexture ? nextTextureId_ : 0;
}

void Renderer::takeId(uint32_t id) noexcept {
  if (!freeIds_.empty()) freeIds_.pop_back();
  else ++nextTextureId_;
  textures_[id].state = TexState::Live;
  ++liveTextures_;
}

Result<TextureId> Renderer::createLevels(uint32_t w, uint32_t h, float fill) {
  const uint32_t id = nextId();
  if (id == 0 || w == 0 || h == 0) return Error{ErrorCode::Overflow, "createLevels: texture table full, or empty", {}};
  Texture& t = textures_[id];
  if (Status s = createImage(t, w, h, TexKind::Levels, TextureFilter::Nearest); !s) return std::move(s).error();
  VkBuffer buffer = VK_NULL_HANDLE;
  VkDeviceSize offset = 0;
  const size_t n = static_cast<size_t>(w) * h;
  uint8_t* dst = stage(n * sizeof(float), buffer, offset);
  if (!dst) {
    destroyImage(t);
    return Error{ErrorCode::Device, "createLevels: staging allocation failed", {}};
  }
  std::fill_n(reinterpret_cast<float*>(dst), n, fill);
  stats_.bytesStaged += n * sizeof(float);
  takeId(id);
  queueCopy({id, 0, buffer, offset, 0, 0, w, h});
  return static_cast<TextureId>(id);
}

Result<TextureId> Renderer::createTarget(uint32_t w, uint32_t h) {
  const uint32_t id = nextId();
  if (id == 0 || w == 0 || h == 0) return Error{ErrorCode::Overflow, "createTarget: texture table full, or empty", {}};
  if (Status s = createImage(textures_[id], w, h, TexKind::Target, TextureFilter::Linear); !s) return std::move(s).error();
  takeId(id);
  return static_cast<TextureId>(id);
}

Result<TextureId> Renderer::createTexture(const Image& img, TextureFilter filter) {
  if (img.width == 0 || img.height == 0 || img.rgba.size() != size_t(img.width) * img.height * 4)
    return Error{ErrorCode::InvalidArgument, "createTexture: empty or malformed image", {}};
  const uint32_t id = nextId();
  if (id == 0) return Error{ErrorCode::Overflow, "createTexture: texture table full", {}};
  Texture& t = textures_[id];
  if (Status s = createImage(t, img.width, img.height, TexKind::Colour, filter); !s) return std::move(s).error();
  VkBuffer buffer = VK_NULL_HANDLE;
  VkDeviceSize offset = 0;
  uint8_t* dst = stage(img.rgba.size(), buffer, offset);
  if (!dst) {
    destroyImage(t);
    return Error{ErrorCode::Device, "createTexture: staging allocation failed", {}};
  }
  std::memcpy(dst, img.rgba.data(), img.rgba.size());
  stats_.bytesStaged += img.rgba.size();
  takeId(id);
  queueCopy({id, 0, buffer, offset, 0, 0, img.width, img.height});
  return static_cast<TextureId>(id);
}

Status Renderer::updateTexture(TextureId id, const TextureRect& rect, std::span<const uint8_t> rgba, uint32_t rowPitch) {
  if (id < kFirstUserTexture || id >= kFirstPictureTexture || textures_[id].state != TexState::Live)
    return Error{ErrorCode::InvalidArgument, "updateTexture: not a live user texture", {}};
  const Texture& t = textures_[id];
  if (t.target) return Error{ErrorCode::InvalidArgument, "updateTexture: a texture the renderer draws", {}};
  if (rect.w == 0 || rect.h == 0) return Ok{};
  if (rect.x > t.width || rect.w > t.width - rect.x || rect.y > t.height || rect.h > t.height - rect.y)
    return Error{ErrorCode::InvalidArgument, "updateTexture: rect outside the texture", {}};
  const size_t rowBytes = size_t(rect.w) * 4;
  const size_t pitch = rowPitch ? rowPitch : rowBytes;
  if (pitch < rowBytes || rgba.size() < pitch * (rect.h - 1) + rowBytes)
    return Error{ErrorCode::InvalidArgument, "updateTexture: data smaller than the rect", {}};
  VkBuffer buffer = VK_NULL_HANDLE;
  VkDeviceSize offset = 0;
  uint8_t* dst = stage(rowBytes * rect.h, buffer, offset);
  if (!dst) return Error{ErrorCode::Device, "updateTexture: staging allocation failed", {}};
  if (pitch == rowBytes) {
    std::memcpy(dst, rgba.data(), rowBytes * rect.h);
  } else {
    for (uint32_t y = 0; y < rect.h; ++y) std::memcpy(dst + rowBytes * y, rgba.data() + pitch * y, rowBytes);
  }
  stats_.bytesStaged += rowBytes * rect.h;
  queueCopy({id, 0, buffer, offset, rect.x, rect.y, rect.w, rect.h});
  return Ok{};
}

Status Renderer::destroyTexture(TextureId id) {
  if (id < kFirstUserTexture || id >= kFirstPictureTexture || textures_[id].state != TexState::Live)
    return Error{ErrorCode::InvalidArgument, "destroyTexture: not a live user texture", {}};
  Texture& t = textures_[id];
  // Queued (not yet bound) uploads die with it; ones bound to a submitted frame complete before the image goes.
  std::erase_if(queued_, [id](const Copy& c) { return c.tex == id; });
  std::erase(sharedWritten_, id);  // VP.6: a write not yet bound to a frame dies with it
  if (terrain_) terrain_->drop(id);
  t.state = TexState::Retiring;
  t.retireAfter = slotSerial_;
  --liveTextures_;
  retiring_.push_back(id);
  return Ok{};
}

void Renderer::retireSlot(uint32_t slot) noexcept {
  // The slot's previous frame has finished: its staging chunks are free again.
  for (uint32_t c : slotChunks_[slot]) releaseChunk(c);
  slotChunks_[slot].clear();
  slotCopies_[slot].clear();
  slotShared_[slot].clear();
  slotSerial_[slot] = ++serial_;
  if (terrain_) terrain_->retire(slot);
  if (picturesGpu_) picturesGpu_->retire(slot);
  // A destroyed texture goes once every slot that had a frame in flight at destroy time has come round again.
  for (size_t i = 0; i < retiring_.size();) {
    Texture& t = textures_[retiring_[i]];
    bool done = true;
    for (uint32_t s = 0; s < kMaxFramesInFlight; ++s)
      if (t.retireAfter[s] != 0 && slotSerial_[s] <= t.retireAfter[s]) done = false;
    if (!done) {
      ++i;
      continue;
    }
    destroyImage(t);
    t.state = TexState::Free;
    freeIds_.push_back(retiring_[i]);
    retiring_[i] = retiring_.back();
    retiring_.pop_back();
  }
}

Status Renderer::ensureAtlasPages() {
  while (atlasPagesCreated_ < atlas_->pageCount()) {
    Texture& t = textures_[atlasPageTexture(atlasPagesCreated_)];
    if (Status s = createImage(t, kAtlasWidth, kAtlasHeight, TexKind::Coverage, TextureFilter::Linear); !s) return s;
    t.state = TexState::Live;
    if (atlasPagesCreated_ == 0) {
      textures_[kAtlasTexture].set = t.set;  // the shared sprites: any page will do, page 0 always exists
      textures_[kAtlasTexture].state = TexState::Live;
    }
    ++atlasPagesCreated_;
  }
  return Ok{};
}

Status Renderer::stageAtlas() {
  if (Status s = ensureAtlasPages(); !s) return s;
  for (uint32_t p = 0; p < atlas_->pageCount(); ++p) {
    const CoverageImage& img = atlas_->pageImage(p);
    for (const Atlas::DirtyRect& d : atlas_->dirtyRects(p)) {
      const uint32_t w = d.x1 - d.x0, h = d.y1 - d.y0;
      VkBuffer buffer = VK_NULL_HANDLE;
      VkDeviceSize offset = 0;
      uint8_t* dst = stage(VkDeviceSize(w) * h, buffer, offset);
      if (!dst) return Error{ErrorCode::Device, "atlas upload: staging allocation failed", {}};
      for (uint32_t y = 0; y < h; ++y) std::memcpy(dst + size_t(w) * y, img.at(d.x0, d.y0 + y), w);
      stats_.bytesStaged += size_t(w) * h;
      stats_.atlasBytesStaged += size_t(w) * h;
      queueCopy({atlasPageTexture(p), 0, buffer, offset, d.x0, d.y0, w, h});  // the rects are disjoint: batch 0
    }
    atlas_->takeDirty(p);
  }
  return Ok{};
}

Status Renderer::stageTiles() {
  TileAtlas& tiles = *tiles_;
  while (tilePagesCreated_ < tiles.pageCount()) {
    Texture& t = textures_[tilePageTexture(tilePagesCreated_)];
    if (Status s = createImage(t, tiles.pageSize(), tiles.pageSize(), TexKind::Coverage, TextureFilter::Linear); !s) return s;
    t.state = TexState::Live;
    ++tilePagesCreated_;
  }
  // One staging copy for the whole frame's tiles (contiguous in the atlas's queue, each 4-byte aligned).
  const std::span<const uint8_t> bytes = tiles.uploadBytes();
  if (!tiles.uploads().empty()) {
    VkBuffer buffer = VK_NULL_HANDLE;
    VkDeviceSize base = 0;
    uint8_t* dst = stage(bytes.size(), buffer, base);
    if (!dst) return Error{ErrorCode::Device, "tile upload: staging allocation failed", {}};
    std::memcpy(dst, bytes.data(), bytes.size());
    stats_.bytesStaged += bytes.size();
    // Tiles never overlap each other (each is its own allocation; a page cleared and refilled within the frame
    // dropped the old queue entries) and nothing else writes tile pages: batch 0, no overlap scan (queueCopy's is
    // quadratic, and a rebuild frame writes hundreds of tiles).
    for (const TileAtlas::Upload& u : tiles.uploads())
      queued_.push_back({tilePageTexture(u.page), 0, buffer, base + u.offset, u.x, u.y, u.w, u.h});
  }
  tiles.clearUploads();
  tiles.beginFrame();
  return Ok{};
}

Status Renderer::ensureBuffer(Buffer& b, VkDeviceSize need, VkBufferUsageFlags usage) {
  if (b.size >= need) return Ok{};
  destroyBuffer(b);
  VkDeviceSize size = 64 * 1024;
  while (size < need) size *= 2;
  VkBufferCreateInfo bci{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
  bci.size = size;
  bci.usage = usage;
  VmaAllocationCreateInfo aci{};
  aci.usage = VMA_MEMORY_USAGE_AUTO_PREFER_HOST;
  // Written once per frame by the CPU, read once by the GPU: persistently mapped system memory. Measured on
  // the RTX 3060 Ti (bench/RESULTS.md): device-local host-visible (ReBAR) memory made the CPU memcpy 4-6×
  // slower (~6.7 GB/s over PCIe) and the whole 10k-rect frame 1.6× slower than letting the GPU pull the
  // vertices from system RAM.
  aci.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT;
  VmaAllocationInfo info{};
  if (VkResult e = vmaCreateBuffer(gpu_->allocator(), &bci, &aci, &b.buffer, &b.alloc, &info); e != VK_SUCCESS)
    return vkError("vmaCreateBuffer(draw list)", e);
  b.mapped = info.pMappedData;
  b.size = size;
  return Ok{};
}

Status Renderer::frameBuffer(Buffer& b, KeptSize& kept, VkDeviceSize need, VkBufferUsageFlags usage) {
  if (b.size > KeptSize::kKeepBytes)
    if (const uint64_t to = kept.use(need, b.size, clock_())) {
      destroyBuffer(b);
      need = std::max<VkDeviceSize>(need, to);
    }
  return ensureBuffer(b, need, usage);
}

VkDeviceSize Renderer::drawBufferBytes() const noexcept {
  VkDeviceSize total = 0;
  for (const Buffer& b : vertexBuffers_) total += b.size;
  for (const Buffer& b : indexBuffers_) total += b.size;
  return total;
}

void Renderer::destroyBuffer(Buffer& b) noexcept {
  if (b.buffer) vmaDestroyBuffer(gpu_->allocator(), b.buffer, b.alloc);
  b = Buffer{};
}

Status Renderer::upload(uint32_t slot, const DrawList& dl) {
  const DrawLayer layer{&dl, kTransientLayer, 0};
  return upload(slot, std::span<const DrawLayer>(&layer, 1));
}

Status Renderer::upload(uint32_t slot, const FrameDesc& frame) {
  if (!frame.lit()) return upload(slot, frame.layers);
  if (frame.layers.size() >= kMaxFrameLayers) return Error{ErrorCode::InvalidArgument, "Renderer::upload: too many layers", {}};
  std::array<DrawLayer, kMaxFrameLayers> all{};
  std::copy(frame.layers.begin(), frame.layers.end(), all.begin());
  all[frame.layers.size()] = {frame.lights, kTransientLayer, 0};
  return upload(slot, std::span<const DrawLayer>(all.data(), frame.layers.size() + 1));
}

Status Renderer::upload(uint32_t slot, std::span<const DrawLayer> layers) {
  if (slot >= framesInFlight_) return Error{ErrorCode::InvalidArgument, "Renderer::upload: bad frame slot", {}};
  if (layers.size() > kMaxFrameLayers) return Error{ErrorCode::InvalidArgument, "Renderer::upload: too many layers", {}};
  for (const DrawLayer& l : layers)
    if (!l.list || (l.retained != kTransientLayer && l.retained >= kMaxRetainedLayers))
      return Error{ErrorCode::InvalidArgument, "Renderer::upload: null list or bad retained-layer id", {}};
  retireSlot(slot);
  ++stats_.framesUploaded;
  bindingCount_[slot] = 0;
  if (Status s = stageAtlas(); !s) return s;
  if (Status s = stageTiles(); !s) return s;
  bindShared(slot);  // VP.6
  if (terrain_)
    if (Status s = terrain_->bind(slot); !s) return s;
  // Bind every queued upload (and the chunks holding its bytes) to this frame. Swaps keep the capacities.
  for (uint32_t c : openChunks_) vmaFlushAllocation(gpu_->allocator(), chunks_[c].alloc, 0, chunks_[c].used);
  slotChunks_[slot].swap(openChunks_);
  slotCopies_[slot].swap(queued_);
  std::sort(slotCopies_[slot].begin(), slotCopies_[slot].end(), [](const Copy& a, const Copy& b) {
    if (a.batch != b.batch) return a.batch < b.batch;
    if (a.tex != b.tex) return a.tex < b.tex;
    return a.buffer < b.buffer;
  });

  // Transient layers go back to back into the slot's buffers (each draws with its own vertex base).
  VkDeviceSize vBytes = 0, iBytes = 0;
  for (const DrawLayer& l : layers)
    if (l.retained == kTransientLayer) {
      vBytes += l.list->vertices().size_bytes();
      iBytes += l.list->indices().size_bytes();
    }
  if (iBytes) {
    if (Status s = frameBuffer(vertexBuffers_[slot], vertexKept_[slot], vBytes, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT); !s) return s;
    if (Status s = frameBuffer(indexBuffers_[slot], indexKept_[slot], iBytes, VK_BUFFER_USAGE_INDEX_BUFFER_BIT); !s) return s;
  }
  uint32_t vtxBase = 0, idxBase = 0;
  for (size_t k = 0; k < layers.size(); ++k) {
    const DrawLayer& l = layers[k];
    const auto v = l.list->vertices();
    const auto i = l.list->indices();
    LayerBinding& b = bindings_[slot][k];
    if (l.retained == kTransientLayer) {
      b = {vertexBuffers_[slot].buffer, indexBuffers_[slot].buffer, static_cast<int32_t>(vtxBase), idxBase};
      if (!i.empty()) {
        std::memcpy(static_cast<Vertex*>(vertexBuffers_[slot].mapped) + vtxBase, v.data(), v.size_bytes());
        std::memcpy(static_cast<uint32_t*>(indexBuffers_[slot].mapped) + idxBase, i.data(), i.size_bytes());
        stats_.vertexBytesUploaded += v.size_bytes() + i.size_bytes();
        stats_.vertices += v.size();
        stats_.indices += i.size();
      }
      vtxBase += static_cast<uint32_t>(v.size());
      idxBase += static_cast<uint32_t>(i.size());
      continue;
    }
    Retained& r = retained_[l.retained];
    if (!r.valid[slot] || r.version[slot] != l.version) {
      r.valid[slot] = false;
      if (!i.empty()) {
        if (Status s = ensureBuffer(r.vertices[slot], v.size_bytes(), VK_BUFFER_USAGE_VERTEX_BUFFER_BIT); !s) return s;
        if (Status s = ensureBuffer(r.indices[slot], i.size_bytes(), VK_BUFFER_USAGE_INDEX_BUFFER_BIT); !s) return s;
        std::memcpy(r.vertices[slot].mapped, v.data(), v.size_bytes());
        std::memcpy(r.indices[slot].mapped, i.data(), i.size_bytes());
        vmaFlushAllocation(gpu_->allocator(), r.vertices[slot].alloc, 0, v.size_bytes());
        vmaFlushAllocation(gpu_->allocator(), r.indices[slot].alloc, 0, i.size_bytes());
        stats_.vertexBytesUploaded += v.size_bytes() + i.size_bytes();
        stats_.vertices += v.size();
        stats_.indices += i.size();
      }
      r.version[slot] = l.version;
      r.valid[slot] = true;
      ++stats_.retainedUploads;
    }
    if (!r.runsValid || r.runsVersion != l.version) {
      // Once per content version: split every command into runs of kRunIndices indices with their bounds.
      r.runs.clear();
      r.cmdRuns.clear();
      for (const DrawCmd& c : l.list->commands()) {
        r.cmdRuns.push_back(static_cast<uint32_t>(r.runs.size()));
        for (uint32_t at = c.idxOffset, end = c.idxOffset + c.idxCount; at < end; at += kRunIndices) {
          const uint32_t n = std::min(kRunIndices, end - at);
          IndexRun run{at, n, 3.0e38f, 3.0e38f, -3.0e38f, -3.0e38f};
          for (uint32_t j = at; j < at + n; ++j) {
            const Vec2 p = v[i[j]].pos;
            run.x0 = std::min(run.x0, p.x);
            run.y0 = std::min(run.y0, p.y);
            run.x1 = std::max(run.x1, p.x);
            run.y1 = std::max(run.y1, p.y);
          }
          r.runs.push_back(run);
        }
      }
      r.cmdRuns.push_back(static_cast<uint32_t>(r.runs.size()));
      r.runsVersion = l.version;
      r.runsValid = true;
    }
    b = {r.vertices[slot].buffer, r.indices[slot].buffer, 0, 0, &r};
  }
  bindingCount_[slot] = static_cast<uint32_t>(layers.size());
  // No-ops on HOST_COHERENT memory (the usual case); required for correctness otherwise.
  if (iBytes) {
    vmaFlushAllocation(gpu_->allocator(), vertexBuffers_[slot].alloc, 0, vBytes);
    vmaFlushAllocation(gpu_->allocator(), indexBuffers_[slot].alloc, 0, iBytes);
  }
  bindPictures(slot);  // LOD.1 (last: a frame that failed above leaves the jobs for the next one)
  return Ok{};
}

// RT-safe in the sense of the UI thread's frame path: no allocation once the scratch vectors have grown, no
// waits.
void Renderer::recordTransfers(VkCommandBuffer cb, uint32_t slot) noexcept {
  if (slot >= framesInFlight_) return;
  recordShared(cb, slot);  // VP.6: shared textures written since the last frame (GPU copies, mip chains)
  recordCopies(cb, slot);
  if (terrain_) terrain_->record(cb, slot);  // VS.0: textures drawn from what was just copied
  if (picturesGpu_) picturesGpu_->record(cb, slot);  // LOD.1: pictures, which may show any of these
}

void Renderer::recordCopies(VkCommandBuffer cb, uint32_t slot) noexcept {
  const std::vector<Copy>& copies = slotCopies_[slot];
  if (copies.empty()) return;

  // Distinct textures (copies are sorted by batch, then texture): one layout transition each, both ways.
  barriers_.clear();
  VkPipelineStageFlags2 readers = VK_PIPELINE_STAGE_2_NONE;
  for (const Copy& c : copies) {
    const Texture& t = textures_[c.tex];
    if (t.state == TexState::Free || !t.image) continue;
    bool seen = false;
    for (const VkImageMemoryBarrier2& b : barriers_) seen = seen || b.image == t.image;
    if (seen) continue;
    readers |= t.readers;
    VkImageMemoryBarrier2 b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2};
    // Earlier frames' shaders may still be sampling the texels about to be replaced (write-after-read:
    // an execution dependency suffices); a first upload discards the undefined contents.
    b.srcStageMask = t.initialized ? t.readers : VK_PIPELINE_STAGE_2_NONE;
    b.srcAccessMask = VK_ACCESS_2_NONE;
    b.dstStageMask = VK_PIPELINE_STAGE_2_COPY_BIT;
    b.dstAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
    b.oldLayout = t.initialized ? VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL : VK_IMAGE_LAYOUT_UNDEFINED;
    b.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.image = t.image;
    b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    barriers_.push_back(b);
  }
  if (barriers_.empty()) return;
  VkDependencyInfo di{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
  di.imageMemoryBarrierCount = static_cast<uint32_t>(barriers_.size());
  di.pImageMemoryBarriers = barriers_.data();
  vkCmdPipelineBarrier2(cb, &di);

  // One vkCmdCopyBufferToImage per (batch, texture, staging buffer) group.
  uint32_t batch = 0;
  for (size_t i = 0; i < copies.size();) {
    const Copy& first = copies[i];
    if (first.batch != batch) {
      // Overlapping copies of a later batch must land after the earlier ones (write-after-write).
      VkMemoryBarrier2 mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER_2};
      mb.srcStageMask = mb.dstStageMask = VK_PIPELINE_STAGE_2_COPY_BIT;
      mb.srcAccessMask = mb.dstAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
      VkDependencyInfo md{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
      md.memoryBarrierCount = 1;
      md.pMemoryBarriers = &mb;
      vkCmdPipelineBarrier2(cb, &md);
      batch = first.batch;
    }
    regions_.clear();
    size_t j = i;
    for (; j < copies.size() && copies[j].batch == first.batch && copies[j].tex == first.tex && copies[j].buffer == first.buffer; ++j) {
      const Copy& c = copies[j];
      VkBufferImageCopy r{};
      r.bufferOffset = c.offset;
      r.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
      r.imageOffset = {static_cast<int32_t>(c.x), static_cast<int32_t>(c.y), 0};
      r.imageExtent = {c.w, c.h, 1};
      regions_.push_back(r);
    }
    const Texture& t = textures_[first.tex];
    if (t.state != TexState::Free && t.image) {
      vkCmdCopyBufferToImage(cb, first.buffer, t.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                             static_cast<uint32_t>(regions_.size()), regions_.data());
      stats_.copiesRecorded += regions_.size();
    }
    i = j;
  }

  for (VkImageMemoryBarrier2& b : barriers_) {
    b.srcStageMask = VK_PIPELINE_STAGE_2_COPY_BIT;
    b.srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
    b.dstStageMask = readers;
    b.dstAccessMask = VK_ACCESS_2_SHADER_SAMPLED_READ_BIT;
    b.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    b.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
  }
  vkCmdPipelineBarrier2(cb, &di);
  for (const Copy& c : copies) textures_[c.tex].initialized = textures_[c.tex].image != VK_NULL_HANDLE;
}

VkDeviceSize Renderer::atlasGpuBytes() const noexcept {
  VkDeviceSize total = 0;
  for (uint32_t p = 0; p < atlasPagesCreated_; ++p) {
    VmaAllocationInfo info{};
    vmaGetAllocationInfo(gpu_->allocator(), textures_[atlasPageTexture(p)].alloc, &info);
    total += info.size;
  }
  return total;
}

VkDeviceSize Renderer::tilesGpuBytes() const noexcept {
  VkDeviceSize total = 0;
  for (uint32_t p = 0; p < tilePagesCreated_; ++p) {
    VmaAllocationInfo info{};
    vmaGetAllocationInfo(gpu_->allocator(), textures_[tilePageTexture(p)].alloc, &info);
    total += info.size;
  }
  return total;
}

void Renderer::record(VkCommandBuffer cb, uint32_t slot, const DrawList& dl) const noexcept {
  const DrawLayer layer{&dl, kTransientLayer, 0};
  FrameDesc f;
  f.layers = std::span<const DrawLayer>(&layer, 1);
  record(cb, slot, f);
}

// RT-safe in the sense of the UI thread's frame path: no allocation, no waits.
void Renderer::record(VkCommandBuffer cb, uint32_t slot, const FrameDesc& frame) const noexcept {
  if (slot < framesInFlight_ && frame.layers.size() + (frame.lit() ? 1 : 0) == bindingCount_[slot]) recordLayers(cb, slot, frame, 0);
}

void Renderer::recordLights(VkCommandBuffer cb, uint32_t slot, const FrameDesc& frame) const noexcept {
  if (slot >= framesInFlight_ || !frame.lit() || frame.layers.size() + 1 != bindingCount_[slot]) return;
  const DrawLayer layer{frame.lights, kTransientLayer, 0};
  FrameDesc f;
  f.layers = std::span<const DrawLayer>(&layer, 1);
  recordLayers(cb, slot, f, frame.layers.size());
}

void Renderer::recordLayers(VkCommandBuffer cb, uint32_t slot, const FrameDesc& frame, size_t first) const noexcept {
  if (frame.layers.empty()) return;
  const DrawList& any = *frame.layers[0].list;
  const int32_t tw = static_cast<int32_t>(any.targetWidth()), th = static_cast<int32_t>(any.targetHeight());
  if (tw <= 0 || th <= 0) return;

  // Partial frame: the damage rects (clamped to the target) are cleared, then every draw is scissored to them.
  constexpr uint32_t kMaxDamage = 64;
  ClipRect damage[kMaxDamage];
  uint32_t nDamage = 0;
  if (!frame.full) {
    VkClearRect clears[kMaxDamage];
    for (const ClipRect& d : frame.damage) {
      if (nDamage == kMaxDamage) break;
      const ClipRect c{std::max(d.x0, 0), std::max(d.y0, 0), std::min(d.x1, tw), std::min(d.y1, th)};
      if (c.x1 <= c.x0 || c.y1 <= c.y0) continue;
      clears[nDamage] = {{{c.x0, c.y0}, {static_cast<uint32_t>(c.x1 - c.x0), static_cast<uint32_t>(c.y1 - c.y0)}}, 0, 1};
      damage[nDamage++] = c;
    }
    if (nDamage == 0) return;
    VkClearAttachment att{};
    att.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    att.colorAttachment = 0;
    att.clearValue.color = {{redOf(frame.clear) / 255.0f, greenOf(frame.clear) / 255.0f, blueOf(frame.clear) / 255.0f,
                             alphaOf(frame.clear) / 255.0f}};
    vkCmdClearAttachments(cb, 1, &att, nDamage, clears);
  }

  const VkViewport viewport{0.0f, 0.0f, static_cast<float>(tw), static_cast<float>(th), 0.0f, 1.0f};
  vkCmdSetViewport(cb, 0, 1, &viewport);
  const PushConstants pc{{2.0f / static_cast<float>(tw), 2.0f / static_cast<float>(th)}, {-1.0f, -1.0f}};
  vkCmdPushConstants(cb, layout_, VK_SHADER_STAGE_VERTEX_BIT, 0, sizeof pc, &pc);

  uint32_t boundBlend = UINT32_MAX;
  VkDescriptorSet boundSet = VK_NULL_HANDLE;
  VkBuffer boundVb = VK_NULL_HANDLE, boundIb = VK_NULL_HANDLE;
  ClipRect boundClip{-1, -1, -1, -1};
  const VkDeviceSize zero = 0;
  uint32_t reached = 0;  // OPT D5: the damage rect the last command drawn lay in
  uint64_t commands = 0, clipTests = 0, draws = 0, scissors = 0, textureBinds = 0;
  const auto draw = [&](uint32_t count, uint32_t firstIndex, int32_t vertexBase) {
    vkCmdDrawIndexed(cb, count, 1, firstIndex, vertexBase, 0);
    ++draws;
  };
  for (size_t k = 0; k < frame.layers.size(); ++k) {
    const DrawList& dl = *frame.layers[k].list;
    const LayerBinding& b = bindings_[slot][first + k];
    if (dl.empty() || !b.vertices || !b.indices) continue;
    if (b.vertices != boundVb) {
      boundVb = b.vertices;
      vkCmdBindVertexBuffers(cb, 0, 1, &b.vertices, &zero);
    }
    if (b.indices != boundIb) {
      boundIb = b.indices;
      vkCmdBindIndexBuffer(cb, b.indices, 0, VK_INDEX_TYPE_UINT32);
    }
    const auto cmds = dl.commands();
    for (size_t ci = 0; ci < cmds.size(); ++ci) {
      const DrawCmd& c = cmds[ci];
      if (c.idxCount == 0) continue;
      if (isPicturePageTexture(c.texture) && textures_[c.texture].state == TexState::Free) continue;  // LOD.1: no memory for it (not the sprites)
      const ClipRect clip{std::max(c.clip.x0, 0), std::max(c.clip.y0, 0), std::min(c.clip.x1, tw), std::min(c.clip.y1, th)};
      if (clip.x1 <= clip.x0 || clip.y1 <= clip.y0) continue;
      // Full frame: one draw. Partial: one draw per damage rect it reaches (the rects are disjoint, so each
      // pixel still sees every primitive exactly once). The tree paints rect by rect, so a command mostly lies in the rect of
      // the one before it, whole: that rect first, and none after the one that holds all of it.
      ++commands;
      const uint32_t passes = frame.full ? 1 : nDamage, start = reached;
      bool whole = false;
      for (uint32_t pass = 0; pass < passes && !whole; ++pass) {
        ClipRect sc = clip;
        if (!frame.full) {
          const uint32_t r = start + pass < nDamage ? start + pass : start + pass - nDamage;
          const ClipRect& d = damage[r];
          ++clipTests;
          sc = {std::max(clip.x0, d.x0), std::max(clip.y0, d.y0), std::min(clip.x1, d.x1), std::min(clip.y1, d.y1)};
          if (sc.x1 <= sc.x0 || sc.y1 <= sc.y0) continue;
          reached = r;
          whole = sc == clip;
        }
        if (static_cast<uint32_t>(c.blend) != boundBlend) {
          boundBlend = static_cast<uint32_t>(c.blend);
          vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, pipelines_[boundBlend]);
        }
        // Unknown or destroyed ids fall back to the shared sprites (page 0). kAtlasTexture and page 0 share a
        // set, so switching between them binds nothing.
        const TextureId tex = c.texture < kMaxTextures && textures_[c.texture].state != TexState::Free ? c.texture : kAtlasTexture;
        const VkDescriptorSet set = textures_[tex].set;
        if (set != boundSet) {
          boundSet = set;
          vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, layout_, 0, 1, &set, 0, nullptr);
          ++textureBinds;
        }
        if (!(sc == boundClip)) {
          boundClip = sc;
          const VkRect2D r2{{sc.x0, sc.y0}, {static_cast<uint32_t>(sc.x1 - sc.x0), static_cast<uint32_t>(sc.y1 - sc.y0)}};
          vkCmdSetScissor(cb, 0, 1, &r2);
          ++scissors;
        }
        if (frame.full || !b.retained) {
          draw(c.idxCount, b.indexBase + c.idxOffset, b.vertexBase);
          continue;
        }
        // Retained layer, partial frame: only the runs whose vertices reach the scissor (a pixel is covered only
        // if its centre is inside a triangle, so inside the triangle's vertex bounds). Consecutive runs merge.
        const float sx0 = static_cast<float>(sc.x0), sy0 = static_cast<float>(sc.y0);
        const float sx1 = static_cast<float>(sc.x1), sy1 = static_cast<float>(sc.y1);
        uint32_t runFirst = 0, count = 0;
        for (uint32_t ri = b.retained->cmdRuns[ci], re = b.retained->cmdRuns[ci + 1]; ri < re; ++ri) {
          const IndexRun& run = b.retained->runs[ri];
          if (run.x1 >= sx0 && run.x0 <= sx1 && run.y1 >= sy0 && run.y0 <= sy1) {
            if (count == 0) runFirst = run.first;
            count += run.count;
          } else if (count) {
            draw(count, b.indexBase + runFirst, b.vertexBase);
            count = 0;
          }
        }
        if (count) draw(count, b.indexBase + runFirst, b.vertexBase);
      }
    }
  }
  stats_.commands += commands;
  stats_.clipTests += clipTests;
  stats_.draws += draws;
  stats_.scissors += scissors;
  stats_.textureBinds += textureBinds;
}

}  // namespace pq::ui
