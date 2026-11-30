#include "pq/engine/plugin_slot.h"

#include "pq/engine/program_image.h"

#include <algorithm>
#include <cstring>
#include <thread>

namespace pq::engine {

PluginSlot::PluginSlot(uint32_t maxBlockFrames, ProcessFn fn, void* user, bool passThrough)
    : fn_(fn), user_(user), maxFrames_(std::max<uint32_t>(maxBlockFrames, 1)), passThrough_(passThrough),
      cache_(static_cast<size_t>(kPluginChannels) * std::max<uint32_t>(maxBlockFrames, 1), 0.0f) {}

void PluginSlot::passThrough(const PluginCall& c, bool through) noexcept {  // RT-safe
  for (uint32_t ch = 0; ch < c.numOut && ch < kPluginChannels; ++ch) {
    if (c.out[ch] == nullptr) continue;
    const float* src = through ? c.in[std::min<uint32_t>(ch, kPluginChannels - 1)] : nullptr;
    if (src != nullptr && src != c.out[ch])
      std::memcpy(c.out[ch], src, sizeof(float) * c.frames);
    else if (src == nullptr)
      std::memset(c.out[ch], 0, sizeof(float) * c.frames);
  }
}

void PluginSlot::process(const PluginCall& c) noexcept {  // RT-safe
  const uint32_t frames = std::min(c.frames, maxFrames_);
  const uint32_t nOut = std::min(c.numOut, kPluginChannels);
  // Everything below under busy_ (VP.13a, review L7: the cache fields are read by whichever task calls, also another
  // unit's during a moved device's fade).
  if (busy_.exchange(true, std::memory_order_seq_cst)) {  // two tasks at once: a moved device's fade (review L7)
    PluginCall z = c;
    passThrough(z, false);
    contended_.fetch_add(1, std::memory_order_relaxed);
    return;
  }
  // This block was processed already (the plugin runs at most once per block): a crossfade's second image in the same
  // unit gets the first call's output (pluginTwin); any other second caller — the old unit's fading image of a device
  // moved to another track (review L7) — passes through.
  if (c.ctx != nullptr && doneTime_ == c.ctx->sampleTime) {
    if (c.ctx->pluginTwin && cacheFrames_ == frames && cacheTime_ == c.ctx->sampleTime) {
      for (uint32_t ch = 0; ch < nOut; ++ch)
        if (c.out[ch] != nullptr)
          std::memcpy(c.out[ch], cache_.data() + static_cast<size_t>(ch) * maxFrames_, sizeof(float) * frames);
      reused_.fetch_add(1, std::memory_order_relaxed);
    } else {
      passThrough(c, passThrough_.load(std::memory_order_relaxed));
      repeated_.fetch_add(1, std::memory_order_relaxed);
    }
    busy_.store(false, std::memory_order_seq_cst);
    return;
  }
  bool ok = false;
  if (!suspended_.load(std::memory_order_seq_cst)) {
    ok = fn_(user_, c);
    if (ok) calls_.fetch_add(1, std::memory_order_relaxed);
  }
  if (ok && c.ctx != nullptr) doneTime_ = c.ctx->sampleTime;
  if (!ok) {
    passThrough(c, passThrough_.load(std::memory_order_relaxed));
    passed_.fetch_add(1, std::memory_order_relaxed);
  }
  if (c.ctx != nullptr && c.ctx->pluginCache) {
    for (uint32_t ch = 0; ch < nOut; ++ch)
      if (c.out[ch] != nullptr)
        std::memcpy(cache_.data() + static_cast<size_t>(ch) * maxFrames_, c.out[ch], sizeof(float) * frames);
    cacheFrames_ = frames;
    cacheOut_ = nOut;
    cacheTime_ = c.ctx->sampleTime;
  } else {
    cacheFrames_ = 0;
  }
  busy_.store(false, std::memory_order_seq_cst);
}

void PluginSlot::suspend() noexcept {
  suspended_.store(true, std::memory_order_seq_cst);
  while (busy_.load(std::memory_order_seq_cst)) std::this_thread::yield();
}

void PluginSlot::resume() noexcept { suspended_.store(false, std::memory_order_seq_cst); }

}  // namespace pq::engine
