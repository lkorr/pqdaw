#pragma once

// WT.7 (docs/plans/WT.md "WT.7"): the Wavetable's FACTORY TABLES — what the face's selector bar lists above the user's
// own. Every table is GENERATED here from a formula (additive spectra, our own shaping formulas, a fixed-seed noise): no
// table data, names or layouts from another product. Each table's keyframes are the exact cycles its generator
// computes (deterministic: the same floats on every run of a build), each keyframe's peak 1 (Basic Shapes: the basic
// cycles themselves, dsp::basicCycle), gaps Spectral, the default dense frame count, the table's name in the data
// (WavetableData::name).
//
//   Basic     Basic Shapes (sine → triangle → square → saw, the four dsp::basicCycle shapes at 0, ⅓, ⅔, 1), Pulse
//             Width, Sync Saw, Sync Sine, Sine Fold, Drive, Phase Bend
//   Harmonic  Saw Build, Odd Build, Even Build, Soft Build (1/n²), Single Harmonic, Harmonic Comb, Formant Sweep, Tilt,
//             Octaves, Primes, Odd to Even
//   Formant   Vowels (a e i o u), Formant Shift
//   Bell      Bell, Glass, Clang
//   Stack     Phased Saws, Octave Stack, Major Stack, Minor Stack
//   Noise     Noise, Noise Sweep, Random Harmonics
//   Digital   Bit Steps, Stairs
//
// Generating one costs ≈ 0.1 … 2 ms (one 2048-point inverse FFT or one formula pass per keyframe, ≤ 16 keyframes);
// nothing is kept. Not RT code.

#include <cstddef>
#include <span>
#include <string_view>

#include "pq/meta/wavetable.h"

namespace pq::meta {

struct WavetableFactoryEntry {
  std::string_view category;
  std::string_view name;
};
// The factory tables in the selector's order (grouped by category, the categories in the order above).
std::span<const WavetableFactoryEntry> wavetableFactory() noexcept;
// The categories in order (each entry's category is one of them).
std::span<const std::string_view> wavetableFactoryCategories() noexcept;
// Factory table `index` (< wavetableFactory().size()) generated; its name is the entry's.
WavetableData wavetableFactoryData(size_t index);
// The index of the factory table named `name`; npos-like wavetableFactory().size() when there is none.
size_t wavetableFactoryIndex(std::string_view name) noexcept;

}  // namespace pq::meta
