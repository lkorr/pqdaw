#pragma once

// The Wavetable meta module, `wavetable` (TMM.5; docs/plans/MM.md "Wavetable", SPEC §15 2026-11-01): a band-limited
// multi-frame table, read by a phase, with keyframes interpolated through a position, and fold / warp / sync baked
// into the table off the audio thread.
//
//   inputs   x    the phase read (Phase mode; Reads::Phase; the chain input). TMM.10-fix1: unwired it is 0 (no
//                 implicit note); at a chain's note source it reads the note's phase phasor(voice.hz) (restarting at
//                 note-on), so a Wavetable first on a MIDI track is an oscillator because the note is wired into it.
//            pos  added to the position (modulation; default 0)
//   params   phase     0 … 1, wraps: the phase slider, added to x (the face's horizontal slider)
//            position  0 … 1: where between the keyframes the table is read (the vertical slider)
//            fold      0 … 1   ┐ bakeable: a static value is baked into the table (dsp/wave_warp.h formulas); a drag
//            warp     −1 … 1   │ rebuilds the table off-thread and crossfades it in, never a compile. TMM.8: a
//            sync      0 … 1   │ modulated one (a lane, a wire, a macro) runs on the live path (TX.mod-all: in
//            pd       −1 … 1   │ either mode). WT.3 / WT.6, the face's second knob row: pd (phase distortion),
//            drive     0 … 1   │ drive (level-compensated tanh saturation) and bias (an asymmetric bend of the wave:
//            bias     −1 … 1   ┘ even harmonics; and the fold's offset) — wave_warp.h pdPhase / shapeValue
//   settings mode      0 Phase, 1 Shape (TMM.8)
//            warpMode  0 Bend, 1 Mirror, 2 Pulse width (dsp::WarpMode)
//            os        TMM.8: the live path's / Shape mode's oversampling: 0 auto, 1 … 4 = ×2 / ×4 / ×8 / ×16
//                      (OS.1: auto inside a per-sample feedback loop runs at most at the project's loop
//                      oversampling, ExpandContext::loopOversample; a chosen factor is kept)
//   output   Phase mode, static controls: out = wavetable_pos(frac(x + phase), clip(position + pos, 0, 1), table:
//            <its slot>).
//            TMM.8, the LIVE PATH (any of fold / warp / sync modulated): ph = frac(x + phase);
//              oversample(n, phase: ph) { out = wavetable_live(ph, pos, warp?, fold?, sync?, pd?, drive?, bias?, table, mode,
//              corr) (WT.3: drive and bias with fold) }
//            with the modulated controls wired (sync also whenever warp is: it comes first) and 0 for the others,
//            which stay baked (fold always bakes; warp unless live; sync unless live). corr = warp or sync live.
//            TMM.8, SHAPE MODE: oversample(n) { out = wavetable_shape(x + phase, pos, table) } over a table with its
//            antiderivative arrays (fold / warp / sync baked into the curve). TX.mod-all: with any of them modulated,
//            oversample(n) { u = frac(clip((x + phase + 1)/2, 0, 1)); out = wavetable_live(u, pos, …) } over the
//            live path's table (the same curve T(clamp(u)), the modulated controls applied per sample; the band
//            follows |Δu|; no ADAA, so the clamp's corner for |x| > 1 is not corrected). The atoms write the slot's
//            voice tap (the face's dots)
//            AQ.11, SWEPT (Phase mode, os = auto): when exactly ONE control of the value stage (fold, drive or bias) is
//              driven, by control signals alone (an Envelope, a macro, a lane: pq/document/wire_depth.h carriesControl),
//              and nothing else is — the other two rest at 0, warp, sync, pd and the position are static — the table is
//              baked over that control's whole range at the static position (dsp::FrameSweep, resource 0) and read with
//              the control as the frame position:
//                out = wavetable_pos(frac(x + phase), clip(fold, 0, 1), table)      (bias: clip(½ + ½·bias, 0, 1))
//              instead of the ×8 live path: ≈ 20 ns per frame of 8 voices, not ≈ 1000. The table is off by at most
//              −51 dB between two of its frames (frame_table_build.h); every control still moves per sample. Moving a
//              baked knob or the position rebuilds the table, as for a static fold; taking a resting control from 0
//              recompiles into the live path. Resource 1 is then the table the face draws (the live path's: it applies
//              the driven control itself).
//            bug-wavetable: fold's knob is @curve(exponential, 2·ln 2) (kWtFoldCurveK): half the travel is fold 1/3,
//            the old full range (θ = 4π), the top half reaches fold 1 (θ = 12π, ≈ 24 folds of a full-scale input)
//   data     WavetableData (below): 1 … 256 keyframes (position + a 2048-sample cycle + optionally the node tool's
//            nodes), a gap mode per gap, the dense frame count, removeDc, normalise. Default: one sine keyframe.
//   chain    any position: the chain's signal is x (the note's phase, a voice signal, audio); ops::addMetaDevice
//            starts one that receives audio in Shape mode (TMM.8).
//
// Cost (static knobs): phasor + add + frac + the wavetable_pos read (position is param rate: clip(position) once per
// block). One keyframe builds one dense frame (the readers' single-frame path; 64 identical frames would cost 64×
// the memory for nothing).

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "pq/core/result.h"
#include "pq/dsp/curve.h"
#include "pq/dsp/frame_table_build.h"
#include "pq/meta/data.h"
#include "pq/meta/type.h"

namespace pq::meta {

const Type& wavetableType() noexcept;

// Indices into the type's specs.
enum WavetableInput : uint32_t { kWtInX = 0, kWtInPos = 1 };
enum WavetableParam : uint32_t {
  kWtPhase = 0, kWtPosition = 1, kWtFold = 2, kWtWarp = 3, kWtSync = 4,
  kWtPd = 5, kWtDrive = 6, kWtBias = 7  // WT.3
};
enum WavetableSetting : uint32_t { kWtMode = 0, kWtWarpMode = 1, kWtOversampling = 2 };
// TMM.8: the factor of the live path's / Shape mode's oversample region for these settings and modulated params:
// the `os` setting (1 … 4 = ×2 … ×16), or auto (0): Shape mode ×2 with nothing modulated; otherwise ×16 with a
// modulated warp or sync, ×8 for fold alone (measured: tests/dsp/test_wave_live.cpp, QUESTIONS TMM.8).
uint32_t wavetableOversampling(std::span<const double> settings, std::span<const uint8_t> modulated) noexcept;
inline constexpr uint32_t kWtDefaultFrames = 64;
// TMM.16: which shaping controls the live path applies on top of the table (not baked into it) for these settings
// and modulated params, in either mode (TX.mod-all). The face draws the table with these applied. The live path reads
// the table it is given, so a live stage takes every stage applied before it in the read (phase stages: sync → warp
// → pd) or after it (the value stage: bias, fold, drive) along — the baked ones would otherwise be applied out of
// order: a live warp takes sync along; WT.3: a live pd takes warp and sync; any live value control takes all three.
inline constexpr uint8_t kWtLiveFold = 1, kWtLiveWarp = 2, kWtLiveSync = 4;
inline constexpr uint8_t kWtLivePd = 8, kWtLiveDrive = 16, kWtLiveBias = 32;  // WT.3
uint8_t wavetableLiveControls(std::span<const double> settings, std::span<const uint8_t> modulated) noexcept;
// AQ.11: the driven control the table is swept over (kWtFold, kWtDrive or kWtBias: its entry of `modulated` is
// kParamSwept), or −1. The voice tap's position is then that control, not the Position (static).
int32_t wavetableSwept(std::span<const uint8_t> modulated) noexcept;

// The data in C++ form (the face's editing tools build it; the file keeps it as a DataValue record):
//   {"keyframes": [{"pos": 0.0, "cycle": {"$f32": …}[, "nodes": {"$f32": …}]}, …], "gaps": ["spectral" | "crossfade", …], "frames": 64,
//    "removeDc": 0, "normalise": 0[, "name": "Basic Shapes"]}
struct WavetableKeyframe {
  float position = 0.0f;     // [0, 1], non-decreasing along the list
  std::vector<float> cycle;  // dsp::kKeyframeCycle samples
  // bug-wavetable: the node tool's form of the cycle (wavetableNodeData; empty: none) — an editing aid: the cycle is
  // what sounds, and every edit but the node tool's drops it. WS.1: when its segments are polynomials the table job
  // passes it as the cycle's exact form (dsp::Keyframe::exact; the builder checks it against the cycle).
  std::vector<float> nodes;
};
struct WavetableData {
  std::vector<WavetableKeyframe> keyframes;  // 1 … 256
  std::vector<dsp::GapMode> gaps;            // keyframes − 1 (Spectral by default)
  uint32_t frames = kWtDefaultFrames;        // dense frames, 1 … 256
  bool removeDc = false;
  bool normalise = false;
  // WT.7: the table's name, shown in the face's selector bar (a factory table's, a user table's, the name it was saved
  // under; "" = none: the bar reads "Init"). Edits keep it. Not read by the table job, but part of the data's hash.
  std::string name;
};
DataPtr wavetableData(const WavetableData& d);
// bug-wavetable: a keyframe's nodes — a dsp::Curve over [−1, 1] (t the phase, y the value's share (v + 1)/2, its first
// and last points' y equal: the cycle is periodic) as floats: n (the segments, 1 … 16), t_0 … t_n, y_0 … y_n,
// shape_0 … shape_(n−1) (dsp::CurveShape codes, Joined excluded), bend_0 … bend_(n−1): 4n + 3 values. The curve read
// back is the one the tool renders the cycle from (rounded to float).
std::vector<float> wavetableNodeData(const dsp::Curve& c);
std::optional<dsp::Curve> wavetableNodeCurve(std::span<const float> nodes) noexcept;
inline constexpr double kWtFoldCurveK = 1.3862943611198906;  // 2·ln 2: travel ½ → fold ⅓ (θ = 4π)
Result<WavetableData> parseWavetableData(const DataValue& v);
std::string wavetableDataProblem(const DataValue& v);  // "" = valid
// The default data: one sine keyframe at position 0.
DataPtr wavetableDefaultData();

// WT.2 / WT.4 "Print": bakes the static shaping (every bakeable param: fold / warp / sync / pd / drive / bias, at
// `params`) into ONE frame — the dense frame the Position reads (params[kWtPosition] clipped to [0, 1], the nearest
// dense frame u_f = f / (F − 1); a modulated position prints at its base value) — and leaves every other keyframe's
// data untouched:
//   a keyframe sits at u_f (|position − u_f| ≤ 1e-6; a one-frame table: its keyframe)  its cycle is replaced (and its
//                                                                                         nodes dropped)
//   none does                                                                            a keyframe is inserted at u_f,
//                                                                                         the gap it splits keeps its
//                                                                                         mode on both sides (before
//                                                                                         the first / after the last
//                                                                                         keyframe: Spectral)
// The printed cycle is the baked frame's spectrum (harmonics 0 … 1023: FrameTableBuilder::frameSpectrum, only that
// frame built: buildFramesInto) as a 2048-sample cycle; `frames` and `removeDc` are kept. WT.5 (Q?-WT.4-a): with
// `normalise` on, it is turned off and every keyframe's cycle (and node form) is scaled as Normalise scaled it, so the
// printed level is the one heard. Built with the type's own table job at `sampleRate`, all controls static. With the
// controls then at their defaults, the table built from the result has frame f equal to the shaped table's frame f at
// every level (WT.5: every bake is full-band, Phase mode's too — QUESTIONS Q?-WT.2-a), and every frame that no longer
// interpolates towards u_f (the frames beyond the keyframes either side of it) equal to the unshaped table's.
// Error when no bakeable param is away from its default (nothing to print). Not RT; ≈ one frame's bake.
struct WavetablePrinted {
  WavetableData data;
  uint32_t keyframe = 0;  // the printed keyframe's index in data.keyframes
};
Result<WavetablePrinted> wavetablePrint(const DataPtr& data, std::span<const double> params, std::span<const double> settings,
                                        double sampleRate);

}  // namespace pq::meta
