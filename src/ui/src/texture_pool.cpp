// Widget-owned textures (pq/ui/texture_pool.h): forwards to the renderer while it lives.

#include "pq/ui/texture_pool.h"

#include <cstring>

#include "pq/ui/renderer.h"

namespace pq::ui {

Result<TextureId> TexturePool::create(uint32_t w, uint32_t h, TextureFilter filter) {
  Image img;
  img.width = w;
  img.height = h;
  img.rgba.assign(static_cast<size_t>(w) * h * 4, 0);
  return create(img, filter);
}

Result<TextureId> TexturePool::create(const Image& img, TextureFilter filter) {
  if (renderer_ == nullptr) return Error{ErrorCode::Device, "TexturePool: no renderer", {}};
  bytes_ += img.rgba.size();
  ++creates_;
  return renderer_->createTexture(img, filter);
}

Status TexturePool::update(TextureId id, const TextureRect& rect, std::span<const uint8_t> rgba, uint32_t rowPitch) {
  if (renderer_ == nullptr) return Error{ErrorCode::Device, "TexturePool: no renderer", {}};
  bytes_ += static_cast<uint64_t>(rect.w) * rect.h * 4;
  ++updates_;
  return renderer_->updateTexture(id, rect, rgba, rowPitch);
}

void TexturePool::destroy(TextureId id) noexcept {
  if (renderer_ != nullptr) (void)renderer_->destroyTexture(id);
}

Result<TextureId> TexturePool::createLevels(uint32_t w, uint32_t h, float fill) {
  if (renderer_ == nullptr) return Error{ErrorCode::Device, "TexturePool: no renderer", {}};
  bytes_ += static_cast<uint64_t>(w) * h * 4;
  ++creates_;
  return renderer_->createLevels(w, h, fill);
}

Result<TextureId> TexturePool::createTarget(uint32_t w, uint32_t h) {
  if (renderer_ == nullptr) return Error{ErrorCode::Device, "TexturePool: no renderer", {}};
  ++creates_;
  return renderer_->createTarget(w, h);
}

Status TexturePool::renderTerrain(const TerrainPass& pass) {
  if (renderer_ == nullptr) return Error{ErrorCode::Device, "TexturePool: no renderer", {}};
  return renderer_->queueTerrain(pass);
}

bool TexturePool::sharedSupported() const noexcept { return renderer_ != nullptr && renderer_->sharedTexturesSupported(); }

bool TexturePool::adapterLuid(uint8_t out[8]) const noexcept {
  if (renderer_ == nullptr || !renderer_->sharedTexturesSupported()) return false;
  std::memcpy(out, renderer_->gpu().luid(), 8);
  return true;
}

Result<TextureId> TexturePool::importShared(void* ntHandle, uint32_t w, uint32_t h) {
  if (renderer_ == nullptr) return Error{ErrorCode::Device, "TexturePool: no renderer", {}};
  return renderer_->importSharedTexture(ntHandle, w, h);
}

Status TexturePool::sharedWritten(TextureId id) {
  if (renderer_ == nullptr) return Error{ErrorCode::Device, "TexturePool: no renderer", {}};
  ++updates_;
  return renderer_->sharedTextureWritten(id);
}

}  // namespace pq::ui
