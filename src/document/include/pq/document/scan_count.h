#pragma once

// How often this thread has walked a whole list for an answer that is needed for many tracks, groups or params at once: one walk
// for all of them, not one each. Tests count it (like rackWalks); nothing else reads it. Not RT code.

#include <array>
#include <cstddef>
#include <cstdint>

namespace pq::doc {

enum class Scan : uint8_t {
  AudioInCables,  // the project's cables for those onto an Audio In (audio_in.h)
  GroupMixes,     // a lowered track's devices for its groups' Mix blocks (lower.cpp)
  Latencies,      // the project for what reports latency (modules_eq.h)
  PluginParams,   // a plugin's params for one id (PluginRef::param)
  Count
};

namespace detail {
inline thread_local std::array<uint64_t, static_cast<size_t>(Scan::Count)> scanCounts{};
inline void countScan(Scan s) noexcept { ++scanCounts[static_cast<size_t>(s)]; }
}  // namespace detail

inline uint64_t scans(Scan s) noexcept { return detail::scanCounts[static_cast<size_t>(s)]; }

}  // namespace pq::doc
