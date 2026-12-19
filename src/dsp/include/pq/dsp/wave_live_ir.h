#pragma once

// SW.J2: what generated code needs to run wavetable_live's per-frame step inline (pq/jit codegen "Wavetable frame
// inline"). In a per-sample Loop region the JIT calls the kernel's per-frame pair (atoms.h "KernelFramePair"): its
// `prepare` at the block's first frame also writes WavetableLiveState's ir* view (the slot entry it describes, that
// entry's table arrays, the tap's reader count, the oversampling factor); the generated frame then runs liveRun's
// arithmetic itself (kernels_wave_live.cpp, kN = 1: the same operations in the same order) while the view describes the
// slot's current entry, no table crossfade runs, no tap is wanted and the lanes are as the step would run them in place;
// otherwise it calls the step. The scalar per-lane event pass of the corrections (rare: a few frames per cycle) stays
// native: the frame stores its vectors as WaveLiveEvent rows and calls wavetableLiveIrEvents.

#include <cstdint>

#include "pq/dsp/atom_state.h"

namespace pq::dsp {

// A group with at most this many voices runs them per lane (kernels_wave_live.cpp; the step: in place or masked).
inline constexpr uint32_t kWaveLiveSparseLanes = 6;

// The rows (8 floats each; the 1-lane form uses element 0) the frame stores for the event pass, liveRun's names.
enum WaveLiveEvent : uint32_t {
  kEvPhi, kEvPrevPhi, kEvPsi, kEvPrevPsi, kEvWrapped, kEvS, kEvWarp, kEvFold, kEvInc, kEvPos, kEvRate, kEvSpeedA,
  kEvSpeedB, kEvPrevSpeedA, kEvPrevSpeedB, kEvDw, kEvPsiRate0, kEvPd, kEvDrive, kEvBias, kEvRows
};

// The corrections' events of the lanes in `lanes` (bit l: lane l had one this frame) into the state's ring, as liveRun
// stamps them (laneEvents over RingSink), for warp mode `mode` (0 Bend, 1 Mirror, 2 Pulse width) on the table of
// st.irEntry. rows: kEvRows × 8 floats. RT-safe.
void wavetableLiveIrEvents(WavetableLiveState& st, const float* rows, uint32_t lanes, uint32_t mode) noexcept;

}  // namespace pq::dsp
