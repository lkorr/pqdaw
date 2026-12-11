#pragma once

// lowbias32 (C. Wellons' hash prospector): a bijective 32-bit mixer with very low avalanche bias; the one hash of the
// noise atoms, their seeds and the generated impulse responses (private to pq_dsp). RT-safe.

#include <cstdint>

namespace pq::dsp::detail {

inline constexpr uint32_t lowbias32(uint32_t x) noexcept {
  x ^= x >> 16;
  x *= 0x7feb352du;
  x ^= x >> 15;
  x *= 0x846ca68bu;
  x ^= x >> 16;
  return x;
}

// Per lane (S: a simd.h lane set).
template <class S>
inline typename S::I lowbias32(typename S::I x) noexcept {
  x = S::xori(x, S::template srli<16>(x));
  x = S::muli(x, S::seti(0x7feb352d));
  x = S::xori(x, S::template srli<15>(x));
  x = S::muli(x, S::seti(static_cast<int32_t>(0x846ca68bu)));
  x = S::xori(x, S::template srli<16>(x));
  return x;
}

}  // namespace pq::dsp::detail
