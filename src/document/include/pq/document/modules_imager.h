#pragma once

// Built-in modules (BS.4: one part of them; what a module is, the catalogue: modules.h).

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

#include "pq/document/modules.h"
#include "pq/dsp/curve.h"
#include "pq/dsp/imager.h"

namespace pq::doc {

// ---- SI.1: the Stereo Imager (docs/plans/SI.md; pq/meta/imager.h, pq/dsp/imager.h, pq/dsp/atoms.h "Stereo") -----------
// A stock device that is a GROUP around the Imager EQ engine (`meta:imager_eq`). Stereo in, stereo out; opened, it shows
// (all in the group), in signal order:
//   In ─► Swap     out = gain(x, 1 − s) + gain_add(·, (R, L), s), s the Swap switch 0 / 1: a runtime value (no recompile)
//                  through the smoothed gains (2 ms), so a click on it crossfades L and R; at rest one multiply by 1 and a
//                  pass-through
//      ─► L/R EQ   the Imager EQ engine: a drawn pan curve p(f) as an FIR pair on the `convolve` atom (pq/meta/imager.h:
//                  its DATA record {nodes: [{freq, pan}], boost} and its `mode` setting 0 Linear / 1 Minimum; the
//                  Linear mode's latency is reported: PDC follows, a mode change recompiles like the Limiter's Lookahead);
//                  BR.AA: its `scale` input wired from the Scale value block (a runtime value: modulated, automated, no
//                  re-design — the engine blends a family of designs: pq/dsp/imager.h "Scale")
//      ─► Wide     the `widen` atom: L + g·D(M), R − g·D(M), M the mid, D a decorrelator, g = Wide (−2 … +2: the knob's
//                  −200 … +200 %, default 0 = bit-transparent and free; the mono sum is the input's at every g)
//      ─► Pan      the mixer's Balance law (lower.h PanMode::Balance: 0 dB at the centre, never above it): a smoothed
//                  `gain` per channel, L by min(1, 1 − p), R by min(1, 1 + p)
//      ─► Mono     SI.7: the `side_band` atom: the side (L − R) / 2 kept only between Mono Low and Mono High, 24 dB an
//                  octave (below the one and above the other the output is mono), and the mid turned in phase with it
//                  (its level stays; pq/dsp/atoms.h). Last, so that it holds whatever Wide, the curve and Pan do; at 20 Hz
//                  and 20 kHz (the defaults) both are off and the block is a copy. The strip's Mix below 100 % lets the
//                  dry side back in and, against the turned phase, colours the sound a little around the cutoff
//      ─► Stereo Image ─► Phase Scope (the analysers' pass-through engines `meta:stereo_image`, `meta:phase_scope`: the
//                  face's two displays tap the module's OUTPUT) ─► Out
// The value blocks carry kImagerRoleSetting (Swap, Wide, Pan, Scale, Mono Low, Mono High). Sleep: a silent input lets the
// gains settle, the convolve atom's tail run out and the widen lines and the side's filters decay — the unit sleeps like
// the Convolution Reverb's.
// PANEL (SI.2; docs/plans/SI_sketch.png): Swap, the Lin | Min chips (the engine's `mode` setting) and Boost (the
// engine's `boost` data knob) on top; the Scale slider (BR.AA: the Scale value block) left of the Stereo Image
// display, the Wide slider right of it, the Pan slider under it (L … R), the Phase Scope display at the bottom. The PAN
// CURVE is drawn and edited ON the Stereo Image: a `pancurve` element (kImagerCurveElement; the views'
// pq/views/panel/pan_curve.h) over the display, bound to the engine's data and to the display it lies on. SI.7: over it the
// two HANDLES of Mono Low (resting at the middle of the image's bottom edge) and Mono High (at its top edge): `monoedge`
// elements (pq/views/panel/mono_edge.h). Element ids: kImager*Element.
// PRESETS (imagerPresetCurve; ops::setImagerPreset; the pan curve's right-click menu lists them): Init (flat), Bass
// Centre (lows held in the middle, highs spread left / right by band), Alternating (bands alternate sides), Tilt (lows
// left, highs right), Pseudo Stereo (SI.2: third-octave bands from 250 Hz up alternately half left / half right, the
// lows centred: a mono source spread across the image).
enum class ImagerRole : uint8_t { None = 0, Swap, Wide, Pan, Scale, MonoLow, MonoHigh };
inline constexpr std::string_view kImagerRoleSetting = "imagerRole";
// SI.7: the ends of Mono Low's and Mono High's travel (the same octave law for both): there each is off.
inline constexpr double kImagerMonoLowOffHz = 20.0, kImagerMonoHighOffHz = 20000.0;
inline constexpr float kImagerPanelW = 300.0f, kImagerPanelH = 312.0f;
inline constexpr uint32_t kImagerSwapElement = 3, kImagerModeElement = 4, kImagerBoostElement = 5, kImagerScaleElement = 6,
                          kImagerImageElement = 7, kImagerWideElement = 8, kImagerPanElement = 9, kImagerScopeElement = 10,
                          kImagerCurveElement = 11,  // SI.2: the pan curve over the image
                          kImagerMonoLowElement = 14, kImagerMonoHighElement = 15;  // SI.7: the handles over it
// ImagerPreset: module_enums.h.
inline constexpr uint32_t kImagerPresetCount = 5;
std::string_view imagerPresetName(ImagerPreset k) noexcept;
dsp::ImagerCurve imagerPresetCurve(ImagerPreset k);
ImagerRole imagerRole(const Device& d) noexcept;
dsp::Curve imagerCurve(ImagerRole role);
struct StereoImagerRoles {
  DeviceId group, eq;         // the group, the Imager EQ engine (its data: the curve; its setting `mode`)
  DeviceId swap, wide, pan, scale;  // the panel's value blocks (BR.AA: scale)
  DeviceId monoLow, monoHigh;       // SI.7
  DeviceId image, scope;      // the Stereo Image and Phase Scope engines (on the module's output)
};
struct StereoImagerOptions {
  DeviceId id;           // the group's (invalid: a fresh one)
  DeviceId inGroup;      // the group it sits in, or none
  std::string name;      // "" = "Stereo Imager"
  ImagerPreset preset = ImagerPreset::Init;
  dsp::ImagerMode mode = dsp::ImagerMode::Minimum;  // BR17.G: zero latency by default
  double wide = 0.0, pan = 0.0;  // −2 … 2, −1 … 1
  double scale = 1.0;            // BR.AA: −2 … 2
  double monoLow = kImagerMonoLowOffHz, monoHigh = kImagerMonoHighOffHz;  // SI.7: Hz
  bool swap = false;
  bool active = true;
};
BlockSet stereoImagerBlocks(IdSource& ids, const StereoImagerOptions& o = {}, StereoImagerRoles* roles = nullptr);
Panel stereoImagerPanel(const StereoImagerRoles& r);
// The Stereo Imager `group` is (by its Imager EQ engine and role blocks), nullopt: not one. `complete`: every role found.
struct StereoImagerInfo {
  StereoImagerRoles roles;
  bool complete = false;
  dsp::ImagerCurve curve;                          // the engine's data
  dsp::ImagerMode mode = dsp::ImagerMode::Minimum;  // its setting (BR17.G: absent = Minimum)
};
std::optional<StereoImagerInfo> stereoImagerInfo(const Project& p, DeviceId group);

// A module's default group preset with ids from 1 (the group first): what spawning it pastes (ops::pasteBlocks gives
// fresh ids).
BlockSet moduleBlocks(ModuleKind k);

}  // namespace pq::doc
