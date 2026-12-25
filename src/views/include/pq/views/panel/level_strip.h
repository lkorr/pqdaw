#pragma once

// MC.1: tests' access to a band's level strip (level_strip_element.cpp). Every function: nullopt / false for another kind.

#include <optional>
#include <string>

#include "pq/views/panel/element.h"

namespace pq::views::panel {

// The ratio a slope is (pq/dsp/level_gain.h): "2.0:1" / "1:2.0" for a compressing one over / under its threshold, "1:1.5" for
// an expanding one, "∞:1" / "1:∞" at −1 / 1.
std::string levelRatioText(double slope, bool above);

namespace test {

bool showLevelStrip(Element& e, float level, float changeDb);  // what the band hears (linear) and what is done to it, frozen
std::optional<float> levelStripX(const Element& e, double db);  // element-local
std::optional<float> levelStripLevel(const Element& e);         // the level bar's end; the strip's left end at silence

}  // namespace test

}  // namespace pq::views::panel
