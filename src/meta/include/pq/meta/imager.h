#pragma once

// The Imager EQ engine, `imager_eq` (SI.1; docs/plans/SI.md): the L / R EQ of the Stereo Imager group
// (pq/document/modules.h "the Stereo Imager") — one `convolve` atom (pq/dsp/atoms.h "Tables") on a pair of FIR filters
// designed from the instance's PAN CURVE (pq/dsp/imager.h). A native engine (`meta:imager_eq`, a leaf); the group puts
// Swap before it and Wide and Pan after it.
//
//   input    in    (stereo or mono audio; the chain input); a mono input feeds both channels
//            scale BR.AA: −2 … +2 (the face's −200 … +200 %; unwired 1): p_eff = clamp(scale · p, −1, 1). A runtime
//                  value — modulated, automated, no re-design: the convolve atom's family position (pq/dsp/imager.h
//                  "Scale"), read once per 64-frame tick
//   output   out   two channels: left through the curve's left filter, right through its right one. Declared with the
//                  INFERRED width (OutputSpec kWidthInfer), because the document lowering hands a meta module with a
//                  fixed-width output the mid (l + r) / 2 of a stereo cable (lower.cpp takesMid)
//   setting  mode  0 Linear (linear phase: L and R stay phase-aligned; the output is delayed by
//                  dsp::imagerLatencyFrames, which the expansion REPORTS through a `lead` atom, so plugin-delay
//                  compensation follows), 1 Minimum (minimum phase, zero latency) — BR17.G: the default (no module
//                  adds latency unless the user picks a mode that needs it). Structural: a change recompiles
//                  (the reported latency is the compiler's), as the Limiter's Lookahead does
//   data     THE RECORD THE FACE EDITS (SI.2) — one record, every field optional:
//              nodes  a list of records {freq, pan}: freq in Hz (20 … 20000), pan −1 (left) … +1 (right); at most
//                     dsp::kImagerMaxNodes, ascending in freq (a reader sanitises: dsp::sanitiseImagerNodes). No nodes:
//                     a flat curve (p = 0). The curve through them: dsp::imagerPan (what a face draws)
//              boost  1 (default): constant power, cut + boost; 0: cut only (the louder side at 0 dB)
//            Data, not params: a change re-designs the pair off the audio thread (no compile) and the new engine fades
//            in (warm-up + linear crossfade; several changes during one fade coalesce into the newest). boost is the
//            type's DATA KNOB (Type::dataFields: a panel control bound to the engine's `boost`).
//            Write the nodes with imagerWithNodes + doc::ops::setMetaData (or ops::setImagerCurve)
//   resource Sample request 0 with `convolve` and `imager` (1 Linear, 2 Minimum): the link designs the family
//            (dsp::designImagerFamily) from the binding's prep vector (imagerPrepVector) and sets the engine on the slot (dsp::SampleSlot::setConvolver)
// Only in a global context (an effect): the atom's ports are global audio.

#include <cstdint>
#include <span>
#include <string_view>
#include <vector>

#include "pq/dsp/imager.h"
#include "pq/meta/type.h"

namespace pq::meta {

const Type& imagerType() noexcept;
inline constexpr std::string_view kImagerType = "imager_eq";
inline constexpr std::string_view kImagerModeSetting = "mode";

// The data's curve, sanitised (null / missing fields: the defaults — no nodes, boost on).
dsp::ImagerCurve imagerCurve(const DataValue* data);
// A data value of `curve` (sanitised first).
DataPtr imagerData(dsp::ImagerCurve curve);
// A copy of `data` (null: the default) with its nodes replaced (sanitised).
DataPtr imagerWithNodes(const DataValue* data, std::vector<dsp::ImagerNode> nodes);
// The mode of resolved settings (empty: Minimum, the default — BR17.G: zero latency unless Linear is chosen).
dsp::ImagerMode imagerMode(std::span<const double> settings) noexcept;
// SampleBinding::prep of an imager (boost, then freq, pan per node) and back.
std::vector<float> imagerPrepVector(const dsp::ImagerCurve& curve);
dsp::ImagerCurve imagerCurveOf(const std::vector<float>& prep);

}  // namespace pq::meta
