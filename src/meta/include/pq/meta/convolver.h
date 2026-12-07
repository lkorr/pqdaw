#pragma once

// The Convolver engine, `convolver` (CV.1; docs/plans/CV.md): the heavy part of the Convolution Reverb group
// (pq/document/modules.h "the Convolution Reverb") — one `convolve` atom (pq/dsp/atoms.h "Tables") on the instance's
// IR. A native engine (`meta:convolver`, a leaf); the group puts predelay, filters, width, gain and dry / wet around it.
//
//   input    in    (stereo or mono audio; the chain input): convolved; a mono input feeds both channels
//   output   out   stereo, wet only (zero latency)
//   data     a record: sample (a SampleId value; 0: none, the built-in IR, dsp::defaultIr) and the prep params
//            (pq/dsp/convolve.h ConvPrep: start, length, decay in seconds, stretch 0.5 … 2, reverse 0 / 1) — data,
//            not params: changing them re-prepares the IR off the audio thread (no compile), and the new engine
//            crossfades in
//   resource Sample request 0 with `convolve`: the link pins and publishes the sample like the Sampler's, then builds
//            the instance's engine from it (or the built-in IR) and the prep params and sets it on the slot
//            (dsp::SampleSlot::setConvolver)
// Only in a global context (an effect): the atom's ports are global audio, so a per-voice expansion does not compile.

#include <cstdint>
#include <string_view>
#include <vector>

#include "pq/dsp/convolve.h"
#include "pq/meta/type.h"

namespace pq::meta {

const Type& convolverType() noexcept;

// The data's sample (0: none) and prep params; a data value with them; a copy of `data` (null: the default) with field
// `name` set to `v` (sample, start, length, stretch, decay, reverse).
uint32_t convolverSample(const DataValue* data) noexcept;
dsp::ConvPrep convolverPrep(const DataValue* data) noexcept;
DataPtr convolverData(uint32_t sample, const dsp::ConvPrep& prep = {});
DataPtr convolverWith(const DataValue* data, std::string_view name, DataValue v);
// SampleBinding::prep of a convolver (start, length, stretch, decay, reverse) and back.
std::vector<float> convolverPrepVector(const dsp::ConvPrep& prep);
dsp::ConvPrep convolverPrepOf(const std::vector<float>& prep) noexcept;

}  // namespace pq::meta
