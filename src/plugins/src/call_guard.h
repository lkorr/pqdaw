#pragma once

#include <immintrin.h>

#include "pq/core/rt_scope.h"
#include "pq/plugins/instance.h"

namespace pq::plugins::detail {

// Around exactly one call into a plugin on the audio thread: the allocation trap suspended (third-party code), MXCSR
// (FTZ / DAZ, rounding, exception masks) restored afterwards in case the plugin changed it. RT-safe.
class PluginCallGuard {
public:
  PluginCallGuard() noexcept : csr_(_mm_getcsr()) {}
  ~PluginCallGuard() noexcept { _mm_setcsr(csr_); }
  PluginCallGuard(const PluginCallGuard&) = delete;
  PluginCallGuard& operator=(const PluginCallGuard&) = delete;

private:
  unsigned csr_;
  RtTrapSuspend suspend_;
};

}  // namespace pq::plugins::detail
