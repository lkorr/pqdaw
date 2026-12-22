#pragma once

// PU.1 (docs/plans/PU.md "Principles" 3): the live glyphs (src/views/src/panel/glyphs.cpp).

#include <array>
#include <string_view>

#include "pq/ui/face_painter.h"

namespace pq::views::panel {

// One table of small line drawings, each PARAMETERISED by `v` in [0, 1]: a knob's normalised value (style "icon"), a
// toggle's state, kGlyphRest for a tab (look "icons" / "both", style "icons"). A few segments each, drawn on repaint only.
//   LFO shapes (LF.1)  sine, triangle, saw up, saw down, square, random, wander, note (v unused)
//   tone               saturate (soft clip bending harder), clip (hard clip), highpass / lowpass (the corner at v),
//                      bandpass (a peak at v), q (a bell narrowing), notch (a dip at v), notches (1 … 6 dips),
//                      bell (a boost at v), low shelf / high shelf (the corner at v), all pass (its phase turning at v),
//                      comb (a swept comb, denser), double (a wave and its copy, further apart)
//   time / space       delay (a pulse and its echo, later), feedback (a loop, thicker), invert (Ø), width (arrows
//                      spreading), phase (two waves, the second v of a cycle on), mix (dry ⨯ wet crossfade, a marker at
//                      v), depth (a wave, taller), env (an envelope, bipolar: 0.5 flat), chorus (three waves spreading),
//                      pan (a dot along a line), tremolo (a wave whose loudness dips deeper)
//   dynamics           attack (a rise, slower), release (a fall, slower), compress (a transfer curve, flatter above the
//                      knee), limit (a ceiling at v), gate (a transfer cut below v)
inline constexpr std::array<std::string_view, 39> kGlyphNames = {
    "none",    "sine",     "triangle", "saw up", "saw down", "square",   "random", "wander", "note",   "saturate", "clip",  "highpass",
    "lowpass", "bandpass", "q",        "notch",  "notches",  "comb",     "double", "delay",  "feedback", "invert", "width", "phase",
    "mix",     "depth",    "env",      "attack", "release",  "compress", "limit",  "gate",   "chorus", "pan",      "tremolo",
    "bell",    "low shelf", "high shelf", "all pass"};
inline constexpr float kGlyphRest = 0.6f;  // the value a tab's glyph is drawn at
// Draws glyph `name` fitted into `box` (centred, its aspect its own: about 2:1); false: no such glyph (nothing drawn).
bool paintGlyph(ui::FacePainter& p, std::string_view name, const ui::Rect& box, ui::Rgba ink, float v, float thickness = 1.1f);

}  // namespace pq::views::panel
