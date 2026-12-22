#pragma once

// Edit builders (BS.4: one part of the edit operations; what they are, their rules: edit_core.h).

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "pq/document/edit_core.h"
#include "pq/document/module_enums.h"
#include "pq/dsp/conv_irs.h"
#include "pq/dsp/convolve.h"
#include "pq/dsp/curve.h"
#include "pq/dsp/imager.h"
#include "pq/meta/type.h"

namespace pq::doc {
class DeviceLibrary;  // devices.h
}

namespace pq::doc::ops {

// ---- Meta modules (TMM.3; model.h "Meta modules", commands.h) ------------------------------------------------------
// Each builder is one Batch = one undo step (a drag: several inside one store gesture, which commits as one).
// A chain meta device of type `type` ("phase_acc") into `track` (or rack chain `chain`) at `index`. Its "" instance
// holds the type's version and default data. TMM.10-fix1 ("a chain is wires"): any type, any position, any track. It
// lands at `index` with the kind its position says (metaDeviceKindAt; model.h "Meta modules"): first where instruments
// go it takes the note source — a stock instrument or Instrument Rack there is replaced (it takes no chain signal, so
// it could not follow), a chain meta device there moves on as an audio effect (AddDevice normalises the kinds) —;
// anywhere else its chain input takes the previous device's signal. A Wavetable that would receive audio starts in
// Shape mode.
Result<DeviceKind> metaDeviceKindAt(const Project& p, const meta::Type& type, TrackId track, uint32_t index = kAppend);
// GU.1 (model.h ControlCurve): the curve of `device`'s param `param` (nullopt, or a curve equal to the declared one:
// the declared curve, the entry removed). The knob position stays (the sound follows). One step: Structural when the
// curve's class changes against the curve it replaces (dsp::curveClass: a driven control's `curve` atom and the wire
// law follow it), else Param (no compile). Refused for a rack (its macros are 0 … 127), a group, an invalid curve or a
// param the device's patch does not have. "Knob Curve".
EditResult setParamCurve(const Project& p, const DeviceLibrary& lib, DeviceId device, std::string param,
                         std::optional<dsp::Curve> curve);
// The knob curve menus: `preset` over the param's declared range (doc::curveWithPreset; the declared preset: back to
// the declared curve).
EditResult setParamCurvePreset(const Project& p, const DeviceLibrary& lib, DeviceId device, std::string param,
                               dsp::CurvePreset preset);
EditResult addMetaDevice(const Project& p, IdSource& ids, TrackId track, std::string_view type, uint32_t index = kAppend);
// A param / setting / data of the instance (device, path; "" = the chain device itself). A nested call without state
// gets its default state in the same step (AddMetaInstance: no compile), so a drag on a fresh call is a param write;
// `type` is the call's type (used only then).
// GU.1: setMetaParam takes a knob position in [0, 1] (what a param stores), setMetaParamValue a value in the param's
// units (the position that gives it through its curve, nearest the current one: the type's declared curve, a chain
// device's own for path "").
EditResult setMetaParam(const Project& p, DeviceId device, std::string path, std::string_view type, std::string param,
                        std::optional<double> position);
EditResult setMetaParamValue(const Project& p, DeviceId device, std::string path, std::string_view type, std::string param,
                             double value);
EditResult setMetaSetting(const Project& p, DeviceId device, std::string path, std::string_view type, std::string setting,
                          std::optional<double> value);
EditResult setMetaData(const Project& p, DeviceId device, std::string path, std::string_view type, meta::DataPtr data);
// SM.3: a Sampler's sample (`sampler`: the Sampler group or its meta:sampler engine): the engine's data (the sample, the
// slice table — start frames, sorted, duplicates dropped; the other fields reset: they belonged to the old sample) and
// its root in ONE undo step. `rootHz`: the sample's detected root (views SampleAnalysisResult::pitch.hz once the
// analysis has it; an unpitched sample's is 261.63 Hz); nullopt (not analysed yet): 261.63 Hz (meta::kSamplerDefaultRoot).
// Errors: NotFound (no such device or sample), InvalidArgument (not a Sampler, a slice < 0 or not finite).
EditResult setSamplerSample(const Project& p, DeviceId sampler, SampleId sample, std::optional<double> rootHz,
                            std::vector<float> slices);
// CV.1: a Convolution Reverb's IR (`group`: the group or its meta:convolver engine): the engine's sample (invalid: its
// built-in IR; the built-in and prep params kept), and its prep params (pq/dsp/convolve.h ConvPrep, the IR kept). Data
// writes, one undo step each: no compile — the link re-prepares the IR off the audio thread and the new engine
// crossfades in (the face names the IR from the data: modules.h convolutionIrName). Errors: NotFound (no such device
// or sample), InvalidArgument (not a Convolution Reverb).
EditResult setConvolutionIr(const Project& p, DeviceId group, SampleId sample);
// SI.1: a Stereo Imager's pan curve (`group`: the group or its meta:imager_eq engine): its nodes (sanitised: sorted,
// clamped, at most dsp::kImagerMaxNodes; scale and boost kept), or a whole preset (modules.h imagerPresetCurve: nodes,
// scale 1, boost on). Data writes, one undo step each: no compile — the link re-designs the FIR pair off the audio
// thread and the new engine fades in. Errors: NotFound (no such device), InvalidArgument (not a Stereo Imager).
// SL.5 (lanes.h "Lane data"): with `lane`, lane `lane`'s own record instead (setMetaLaneData; the first edit of a lane
// starts from All's record: its nodes as All has them).
EditResult setImagerCurve(const Project& p, DeviceId group, std::vector<dsp::ImagerNode> nodes, std::optional<uint32_t> lane = std::nullopt);
EditResult setImagerPreset(const Project& p, DeviceId group, ImagerPreset preset, std::optional<uint32_t> lane = std::nullopt);
EditResult setConvolutionPrep(const Project& p, DeviceId group, const dsp::ConvPrep& prep);
// CV.2: PRESET `k` (modules.h convPreset) on Convolution Reverb `group` (the group itself): built-in IR k (no sample),
// the prep params back to the whole IR, and the preset's Predelay, Low Cut, High Cut, Width and Gain on the knobs (Mix
// stays) — ONE undo step, no compile. Errors: NotFound, InvalidArgument (not a Convolution Reverb group).
EditResult setConvolutionPreset(const Project& p, DeviceId group, dsp::ConvBuiltin k);
// SM.12 (docs/plans/SM.md "SM.12"): SLICING — how a Sampler's slice table is made, a data write (no recompile). The
// engine's data keeps the way (`sliceBy`) and its amounts (`sensitivity`, `sliceBeats`, `sliceCount`) for the panel.
//   Manual     the slices as they are (drawn in the editor)
//   Transient  the sample's onsets (views: the sample analysis, media::Transients) whose strength (× the file's median
//              flux above the local mean) reaches sliceThreshold(sensitivity): sensitivity 1 keeps every detected onset
//              (the drop's slices), 0 only those 8 × stronger
//   Beat       every `beats` content beats (1/16 note = 0.25 … 4 bars = 16) through the data's warp markers (none: the
//              engine's sampleBpm), as the stretch modes read the sample
//   Region     `count` equal parts
// Slice 1 always starts the sample (frame 0); at most kMaxSlices.
enum class SliceBy : uint8_t { Manual = 0, Transient = 1, Beat = 2, Region = 3 };
struct SliceSpec {
  SliceBy by = SliceBy::Transient;
  double sensitivity = 1.0;
  double beats = 1.0;
  uint32_t count = 8;
};
inline constexpr uint32_t kMaxSlices = 128;
inline constexpr double kSliceBaseThreshold = 5.0;  // media::TransientOptions' default threshold (sensitivity 1)
double sliceThreshold(double sensitivity) noexcept;
// The slice starts (frames, ascending) of a sample of `frames` at `rate` (Manual: empty). Pure.
std::vector<float> sliceStarts(const SliceSpec& spec, int64_t frames, double rate, std::span<const double> onsets,
                               std::span<const float> strengths, std::span<const float> markers, double sampleBpm);
// The Sampler's (`sampler`: the group or its engine) slices made by `spec` and the way stored (with that way's amount
// only), ONE undo step.
// `onsets` / `strengths`: the sample's transients (Transient only). Errors: not a Sampler, no sample (except Manual).
EditResult sliceSampler(const Project& p, DeviceId sampler, const SliceSpec& spec, std::span<const double> onsets = {},
                        std::span<const float> strengths = {});
// SLICE TO NOTES: a note clip on the Sampler's (MIDI) track at `at`, one note per slice in order, each from its slice's
// start to the next one's (the last to the sample's end): in content beats through the markers / sampleBpm while the
// warp is on, else in seconds from the first slice through the tempo map from `at`. Slice n's note is the identity
// whose key is 36 + n (DegreeKeyMap::degreeOf, the inverse of doc::midiKeyOf: 12-EDO degree n − 24 without a .kbm).
// One undo step ("Slice to Notes", overwriting what lies under the clip as a capture does). Errors: not a Sampler, not on
// a MIDI track, no sample or no slices, a key the track's .kbm maps to no degree.
inline constexpr int64_t kSliceKey0 = 36;
// The meta:sampler engine of `sampler` (the Sampler group or the engine itself); invalid: not a Sampler.
DeviceId samplerEngineOf(const Project& p, DeviceId sampler);
EditResult sliceToNotes(const Project& p, IdSource& ids, DeviceId sampler, Ticks at);

}  // namespace pq::doc::ops
