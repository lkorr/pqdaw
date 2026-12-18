#pragma once

// The Tuner meta module, `tuner` (FX.3; docs/plans/LX.md "FX.3", decision D4): a pass-through analyser. Placed in a
// chain (a device) or in a circuit, its face (pq/views/meta tuner_face.cpp) names the pitch of the signal passing
// through it as the nearest degree of the TRACK'S tuning, with the cents off it, the Hz, the tuning's reference and a
// short pitch-history strip; it changes nothing.
//
//   inputs   in   (the chain input; default 0): any width, any poly
//   outputs  out  = in, exactly (the input port drives the output port: bit-identical, no op)
//   tap      the Oscilloscope's layout (pq/meta/oscilloscope.h): signal_tap(transport.beat, note, in[0], in[1]) into its
//            SignalTap request 0, so the face reads the scope history (devices::kWantScope) and runs the Oscilloscope's
//            pitch tracker on it (dsp::ScopeTracker: McLeod NSDF, clarity, smoothing) on the UI thread, only while the
//            face is painted. Unwatched it costs one relaxed load per block; no new audio-thread DSP.
//
// No params or settings: the face's options (the detector's range and clarity floor, the history's length) are display
// state, kept in the instance's DATA (a record of numbers; data never recompiles) so they are saved and undoable.

#include "pq/meta/type.h"

namespace pq::meta {

const Type& tunerType() noexcept;

}  // namespace pq::meta
