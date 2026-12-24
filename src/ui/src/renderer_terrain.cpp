// VS.0: the renderer's terrain passes (renderer_terrain.h). Shaders: src/ui/shaders/terrain*.

#include "renderer_terrain.h"

#include <vk_mem_alloc.h>

#include <algorithm>
#include <cstring>

namespace pq::ui {

namespace {

const uint32_t kSurfaceVert[] =
#include "terrain.vert.spv.inc"
    ;
const uint32_t kSurfaceFrag[] =
#include "terrain.frag.spv.inc"
    ;
const uint32_t kLineVert[] =
#include "terrain_line.vert.spv.inc"
    ;
const uint32_t kLineFrag[] =
#include "terrain_line.frag.spv.inc"
    ;
const uint32_t kFrontVert[] =
#include "terrain_front.vert.spv.inc"
    ;
const uint32_t kFrontFrag[] =
#include "terrain_front.frag.spv.inc"
    ;

const uint32_t kSheetVert[] =
#include "terrain_sheet.vert.spv.inc"
    ;
const uint32_t kSheetFrag[] =
#include "terrain_sheet.frag.spv.inc"
    ;

constexpr VkFormat kColour = VK_FORMAT_R8G8B8A8_UNORM;
// 16 bits: the depth separates a plane from the terrain, nothing else (the terrain itself is in painter's order), and
// it is as large as the colour at 32.
constexpr VkFormat kDepth = VK_FORMAT_D16_UNORM;
// 8 samples where the picture is small enough that several slices share a pixel, 4 once they are spread out.
constexpr uint64_t kEightSamplePixels = 1500000;
constexpr uint32_t kMaxPasses = 96;           // a frame's (each needs three textures of a table of 246)
constexpr uint64_t kIdleFrames = 600;         // a target no pass used for this many frames is freed

// std140, as `View` in terrain_common.glsl.
struct ViewBlock {
  float R0[4], R1[4], R2[4], xf[4], size[4], level[4], look[4], line[4], glow[4], line2[4];
  float pic0[4], pic1[4], pic2[4], ground[4], rules[kTerrainRules], pic3[4], tints[kTerrainTints][4], field[4], above[4], below[4];
  float sheet0[4], sheet1[4], sheet2[4], sheet3[4], sheet4[4], sheetAbove[4], sheetBelow[4], sheetFlat[4], sheet5[4];
};
struct Push {
  int32_t mode, flip, row;
};
// VS.10: a picture's terrain seen straight from the front: a row's depth moves nothing on the screen, and there is no light and no bar
// line on it (terrain_front.vert).
bool fromFront(const TerrainView& v, const TerrainPicture& c) noexcept {
  return c.texture != 0 && v.R[2] == 0.0f && v.R[5] == 0.0f && v.perspK == 0.0f && v.shading == 0.0f && v.emissive == 1.0f && c.barAlpha == 0.0f;
}
static_assert(sizeof(TerrainRow) == 32, "two vec4 a row (terrain_vertex.glsl)");
static_assert(sizeof(TerrainRowLook) == 32 && kTerrainRules == 16, "two vec4 a row, four of rules (terrain_vertex.glsl, terrain_common.glsl)");

}  // namespace

Status Renderer::queueTerrain(const TerrainPass& p) {
  if (!terrain_) {  // the first terrain
    auto g = std::make_unique<TerrainGpu>(*this);
    if (Status s = g->create(); !s) return s;
    terrain_ = std::move(g);
  }
  return terrain_->queue(p);
}

Renderer::TerrainGpu::~TerrainGpu() {  // (the device is idle: Renderer::~Renderer)
  const VkDevice dev = r.gpu_->device();
  for (const Target& t : targets) destroy(t);
  for (const Target& t : retiring) destroy(t);
  for (Slot& s : slots) {
    r.destroyBuffer(s.buffer);
    if (s.pool) vkDestroyDescriptorPool(dev, s.pool, nullptr);  // frees the sets
  }
  for (auto& of : pipelines)
    for (VkPipeline p : of)
      if (p) vkDestroyPipeline(dev, p, nullptr);
  if (layout) vkDestroyPipelineLayout(dev, layout, nullptr);
  if (setLayout) vkDestroyDescriptorSetLayout(dev, setLayout, nullptr);
}

Status Renderer::TerrainGpu::create() {
  const VkDevice dev = r.gpu_->device();
  VkPhysicalDeviceProperties props{};
  vkGetPhysicalDeviceProperties(r.gpu_->physicalDevice(), &props);
  const VkSampleCountFlags can = props.limits.framebufferColorSampleCounts & props.limits.framebufferDepthSampleCounts;
  if (!(can & VK_SAMPLE_COUNT_8_BIT)) samples[0] = VK_SAMPLE_COUNT_4_BIT;  // (4 is guaranteed)
  align = std::max<VkDeviceSize>({16, props.limits.minUniformBufferOffsetAlignment, props.limits.minStorageBufferOffsetAlignment});

  VkDescriptorSetLayoutBinding b[5]{};
  for (uint32_t i = 0; i < 5; ++i) {
    b[i].binding = i;
    b[i].descriptorCount = 1;
    // The levels in both stages: a pixel may want the field again (VS.7: where it stands against a threshold).
    b[i].stageFlags = i == 1 ? VK_SHADER_STAGE_FRAGMENT_BIT
                      : i >= 3 ? VK_SHADER_STAGE_VERTEX_BIT
                               : VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
    b[i].descriptorType = i < 2 || i == 4 ? VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER
                          : i == 2 ? VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER
                                   : VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
  }
  VkDescriptorSetLayoutCreateInfo slci{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
  slci.bindingCount = 5;
  slci.pBindings = b;
  if (VkResult e = vkCreateDescriptorSetLayout(dev, &slci, nullptr, &setLayout); e != VK_SUCCESS)
    return vkError("vkCreateDescriptorSetLayout(terrain)", e);
  VkPushConstantRange pcr{VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(Push)};
  VkPipelineLayoutCreateInfo plci{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
  plci.setLayoutCount = 1;
  plci.pSetLayouts = &setLayout;
  plci.pushConstantRangeCount = 1;
  plci.pPushConstantRanges = &pcr;
  if (VkResult e = vkCreatePipelineLayout(dev, &plci, nullptr, &layout); e != VK_SUCCESS)
    return vkError("vkCreatePipelineLayout(terrain)", e);
  for (uint32_t s = 0; s < r.framesInFlight_; ++s) {
    const VkDescriptorPoolSize ps[3] = {{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 3 * kMaxPasses},
                                        {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, kMaxPasses},
                                        {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, kMaxPasses}};
    VkDescriptorPoolCreateInfo dpci{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    dpci.maxSets = kMaxPasses;
    dpci.poolSizeCount = 3;
    dpci.pPoolSizes = ps;
    if (VkResult e = vkCreateDescriptorPool(dev, &dpci, nullptr, &slots[s].pool); e != VK_SUCCESS)
      return vkError("vkCreateDescriptorPool(terrain)", e);
  }
  return Ok{};
}

Status Renderer::TerrainGpu::pipelinesFor(uint32_t which) {
  const uint32_t kinds = which == kDirect ? kKinds : Front;
  if (std::all_of(pipelines[which], pipelines[which] + kinds, [](VkPipeline p) { return p != VK_NULL_HANDLE; })) return Ok{};
  const VkDevice dev = r.gpu_->device();
  struct Code {
    const uint32_t* spv;
    size_t bytes;
    VkShaderStageFlagBits stage;
  };
  const Code code[kKinds][2] = {
      {{kSurfaceVert, sizeof kSurfaceVert, VK_SHADER_STAGE_VERTEX_BIT}, {kSurfaceFrag, sizeof kSurfaceFrag, VK_SHADER_STAGE_FRAGMENT_BIT}},
      {{kLineVert, sizeof kLineVert, VK_SHADER_STAGE_VERTEX_BIT}, {kLineFrag, sizeof kLineFrag, VK_SHADER_STAGE_FRAGMENT_BIT}},
      {{kSheetVert, sizeof kSheetVert, VK_SHADER_STAGE_VERTEX_BIT}, {kSheetFrag, sizeof kSheetFrag, VK_SHADER_STAGE_FRAGMENT_BIT}},
      {{kFrontVert, sizeof kFrontVert, VK_SHADER_STAGE_VERTEX_BIT}, {kFrontFrag, sizeof kFrontFrag, VK_SHADER_STAGE_FRAGMENT_BIT}}};
  for (uint32_t kind = 0; kind < kinds; ++kind) {
    if (pipelines[which][kind]) continue;
    VkShaderModuleCreateInfo mci[2]{};
    VkPipelineShaderStageCreateInfo stages[2]{};
    for (int i = 0; i < 2; ++i) {  // (Vulkan 1.3 has no module-less stage: made here, destroyed below)
      mci[i].sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
      mci[i].codeSize = code[kind][i].bytes;
      mci[i].pCode = code[kind][i].spv;
      stages[i].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
      stages[i].stage = code[kind][i].stage;
      stages[i].pName = "main";
    }
    VkResult e = vkCreateShaderModule(dev, &mci[0], nullptr, &stages[0].module);
    if (e == VK_SUCCESS) e = vkCreateShaderModule(dev, &mci[1], nullptr, &stages[1].module);
    if (e == VK_SUCCESS) {
      VkPipelineVertexInputStateCreateInfo vi{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};  // (none)
      VkPipelineInputAssemblyStateCreateInfo ia{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
      ia.topology = kind == Line ? VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST : VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP;
      VkPipelineViewportStateCreateInfo vp{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
      vp.viewportCount = vp.scissorCount = 1;
      VkPipelineRasterizationStateCreateInfo rs{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
      rs.polygonMode = VK_POLYGON_MODE_FILL;
      rs.cullMode = VK_CULL_MODE_NONE;
      rs.lineWidth = 1.0f;
      VkPipelineMultisampleStateCreateInfo ms{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
      ms.rasterizationSamples = samples[which];
      // Painter's order decides what is seen (rows fade and blend); the surface leaves its depth behind for what is
      // drawn after it in the pass. A stroke's fringe and halo are no surface: no depth.
      VkPipelineDepthStencilStateCreateInfo ds{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
      ds.depthTestEnable = VK_TRUE;
      ds.depthWriteEnable = kind == Surface ? VK_TRUE : VK_FALSE;
      ds.depthCompareOp = VK_COMPARE_OP_ALWAYS;
      VkPipelineColorBlendAttachmentState att{};  // premultiplied throughout
      att.blendEnable = VK_TRUE;
      att.srcColorBlendFactor = att.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
      att.dstColorBlendFactor = att.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
      att.colorBlendOp = att.alphaBlendOp = VK_BLEND_OP_ADD;
      att.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
      VkPipelineColorBlendStateCreateInfo cb{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
      cb.attachmentCount = 1;
      cb.pAttachments = &att;
      const VkDynamicState dyn[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR, VK_DYNAMIC_STATE_DEPTH_TEST_ENABLE};
      VkPipelineDynamicStateCreateInfo dy{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
      dy.dynamicStateCount = 3;
      dy.pDynamicStates = dyn;
      VkPipelineRenderingCreateInfo rci{VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO};
      rci.colorAttachmentCount = 1;
      rci.pColorAttachmentFormats = &kColour;
      rci.depthAttachmentFormat = which == kDirect ? VK_FORMAT_UNDEFINED : kDepth;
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
      gp.layout = layout;
      e = vkCreateGraphicsPipelines(dev, r.pipelineCache_, 1, &gp, nullptr, &pipelines[which][kind]);
    }
    for (const VkPipelineShaderStageCreateInfo& s : stages)
      if (s.module) vkDestroyShaderModule(dev, s.module, nullptr);
    if (e != VK_SUCCESS) return vkError("terrain pipeline", e);
  }
  return Ok{};
}

void Renderer::TerrainGpu::retireTarget(uint32_t which) noexcept {
  Target& t = targets[which];
  if (t.color || t.depth) {
    t.retireAfter = r.slotSerial_;
    retiring.push_back(t);
  }
  t = Target{};
}

Status Renderer::TerrainGpu::targetFor(uint32_t which, uint32_t w, uint32_t h) {
  Target& t = targets[which];
  if (t.color && t.w >= w && t.h >= h) return Ok{};
  const uint32_t nw = std::max(t.w, w), nh = std::max(t.h, h);
  retireTarget(which);
  const VkDevice dev = r.gpu_->device();
  auto make = [&](VkFormat format, VkImageUsageFlags usage, VkImageAspectFlags aspect, VkImage& image, VmaAllocation_T*& alloc,
                  VkImageView& view) -> VkResult {
    VkImageCreateInfo ici{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    ici.imageType = VK_IMAGE_TYPE_2D;
    ici.format = format;
    ici.extent = {nw, nh, 1};
    ici.mipLevels = ici.arrayLayers = 1;
    ici.samples = samples[which];
    ici.tiling = VK_IMAGE_TILING_OPTIMAL;
    ici.usage = usage | VK_IMAGE_USAGE_TRANSIENT_ATTACHMENT_BIT;  // never stored: resolved, or gone with the pass
    VmaAllocationCreateInfo aci{};
    aci.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE;
    aci.flags = VMA_ALLOCATION_CREATE_DEDICATED_MEMORY_BIT;  // (large, and really given back when freed)
    if (VkResult e = vmaCreateImage(r.gpu_->allocator(), &ici, &aci, &image, &alloc, nullptr); e != VK_SUCCESS) return e;
    VkImageViewCreateInfo vci{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    vci.image = image;
    vci.viewType = VK_IMAGE_VIEW_TYPE_2D;
    vci.format = format;
    vci.subresourceRange = {aspect, 0, 1, 0, 1};
    return vkCreateImageView(dev, &vci, nullptr, &view);
  };
  VkResult e = make(kColour, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT, VK_IMAGE_ASPECT_COLOR_BIT, t.color, t.colorAlloc, t.colorView);
  if (e == VK_SUCCESS)
    e = make(kDepth, VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT, VK_IMAGE_ASPECT_DEPTH_BIT, t.depth, t.depthAlloc, t.depthView);
  if (e != VK_SUCCESS) {
    retireTarget(which);
    return vkError("terrain target", e);
  }
  t.w = nw;
  t.h = nh;
  t.usedAt = r.serial_;
  return Ok{};
}

void Renderer::TerrainGpu::destroy(const Target& t) noexcept {
  const VkDevice dev = r.gpu_->device();
  if (t.colorView) vkDestroyImageView(dev, t.colorView, nullptr);
  if (t.depthView) vkDestroyImageView(dev, t.depthView, nullptr);
  if (t.color) vmaDestroyImage(r.gpu_->allocator(), t.color, t.colorAlloc);
  if (t.depth) vmaDestroyImage(r.gpu_->allocator(), t.depth, t.depthAlloc);
}

Status Renderer::TerrainGpu::queue(const TerrainPass& p) {
  auto live = [this](TextureId id) { return id >= kFirstUserTexture && id < kMaxTextures && r.textures_[id].state == TexState::Live; };
  if (!live(p.levels) || !live(p.palette) || !live(p.out) || !r.textures_[p.out].target)
    return Error{ErrorCode::InvalidArgument, "queueTerrain: not live textures", {}};
  if (p.picture.texture != 0 && (!live(p.picture.texture) || p.looks.size() != p.rows.size() || p.picture.front >= p.rows.size() ||
                                 p.curves.size() > kTerrainMaxCurves || (p.sheet.heights != 0 && !live(p.sheet.heights))))
    return Error{ErrorCode::InvalidArgument, "queueTerrain: a picture that is not live, or not a look a row", {}};
  const Texture& out = r.textures_[p.out];
  if (p.w == 0 || p.h == 0 || p.w > out.width || p.h > out.height || p.rows.empty() || p.rows.size() > kTerrainMaxRows + kTerrainMoreRows)
    return Error{ErrorCode::InvalidArgument, "queueTerrain: bad size or rows", {}};
  const uint32_t which = fromFront(p.view, p.picture) ? kDirect : static_cast<uint64_t>(out.width) * out.height <= kEightSamplePixels ? 0 : 1;
  if (Status s = pipelinesFor(which); !s) return s;
  if (p.picture.texture != 0)  // (with the first one, not in the middle of a turn)
    if (Status s = pipelinesFor(kDirect); !s) return s;
  if (which != kDirect)
    if (Status s = targetFor(which, out.width, out.height); !s) return s;
  // The last request for a texture before a frame is the one drawn.
  uint32_t k = 0;
  while (k < queuedCount && queued[k].d.out != p.out) ++k;
  if (k == queuedCount) {
    if (k == kMaxPasses) return Error{ErrorCode::Overflow, "queueTerrain: too many in one frame", {}};
    if (++queuedCount > queued.size()) queued.emplace_back();
  }
  Pass& q = queued[k];
  q.d = p;
  q.rows.assign(p.rows.begin(), p.rows.end());
  q.looks.assign(p.looks.begin(), p.looks.end());
  q.curves.assign(p.curves.begin(), p.curves.end());
  q.ribs.assign(p.ribs.begin(), p.ribs.end());
  q.d.rows = {}, q.d.looks = {}, q.d.curves = {}, q.d.ribs = {};
  q.which = which;
  return Ok{};
}

void Renderer::TerrainGpu::drop(TextureId id) noexcept {
  for (uint32_t k = 0; k < queuedCount;) {
    const TerrainPass& d = queued[k].d;
    if (d.out == id || d.levels == id || d.palette == id || d.picture.texture == id || d.sheet.heights == id) std::swap(queued[k], queued[--queuedCount]);  // (any order: independent)
    else ++k;
  }
}

void Renderer::TerrainGpu::retire(uint32_t slot) noexcept {
  slots[slot].count = 0;
  for (uint32_t i = 0; i < 2; ++i)
    if (targets[i].color && queuedCount == 0 && r.serial_ > targets[i].usedAt + kIdleFrames) retireTarget(i);
  for (size_t i = 0; i < retiring.size();) {
    bool done = true;
    for (uint32_t s = 0; s < kMaxFramesInFlight; ++s)
      if (retiring[i].retireAfter[s] != 0 && r.slotSerial_[s] <= retiring[i].retireAfter[s]) done = false;
    if (!done) {
      ++i;
      continue;
    }
    destroy(retiring[i]);
    retiring[i] = retiring.back();
    retiring.pop_back();
  }
}

Status Renderer::TerrainGpu::bind(uint32_t slot) {
  if (queuedCount == 0) return Ok{};
  Slot& s = slots[slot];
  s.passes.swap(queued);  // (both keep their capacities, and their rows')
  s.count = queuedCount;
  queuedCount = 0;
  VkDeviceSize bytes = 0;
  auto up = [this](VkDeviceSize v) { return (v + align - 1) / align * align; };
  // The storage: the rows (two vec4 each), with a picture their looks (two) and the curves (three).
  const auto rowsOf = [](const Pass& p) { return p.rows.size() * sizeof(TerrainRow) + p.looks.size() * sizeof(TerrainRowLook) + p.curves.size() * 12 * sizeof(float) + p.ribs.size() * sizeof(TerrainRow); };
  for (uint32_t k = 0; k < s.count; ++k) bytes += up(sizeof(ViewBlock)) + up(rowsOf(s.passes[k]));
  if (Status st = r.ensureBuffer(s.buffer, bytes, VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT); !st) {
    s.count = 0;
    return st;
  }
  const VkDevice dev = r.gpu_->device();
  vkResetDescriptorPool(dev, s.pool, 0);  // (the slot's previous frame is done)
  s.sets.resize(s.count);
  VkDeviceSize at = 0;
  for (uint32_t k = 0; k < s.count; ++k) {
    const Pass& p = s.passes[k];
    const TerrainView& v = p.d.view;
    const TerrainLine& l = p.d.line;
    const bool halo = l.glow[0] > 0.0f || l.glow[1] > 0.0f || l.glow[2] > 0.0f;
    const float half = std::max({l.halfPx, l.corePx, halo ? 3.0f * l.widthPx : 0.0f}) + 1.0f;
    const TerrainPicture& c = p.d.picture;
    ViewBlock b = {{v.R[0], v.R[1], v.R[2], v.len[0]},
                         {v.R[3], v.R[4], v.R[5], v.len[1]},
                         {v.R[6], v.R[7], v.R[8], v.len[2]},
                         {v.sx, v.sy, v.cx, v.cy},
                         {static_cast<float>(p.d.w), static_cast<float>(p.d.h), v.perspK, v.height},
                         {v.floorDb, v.invRange, v.gamma, v.timeFade},
                         {v.shading, v.emissive, v.edgeFade, v.solid ? v.edgeFade : 1.0f},
                         {half, l.halfPx, l.corePx, l.widthPx},
                         {l.glow[0], l.glow[1], l.glow[2], halo ? l.glowMaxAge : -1.0f},
                         {l.bright0, l.bright1, 0.0f, 0.0f},
                         {c.rows, c.lines, c.row0, c.row1},
                         {c.bend, c.bendHz, c.hz0, c.octaves},
                         {c.lit, c.ruleAlpha, c.barAlpha, static_cast<float>(p.rows.size())},
                         {c.ground[0], c.ground[1], c.ground[2], c.texture != 0 ? 1.0f : 0.0f},
                         {},
                         {c.tint, 1.0f / c.rows, 1.0f / (c.lines + 2.0f), c.risen},
                         {},
                         {c.field.alpha, c.field.veil ? 1.0f : 0.0f, c.field.widthPx, c.field.dash},
                         {c.field.above.r, c.field.above.g, c.field.above.b, static_cast<float>(p.d.second)},
                         {c.field.below.r, c.field.below.g, c.field.below.b, 0.0f},
                         {p.d.sheet.at, p.d.sheet.perDb, p.d.sheet.even, p.d.sheet.heights != 0 ? p.d.sheet.alpha : 0.0f},
                         {p.d.sheet.fill, p.d.sheet.rim, 1.0f / std::max(p.d.sheet.fullDb, 1e-3f), p.d.sheet.behind},
                         {p.d.sheet.along.flat, p.d.sheet.along.full, p.d.sheet.across.flat, p.d.sheet.across.full},
                         {p.d.sheet.halves, p.d.sheet.curtain, p.d.sheet.shade, p.d.sheet.widthPx},
                         {1.0f / std::max(p.d.sheet.rowsPerLine, 1e-3f), p.d.sheet.linesPerBar, p.d.sheet.border.flat, p.d.sheet.border.full},
                         {p.d.sheet.above.r, p.d.sheet.above.g, p.d.sheet.above.b, p.rows.front().T},
                         {p.d.sheet.below.r, p.d.sheet.below.g, p.d.sheet.below.b, p.rows.back().T},
                         {p.d.sheet.flat.r, p.d.sheet.flat.g, p.d.sheet.flat.b, p.d.sheet.before},
                         {std::max(p.d.sheet.over, 1e-4f), std::max(p.d.sheet.under, 1e-4f), p.d.second != 0 ? c.second : 0.0f, c.back}};
    std::copy(std::begin(c.rules), std::end(c.rules), b.rules);
    for (uint32_t i = 0; i < kTerrainTints; ++i) std::copy_n(&c.tints[i].r, 3, b.tints[i]);
    if (c.texture != 0) {
      b.level[0] = c.lift, b.level[1] = c.thin;
      b.look[2] = c.wallAlpha, b.look[3] = 1.0f;  // (a curve has its own)
      b.line2[2] = p.rows[c.front].T, b.line2[3] = static_cast<float>(c.front);
    }
    auto* to = static_cast<uint8_t*>(s.buffer.mapped);
    const VkDescriptorBufferInfo vb{s.buffer.buffer, at, sizeof b};
    std::memcpy(to + at, &b, sizeof b);
    at += up(sizeof b);
    const size_t rowBytes = rowsOf(p);
    const VkDescriptorBufferInfo rb{s.buffer.buffer, at, rowBytes};
    uint8_t* next = to + at;
    const auto put = [&next](const void* from, size_t n) {
      if (n != 0) std::memcpy(next, from, n);
      next += n;
    };
    put(p.rows.data(), p.rows.size() * sizeof(TerrainRow));
    put(p.looks.data(), p.looks.size() * sizeof(TerrainRowLook));
    for (const TerrainCurve& x : p.curves) {
      const float packed[12] = {x.slot, x.fill, x.halfPx, x.glow, x.r, x.g, x.b, x.a, x.to, x.coat, 0.0f, 0.0f};
      put(packed, sizeof packed);
    }
    put(p.ribs.data(), p.ribs.size() * sizeof(TerrainRow));
    at += up(rowBytes);
    VkDescriptorSetAllocateInfo dai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    dai.descriptorPool = s.pool;
    dai.descriptorSetCount = 1;
    dai.pSetLayouts = &setLayout;
    if (VkResult e = vkAllocateDescriptorSets(dev, &dai, &s.sets[k]); e != VK_SUCCESS) {
      s.count = 0;
      return vkError("vkAllocateDescriptorSets(terrain)", e);
    }
    const VkDescriptorImageInfo img[2] = {
        {r.samplers_[1], r.textures_[p.d.levels].view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL},
        {r.samplers_[0], r.textures_[c.texture != 0 ? c.texture : p.d.palette].view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL}};
    const VkDescriptorImageInfo over{r.samplers_[1], r.textures_[p.d.sheet.heights != 0 ? p.d.sheet.heights : p.d.levels].view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    VkWriteDescriptorSet w[5]{};
    for (uint32_t i = 0; i < 5; ++i) {
      w[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
      w[i].dstSet = s.sets[k];
      w[i].dstBinding = i;
      w[i].descriptorCount = 1;
      w[i].descriptorType = i < 2 || i == 4 ? VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER
                            : i == 2 ? VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER
                                     : VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    }
    w[0].pImageInfo = &img[0];
    w[1].pImageInfo = &img[1];
    w[2].pBufferInfo = &vb;
    w[3].pBufferInfo = &rb;
    w[4].pImageInfo = &over;
    vkUpdateDescriptorSets(dev, 5, w, 0, nullptr);
    if (p.which != kDirect) targets[p.which].usedAt = r.serial_;
  }
  vmaFlushAllocation(r.gpu_->allocator(), s.buffer.alloc, 0, at);
  return Ok{};
}

void Renderer::TerrainGpu::record(VkCommandBuffer cb, uint32_t slot) noexcept {
  const Slot& s = slots[slot];
  constexpr VkPipelineStageFlags2 kDepthStages = VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT;
  for (uint32_t k = 0; k < s.count; ++k) {
    const Pass& p = s.passes[k];
    const bool direct = p.which == kDirect;
    const Target& t = targets[direct ? 0 : p.which];
    Texture& out = r.textures_[p.d.out];
    if ((!direct && !t.color) || !out.image) continue;
    // The shared target: the pass before it (of this frame or an earlier one) is done with it; its contents go. The
    // texture: earlier frames may still sample it (write after read); its contents go too.
    VkImageMemoryBarrier2 b[3];
    for (VkImageMemoryBarrier2& x : b) {
      x = {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2};
      x.srcStageMask = x.dstStageMask = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT;
      x.srcAccessMask = x.dstAccessMask = VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT;
      x.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
      x.newLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
      x.srcQueueFamilyIndex = x.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
      x.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    }
    b[0].image = t.color;
    b[0].dstAccessMask |= VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT;
    b[1].image = t.depth;
    b[1].srcStageMask = b[1].dstStageMask = kDepthStages;
    b[1].srcAccessMask = VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
    b[1].dstAccessMask = VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT | VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT;
    b[1].newLayout = VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL;
    b[1].subresourceRange.aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT;
    b[2].image = out.image;
    b[2].srcStageMask = VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT;
    b[2].srcAccessMask = VK_ACCESS_2_NONE;
    b[2].dstAccessMask |= VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT;  // (direct: blended into)
    VkDependencyInfo di{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    di.imageMemoryBarrierCount = direct ? 1 : 3;
    di.pImageMemoryBarriers = direct ? b + 2 : b;
    vkCmdPipelineBarrier2(cb, &di);

    VkRenderingAttachmentInfo ca{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
    ca.imageView = direct ? out.view : t.colorView;
    ca.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    ca.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
    ca.storeOp = direct ? VK_ATTACHMENT_STORE_OP_STORE : VK_ATTACHMENT_STORE_OP_DONT_CARE;
    if (!direct) {
      ca.resolveMode = VK_RESOLVE_MODE_AVERAGE_BIT;
      ca.resolveImageView = out.view;
      ca.resolveImageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    }
    VkRenderingAttachmentInfo da{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
    da.imageView = t.depthView;
    da.imageLayout = VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL;
    da.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
    da.storeOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    da.clearValue.depthStencil = {1.0f, 0};
    VkRenderingInfo ri{VK_STRUCTURE_TYPE_RENDERING_INFO};
    // The whole texture, not only the w × h drawn: past them it is transparent, whatever a stretched draw's filter reads.
    ri.renderArea = {{0, 0}, {out.width, out.height}};
    ri.layerCount = 1;
    ri.colorAttachmentCount = 1;
    ri.pColorAttachments = &ca;
    ri.pDepthAttachment = direct ? nullptr : &da;
    vkCmdBeginRendering(cb, &ri);
    const VkViewport vp{0.0f, 0.0f, static_cast<float>(p.d.w), static_cast<float>(p.d.h), 0.0f, 1.0f};
    const VkRect2D sc{{0, 0}, {p.d.w, p.d.h}};
    vkCmdSetViewport(cb, 0, 1, &vp);
    vkCmdSetScissor(cb, 0, 1, &sc);
    // (VS.10: nothing is drawn after a picture's terrain that would ask for its depth, and dozens of rows over each other would write it.)
    vkCmdSetDepthTestEnable(cb, p.d.picture.texture == 0 ? VK_TRUE : VK_FALSE);
    vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, layout, 0, 1, &s.sets[k], 0, nullptr);

    const TerrainView& v = p.d.view;
    const auto n = static_cast<uint32_t>(p.rows.size());
    const int32_t flip = v.R[6] < 0.0f ? 1 : 0;  // R[6]: how much the frequency axis faces the viewer
    VkPipeline bound = VK_NULL_HANDLE;
    auto draw = [&](Kind kind, int32_t mode, uint32_t row, uint32_t vertices, uint32_t instances) {
      if (instances == 0) return;
      if (pipelines[p.which][kind] != bound) {
        bound = pipelines[p.which][kind];
        vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, bound);
      }
      const Push push{mode, flip, static_cast<int32_t>(row)};
      vkCmdPushConstants(cb, layout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof push, &push);
      vkCmdDraw(cb, vertices, instances, 0, 0);
    };
    constexpr uint32_t kFace = 2 * kTerrainCols, kStrip = 2 * (kTerrainCols + 4), kCurve = 6 * (kTerrainCols - 1);
    if (p.d.picture.texture != 0) {  // VS.10: up to the front row, its wall and the curves in it, then what lies before it
      const uint32_t front = p.d.picture.front;
      const bool walls = p.d.picture.wallAlpha > 0.004f;
      // VS.25: the sheet, from behind to the front, its curtains in between. It lies above all the rest: before it along the lines of sight
      // that go down through the sheet, behind it along those that go up; which of the two is the same everywhere. (Up: seen from low down, where
      // the perspective makes a ceiling of it.) The rows need no such look: nobody gets behind them (cam3d::Limits).
      const bool sheet = p.d.sheet.heights != 0 && p.d.sheet.alpha > 0.0f && !direct, above = v.R[7] > v.perspK * v.R[4] * v.R[4] * v.len[1] * p.d.sheet.at;
      const auto sheets = [&] {
        const auto firstRib = static_cast<uint32_t>(4 * p.rows.size() + 3 * p.curves.size());  // (vec4s)
        uint32_t from = 0;
        for (uint32_t i = 0; i < p.ribs.size(); ++i) {
          const uint32_t after = std::min(static_cast<uint32_t>(p.ribs[i].invDT), n - 1);
          if (after > from) draw(Sheet, 0, from, kFace, after - from), from = after;
          draw(Sheet, 1, firstRib + 2 * i, kFace, 1);
        }
        if (n - 1 > from) draw(Sheet, 0, from, kFace, n - 1 - from);
      };
      if (sheet && !above) sheets();
      if (walls) draw(Surface, 1, 0, kFace, 1);
      const auto strips = [&](uint32_t first, uint32_t count) { direct ? draw(Front, 0, first, kFace, count) : draw(Surface, 0, first, kStrip, count); };
      strips(0, front);
      if (walls) draw(Surface, 1, front, kFace, 1);
      draw(Line, 2, 0, kCurve, static_cast<uint32_t>(p.curves.size()));
      if (!p.d.picture.through) draw(Line, 1, 0, kCurve, static_cast<uint32_t>(p.curves.size()));
      if (n > front + 2) {
        strips(front + 1, n - front - 2);
        if (walls) draw(Surface, 1, n - 1, kFace, 1);
      }
      if (sheet && above) sheets();
      if (p.d.picture.through) draw(Line, 1, 0, kCurve, static_cast<uint32_t>(p.curves.size()));
    } else if (v.solid) {
      const bool ends = v.edgeFade > 0.004f;
      const uint32_t newest = v.newestLast ? n - 1 : 0;
      if (ends) draw(Surface, 1, 0, kFace, 1);
      // Seen from behind, the leading edge is the deepest thing there is and the terrain has to be able to hide it.
      if (ends && !v.newestLast) draw(Line, 0, newest, kCurve, 1);
      draw(Surface, 0, 0, kStrip, n - 1);
      if (ends && n > 1) draw(Surface, 1, n - 1, kFace, 1);
      if (ends && v.newestLast) draw(Line, 0, newest, kCurve, 1);
    } else {
      draw(Line, 0, 0, kCurve, n);
    }
    vkCmdEndRendering(cb);

    VkImageMemoryBarrier2 e{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2};
    e.srcStageMask = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT;  // (a resolve is this stage's write)
    e.srcAccessMask = VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT;
    e.dstStageMask = VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT;
    e.dstAccessMask = VK_ACCESS_2_SHADER_SAMPLED_READ_BIT;
    e.oldLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    e.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    e.srcQueueFamilyIndex = e.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    e.image = out.image;
    e.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    VkDependencyInfo ed{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    ed.imageMemoryBarrierCount = 1;
    ed.pImageMemoryBarriers = &e;
    vkCmdPipelineBarrier2(cb, &ed);
    out.initialized = true;
  }
}

}  // namespace pq::ui
