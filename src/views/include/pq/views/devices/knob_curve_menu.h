#pragma once

// TX.knob-curves (SPEC §15 2026-11-01 "answers to Q186"): the "Knob Curve" submenu every continuous knob's context menu
// carries — Device view panels and faces, circuit panels, meta faces' sliders (GU.1: curve presets, doc::curvePresets; doc::ops::setParamCurvePreset).
// UI thread only.

#include <optional>
#include <string>
#include <vector>

#include "pq/document/model.h"
#include "pq/ui/overlay.h"

namespace pq::views {

class ViewContext;

// "Knob Curve ▸ Octave / Exponential / Logarithmic / Linear" for `param` of `device` (the one it is on checked, the
// declared one marked "(default)"; choosing the declared one stores Default), or nullopt when the knob has no curve to
// choose (a rack's macro, a bool or stepped param, an input, a param the patch does not declare).
std::optional<ui::MenuItem> knobCurveMenu(ViewContext& ctx, doc::DeviceId device, const std::string& param);

// MM.1: "MIDI Learn" (ViewContext::learnOnce: the next controller maps it, no MIDI Map mode needed) and, when mapped,
// "Remove MIDI Mapping (CC 21)" for any automatable param `ref` (`param`: a device param's name) — every control menu
// that offers Show Automation carries them. Nothing for a param that cannot be mapped.
void appendMidiLearnItems(std::vector<ui::MenuItem>& items, ViewContext& ctx, const doc::ParamRef& ref, const std::string& param = {});

}  // namespace pq::views
