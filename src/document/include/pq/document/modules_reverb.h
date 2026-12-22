#pragma once

// Built-in modules (BS.4: one part of them; what a module is, the catalogue: modules.h).

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

#include "pq/document/modules_lanes.h"
#include "pq/dsp/conv_irs.h"
#include "pq/dsp/curve.h"

namespace pq::doc {

// ---- FD.6: the Reverb (docs/plans/FD.md "FD.6"; SPEC §15 "lanes and the matrix") ---------------------------------------
// A stock device that is a GROUP of the lane modules — no engine of its own. Opened, it shows (all in the Reverb group):
//   In ─► Predelay (`delay_fade`, Crossfade) ─► × kReverbInputGain ─► Lanes(N) ─► "Diffusion" (a Matrix, Mix 1, Stages 2 – 3,
//         Guard off: the input smeared into N decorrelated lanes, not in the loop) ─► (+) ◄── the feedback
//   (+) ─► "Tank" (`delay_cubic` on the lane cable, time per lane) ─► "Damping" (`svf` high shelf per lane) ─►
//         "Matrix" (Mix 1, Stages 2, Guard on) ─► × the per-lane decay gain ─► back into (+)
//   (+) ─► Merge(N) ─► × kReverbWetGain ─► the dry / wet (`gain_add`: out = in + Mix · (wet − in)) ─► Out
// THE TIMES, at param rate (N values, recomputed only in the blocks in which a knob moves):
//   base_i  = max(Size, kReverbTimeFloor) · ratio_i, ratio_i the "Scatter" Spread (shape Scatter, Min 1 … Max = the preset's ratio);
//   t_i     = ⌊base_i · sr + 0.5⌋ / sr — WHOLE samples, so the cubic read sits on a sample and loses
//             nothing while Mod is 0 (a fractional static read would damp the highs by a different amount per lane);
//   time_i  = max(t_i + min(Mod, t_i − kReverbTimeFloor) · sine(phasor(Mod Rate) + Mod Spread · phase_i), kReverbTimeFloor),
//             Mod 0 … 10 ms (a short lane swings no further than its own length), phase_i the "Phases" Spread (Random);
//             Mod Spread 0: every lane swings together.
//   THE SUB-BLOCK: the floor is far below a block, so the loop runs on run-time bounds (graph/schedule.h "Run-time bounds"):
//   in sub-blocks as long as the shortest lane is now — the whole engine block at an ordinary Size, down to a few frames
//   at Size 0 — with the Matrix's stage delays, the shelf and the gains fused inside.
// DECAY (seconds, T60) and DAMP, at param rate: a lane's round trip is t_i plus the loop Matrix's stage delay, on
//   average s = the preset's loop Smear · the mean stage fraction + (N + 1) / 2 samples (a constant of the patch), so
//   a_i = −3 ln 10 · (t_i + s) / Decay,  gain_i = e^(a_i) = 10^(−3 (t_i + s) / Decay)   (−60 dB after Decay seconds),
//   shelf_i = e^(a_i · Damp · kReverbDampMax): the high shelf's gain (corner "Damp Freq", Q 0.5), so above the corner the
//   tail decays 1 + Damp · kReverbDampMax times as fast. Both ≤ 1 and the Matrix is orthogonal: the loop cannot gain.
// The panel knobs are value blocks of the Reverb group (kReverbRoleSetting): Size, Decay, Damp, Mod, Predelay and Mix;
// Mod Rate, Mod Spread, Damp Freq and the input's Low Cut and High Cut (12 dB/oct, before the tank).
// The other values are inside (open the group): the Scatter's Max (the ratio of the longest lane to the shortest), the Diffusion's and the loop Matrix's Smear and Stages.
// PRESETS (group setting kReverbPresetSetting 1 … 3 = Room, Hall, Plate; the face's chip) are different insides behind
// the same panel: ops::setReverb (edit_ops.h "FD.6") rebuilds the inside from reverbPreset() and keeps the knobs.
// N (kLaneCountSetting; the face's N chip, ops::setLaneCount) is 2, 4, 8 (default) or 16.
// ReverbPreset: module_enums.h.
enum class ReverbRole : uint8_t { None = 0, Size, Decay, Damp, Mod, Predelay, Mix, ModRate, ModSpread, DampFreq, LowCut, HighCut };
inline constexpr uint32_t kReverbRoleCount = 11;  // (None aside)
inline constexpr std::string_view kReverbPresetSetting = "reverbPreset", kReverbRoleSetting = "reverbRole";
inline constexpr uint32_t kReverbPresetElement = 10;  // the preset chip's panel element id (the N chip: kLaneChipElement)
inline constexpr double kReverbTimeFloor = 0.0002;                         // seconds: the Tank's shortest time (Size 0)
inline constexpr double kReverbModMax = 0.010;                             // seconds: Mod's deepest swing
inline constexpr double kReverbSizeMax = 0.100;                            // the shortest lane's delay (from 0)
inline constexpr double kReverbLowCutMin = 20.0, kReverbLowCutMax = 2000.0, kReverbHighCutMin = 500.0, kReverbHighCutMax = 20000.0;
inline constexpr double kReverbRatioMax = 4.0;                             // the Scatter's Max at most
inline constexpr double kReverbDecayMin = 0.2, kReverbDecayMax = 30.0;
inline constexpr double kReverbDampMax = 7.0;                              // Damp 1: the highs decay 8× as fast
inline constexpr double kReverbPredelayMax = 0.25;
inline constexpr double kReverbInputGain = 0.25, kReverbWetGain = 4.0;      // 12 dB of headroom below the Guard, given back
struct ReverbPresetValues {
  std::string_view name;
  double size, ratio, decay, damp, dampHz, mod, modHz, predelay;  // seconds, ×, seconds, 0 … 1, Hz, seconds, Hz, seconds
  uint32_t diffusionStages;                                        // the input Matrix's
  double diffusionSmear, loopSmear;                                // seconds
  uint32_t phaseSeed;
  double mix;                                                      // the dry / wet a fresh Reverb starts with
};
const ReverbPresetValues& reverbPreset(ReverbPreset p) noexcept;
// BR.AA / BR.AC: a preset's Diffusion / loop Matrix Smear on N lanes. The presets were tuned with the velvet rule's
// mean stage fraction 1/2; the prime-division rule's mean is Σ 1 / d / N (0.30 at 8 lanes, 0.18 at 16), so the Smear is
// scaled by 0.5 / that mean: each Matrix's AVERAGE delay is the one the preset was set by ear for, its ratios 1 / d.
double reverbMatrixSmear(double presetSeconds, uint32_t lanes) noexcept;
ReverbRole reverbRole(const Device& d) noexcept;
struct ReverbRoles {
  DeviceId group;
  DeviceId size, decay, damp, mod, predelay, mix, modRate, modSpread, dampFreq, lowCut, highCut;  // the panel's value blocks
  DeviceId& knob(ReverbRole role) noexcept;  // (role != None)
  DeviceId lanes, diffusion, scatter, phases, tank, damping, matrix, merge;  // Lanes, Matrices, Spreads (groups), the delay line, the shelf
};
struct ReverbOptions {
  DeviceId id;       // the group's (invalid: a fresh one)
  DeviceId inGroup;  // the group it sits in, or none
  std::string name;  // "" = "Reverb"
  ReverbPreset preset = ReverbPreset::Hall;
  uint32_t lanes = kDefaultLaneCount;  // 2, 4, 8 or 16 (anything else: 8)
  bool active = true;
};
BlockSet reverbBlocks(IdSource& ids, const ReverbOptions& o = {}, ReverbRoles* roles = nullptr);
Panel reverbPanel(const ReverbRoles& r);
// The curve of a panel knob (the builder's and ops::setReverb's, which sets a kept knob to a preset's value).
dsp::Curve reverbCurve(ReverbRole role);
// The Reverb `group` is (by its preset setting and role blocks), nullopt: not one. `complete`: all six knobs found.
struct ReverbInfo {
  ReverbRoles roles;  // group and the six knobs (the rest is not looked up)
  ReverbPreset preset = ReverbPreset::Hall;
  uint32_t lanes = 0;
  bool complete = false;
};
std::optional<ReverbInfo> reverbInfo(const Project& p, DeviceId group);

// ---- CV.1: the Convolution Reverb (docs/plans/CV.md; pq/meta/convolver.h, pq/dsp/convolve.h) ----------------------------
// A stock device that is a GROUP around the Convolver engine (`meta:convolver`: one `convolve` atom on the instance's
// impulse response, zero latency). Opened, it shows (all in the group):
//   In ─► Predelay (`delay_fade`, Crossfade; 0 … kConvPredelayMax; at 0 a `select` takes In itself: no latency) ─►
//   Convolver ─► Low Cut (`svf`
//   high-pass, Q 0.707) ─► High Cut (`svf` low-pass) ─► Width (out_L = a·L + b·R, out_R = b·L + a·R, a = (1 + w) / 2,
//   b = (1 − w) / 2: w 0 mono, 1 as is, 2 sides doubled) ─► × Gain ─► the dry / wet, equal power (out = in · sin((Mix +
//   1) · π/2) + wet · sin(Mix · π/2): `sine` of the phase Mix / 4) ─► Out
// The panel knobs are value blocks of the group (kConvRoleSetting): Mix, Predelay, Low Cut, High Cut, Width, Gain — live,
// no re-prep. The IR and its prep params (start, length, stretch, decay, reverse) are the Convolver's data
// (ops::setConvolutionIr / setConvolutionPrep / setConvolutionPreset): a change re-prepares the IR off the audio thread
// and crossfades. No sample: the data's BUILT-IN IR (CV.2, pq/dsp/conv_irs.h: Room, Hall, Plate, Chamber, Spring).
// PRESETS (CV.2, the way the Reverb has them): one per built-in (convPreset) — choosing one (the face's IR menu,
// ops::setConvolutionPreset) plays that built-in with its Predelay, Low Cut, High Cut, Width and Gain; Mix (the send
// level) and nothing else stays; the prep params go back to the whole IR. A new Convolution Reverb is the Hall preset.
// FACE (CV.2, 332 × 220; docs/plans/CV.md "Face"): the caption and the IR MENU (kConvIrElement, the views' `convirmenu`:
// the IR's name — the sample's, or the built-in's — a click opens the presets and "Sample…"), the IR DISPLAY
// (kConvDisplayElement, `convir`: the source IR's decay envelope, the trimmed parts dimmed, the kept part mirrored when
// reversed, the measured RT60; a sample dropped on the face is the IR), the prep row (data knobs of the Convolver,
// meta::DataFieldSpec: Start, Length, Stretch, Decay knobs and the Reverse switch) and the live row (the six knobs).
enum class ConvRole : uint8_t { None = 0, Mix, Predelay, LowCut, HighCut, Width, Gain };
inline constexpr std::string_view kConvRoleSetting = "convRole";
inline constexpr uint32_t kConvIrElement = 3;       // the IR menu's panel element id
inline constexpr uint32_t kConvDisplayElement = 4;  // the IR display's
inline constexpr float kConvPanelW = 332.0f, kConvPanelH = 220.0f;
inline constexpr double kConvPredelayMax = 0.25;
inline constexpr double kConvLowCutMin = 20.0, kConvLowCutMax = 2000.0, kConvHighCutMin = 1000.0, kConvHighCutMax = 20000.0;
inline constexpr double kConvGainMin = -24.0, kConvGainMax = 12.0;
inline constexpr double kConvDefaultMix = 0.35;
ConvRole convRole(const Device& d) noexcept;
dsp::Curve convCurve(ConvRole role);
struct ConvPresetValues {
  dsp::ConvBuiltin builtin;
  double predelay, lowCut, highCut, width, gain;  // seconds, Hz, Hz, 0 … 2, dB
};
const ConvPresetValues& convPreset(dsp::ConvBuiltin k) noexcept;
struct ConvolutionRoles {
  DeviceId group, convolver;                             // the group, the engine
  DeviceId mix, predelay, lowCut, highCut, width, gain;  // the panel's value blocks
};
struct ConvolutionOptions {
  DeviceId id;           // the group's (invalid: a fresh one)
  DeviceId inGroup;      // the group it sits in, or none
  std::string name;      // "" = "Convolution Reverb"
  uint32_t sample = 0;   // the IR (a SampleId value; 0: the preset's built-in IR)
  dsp::ConvBuiltin preset = dsp::kConvDefaultBuiltin;  // the knobs' values and the built-in
  bool active = true;
};
BlockSet convolutionBlocks(IdSource& ids, const ConvolutionOptions& o = {}, ConvolutionRoles* roles = nullptr);
Panel convolutionPanel(const ConvolutionRoles& r);
// The Convolution Reverb `group` is (by its Convolver and role blocks), nullopt: not one. `complete`: all six knobs found.
// `sample` / `builtin`: its IR (the Convolver's data).
struct ConvolutionInfo {
  ConvolutionRoles roles;
  bool complete = false;
  uint32_t sample = 0;
  dsp::ConvBuiltin builtin = dsp::kConvDefaultBuiltin;
};
// The name the face shows for the IR of Convolver data `data` (the sample's display name or file stem; a missing
// sample's id; the built-in's name).
std::string convolutionIrName(const Project& p, const meta::DataValue* data);
std::optional<ConvolutionInfo> convolutionInfo(const Project& p, DeviceId group);

}  // namespace pq::doc
