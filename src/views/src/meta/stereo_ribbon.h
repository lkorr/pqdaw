#pragma once

// What a stereo image is drawn with (VS.2), shared by the Stereo Image face (stereo_faces.cpp: one sound) and the
// Visualizer's stereo pane (visualizer/stereo_pane.h: every source over the others):
//
//   the mapping    StereoImagePlot (faces.h): pan ↔ x, frequency ↔ y
//   the ribbon     RibbonLook: a level's opacity, the half width a stereo width is drawn with, PQ's glow by width
//   the frame      grid() (freqGridLines' rules and labels, the pan lines, the centre), sideLabels()
//   the numbers    hzText, noteText
//
// The face paints its one ribbon a translucent segment at a time (PQ Meter's look). Sixteen of them that way would be
// a muddle, the last one painted on top of all, at four times the cost: RibbonStack draws them as one mesh, layered row
// by row.
//
// Sizes are in units: 1 in the face's own world, more where a picture is drawn larger. UI thread.

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <span>
#include <vector>

#include "analyser_face.h"
#include "faces.h"
#include "pq/ui/theme.h"

namespace pq::views::stereo {

using ui::Rect;
using ui::Rgba;
using ui::Vec2;

// ---- colours ---------------------------------------------------------------------------------------------------------------

inline Rgba rgbF(float r, float g, float b, float a = 1.0f) noexcept {
  auto c = [](float v) { return static_cast<uint8_t>(std::clamp(v, 0.0f, 1.0f) * 255.0f + 0.5f); };
  return ui::rgba(c(r), c(g), c(b), c(a));
}
struct Col {
  float r = 1, g = 1, b = 1;
};
inline Col mixC(Col a, Col b, float u) noexcept { return {a.r + (b.r - a.r) * u, a.g + (b.g - a.g) * u, a.b + (b.b - a.b) * u}; }
inline Col ofRgba(Rgba c) noexcept { return {ui::redOf(c) / 255.0f, ui::greenOf(c) / 255.0f, ui::blueOf(c) / 255.0f}; }
// Width → brightness (PQ widthGlow): mono content sits at `floor` of its hue, fully wide burns floor + amount, past 1
// toward white (the hue kept).
inline Col widthGlow(Col c, float width, float floor, float amount) noexcept {
  const float gain = floor + std::clamp(width, 0.0f, 1.0f) * amount;
  if (gain <= 1.0f) return {c.r * gain, c.g * gain, c.b * gain};
  const float over = std::clamp(gain - 1.0f, 0.0f, 1.0f);
  return {c.r + (1.0f - c.r) * over, c.g + (1.0f - c.g) * over, c.b + (1.0f - c.b) * over};
}
// The position line's lighter shade of a ribbon.
inline Col lineTint(Col c) noexcept { return {c.r + (1.0f - c.r) * 0.45f, c.g + (1.0f - c.g) * 0.45f, c.b + (1.0f - c.b) * 0.45f}; }

// ---- the ribbon --------------------------------------------------------------------------------------------------------------

struct RibbonLook {
  float floorDb = -72.0f, ceilDb = -12.0f;  // opacity 0 and 1
  float widthScale = 1.0f;
  float levelOf(float db) const noexcept { return std::clamp((db - floorDb) / (ceilDb - floorDb), 0.0f, 1.0f); }
  // Half the width it is drawn with, in positions (−1 … +1), never under `least`.
  float halfOf(float width, float least) const noexcept { return std::max(least, std::clamp(width * widthScale, 0.0f, 1.0f)); }
};

// Many sounds in one image. A ribbon is n rows from the bottom of the axis (row 0: fMin) to its top (row n − 1: fMax).
//   thickness  a narrow sound is drawn wider the louder it is (kThin … kThick units each side): sounds in the same place
//              at the same frequency lie inside each other
//   layers     row by row, the widest first: a narrow one is never under a wide one, a quiet one never under a loud one
//              in the same place. (One mesh whose index list is sorted per row: the vertices of a ribbon are shared.)
//   opacity    its level; the wider, the more transparent (the same sound over more room), most at its position, so
//              the ridge down a wide ribbon is where it sits
//   glow       a halo beside it, brighter and farther the louder
class RibbonStack {
public:
  static constexpr float kThin = 0.55f, kThick = 5.5f, kGlow = 9.0f;  // units
  static constexpr uint32_t kMax = 64;
  struct Ribbon {
    const float* pos = nullptr;     // −1 … +1, per row
    const float* half = nullptr;    // half the width, in positions
    const float* level = nullptr;   // 0 … 1
    const Rgba* colour = nullptr;   // opaque
    const Rgba* ridge = nullptr;    // the lighter shade at its position
    float opacity = 1.0f;
  };
  // Into `dl` at `plot` (device px), clipped to it.
  void draw(ui::DrawList& dl, const StereoImagePlot& plot, std::span<const Ribbon> ribbons, uint32_t n, float unit);
  // Half the width a row is drawn with, device px.
  static float halfPx(const StereoImagePlot& plot, float half, float level, float unit) noexcept {
    return std::max(half * plot.zoom * plot.halfW(), (kThin + (kThick - kThin) * level * level) * unit);
  }
  uint32_t quads() const noexcept { return quads_; }  // drawn last (tests)

private:
  struct Row {
    float x, half, level;  // device px
    uint32_t vertex;
  };
  std::vector<Row> rows_;
  uint32_t quads_ = 0;
};

// ---- the frame ---------------------------------------------------------------------------------------------------------------

// The rules of the frequency axis and of −1, −½, ½ and 1 between left and right. `labels`: the frequencies' names at the
// right edge, each only where `guard` has room for it. A unit is one of the face's.
inline void grid(ui::FacePainter& p, const StereoImagePlot& pm, bool labels, analyser::LabelGuard& guard, float unit = 1.0f) {
  using namespace ui::signal_theme;
  const float plotL = pm.plot.x0, plotR = pm.plot.x1, plotT = pm.plot.y0, plotB = pm.plot.y1;
  dsp::FreqGridLine lines[10];
  const int n = dsp::freqGridLines(pm.axis, lines, 10);
  for (int i = 0; i < n; ++i) {
    const float y = pm.yOf(lines[i].hz);
    p.line({plotL, y}, {plotR, y}, 0.5f * unit, kGrid);
    if (!labels) continue;
    const Vec2 at{plotR - 1.5f * unit, y - 3.0f * unit};
    const Rect box = analyser::labelBox(p, at, lines[i].label, 5.0f * unit, 1.0f);
    if (guard.place({box.x0, box.y0 - unit, box.x1, box.y1 + unit}, pm.plot)) p.textAligned(at, lines[i].label, 5.0f * unit, kGridLabel, 1.0f);
  }
  for (const float g : {-1.0f, -0.5f, 0.5f, 1.0f}) p.line({pm.xOf(g), plotT}, {pm.xOf(g), plotB}, 0.5f * unit, kGrid);
}
// The centre: the reference.
inline void centreLine(ui::FacePainter& p, const StereoImagePlot& pm, float unit = 1.0f) {
  p.line({pm.cx(), pm.plot.y0}, {pm.cx(), pm.plot.y1}, 0.5f * unit, ui::rgba(255, 255, 255, 45));
}
// Under the plot, their middle at y.
inline void sideLabels(ui::FacePainter& p, const StereoImagePlot& pm, float y, float unit = 1.0f) {
  using namespace ui::signal_theme;
  p.textAligned({pm.plot.x0 + 2.0f * unit, y}, "LEFT", 5.5f * unit, kGridLabel, 0.0f);
  p.textAligned({pm.cx(), y}, "0", 5.5f * unit, kGridLabel, 0.5f);
  p.textAligned({pm.plot.x1 - 2.0f * unit, y}, "RIGHT", 5.5f * unit, kGridLabel, 1.0f);
}

// ---- the numbers -------------------------------------------------------------------------------------------------------------

inline void hzText(float f, char* buf, size_t n) {
  if (f >= 1000.0f) std::snprintf(buf, n, "%.2f kHz", f / 1000.0f);
  else std::snprintf(buf, n, "%.0f Hz", f);
}
// The nearest 12-EDO note and its cents (PQ dsp/note_name.h: A4 = 440).
inline void noteText(float hz, char* out, size_t n) {
  if (hz <= 0.0f) {
    std::snprintf(out, n, "-");
    return;
  }
  static const char* const kNames[12] = {"C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"};
  const double semis = 12.0 * std::log2(hz / 440.0);
  const int r = static_cast<int>(std::lround(semis));
  const int midi = r + 69;
  std::snprintf(out, n, "%s%d %+.0f c", kNames[((midi % 12) + 12) % 12], midi / 12 - 1, (semis - r) * 100.0);
}

}  // namespace pq::views::stereo
