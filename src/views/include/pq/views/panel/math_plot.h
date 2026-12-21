#pragma once

// MX.12: test access to the Math face's function plot (`mathplot`, math_plot_element.cpp): what it drew at its last
// paint.

#include <complex>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "pq/ui/draw_list.h"
#include "pq/views/panel/element.h"

namespace pq::views::panel::test {

struct MathPlotState {
  enum class Mode : uint8_t { None, Static, Response } mode = Mode::None;
  bool curve = false;             // a curve is drawn (else `label` says why not)
  std::string label;              // the no-curve text ("" with a curve)
  std::vector<ui::Vec2> points;   // the curve in element units (left to right)
  double lo = 0.0, hi = 0.0;      // the y axis (static: Out; response: dB)
  uint32_t letter = 0;            // the plotted letter (0 = A)
  uint64_t evaluations = 0;       // curves computed so far (the face caches: not one per frame)
  bool dot = false;               // the live dot was drawn …
  ui::Vec2 dotAt{};               // … here (element units)
  // MX.14: the z-plane view.
  bool zplane = false;            // the z-plane shows (else the curve)
  bool surface = false;           // the |H| surface was drawn (else `label` says why not)
  uint8_t zkind = 0;              // doc::MathZKind
  bool unstable = false;
  size_t poles = 0, zeros = 0;    // all of them (on the floor: those within the rim, poleAt / zeroAt)
  float az = 0.0f, el = 0.0f;     // the camera (degrees)
  uint64_t projections = 0;       // re-projections of the cached grid so far (a turn: one per moved camera)
  ui::Rect chips[3]{};            // Response, z-plane, Impulse (element units; set at the first paint; laid out Response,
                                  // Impulse, z-plane from the left)
  std::vector<std::string> labels;
  std::vector<ui::Vec2> poleAt, zeroAt;  // the markers (element units)
  // MX.15: the roots of an order above doc::kMathRootsInline come from a background job.
  uint32_t order = 0;             // H's order
  uint32_t spokes = 0;            // the polar mesh's spokes (grow with the order)
  bool computing = false;         // a root job is running (its result lands at a later paint)
  uint64_t jobs = 0;              // root jobs started so far
  // BR.Y: the response view's phase curve (in `labels` too: its legend "phase <top> ... <bottom> deg").
  bool phase = false;             // drawn (a response curve that is no dense comb's band)
  std::vector<ui::Vec2> phasePoints;  // element units, left to right
  double phaseLo = 0.0, phaseHi = 0.0;  // its axis (degrees: bottom, top of the plot)
  bool phaseWrapped = false;      // the principal value (more than 720° of travel), else unwrapped
  uint64_t frameUpdates = 0;      // MX.16: frame ticks (Element::update) that found a moved cabled value and repainted
  double evalMicros = 0.0, projectMicros = 0.0;  // the last evaluation's / z-plane projection's wall time (µs)
  // MX.20: the operating point of the last H (doc::MathTransfer level, restY), whether the level is live (the tap's), and
  // the poles found (z).
  double level = 0.0, restY = 0.0;
  bool levelLive = false;
  std::vector<std::complex<double>> poleZ;
  // MX.22: the Impulse view (shown: `impulse`) — doc::MathImpulseKind, h[n] as computed, whether it died away before the
  // cap, drawn as stems (else `points` is the curve), the simulator steps it took (0: from H).
  bool impulse = false;
  uint8_t ikind = 0;
  std::vector<double> h;
  bool decayed = false, stems = false;
  uint32_t steps = 0;
  // BR21.C: the samples the window shows (the wheel's zoom; the automatic length h.size() by default) and the traced
  // waveform drawn through the stems (kTracePerSample = 8 points per sample from sample 0; empty without stems).
  size_t shown = 0;
  std::vector<double> trace;
  // MX.24: the static view's fixed range (±range on both axes) and its zoom chips (− + ±R; element units, at the first
  // paint).
  double range = 1.0;
  ui::Rect zoomChips[3]{};
};
std::optional<MathPlotState> mathPlotState(const Element& e);
// MX.15: blocks until the element's root job (if any) has finished; the next paint takes its result. False: not a plot.
bool mathPlotWaitRoots(const Element& e);

}  // namespace pq::views::panel::test
