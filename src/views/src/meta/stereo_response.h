#pragma once

// How a stereo image follows the sound, and which levels it shows: the options the Stereo Image module (stereo_faces.cpp:
// rows of its SET sheet) and the Visualizer's stereo pane (visualizer/response_card.h) have in common, so both have the same
// names, ranges and numbers. The defaults are the module's; the ballistics themselves are dsp::StereoEase. (Contrast is the
// Visualizer's alone.)

#include "option_sheet.h"

namespace pq::views::stereo {

inline constexpr sheet::Opt kAttackOpt{"att", "Attack", 60, 1, 400, sheet::Opt::LogNumber, nullptr, "%.0f ms"};
inline constexpr sheet::Opt kReleaseOpt{"rel", "Release", 400, 20, 3000, sheet::Opt::LogNumber, nullptr, "%.0f ms"};
inline constexpr sheet::Opt kWidthTimeOpt{"coh", "Width smoothing", 400, 10, 3000, sheet::Opt::LogNumber, nullptr, "%.0f ms"};
inline constexpr sheet::Opt kHoldOpt{"hold", "Hold position", 1, 0, 1, sheet::Opt::Toggle, sheet::kOnOff};
inline constexpr sheet::Opt kFloorOpt{"floor", "Fade floor", -72, -120, -20, sheet::Opt::Number, nullptr, "%.0f dB", 1};
inline constexpr sheet::Opt kCeilOpt{"ceil", "Full opacity", -12, -60, 0, sheet::Opt::Number, nullptr, "%.0f dB", 1};
inline constexpr sheet::Opt kContrastOpt{"contrast", "Contrast", 60, 0, 100, sheet::Opt::Number, nullptr, "%.0f %%", 1};

// The ceiling as it is used: over the floor, wherever the two were set.
inline float ceilingOver(float floorDb, float ceilDb) noexcept { return std::max(ceilDb, floorDb + 1.0f); }

}  // namespace pq::views::stereo
