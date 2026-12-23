#pragma once

// AQ.13: a plugin's one-channel bus on the host's stereo signals (VST3 and CLAP alike). RT-safe.

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <vector>

namespace pq::plugins {

// What a one-channel input hears of a stereo signal: the mean of the two (a signal that is the same in both keeps its
// level; it used to hear the left channel alone). `mix`: at least `frames` long.
inline float* monoOf(const float* const* in, uint32_t frames, std::vector<float>& mix) noexcept {
  const float *l = in[0], *r = in[1];
  float* out = mix.data();
  for (uint32_t f = 0; f < frames; ++f) out[f] = 0.5f * (l[f] + r[f]);
  return out;
}

// After the plugin ran: its one output channel in every channel of the host's, or silence in those it does not have.
inline void fillOutputs(float* const* out, uint32_t channels, size_t pluginChannels, uint32_t frames) noexcept {
  for (size_t c = pluginChannels; c < channels; ++c) {
    if (pluginChannels == 1) std::memcpy(out[c], out[0], sizeof(float) * frames);
    else std::memset(out[c], 0, sizeof(float) * frames);
  }
}

}  // namespace pq::plugins
