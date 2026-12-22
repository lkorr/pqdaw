// The Spectrogram face (TX.spectrogram; SPEC §15 2026-11-01 "analysis modules", spectrogram added by the user): the
// module IS its picture. PQ Meter's spectrogram (pq meter/src/modules/spectrogram.cpp, read in full) is the reference for
// what it does and how it looks: the analysis is pq/dsp/spectrogram.h on the feed's worker (kWantSpectrogram), this
// file is PQ Meter's display side (uploadDirty, estimateNoise, applyGate, the smooth-scroll servo, the grid, the time
// ruler, the keyboard, the hover readout) in pqdaw's face idiom.
//
//   picture    a ring texture of (columns + 64) × rows RGBA texels. BR.P: its resolution is the DATA's, in steps — 256 /
//              512 / 1024 columns (time buckets across the span) × 128 / 256 / 512 / 1024 rows, the smallest the plot's
//              device size does not outgrow by 15 % — never the screen's: a canvas zoom changes it only across a step
//              (after the size rests), and the whole span is kept (the feed's ring re-read, every column placed by its
//              centre's time, whatever hop it was analysed at). Only the columns that are new (or whose colour changed)
//              are coloured and uploaded (TexturePool::update, one rect per run of changed columns), the rest stays on
//              the GPU. Drawn as one or two textured quads that scroll by a servo (sub-column smooth; faster than 60
//              device px a second it steps every displayed frame, Face::update, not only at the hosts' readout polls);
//              Loop: the columns are placed by the transport's beat over a span (1 beat … 4 bars) and the write head
//              sweeps, the last pass standing.
//   colour     a column's 1024 analysis rows are reduced by MAX into the texel rows (thin lines survive), its level
//              cached per texel; then tilt (dB/oct about 1 kHz), the visual gate (a downward expander keyed to each
//              row's own noise floor, estimated from the visible history and slewed; a floor that moved recolours
//              the history a few bands of rows per paint: a fixed budget of texels), floor / ceiling, gamma, fade,
//              through one of the ten colormaps by level (or hue by frequency / by the column's brightness). An option
//              or gate move recolours from the cache (no analysis) and uploads only texels that changed.
//   overlays   the frequency rules + labels (decades on log / mel, round steps on linear), the time ruler (seconds;
//              Loop: beat rules), the piano keyboard (12-EDO keys at their pitch, C tinted, the hovered key lit), the
//              track tuning's degrees as guide lines (pqdaw's extra), the hover line with Hz and the nearest note
//              (C3 = 261.626 Hz naming) and degree, chips and the settings sheet.
//   chips      top-left: the channel (MID / L / R / SIDE), the axis (LOG / MEL / LIN), the colormap; top-right: FREEZE
//              (the picture holds; the analysis goes on), SET (every option as a row: a click cycles a choice, a vertical
//              drag sets a number, Shift fine, a double-click resets; RESET puts them all back)
//
// Options are the instance's data (a record of numbers: pq/meta/spectrogram.h), saved, undoable, never recompiling; a
// read-only target keeps them for the face's life. Freeze and the sheet are view state. World units 300 × 170.
//
// VZ.3 tone preview (PQ Meter b721058 / 5dab446): with "Play keys" a press on the keyboard's keys plays the pitch under
// the pointer; with "Ctrl+click tone" Ctrl+press anywhere on the picture does (keyboard shown or not). Snapped (off /
// 12-EDO / the track's tuning), held while the button is down, a drag glides it, the release stops it; a rule marks
// the sounding pitch. Through the target's TonePort: the monitor output, never the project.

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <immintrin.h>
#include <limits>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "faces.h"
#include "option_sheet.h"
#include "tone_gesture.h"
#include "pq/core/fast_math.h"
#include "pq/dsp/spectrogram.h"
#include "pq/ui/colormap.h"
#include "pq/ui/renderer.h"
#include "pq/ui/texture_pool.h"
#include "pq/views/devices/analysis.h"

namespace pq::views {

namespace {

using ui::Rect;
using ui::Rgba;
using ui::Vec2;
using dsp::FreqScale;
using devices::SpectrumFeed;

constexpr float kW = 300.0f, kH = 170.0f;
constexpr float kRadius = 10.0f;
constexpr Rect kPlot{8.0f, 8.0f, kW - 8.0f, kH - 8.0f};
constexpr float kChipH = 10.0f, kChipY = 12.0f;
constexpr Rect kChChip{12.0f, kChipY, 40.0f, kChipY + kChipH};
constexpr Rect kScaleChip{43.0f, kChipY, 69.0f, kChipY + kChipH};
constexpr Rect kMapChip{72.0f, kChipY, 112.0f, kChipY + kChipH};
constexpr Rect kFreezeChip{kW - 74.0f, kChipY, kW - 41.0f, kChipY + kChipH};
constexpr Rect kSetChip{kW - 38.0f, kChipY, kW - 12.0f, kChipY + kChipH};
constexpr float kLabelPx = 7.0f;           // world units
constexpr float kLabelMinDevicePx = 6.0f;  // below this the text and chips are left out (the picture stays)
constexpr uint32_t kRows = dsp::Spectrogram::kRows;
// BR.P: the picture's resolution is the DATA's, in a few fixed steps — never the screen's. Columns (time buckets across
// the span) and texel rows are powers of two: the smallest step the plot's device size does not outgrow by more than
// 15 % (bilinear magnification beyond the last step; never minified more than 2x, so a one-texel line cannot drop out).
// A canvas zoom changes the geometry only when it crosses a step (and rests), and what a frame costs is bounded by
// budgets below, not by the texel count.
constexpr uint32_t kColSteps[] = {256, 512, 1024};
constexpr uint32_t kRowSteps[] = {128, 256, 512, 1024};
constexpr float kStepSlack = 1.15f;
constexpr uint32_t kGatePasses = 64;      // noise-floor estimates per span (PQ Meter: one every 8 of its 2048 columns)
constexpr uint32_t kGateBands = 256;      // frequency bands the estimate is taken on (interpolated to the texel rows)
constexpr uint32_t kGateSamples = 128;    // columns of the visible history an estimate reads, at most
constexpr uint32_t kGateTexels = 65536;   // texels a paint may recolour for a floor that drifted (spread over paints)
constexpr float kGateHold = 0.4f;         // dB the floor estimate may stand off its target (its own jitter) before it moves
constexpr uint32_t kBand = 16;            // texel rows stored together (a cache line of levels a column); the recolour's unit
static_assert(kRowSteps[0] % kBand == 0);
constexpr uint32_t kSpare = 64;     // ring slots past the visible columns: the servo's lag and the blank next slot
constexpr double kMaxLag = 48.0;    // columns the servo may trail the newest before it snaps (PQ Meter: 0.25 s)
constexpr double kSmoothPxPerSecond = 60.0;  // a scroll faster than this (device px) steps at the display's rate
constexpr int64_t kMaxFill = 8;     // buckets a coarser analysis hop may leave between two columns (filled with the newer)
constexpr uint32_t kColMap = 2048;  // feed columns whose bucket is remembered (tests read texels by feed column)

enum Part : int32_t {
  kPlotPart = 0, kChPart = 1, kScalePart = 2, kMapPart = 3, kFreezePart = 4, kSetPart = 5, kSheetPart = 6, kRowBase = 100
};

constexpr Rgba kGrid = ui::signal_theme::kGrid, kGridLabel = ui::signal_theme::kGridLabel;
constexpr Rgba kFrozen = ui::rgba(255, 180, 90, 230);
constexpr Rgba kPad = ui::rgba(8, 8, 12, 200);

bool inside(const Rect& r, Vec2 p) noexcept { return p.x >= r.x0 && p.x <= r.x1 && p.y >= r.y0 && p.y <= r.y1; }

// ---- options (the instance's data) -----------------------------------------------------------------------------------

constexpr const char* kChLong[] = {"Mid", "Left", "Right", "Side"};
constexpr const char* kChShort[] = {"MID", "L", "R", "SIDE"};
constexpr const char* kMapNames[] = {"Magma", "Inferno", "Viridis", "Grayscale", "Ice", "Gold", "Silver", "Pastel", "Neon", "Copper",
                                     "Custom"};
constexpr const char* kMapShort[] = {"MAGMA", "INFERNO", "VIRIDIS", "GRAY", "ICE", "GOLD", "SILVER", "PASTEL", "NEON", "COPPER",
                                     "CUSTOM"};
constexpr const char* kSourceNames[] = {"Level", "Frequency", "Brightness"};
constexpr const char* kPlayheadNames[] = {"Scroll", "Loop"};
constexpr double kBeatSpans[] = {1.0, 2.0, 4.0, 8.0, 16.0};
constexpr const char* kBeatSpanNames[] = {"1 beat", "2 beats", "1 bar", "2 bars", "4 bars"};
constexpr const char* kKeysNames[] = {"Off", "Left", "Right"};
static_assert(std::size(kMapNames) == static_cast<size_t>(ui::Gradient::kCustomIndex + 1));

using sheet::Opt;
using sheet::kOnOff;
enum O : uint32_t {
  oSpan, oFft, oChannel, oReassign, oMaxDev, oConsensus, oPlayhead, oLoopSpan, oFloor, oCeil, oGamma, oFade, oTilt,
  oGate, oDepth, oThresh, oKnee, oExpand, oScale, oFMin, oFMax, oMap, oSource, oGrid, oRuler, oNote, oKeys, oTuning,
  oKeysW, oKeysOpacity, oKeysTintC, oBase, oStop2, oStop3, oStop4, oStop5, oSilence, oPlayKeys, oCtrlTone, oToneSnap,
  oToneDb, oToneWave, oColS1, oColS2, oColS3, oColS4, oColS5, oColS6, oCount
};
// PQ Meter's defaults (the power user's tuned analysis, the MiniMeters-calibrated level mapping, the gate on): a 2048
// window, reassignment, 3.5 bins, consensus 0.5, floor −100 / ceiling −24 dB, gamma 1.57, fade 0.4, tilt 4.5 dB/oct,
// gate depth 1 / threshold −6 / knee 40 / expand 1.31, log axis from 0 Hz, Magma, grid, ruler and note readout on. The
// span is PQ Meter's 9 s at 1× scaled to a face (6 s: PQ Meter's 9 s are across a whole screen).
const Opt kOpts[oCount] = {
    {"span", "Span", 6.0, 0.5, 60.0, Opt::LogNumber, nullptr, "%.1f s"},
    {"fft", "Window", 11, 8, 14, Opt::Pow2},
    {"ch", "Channel", 0, 0, 3, Opt::Choice, kChLong},
    {"re", "Reassign", 1, 0, 1, Opt::Toggle, kOnOff},
    {"dev", "Max deviation", 3.5, 0.5, 8.0, Opt::Number, nullptr, "%.1f bins", 0.1},
    {"cons", "Consensus", 0.5, 0.0, 2.0, Opt::Number, nullptr, "%.2f bins", 0.05},
    {"ph", "Playhead", 0, 0, 1, Opt::Choice, kPlayheadNames},
    {"loop", "Loop span", 2, 0, 4, Opt::Choice, kBeatSpanNames},
    {"floor", "Floor", -100, -140, -40, Opt::Number, nullptr, "%.0f dB", 1.0},
    {"ceil", "Ceiling", -24, -60, 12, Opt::Number, nullptr, "%.0f dB", 1.0},
    {"gamma", "Gamma", 1.57, 0.3, 3.0, Opt::Number, nullptr, "%.2f", 0.01},
    {"fade", "Fade", 0.4, 0.0, 1.0, Opt::Number, nullptr, "%.2f", 0.01},
    {"tilt", "Tilt", 4.5, -6.0, 6.0, Opt::Number, nullptr, "%.1f dB/oct", 0.1},
    {"gate", "Visual gate", 1, 0, 1, Opt::Toggle, kOnOff},
    {"gdep", "Gate depth", 1.0, 0.0, 1.0, Opt::Number, nullptr, "%.2f", 0.01},
    {"gthr", "Gate threshold", -6, -6, 24, Opt::Number, nullptr, "%+.0f dB", 1.0},
    {"gknee", "Gate knee", 40, 1, 40, Opt::Number, nullptr, "%.0f dB", 1.0},
    {"gexp", "Gate expand", 1.31, 1.0, 4.0, Opt::Number, nullptr, "%.2fx", 0.01},
    {"scale", "Frequency scale", 0, 0, 2, Opt::Choice, dsp::kFreqScaleNames},
    {"fmin", "Min frequency", 0, 0, 500, Opt::Number, nullptr, "%.0f Hz", 1.0},
    {"fmax", "Max frequency", 24000, 1000, 24000, Opt::LogNumber, nullptr, "%.0f Hz", 10.0},
    {"map", "Colormap", 0, 0, 10, Opt::Choice, kMapNames},
    {"src", "Colour by", 0, 0, 2, Opt::Choice, kSourceNames},
    {"grid", "Frequency grid", 1, 0, 1, Opt::Toggle, kOnOff},
    {"ruler", "Time ruler", 1, 0, 1, Opt::Toggle, kOnOff},
    {"note", "Note readout", 1, 0, 1, Opt::Toggle, kOnOff},
    {"keys", "Keyboard", 0, 0, 2, Opt::Choice, kKeysNames},
    {"tune", "Scale lines", 0, 0, 1, Opt::Toggle, kOnOff},
    // VZ.1: PQ Meter's keyboard_width / keyboard_opacity / keyboard_tint_c (its 40 px at a face's scale: 22 units).
    {"kw", "Keyboard width", 22, 8, 60, Opt::Number, nullptr, "%.0f", 1.0},
    {"kop", "Keyboard opacity", 0.85, 0.1, 1.0, Opt::Number, nullptr, "%.2f", 0.01},
    {"kc", "Tint the Cs", 1, 0, 1, Opt::Toggle, kOnOff},
    // VZ.2 X2 / G2 (PQ Meter 5c9b3f9, f6bbc4a, b4528b7): the Custom ramp — its colours from a colormap, its four
    // middle stops in dB (Gamma folded in: the level that paints each colour; the defaults are Magma's own stop
    // positions on the default −100 … −24 dB, gamma 1.57) — and how much of the Silence colour covers the panel.
    {"base", "Custom colours", 0, 0, 9, Opt::Choice, kMapNames},
    {"s2", "Stop 2", -69, -140, 12, Opt::Number, nullptr, "%.0f dB", 1.0},
    {"s3", "Stop 3", -51, -140, 12, Opt::Number, nullptr, "%.0f dB", 1.0},
    {"s4", "Stop 4", -37, -140, 12, Opt::Number, nullptr, "%.0f dB", 1.0},
    {"s5", "Stop 5", -29, -140, 12, Opt::Number, nullptr, "%.0f dB", 1.0},
    {"sil", "Silence opacity", 1.0, 0.0, 1.0, Opt::Number, nullptr, "%.2f", 0.01},
    // VZ.3: the tone preview (PQ Meter's tone_preview / tone_ctrl_click / tone_snap / tone_db / tone_wave).
    {"tkeys", "Play keys", 0, 0, 1, Opt::Toggle, kOnOff},
    {"tctrl", "Ctrl+click tone", 0, 0, 1, Opt::Toggle, kOnOff},
    {"tsnap", "Tone snap", 2, 0, 2, Opt::Choice, kToneSnapNames},
    {"tdb", "Tone level", -18, -60, 0, Opt::Number, nullptr, "%.0f dBFS", 1.0},
    {"twave", "Tone shape", 0, 0, 2, Opt::Choice, dsp::kToneWaveNames},
    // VZ.10: the Custom ramp's stop colours (over its base's; stop 1 is the Silence colour under Colour by Level: G1's
    // fade blends toward it).
    sheet::colourOpt("c1", "Silence colour"),
    sheet::colourOpt("c2", "Stop 2 colour"),
    sheet::colourOpt("c3", "Stop 3 colour"),
    sheet::colourOpt("c4", "Stop 4 colour"),
    sheet::colourOpt("c5", "Stop 5 colour"),
    sheet::colourOpt("c6", "Stop 6 colour"),
};

struct Options : sheet::Values {
  Options() : Values(kOpts) {}
  FreqScale scale() const noexcept { return dsp::freqScaleOf(choice(oScale)); }
  bool custom() const noexcept { return choice(oMap) >= ui::Gradient::kCustomIndex; }
  ui::LevelAxis levelAxis() const noexcept { return {floorDb(), ceilDb(), static_cast<float>((*this)[oGamma])}; }
  // VZ.2 X2: a Custom stop halts 1 dB from its neighbours (the floor / ceiling for the outer ones).
  double fenced(uint32_t o, double v) const noexcept {
    if (o < oStop2 || o > oStop5) return v;
    float st[4];
    for (int i = 0; i < 4; ++i) st[i] = static_cast<float>((*this)[oStop2 + static_cast<uint32_t>(i)]);
    float lo = 0.0f, hi = 0.0f;
    ui::stopFence(st, static_cast<int>(o - oStop2), levelAxis(), lo, hi);
    return std::clamp(v, static_cast<double>(lo), static_cast<double>(hi));
  }
  bool loop() const noexcept { return choice(oPlayhead) == 1; }
  // The level range (the ceiling at least 10 dB over the floor, as PQ Meter's sliders keep it).
  float floorDb() const noexcept { return static_cast<float>((*this)[oFloor]); }
  float ceilDb() const noexcept { return std::max(static_cast<float>((*this)[oCeil]), floorDb() + 10.0f); }
  float fMin() const noexcept { return static_cast<float>((*this)[oFMin]); }
  float fMax() const noexcept { return std::max(static_cast<float>((*this)[oFMax]), 2.0f * fMin()); }
  float keysW() const noexcept { return choice(oKeys) != 0 ? static_cast<float>((*this)[oKeysW]) : 0.0f; }
};

// The rows a sheet tab shows for these options (in order): ANALYSIS what the analysis computes (it re-analyses or
// re-reads), DISPLAY how the columns are coloured and what is drawn over them (recoloured from the cache).
void visibleRows(const Options& o, int tab, std::vector<uint32_t>& out) {
  out.clear();
  if (tab == sheet::kColours) {  // the colormap and the Custom ramp's colours
    out.push_back(oMap);
    if (o.custom())
      for (const uint32_t i : {oBase, oColS1, oColS2, oColS3, oColS4, oColS5, oColS6}) out.push_back(i);
    out.push_back(oSource);
    return;
  }
  if (tab == sheet::kAnalysis) {
    for (const uint32_t i : {oSpan, oFft, oChannel, oReassign}) out.push_back(i);
    if (o.on(oReassign)) {
      out.push_back(oMaxDev);
      out.push_back(oConsensus);
    }
    out.push_back(oPlayhead);
    if (o.loop()) out.push_back(oLoopSpan);
    for (const uint32_t i : {oScale, oFMin, oFMax}) out.push_back(i);
    return;
  }
  for (const uint32_t i : {oFloor, oCeil, oGamma, oFade, oTilt, oGate}) out.push_back(i);
  if (o.on(oGate))
    for (const uint32_t i : {oDepth, oThresh, oKnee, oExpand}) out.push_back(i);
  out.push_back(oMap);
  if (o.custom())
    for (const uint32_t i : {oBase, oStop2, oStop3, oStop4, oStop5}) out.push_back(i);
  out.push_back(oSource);
  if (o.choice(oSource) == 0) out.push_back(oSilence);  // Level: the one source whose low stop IS silence
  for (const uint32_t i : {oGrid, oRuler, oNote, oTuning, oKeys}) out.push_back(i);
  if (o.choice(oKeys) != 0)
    for (const uint32_t i : {oKeysW, oKeysOpacity, oKeysTintC}) out.push_back(i);
  out.push_back(oPlayKeys);
  out.push_back(oCtrlTone);
  if (o.on(oPlayKeys) || o.on(oCtrlTone))
    for (const uint32_t i : {oToneSnap, oToneDb, oToneWave}) out.push_back(i);
}

// The nearest 12-EDO note of hz (C3 = 261.626 Hz, the spectrum display's naming) and its cents.
void noteName(double hz, char* out, size_t n) {
  static const char* const kNames[] = {"C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"};
  if (!(hz > 8.0)) {
    out[0] = '\0';
    return;
  }
  const double semis = 60.0 + 12.0 * std::log2(hz / 261.6256);
  const long midi = std::lround(semis);
  const int cents = static_cast<int>(std::lround((semis - static_cast<double>(midi)) * 100.0));
  const long octave = midi / 12 - 2 - (midi < 0 && midi % 12 != 0 ? 1 : 0);
  std::snprintf(out, n, "%s%ld %+d", kNames[((midi % 12) + 12) % 12], octave, cents);
}

// What the analysis must compute for a display of `cols` columns with these options: the hop that puts the span (Loop
// with a known tempo: the beat span) across the columns.
devices::SpectrogramRequest requestFor(const Options& o, uint32_t cols, double sr, double beatRate) {
  devices::SpectrogramRequest q;
  double hop = o[oSpan] * sr / static_cast<double>(std::max<uint32_t>(1, cols));
  if (o.loop() && beatRate > 0.0) {
    const double spanBeats = kBeatSpans[std::clamp(o.choice(oLoopSpan), 0, 4)];
    hop = spanBeats / (beatRate * static_cast<double>(cols));
  }
  q.config.sampleRate = sr;
  q.config.hop = static_cast<uint32_t>(std::clamp(std::lround(hop), 32L, 8192L));
  q.config.fftSize = 1u << std::clamp(o.choice(oFft), 8, 14);
  q.config.reassign = o.on(oReassign);
  q.config.maxBinDev = static_cast<float>(o[oMaxDev]);
  q.config.consensus = static_cast<float>(o[oConsensus]);
  q.config.floorDb = o.floorDb();
  q.config.scale = o.scale();
  q.config.fMin = o.fMin();
  q.config.fMax = o.fMax();
  q.channel = static_cast<uint32_t>(std::clamp(o.choice(oChannel), 0, 3));
  q.columns = cols;
  return q;
}

// The resolution step for `px` device px, from the one in force (0: none). Kept while the size stays between half of it
// (the step below then shows everything) and 15 % over it; otherwise the smallest step that is not outgrown.
template <size_t N>
uint32_t stepFor(const uint32_t (&steps)[N], float px, uint32_t current) noexcept {
  if (current != 0 && px > 0.5f * static_cast<float>(current) && px <= kStepSlack * static_cast<float>(current)) return current;
  for (const uint32_t s : steps)
    if (px <= kStepSlack * static_cast<float>(s)) return s;
  return steps[N - 1];
}
// The columns a plot `wPx` device px wide shows, when none are in force yet.
uint32_t columnsFor(float wPx) noexcept { return stepFor(kColSteps, wPx, 0); }

class FeedFrames final : public VoiceTapReader {
public:
  uint32_t read(std::span<FaceVoice>) override { return 0; }
  uint64_t serial() const noexcept override { return serial_; }
  bool live() const noexcept override { return live_; }
  uint64_t serial_ = 0;
  bool live_ = false;
};

// ---- the picture: the column cache, the colouring, the texture ------------------------------------------------------

struct Tone {  // what the colouring of a texel depends on (a change recolours from the cache)
  float floorDb = -100, ceilDb = -24, gamma = 1.57f, fade = 0.4f, tilt = 4.5f;
  bool gate = true;
  float depth = 1, thresh = -6, knee = 40, expand = 1.31f;
  int map = 0, source = 0;
  int base = 0;                                  // Custom: its colours' colormap
  float stops[4] = {-69.0f, -51.0f, -37.0f, -29.0f};  // Custom: the middle stops (dB)
  ui::StopColours colours;                       // VZ.10: Custom: the stops' own colours
  float silence = 1.0f;                          // the Silence colour's opacity (Level)
  FreqScale scale = FreqScale::Log;
  float fMin = 0, fMax = 24000;
  bool operator==(const Tone&) const = default;
};

// BR.P: the storage (the level cache, the source rows, the mirror of the texture) is BAND-major: the picture in bands of
// kBand texel rows, each band slot by slot, a slot's kBand texels together — texel (slot s, row y) at
// ((y / kBand) · texCols + s) · kBand + y % kBand. A new column touches one cache line per band and array (prefetched
// together); a recolour of rows (the gate's floor moved: every slot of a band) runs straight through memory. It was
// column-major: zoomed in (10 MB of it) a row pass took a cache line and a page per column per array, ~20 ns a texel.
class Picture {
public:
  uint32_t cols() const noexcept { return cols_; }
  uint32_t texCols() const noexcept { return texCols_; }
  uint32_t texRows() const noexcept { return texRows_; }
  bool sized() const noexcept { return texRows_ > 0; }

  // Geometry: `cols` columns (time buckets) across the display, `rows` texel rows (a power of two ≤ kRows), a ring of
  // cols + kSpare slots. Clears the picture when it changes.
  bool resize(uint32_t cols, uint32_t rows) {
    const uint32_t tc = cols + kSpare;
    if (cols == cols_ && rows == texRows_ && tc == texCols_) return false;
    cols_ = cols;
    texCols_ = tc;
    texRows_ = rows;
    const size_t n = static_cast<size_t>(texCols_) * texRows_;
    cacheDb_.assign(n, 0.0f);
    cacheRow_.assign(n, int16_t{-1});
    mirror_.assign(n, 0u);  // transparent: differs from every colour, so the first colouring uploads everything
    bright_.assign(texCols_, 0.0f);
    filled_.assign(texCols_, 0);
    dirty_.assign(texCols_, 1);
    toneRev_.assign(texCols_, 0u);
    noise_.assign(texRows_, tone_.floorDb);
    applied_.assign(texRows_, tone_.floorDb);  // (ungated until the first estimate, as a new face)
    noiseValid_ = false;
    noiseSeeded_ = false;
    appliedValid_ = false;
    pending_.assign(texRows_, 0);
    gateRows(0, texRows_);
    sinceNoise_ = phase_ % gateEvery();  // faces estimate on different columns (four faces fed alike do not all estimate in one frame)
    allChanged_ = true;
    return true;
  }
  // Columns between noise-floor estimates: kGatePasses of them per span, whatever the resolution.
  uint32_t gateEvery() const noexcept { return std::max<uint32_t>(1, cols_ / kGatePasses); }
  void clear() {
    std::fill(cacheRow_.begin(), cacheRow_.end(), int16_t{-1});
    std::fill(filled_.begin(), filled_.end(), uint8_t{0});
    std::fill(dirty_.begin(), dirty_.end(), uint8_t{1});
    noiseValid_ = false;
    noiseSeeded_ = false;
  }
  void setTone(const Tone& t) {
    if (t == tone_ && lut_ != nullptr) return;
    const bool first = lut_ == nullptr;
    const bool axisMoved = first || t.scale != tone_.scale || t.fMin != tone_.fMin || t.fMax != tone_.fMax || t.tilt != tone_.tilt;
    const bool level = t.floorDb != tone_.floorDb || t.ceilDb != tone_.ceilDb || t.gate != tone_.gate ||
                       t.depth != tone_.depth || t.thresh != tone_.thresh || t.knee != tone_.knee || t.expand != tone_.expand;
    const bool source = t.source != tone_.source;
    tone_ = t;
    if (axisMoved) {
      axis_ = dsp::FreqAxis(t.scale, t.fMin, t.fMax);
      const dsp::FreqAxis& axis = axis_;
      tilt_.resize(kRows);
      for (uint32_t r = 0; r < kRows; ++r) {
        if (t.tilt == 0.0f) {
          tilt_[r] = 0.0f;
          continue;
        }
        const float u = 1.0f - static_cast<float>(r) / static_cast<float>(kRows - 1);
        const float f = axis.hz(u);
        tilt_[r] = t.tilt * std::log2(std::max(f, 1.0f) / 1000.0f);  // +tilt dB/oct about 1 kHz
      }
    }
    if (level) {
      noiseValid_ = false;  // the floor estimate describes the old settings: the next one snaps
      noiseSeeded_ = false;
      appliedValid_ = false;
    }
    // The two power curves per texel as tables (a recolour of the whole ring is ~200 k texels: no pow per texel).
    gammaLut_.resize(4097);
    expandLut_.resize(4097);
    for (uint32_t i = 0; i <= 4096; ++i) {
      const float x = static_cast<float>(i) / 4096.0f;
      gammaLut_[i] = std::pow(x, t.gamma);
      expandLut_[i] = std::pow(x, 1.0f / std::max(1.0f, t.expand));
    }
    if (t.map >= ui::Gradient::kCustomIndex) {
      // X2: the Custom ramp, its middle stops at their dB on floor … ceiling raised to Gamma (the texel's own t).
      ui::levelGradient(custom_, static_cast<ui::Colormap>(std::clamp(t.base, 0, ui::kColormapCount - 1)), t.stops,
                        ui::LevelAxis{t.floorDb, t.ceilDb, t.gamma}, &t.colours);
      lut_ = &custom_.lut;
    } else {
      lut_ = &ui::colormapLut(static_cast<ui::Colormap>(std::clamp(t.map, 0, ui::kColormapCount - 1)));
    }
    // G1 / G2: what an empty texel paints — the Silence colour under Level (the ramp's bottom), black otherwise.
    ground_ = t.source == 0 ? ui::withAlpha((*lut_)[0], 255) : ui::rgba(0, 0, 0);
    // BR.P: under Colour by Level a texel's colour is a function of its level position alone (gamma, the ramp, the fade
    // toward silence, the un-blend): one table, so a texel costs a gate and a lookup.
    toneLut_.resize(4097);
    for (uint32_t i = 0; i <= 4096; ++i) toneLut_[i] = levelColour(gammaLut_[i]);
    gateOn_ = t.gate && !(t.depth <= 0.0f && t.expand == 1.0f);
    invRange_ = 1.0f / std::max(1.0f, t.ceilDb - t.floorDb);
    invKnee_ = 1.0f / std::max(1.0f, t.knee);
    gateRows(0, texRows_);
    if (source) std::fill(dirty_.begin(), dirty_.end(), uint8_t{1});  // brightness is computed at the reduce
    ++rev_;  // recolour everything at the next colour()
  }
  const Tone& tone() const noexcept { return tone_; }
  const dsp::FreqAxis& axis() const noexcept { return axis_; }
  ui::Rgba ground() const noexcept { return ground_; }
  // G2: the ground is drawn see-through (Silence opacity under 1, Level): the texels carry their own alpha.
  bool seeThrough() const noexcept { return tone_.source == 0 && tone_.silence < 0.999f; }

  // One analysis column into slot `slot` (reduced by max into the texel rows; its level and source row cached).
  // `merge`: the slot keeps what it holds where that is louder (a finer analysis hop: several columns a bucket).
  void put(uint32_t slot, const float* rows, bool merge = false) {
    const bool keep = merge && rows != nullptr && filled_[slot];
    filled_[slot] = rows != nullptr;
    const uint32_t bands = texRows_ / kBand;
    for (uint32_t b = 0; b < bands; ++b) {  // (a line per band per array, far apart: fetched together)
      _mm_prefetch(reinterpret_cast<const char*>(cacheRow_.data() + at(slot, b * kBand)), _MM_HINT_T0);
      if (rows != nullptr) _mm_prefetch(reinterpret_cast<const char*>(cacheDb_.data() + at(slot, b * kBand)), _MM_HINT_T0);
    }
    if (rows == nullptr) {
      for (uint32_t b = 0; b < bands; ++b) std::fill_n(cacheRow_.data() + at(slot, b * kBand), kBand, int16_t{-1});
    } else {
      if (tone_.source == 2) {  // brightness: the energy above 700 Hz over the whole column (PQ Meter: the Waveform's split)
        const float u = axis_.unit(700.0f);
        const auto split = static_cast<uint32_t>(std::clamp((1.0f - u) * static_cast<float>(kRows - 1), 0.0f, static_cast<float>(kRows - 1)));
        double lo = 0.0, hi = 0.0;
        for (uint32_t r = 0; r < split; ++r) hi += rows[r];
        for (uint32_t r = split; r < kRows; ++r) lo += rows[r];
        if (lo + hi > 1e-18) bright_[slot] = static_cast<float>(hi / (lo + hi));
      }
      const uint32_t group = std::max<uint32_t>(1, kRows / texRows_);  // analysis rows a texel row covers
      const float* g = rows;
      for (uint32_t b = 0; b < bands; ++b) {
        float* cdb = cacheDb_.data() + at(slot, b * kBand);
        int16_t* crow = cacheRow_.data() + at(slot, b * kBand);
        for (uint32_t r = 0; r < kBand; ++r, g += group) {
          float best = 0.0f;
          uint32_t bestK = 0;
          for (uint32_t k = 0; k < group; ++k)
            if (g[k] > best) {
              best = g[k];
              bestK = k;
            }
          if (best > 1e-12f) {
            const float db = 3.0102999566f * fastLog2(best);  // 10·log10 (1.4e-5 dB off: nothing a colour shows)
            if (!keep || crow[r] < 0 || db > cdb[r]) {
              cdb[r] = db;
              crow[r] = static_cast<int16_t>((b * kBand + r) * group + bestK);
            }
          } else if (!keep) {
            crow[r] = -1;
          }
        }
      }
    }
    dirty_[slot] = 1;
  }
  void copySlot(uint32_t from, uint32_t to) {
    for (uint32_t b = 0; b < texRows_ / kBand; ++b) {
      std::copy_n(cacheDb_.data() + at(from, b * kBand), kBand, cacheDb_.data() + at(to, b * kBand));
      std::copy_n(cacheRow_.data() + at(from, b * kBand), kBand, cacheRow_.data() + at(to, b * kBand));
    }
    bright_[to] = bright_[from];
    filled_[to] = filled_[from];
    dirty_[to] = 1;
  }
  void columnsAdded(uint32_t n) noexcept { sinceNoise_ += n; }
  void setPhase(uint32_t p) noexcept { phase_ = sinceNoise_ = p; }

  // The per-row noise floor (PQ Meter's estimateNoise): a low percentile of each frequency band over the visible slots,
  // then the median over a frequency neighbourhood (noise is broadband, a partial is a line), slewed (up 0.25 dB, down
  // 2 dB per pass; the first real pass snaps). BR.P: a pass costs the same at every resolution — at most kGateBands
  // bands (one texel row each, evenly spaced; the rows between are interpolated: the floor is a median over ± 1/32 of the
  // axis anyway) and at most kGateSamples of the visible columns (walked band by band, as the cache lies).
  // `first`: the column number of visible[0] (Scroll: its time bucket). The columns read are those whose NUMBER is a
  // multiple of the stride, so two passes read the same columns but for the few that came and went: read from the
  // window's start instead, the set changed with every pass (the window moves by a column or two more or less than
  // the stride's multiple), and on anything periodic — a kick — the percentile swung ± 1.5 dB with the beat between
  // the stride and the period: a floor yanked down 2 dB and creeping back, recolouring the history all the time.
  void estimateNoise(const std::vector<uint32_t>& visible, int64_t first) {
    const uint32_t rows = texRows_;
    if (noise_.size() != rows) noise_.assign(rows, tone_.floorDb);
    const uint32_t bands = std::min(rows, kGateBands), bstep = rows / bands;
    const size_t stride = std::max<size_t>(1, (visible.size() + kGateSamples - 1) / kGateSamples);
    const size_t nSamp = visible.size() / stride + 1;
    vals_.resize(static_cast<size_t>(bands) * nSamp);
    counts_.assign(bands, 0u);
    const auto st = static_cast<int64_t>(stride);
    const auto k0 = static_cast<size_t>(((st - first % st) % st + st) % st);
    const uint32_t perBand = bands * kBand / rows;  // estimate bands in a storage band (bstep ≤ kBand: at least one)
    for (uint32_t tb = 0; tb < rows / kBand; ++tb)
      for (size_t k = k0; k < visible.size(); k += stride) {
        const size_t base = at(visible[k], tb * kBand) + bstep / 2;
        for (uint32_t i = 0; i < perBand; ++i) {
          const uint32_t b = tb * perBand + i;
          if (cacheRow_[base + static_cast<size_t>(i) * bstep] >= 0)
            vals_[static_cast<size_t>(b) * nSamp + counts_[b]++] = cacheDb_[base + static_cast<size_t>(i) * bstep];
        }
      }
    rowDb_.assign(bands, -300.0f);
    uint32_t measured = 0;
    for (uint32_t b = 0; b < bands; ++b) {
      const uint32_t n = counts_[b];
      if (n < 8) continue;
      float* v = vals_.data() + static_cast<size_t>(b) * nSamp;
      std::nth_element(v, v + n / 4, v + n);  // the 25th percentile over time
      rowDb_[b] = v[n / 4];
      ++measured;
    }
    const auto half = static_cast<int32_t>(std::max<uint32_t>(2, bands / 32));
    band_.assign(bands, tone_.floorDb);
    for (int32_t b = 0; b < static_cast<int32_t>(bands); ++b) {
      nb_.clear();
      for (int32_t i = std::max(0, b - half); i <= std::min<int32_t>(static_cast<int32_t>(bands) - 1, b + half); ++i)
        if (rowDb_[static_cast<size_t>(i)] > -300.0f) nb_.push_back(rowDb_[static_cast<size_t>(i)]);
      if (nb_.size() < 4) continue;
      const size_t m = nb_.size() / 2;
      std::nth_element(nb_.begin(), nb_.begin() + static_cast<std::ptrdiff_t>(m), nb_.end());
      band_[static_cast<size_t>(b)] = nb_[m];
    }
    // BR.P: a band's target is the median of its last three passes. A band with few columns that hold anything (noise
    // under the analysis' own floor most of the time) loses or gains a sample and its percentile jumps a dB or two for
    // one pass; the floor followed that dip at 2 dB a pass, crept back at 0.25, and the whole history was recoloured
    // for it again and again. One pass's outlier is dropped; a floor that really moved is followed one pass later.
    if (bandPast_[0].size() != bands || !noiseSeeded_) bandPast_[0] = bandPast_[1] = band_;
    for (uint32_t b = 0; b < bands; ++b) {
      const float now = band_[b], p1 = bandPast_[0][b], p2 = bandPast_[1][b];
      bandPast_[1][b] = p1;
      bandPast_[0][b] = now;
      band_[b] = std::max(std::min(now, p1), std::min(std::max(now, p1), p2));
    }
    const float maxNoise = tone_.ceilDb - tone_.thresh - 45.0f;  // the knee never climbs into the top 45 dB
    const bool slew = noiseSeeded_;
    for (uint32_t y = 0; y < rows; ++y) {
      // The band targets between their rows (band b sits at row b · bstep + bstep / 2).
      float target = band_[y / bstep];
      if (bstep > 1) {
        const float fb = (static_cast<float>(y) - static_cast<float>(bstep / 2)) / static_cast<float>(bstep);
        const auto b0 = static_cast<int32_t>(std::floor(fb));
        const float fr = fb - static_cast<float>(b0);
        const float a = band_[static_cast<size_t>(std::clamp(b0, 0, static_cast<int32_t>(bands) - 1))];
        const float c = band_[static_cast<size_t>(std::clamp(b0 + 1, 0, static_cast<int32_t>(bands) - 1))];
        target = a + (c - a) * fr;
      }
      // BR.P: the estimate holds still inside ± kGateHold dB of its target. A percentile of 128 samples of noise is
      // itself noisy (± 0.2 – 0.3 dB from pass to pass on a steady signal), and following that recoloured four rows in
      // ten on every pass for nothing a colour shows; a floor that really moves is followed as before.
      const float d = std::min(target, maxNoise) - noise_[y];
      if (slew && std::fabs(d) < kGateHold) continue;
      noise_[y] += slew ? std::clamp(d, -2.0f, 0.25f) : d;
    }
    noiseValid_ = true;
    if (measured >= bands / 4) noiseSeeded_ = true;
    sinceNoise_ = 0;
    // Apply: the colours follow the estimate row by row, once a row's estimate is 0.5 dB from what it is painted with (a
    // fraction of a colormap step: invisible as a step), so a slow drift recolours a few rows now and then instead of
    // the whole picture every pass (PQ Meter recoloured the visible ring; four faces doing that in one frame cost ms).
    if (applied_.size() != rows || !appliedValid_) {
      applied_ = noise_;
      appliedValid_ = true;
      gateRows(0, rows);
      ++rev_;  // everything, at the next colour()
      return;
    }
    if (pending_.size() != rows) pending_.assign(rows, 0);
    for (uint32_t y = 0; y < rows; ++y)
      if (std::fabs(noise_[y] - applied_[y]) >= 0.5f) pending_[y] = 1;
  }
  bool noiseDue() const noexcept { return tone_.gate && (!noiseValid_ || sinceNoise_ >= gateEvery()); }

  // Colours the slots that are dirty or behind the tone revision; returns the slots whose texels changed (in order).
  const std::vector<uint32_t>& colour() {
    changed_.clear();
    if (!sized() || lut_ == nullptr) return changed_;
    todo_.clear();
    for (uint32_t s = 0; s < texCols_; ++s) {
      if (!dirty_[s] && toneRev_[s] == rev_ && !allChanged_) continue;
      dirty_[s] = 0;
      toneRev_[s] = rev_;
      todo_.push_back(s);
    }
    allChanged_ = false;
    if (todo_.empty()) return changed_;
    const uint32_t bands = texRows_ / kBand;
    slotHit_.assign(texCols_, 0);
    // One band of one slot: its kBand texels against the mirror (upload only what changed).
    auto chunk = [&](uint32_t s, uint32_t b) {
      const size_t off = at(s, b * kBand);
      uint32_t* m = mirror_.data() + off;
      uint32_t diff = 0;
      if (!filled_[s]) {  // VZ.1: an empty slot (a rebuild's whole ring until it is re-read) is one colour: no tonemap
        const uint32_t g = texelColour(0.0f, int16_t{-1}, 0, s);
        for (uint32_t r = 0; r < kBand; ++r) {
          diff |= m[r] ^ g;
          m[r] = g;
        }
      } else {
        diff = colourBand(off, b * kBand, s);
      }
      if (diff != 0) slotHit_[s] = 1;
    };
    if (todo_.size() * 4 >= texCols_) {  // most of the ring (a tone or floor change, a rebuild): as the memory lies
      for (uint32_t b = 0; b < bands; ++b)
        for (const uint32_t s : todo_) chunk(s, b);
    } else {
      for (const uint32_t s : todo_) {  // a few new columns: each one's lines fetched together
        for (uint32_t b = 0; b < bands; ++b) {
          const size_t off = at(s, b * kBand);
          _mm_prefetch(reinterpret_cast<const char*>(mirror_.data() + off), _MM_HINT_T0);
          if (filled_[s]) {
            _mm_prefetch(reinterpret_cast<const char*>(cacheDb_.data() + off), _MM_HINT_T0);
            _mm_prefetch(reinterpret_cast<const char*>(cacheRow_.data() + off), _MM_HINT_T0);
          }
        }
        for (uint32_t b = 0; b < bands; ++b) chunk(s, b);
      }
    }
    for (const uint32_t s : todo_) {
      if (filled_[s]) coloured_ += texRows_;
      if (slotHit_[s]) changed_.push_back(s);
    }
    return changed_;
  }
  // Recolours rows the gate's floor moved in (every slot). BR.P: in whole storage BANDS (kBand adjacent rows: memory
  // in order, one upload rect), at most kGateTexels texels per paint whatever the picture's resolution. It was an eighth
  // of the rows per paint, each row on its own: zoomed in, 130 k texels on 130 k cache lines and half a megabyte of
  // upload in 30 rects per paint, 1 – 2 ms with spikes past 10. The bands are taken in a scattered order (a golden-ratio
  // stride: a drift that moves every row dithers in over a few paints instead of wiping down the picture). Returns the
  // rows whose texels changed (ascending).
  const std::vector<uint32_t>& colourMovedRows() {
    changedRows_.clear();
    const uint32_t rows = texRows_;
    if (!sized() || lut_ == nullptr || pending_.size() != rows) return changedRows_;
    take_.clear();
    const uint32_t bands = rows / kBand;
    // (… and of a small picture at most an eighth of its rows, as it always was: its recolour is spread too.)
    const uint32_t budget = std::max<uint32_t>(1, std::min(kGateTexels / (texCols_ * kBand), bands / 8));
    const uint32_t stride = bands > 1 ? (static_cast<uint32_t>(static_cast<float>(bands) * 0.618f) | 1u) % bands : 0u;  // odd: every band once
    for (uint32_t k = 0, b = rowCursor_ % bands; k < bands && take_.size() < budget; ++k, b = (b + stride) % bands) {
      bool any = false;
      for (uint32_t y = b * kBand; y < (b + 1) * kBand; ++y) any = any || pending_[y] != 0;
      if (!any) continue;
      for (uint32_t y = b * kBand; y < (b + 1) * kBand; ++y) {  // the whole band follows the estimate
        pending_[y] = 0;
        applied_[y] = noise_[y];
      }
      gateRows(b * kBand, (b + 1) * kBand);
      take_.push_back(b);
      rowCursor_ = (b + stride) % bands;
    }
    if (take_.empty()) return changedRows_;
    std::sort(take_.begin(), take_.end());
    for (const uint32_t b : take_) {
      uint32_t diff = 0;
      size_t off = at(0, b * kBand);
      for (uint32_t s = 0; s < texCols_; ++s, off += kBand) {
        if (!filled_[s]) continue;  // an empty slot is the ground whatever the floor
        coloured_ += kBand;
        diff |= colourBand(off, b * kBand, s);
      }
      if (diff != 0)
        for (uint32_t y = b * kBand; y < (b + 1) * kBand; ++y) changedRows_.push_back(y);
    }
    return changedRows_;
  }
  // Uploads whole rows (ascending): one rect per run of consecutive rows across the ring.
  void uploadRows(ui::TexturePool& pool, ui::TextureId tex, const std::vector<uint32_t>& rowsChanged) {
    for (size_t i = 0; i < rowsChanged.size();) {
      size_t j = i + 1;
      while (j < rowsChanged.size() && rowsChanged[j] == rowsChanged[j - 1] + 1) ++j;
      const uint32_t y0 = rowsChanged[i];
      const auto n = static_cast<uint32_t>(j - i);
      staging_.resize(static_cast<size_t>(n) * texCols_);
      for (uint32_t k = 0; k < n; ++k) {
        const uint32_t* m = mirror_.data() + at(0, y0 + k);  // (the row's texels: kBand apart)
        uint32_t* out = staging_.data() + static_cast<size_t>(k) * texCols_;
        for (uint32_t s = 0; s < texCols_; ++s) out[s] = m[static_cast<size_t>(s) * kBand];
      }
      (void)pool.update(tex, {0, y0, texCols_, n}, {reinterpret_cast<const uint8_t*>(staging_.data()), staging_.size() * 4});
      i = j;
    }
  }
  // Uploads the slots `changed` (ascending) to `tex`: one rect per run of consecutive slots (gathered from the mirror's
  // bands into row-major staging, at most 256 columns at a time).
  void upload(ui::TexturePool& pool, ui::TextureId tex, const std::vector<uint32_t>& changed) {
    const uint32_t rows = texRows_;
    for (size_t i = 0; i < changed.size();) {
      size_t j = i + 1;
      while (j < changed.size() && changed[j] == changed[j - 1] + 1 && j - i < 256) ++j;
      const uint32_t s0 = changed[i];
      const auto n = static_cast<uint32_t>(j - i);
      staging_.resize(static_cast<size_t>(n) * rows);
      for (uint32_t b = 0; b < rows / kBand; ++b) {
        const uint32_t* m = mirror_.data() + at(s0, b * kBand);
        for (uint32_t k = 0; k < n; ++k, m += kBand)
          for (uint32_t r = 0; r < kBand; ++r) staging_[static_cast<size_t>(b * kBand + r) * n + k] = m[r];
      }
      (void)pool.update(tex, {s0, 0, n, rows}, {reinterpret_cast<const uint8_t*>(staging_.data()), staging_.size() * 4});
      i = j;
    }
  }
  void markAllChanged() noexcept { allChanged_ = true; }
  // Tests: the texels of the filled slots that are not what texelColour gives for their cached level now (0 after a
  // paint: every path that colours — a new column, a band of rows, eight at a time — writes the same texels).
  size_t mismatches() const noexcept {
    size_t n = 0;
    for (uint32_t s = 0; s < texCols_; ++s) {
      if (!filled_[s] || dirty_[s] || toneRev_[s] != rev_) continue;
      for (uint32_t y = 0; y < texRows_; ++y)
        if (mirror_[at(s, y)] != texelColour(cacheDb_[at(s, y)], cacheRow_[at(s, y)], y, s)) ++n;
    }
    return n;
  }
  // Texels put through the colouring so far (tests: what a frame costs, counted).
  uint64_t coloured() const noexcept { return coloured_; }

  // Tests: the texel and the cached level of slot s, row y.
  uint32_t texel(uint32_t s, uint32_t y) const noexcept { return mirror_[at(s, y)]; }
  int16_t sourceRow(uint32_t s, uint32_t y) const noexcept { return cacheRow_[at(s, y)]; }
  float levelDb(uint32_t s, uint32_t y) const noexcept { return cacheDb_[at(s, y)]; }
  float noiseDb(uint32_t y) const noexcept { return y < noise_.size() ? noise_[y] : 0.0f; }

private:
  // Where texel (slot s, row y) lives (band-major: see the class comment).
  size_t at(uint32_t s, uint32_t y) const noexcept {
    return (static_cast<size_t>(y / kBand) * texCols_ + s) * kBand + y % kBand;
  }
  // A texel's colour: its cached level, tilted (the source row's), gated (this row's applied floor), mapped to 0 … 1
  // between floor and ceiling, gamma, then the colormap by level (G1: the fade blends toward the Silence colour, not
  // black — the presets start at black, so for them it is the same picture; a Custom ramp's Silence is honoured) or
  // by the attribute with the level as brightness. G2: see-through, the colour is un-blended from the ground
  // (colour-to-alpha: drawn over the ground it is exactly the opaque colour; silence is alpha 0, its rgb the ground's
  // so the texture's linear filtering does not fringe the edges dark).
  uint32_t texelColour(float level, int16_t br, uint32_t y, uint32_t s) const noexcept {
    size_t q = 0;  // the level's position floor … ceiling, in 4096 steps
    if (br >= 0) {
      float db = level + tilt_[static_cast<size_t>(br)];
      if (gateOn_) {
        // PQ Meter's applyGate, on the row's constants (gateRows): below the knee down by depth · 60 dB over the knee
        // width; above it stretched away from the knee (expand), the ceiling mapping to itself. Both sides computed,
        // one picked (near the floor the side is a coin toss: no branch to mispredict), no division.
        const float knee = rowKnee_[y], head = rowHead_[y], rel = db - knee;
        const float up = knee + head * expandLut_[static_cast<size_t>(std::clamp(rel * rowInvHead_[y], 0.0f, 1.0f) * 4096.0f + 0.5f)];
        const float down = db - tone_.depth * 60.0f * std::clamp(-rel * invKnee_, 0.0f, 1.0f);
        db = rel >= 0.0f ? up : down;
      }
      q = static_cast<size_t>(std::clamp((db - tone_.floorDb) * invRange_, 0.0f, 1.0f) * 4096.0f + 0.5f);
    }
    if (tone_.source == 0) return toneLut_[q];
    // Hue from the attribute (the peak's own row: one hue along a reassigned line; or the column's brightness),
    // level as brightness: an empty texel comes out black either way.
    const float t = gammaLut_[q];
    const float fa = tone_.fade > 0.0f ? std::clamp(t / tone_.fade, 0.0f, 1.0f) : 1.0f;
    const float attr = tone_.source == 2 ? bright_[s] : (br >= 0 ? 1.0f - static_cast<float>(br) / static_cast<float>(kRows - 1) : 0.0f);
    return ui::withAlpha(ui::scaleRgb(ui::lutAt(*lut_, std::clamp(attr, 0.0f, 1.0f)), t * fa), 255);
  }
  // One band of one slot (the kBand texels at `off`, rows y0 …) coloured into the mirror; returns the bits that changed.
  // BR.P: under Colour by Level eight texels at a time (AVX2, the build's baseline) — texelColour's own arithmetic in
  // the same order (the same texels, bit for bit), the tilt, the expander's curve and the colour table gathered.
  uint32_t colourBand(size_t off, uint32_t y0, uint32_t s) noexcept {
    uint32_t* m = mirror_.data() + off;
    const float* cdb = cacheDb_.data() + off;
    const int16_t* crow = cacheRow_.data() + off;
    if (tone_.source != 0) {
      uint32_t diff = 0;
      for (uint32_t r = 0; r < kBand; ++r) {
        const uint32_t c = texelColour(cdb[r], crow[r], y0 + r, s);
        diff |= m[r] ^ c;
        m[r] = c;
      }
      return diff;
    }
    static_assert(kBand % 8 == 0);
    const __m256 zero = _mm256_setzero_ps(), one = _mm256_set1_ps(1.0f), steps = _mm256_set1_ps(4096.0f), half = _mm256_set1_ps(0.5f);
    const __m256 floorDb = _mm256_set1_ps(tone_.floorDb), invRange = _mm256_set1_ps(invRange_);
    const __m256 invKnee = _mm256_set1_ps(invKnee_), depth = _mm256_set1_ps(tone_.depth * 60.0f);
    __m256i diff = _mm256_setzero_si256();
    for (uint32_t r = 0; r < kBand; r += 8) {
      const __m256i br = _mm256_cvtepi16_epi32(_mm_loadu_si128(reinterpret_cast<const __m128i*>(crow + r)));
      const __m256i empty = _mm256_cmpgt_epi32(_mm256_setzero_si256(), br);  // no source row: the ground
      __m256 db = _mm256_add_ps(_mm256_loadu_ps(cdb + r), _mm256_i32gather_ps(tilt_.data(), _mm256_andnot_si256(empty, br), 4));
      if (gateOn_) {
        const __m256 knee = _mm256_loadu_ps(rowKnee_.data() + y0 + r), head = _mm256_loadu_ps(rowHead_.data() + y0 + r);
        const __m256 rel = _mm256_sub_ps(db, knee);
        const __m256 tu = _mm256_min_ps(_mm256_max_ps(_mm256_mul_ps(rel, _mm256_loadu_ps(rowInvHead_.data() + y0 + r)), zero), one);
        const __m256i iu = _mm256_cvttps_epi32(_mm256_add_ps(_mm256_mul_ps(tu, steps), half));
        const __m256 up = _mm256_add_ps(knee, _mm256_mul_ps(head, _mm256_i32gather_ps(expandLut_.data(), iu, 4)));
        const __m256 td = _mm256_min_ps(_mm256_max_ps(_mm256_mul_ps(_mm256_sub_ps(zero, rel), invKnee), zero), one);
        const __m256 down = _mm256_sub_ps(db, _mm256_mul_ps(depth, td));
        db = _mm256_blendv_ps(down, up, _mm256_cmp_ps(rel, zero, _CMP_GE_OQ));
      }
      const __m256 t = _mm256_min_ps(_mm256_max_ps(_mm256_mul_ps(_mm256_sub_ps(db, floorDb), invRange), zero), one);
      const __m256i q = _mm256_andnot_si256(empty, _mm256_cvttps_epi32(_mm256_add_ps(_mm256_mul_ps(t, steps), half)));
      const __m256i c = _mm256_i32gather_epi32(reinterpret_cast<const int*>(toneLut_.data()), q, 4);
      diff = _mm256_or_si256(diff, _mm256_xor_si256(c, _mm256_loadu_si256(reinterpret_cast<const __m256i*>(m + r))));
      _mm256_storeu_si256(reinterpret_cast<__m256i*>(m + r), c);
    }
    return _mm256_testz_si256(diff, diff) ? 0u : 1u;
  }
  // Colour by Level: the colour of level position t (0 … 1, after gamma) — the ramp, faded toward the Silence colour.
  uint32_t levelColour(float t) const noexcept {
    const float fa = tone_.fade > 0.0f ? std::clamp(t / tone_.fade, 0.0f, 1.0f) : 1.0f;
    Rgba c = ui::lutAt(*lut_, t);
    if (tone_.fade > 0.0f && fa < 1.0f) {
      const ui::Rgba g = ground_;
      auto mix = [fa](uint32_t a, uint32_t b) {
        return static_cast<uint32_t>(static_cast<float>(a) + (static_cast<float>(b) - static_cast<float>(a)) * fa + 0.5f);
      };
      c = ui::rgba(mix(ui::redOf(g), ui::redOf(c)), mix(ui::greenOf(g), ui::greenOf(c)), mix(ui::blueOf(g), ui::blueOf(c)));
    }
    if (tone_.silence < 0.999f) return toAlpha(c);
    return ui::withAlpha(c, 255);
  }

  // Colour-to-alpha against the ground: the least alpha that reaches c from the ground, per channel.
  uint32_t toAlpha(Rgba c) const noexcept {
    const float pc[3] = {static_cast<float>(ui::redOf(c)), static_cast<float>(ui::greenOf(c)), static_cast<float>(ui::blueOf(c))};
    const float gc[3] = {static_cast<float>(ui::redOf(ground_)), static_cast<float>(ui::greenOf(ground_)),
                         static_cast<float>(ui::blueOf(ground_))};
    float a = 0.0f;
    for (int k = 0; k < 3; ++k) {
      const float d = pc[k] - gc[k];
      if (d > 0.0f) a = std::max(a, d / (255.0f - gc[k]));
      else if (d < 0.0f) a = std::max(a, -d / gc[k]);
    }
    const auto ai = static_cast<uint32_t>(std::min(1.0f, a) * 255.0f + 0.5f);
    if (ai == 0) return ui::withAlpha(ground_, 0);
    const float inv = 255.0f / static_cast<float>(ai);
    auto ch = [&](int k) { return static_cast<uint32_t>(std::clamp(gc[k] + (pc[k] - gc[k]) * inv + 0.5f, 0.0f, 255.0f)); };
    return ui::rgba(ch(0), ch(1), ch(2), ai);
  }

  // BR.P: the gate's constants of texel rows [y0, y1) — the knee (the row's applied floor + the threshold, tilted as
  // the row's middle is: a texel row covers at most 8 analysis rows, a third of a dB of tilt), the headroom above it
  // up to the ceiling and its reciprocal. Refreshed when a row's applied floor or the tone changes, so a texel pays no
  // division and reads three numbers of its row.
  void gateRows(uint32_t y0, uint32_t y1) {
    if (rowKnee_.size() != texRows_) {
      rowKnee_.assign(texRows_, 0.0f);
      rowHead_.assign(texRows_, 1.0f);
      rowInvHead_.assign(texRows_, 1.0f);
      y0 = 0, y1 = texRows_;
    }
    if (texRows_ == 0) return;
    const uint32_t group = std::max<uint32_t>(1, kRows / texRows_);
    for (uint32_t y = y0; y < y1 && y < texRows_; ++y) {
      const float tilt = tilt_[std::min<size_t>(kRows - 1, static_cast<size_t>(y) * group + group / 2)];
      const float knee = (y < applied_.size() ? applied_[y] : tone_.floorDb) + tilt + tone_.thresh;
      const float head = std::max(1.0f, tone_.ceilDb - knee);
      rowKnee_[y] = knee;
      rowHead_[y] = head;
      rowInvHead_[y] = 1.0f / head;
    }
  }

  uint32_t cols_ = 0, texCols_ = 0, texRows_ = 0;
  std::vector<float> cacheDb_;
  std::vector<int16_t> cacheRow_;
  std::vector<uint32_t> mirror_, staging_, todo_;
  std::vector<float> bright_;
  std::vector<uint8_t> filled_;  // the slot holds a column (else every texel is empty)
  std::vector<uint8_t> dirty_;
  std::vector<uint32_t> toneRev_;
  uint32_t rev_ = 1;
  bool allChanged_ = true;
  Tone tone_;
  std::vector<float> tilt_ = std::vector<float>(kRows, 0.0f), gammaLut_, expandLut_;
  const ui::ColorLut* lut_ = nullptr;
  ui::Gradient custom_;
  Rgba ground_ = ui::rgba(0, 0, 0);
  dsp::FreqAxis axis_;
  std::vector<float> noise_, applied_, rowDb_, vals_, band_, nb_;
  std::vector<float> bandPast_[2];  // the band targets of the last two passes
  std::vector<float> rowKnee_, rowHead_, rowInvHead_;  // the gate per texel row (gateRows)
  float invRange_ = 1.0f / 76.0f, invKnee_ = 1.0f / 40.0f;
  bool gateOn_ = true;
  std::vector<uint32_t> toneLut_;  // Colour by Level: the colour by level position (4097 entries)
  std::vector<uint32_t> counts_, take_, changedRows_;
  std::vector<uint8_t> pending_, slotHit_;
  uint32_t rowCursor_ = 0;
  uint64_t coloured_ = 0;
  bool noiseValid_ = false, noiseSeeded_ = false, appliedValid_ = false;
  uint32_t sinceNoise_ = 0, phase_ = 0;
  std::vector<uint32_t> changed_;
};

// ---- the face --------------------------------------------------------------------------------------------------------

class SpectrogramFace final : public MetaFace, private sheet::PickerHost {
public:
  explicit SpectrogramFace(const meta::Type& t) : MetaFace(t) {
    static uint32_t made = 0;  // UI thread: faces made so far (their gate estimates land on different columns)
    pic_.setPhase(made++ * 3u);
    panel_.tabs = 3;
    visibleRows(opts_, panel_.tab, rows_);
    applyTone();
  }
  ~SpectrogramFace() override {
    stopTone();
    letGo();
    dropTexture();
  }

  Vec2 worldSize() const noexcept override { return {kW, kH}; }
  float inputY(size_t, size_t) const noexcept override { return 0.5f * kH; }
  float jackInset() const noexcept override { return 0.0f; }  // TMM.13-fix2 (L23): on the frame's edge, off the plot
  float outputY(size_t, size_t) const noexcept override { return 0.5f * kH; }

  void setAnalysis(std::function<SpectrumFeed*()> feedOf, std::function<void()> wakeHost) override {
    feedOf_ = std::move(feedOf);
    wakeHost_ = std::move(wakeHost);
    syncFeed();
  }
  bool wantsAnalysis() const noexcept override { return true; }
  VoiceTapReader* voices() const noexcept override { return feedOf_ ? &frames_ : nullptr; }
  bool animating() const noexcept override { return frames_.live_; }

  // BR.P: the face's own clock (a host that runs one: the canvas) — while the picture scrolls fast on screen it moves
  // every displayed frame; the feed is still read, coloured and uploaded at the readout rate (pollVoices).
  void attach(FaceHost* host) override { host_ = host; }
  bool smoothNow() const noexcept { return smooth_ && !frozen_ && acquired_ && clockNow() - lastPaint_ < 0.25; }
  bool update(double hostNow) override {
    if (!smooth_) return false;
    if (!smoothNow()) {  // frozen, let go or not painted lately (off screen): the polls take over again
      smooth_ = false;
      return false;
    }
    const bool moved = servo(clockNow(), false);
    // BR.U: the next step at the host's next frame while the picture moves (its damage paces the frames); a step that
    // moved nothing (the picture caught up with what is measured) waits 4 ms — a frame request without damage would
    // spin the app's loop until the next poll, and inside a panel these steps now really run (GroupPanelFace::update).
    nextStep_ = moved ? 0.0 : hostNow + 1.0 / 240.0;
    return moved;
  }
  double nextWake() const noexcept override { return smooth_ ? nextStep_ : std::numeric_limits<double>::infinity(); }

  bool pollVoices() override {
    bound_ = true;
    const bool bound = syncFeed();  // the feed before the options (VZ.9 H1: never a request to a freed feed)
    syncOptions();
    if (!bound) return true;  // no tap yet: one repaint (the host asks again at its next wake)
    const double now = clockNow();
    if (now - lastPaint_ > 0.5) {  // not painted lately: its host is hidden — after one unanswered repaint, let go
      if (probe_ == 0.0) {
        probe_ = now;
        return true;
      }
      if (lastPaint_ < probe_ && now - probe_ > 0.05) {
        stopTone();
        letGo();
        dropTexture();
        frames_.live_ = false;
        probe_ = 0.0;
        return false;
      }
    }
    if (frozen_ || !acquired_) {
      frames_.live_ = geomPending_;  // a zoom that rested still gets its rebuild
      return geomPending_;
    }
    bool changed = ingest();
    changed = servo(now) || changed || geomPending_;
    frames_.live_ = !settled_ || moving_ || geomPending_;
    if (changed) ++frames_.serial_;
    return changed;
  }

  // ---- static layers: body; the plot's well; frame ----
  uint32_t staticLayerCount() const noexcept override { return 3; }
  Rgba staticLayerColour(const ui::Theme& th, uint32_t layer) const noexcept override {
    return layer == 0 ? th.face.body : (layer == 1 ? th.device.display : th.face.frame);
  }
  void paintStatic(ui::FacePainter& p, uint32_t layer) const override {
    const Rgba w = ui::rgba(255, 255, 255);
    if (layer == 0) p.roundedRect({1.0f, 1.0f, kW - 1.0f, kH - 1.0f}, kRadius, w);
    else if (layer == 1) p.roundedRect(kPlot, 4.0f, w);
    else outline(p, w);
  }

  void paintLive(ui::FacePainter& p, const FaceEnv& env) override {
    const ui::Theme& th = *env.theme;
    syncFeed();  // (before the options: see pollVoices)
    syncOptions();
    lastPaint_ = clockNow();
    probe_ = 0.0;
    const ui::FaceTransform& t = p.transform();
    const float scale = t.scale;
    const Vec2 a = t.map({kPlot.x0, kPlot.y0}), b = t.map({kPlot.x1, kPlot.y1});
    const Rect r{a.x, a.y, b.x, b.y};
    // The geometry this paint needs: columns ≈ the plot's device px width (quantised, with hysteresis), texel rows ≥
    // its height (rounded up to 64; shrunk only when 128 rows too many).
    sizeFor(r.x1 - r.x0, r.y1 - r.y0);
    if (feed_ != nullptr) feed_->look();  // BR22.F: on screen
    if (feed_ != nullptr && !acquired_) {
      acquire();
      if (!frozen_) (void)ingest();  // a display that just appeared shows what the feed holds at once
      if (wakeHost_) wakeHost_();
    }
    ui::TexturePool* pool = p.images();
    if (pool != nullptr && pool->attached()) {
      if (pool_.get() != pool) {
        dropTexture();
        pool_ = pool->share();
      }
      if (tex_ == 0 || texW_ != pic_.texCols() || texH_ != pic_.texRows()) makeTexture();
    }
    flush();
    ui::DrawList& dl = p.drawList();
    const bool labels = kLabelPx * scale >= kLabelMinDevicePx * env.uiScale;
    dl.pushClip(r);
    // TMM.13-fix1 L17: tex_ is a texture of pool_'s renderer; a painter without that pool (none, or another renderer's)
    // gets the ground only, never another renderer's texture id.
    paintPicture(dl, r, pool != nullptr && pool->attached() && pool_.get() == pool);
    dl.popClip();
    paintOverlays(p, labels && !coversPlot());
    if (labels) {
      chip(p, leftChip(kChChip), kChShort[std::clamp(opts_.choice(oChannel), 0, 3)], false, th);
      chip(p, leftChip(kScaleChip), dsp::kFreqScaleShort[static_cast<int>(opts_.scale())], false, th);
      chip(p, leftChip(kMapChip), kMapShort[std::clamp(opts_.choice(oMap), 0, ui::Gradient::kCustomIndex)], false, th);
      chip(p, kFreezeChip, "FREEZE", frozen_, th, frozen_ ? kFrozen : 0);
      chip(p, kSetChip, "SET", sheet_, th);
      if (coversPlot()) paintSheet(p, th);
    }
    for (const FaceJack& j : env.jacks) {  // leads in and out: the signal passes through unchanged
      if (!j.visible) continue;
      const float x0 = j.input ? 5.0f : kPlot.x1, x1 = j.input ? kPlot.x0 : kW - 5.0f;
      p.line({x0, j.at.y}, {x1, j.at.y}, 1.25f, j.connected ? th.face.signal : th.face.jackRing);
    }
    if (env.selected || (env.hovered && hovered_ == kFrame)) outline(p, env.selected ? th.circuit.selected : th.circuit.hover);
  }

  // (A side sheet is not live: it changes only through its own presses, which repaint the host.)
  void liveRects(std::vector<Rect>& out) const override { out.push_back({0.0f, 0.0f, kW, kH}); }

  // BR.ui: the sheet beside the face is a floating panel (the picture stays in view while its options change).
  std::optional<Rect> popupRect() const noexcept override {
    if (!sheet_ || !panel_.beside()) return std::nullopt;
    return panel_.area();
  }
  void paintPopup(ui::FacePainter& p, const FaceEnv& env) override {
    if (sheet_ && panel_.beside() && env.theme != nullptr) paintSheet(p, *env.theme);
  }
  void setPopupOverFace(bool on) override { hostOver_ = on; }

  int32_t hitTest(Vec2 l, float) const noexcept override {
    if (sheet_ && panel_.beside()) {
      const int32_t part = panel_.hit(l, rows_.size());
      if (part >= 0) return part == sheet::kBody ? kSheetPart : part;
    }
    if (l.x < 0.0f || l.y < 0.0f || l.x > kW || l.y > kH) return kNone;
    if (inside(leftChip(kChChip), l)) return kChPart;
    if (inside(leftChip(kScaleChip), l)) return kScalePart;
    if (inside(leftChip(kMapChip), l)) return kMapPart;
    if (inside(kFreezeChip, l)) return kFreezePart;
    if (inside(kSetChip, l)) return kSetPart;
    if (sheet_) {
      const int32_t part = panel_.hit(l, rows_.size());
      if (part >= 0) return part == sheet::kBody ? kSheetPart : part;
    }
    if (inside(kPlot, l)) return kPlotPart;
    return kFrame;
  }

  bool onPointer(const FacePointer& e) override {
    using K = FacePointer::Kind;
    const bool shift = (e.mods & ui::mod::kShift) != 0;
    switch (e.kind) {
      case K::Down: {
        if (e.button != ui::PointerButton::Left) return false;
        if (bound_) syncOptions();  // (an option changed elsewhere since the last paint)
        const int32_t part = hitTest(e.local, e.pxPerUnit);
        if (sheet::isPicker(part)) return sheet::pickerDown(panel_, opts_, *this, part, e.local);
        panel_.closePicker();  // (a press anywhere else keeps the colour)
        if (part == kChPart || part == kScalePart || part == kMapPart) {
          const uint32_t o = part == kChPart ? oChannel : part == kScalePart ? oScale : oMap;
          setOption(o, sheet::cycled(opts_, o, shift ? -1 : 1));
          return true;
        }
        if (part == kFreezePart) {
          frozen_ = !frozen_;
          if (!frozen_) {
            servoPrev_ = -1.0;  // re-lock instead of measuring the frozen span as one frame's motion
            (void)ingest();
            if (wakeHost_) wakeHost_();
          }
          return true;
        }
        if (part == kSetPart) {
          sheet_ = !sheet_;
          if (sheet_)
            panel_.place(sheet::choosePlace(e.device.x - e.local.x * e.pxPerUnit, e.pxPerUnit, kW, kW, e.room.x0, e.room.x1, hostOver_), kW, kH);
          return true;
        }
        if (part >= kRowBase) return rowDown(static_cast<uint32_t>(part - kRowBase), e);
        if (sheet::isTab(part)) {
          panel_.tab = sheet::tabOf(part);
          visibleRows(opts_, panel_.tab, rows_);
          return true;
        }
        if (part == sheet::kSave) {
          meta::saveUserDefaultData(type().id, opts_.data());
          return true;
        }
        if (part == sheet::kReset) {
          resetOptions();
          return true;
        }
        if (part == kSheetPart) return true;
        // VZ.3: the keys (Play keys) or, with Ctrl, the whole picture (Ctrl+click tone) play their pitch while held.
        if (part == kPlotPart && !(e.mods & ui::mod::kAlt) && !coversPlot() && tonePort() != nullptr &&
            ((opts_.on(oPlayKeys) && onKeys(e.local)) || (opts_.on(oCtrlTone) && (e.mods & ui::mod::kCtrl) != 0))) {
          playAt(e.local.y);
          return true;
        }
        return false;  // the plot: the host's (select, move)
      }
      case K::Move: {
        if (tone_.held()) {  // the drag steers the tone (clamped to the plot's ends past them)
          playAt(e.local.y);
          hover_ = {std::clamp(e.local.x, kPlot.x0, kPlot.x1), std::clamp(e.local.y, kPlot.y0, kPlot.y1)};
          return true;
        }
        if (sheet::pickerMove(panel_, opts_, *this, e.local)) return true;
        if (drag_) {
          const Opt& op = kOpts[dragOpt_];
          const double k = (shift ? 0.1 : 1.0) / 160.0;
          setOption(dragOpt_, sheet::fromTravel(op, std::clamp(pressTravel_ + (pressY_ - e.device.y) * k, 0.0, 1.0)));
          return true;
        }
        const Vec2 h = inside(kPlot, e.local) && !coversPlot() && hitTest(e.local, e.pxPerUnit) == kPlotPart ? e.local : Vec2{-1.0f, -1.0f};
        if (h.x == hover_.x && h.y == hover_.y) return false;
        hover_ = h;
        return true;
      }
      case K::Up: {
        if (tone_.held()) {
          stopTone();
          return true;
        }
        if (sheet::pickerUp(panel_, *this)) return true;
        const bool was = drag_;
        drag_ = false;
        if (was && editing_) {
          target().end();
          editing_ = false;
        }
        return was;
      }
      case K::Wheel: return false;
      case K::Leave:
        if (hover_.x < 0.0f) return false;
        hover_ = {-1.0f, -1.0f};
        return true;
    }
    return false;
  }
  bool dragging() const noexcept override { return drag_ || tone_.held() || panel_.picking(); }
  void cancelDrag() override {
    stopTone();
    if (sheet::pickerCancel(panel_, *this)) return;
    if (drag_ && editing_) {
      target().cancel();
      editing_ = false;
      syncOptions(true);
    }
    drag_ = false;
  }
  bool onText(const ui::TextEvent& e) override { return sheet_ && panel_.typeText(e.text()); }
  bool wantsText() const noexcept override { return sheet_ && panel_.typing(); }
  void focusLost() override { panel_.closePicker(); }
  bool onKey(const ui::KeyEvent& e) override {
    if (sheet_ && sheet::pickerKey(panel_, opts_, *this, e)) return true;
    if (!e.down || e.key != ui::key::kEscape || !sheet_) return false;
    sheet_ = false;
    return true;
  }
  ui::Cursor cursor(int32_t part) const noexcept override {
    if (part == kChPart || part == kScalePart || part == kMapPart || part == kFreezePart || part == kSetPart) return ui::Cursor::Pointer;
    if (part >= kRowBase) {
      const auto i = static_cast<size_t>(part - kRowBase);
      if (i < rows_.size() && sheet::numeric(kOpts[rows_[i]])) return ui::Cursor::ResizeNS;
      return ui::Cursor::Pointer;
    }
    if (sheet::isPicker(part)) return part == sheet::kPickBox ? ui::Cursor::Inherit : ui::Cursor::Pointer;
    if (sheet::isHead(part)) return ui::Cursor::Pointer;
    return ui::Cursor::Inherit;
  }

  void describe(int32_t part, std::string& title, std::string& body) const override {
    switch (part) {
      case kChPart:
        title = "Channel";
        body = "Click to cycle (Shift: back): MID (L + R) / 2, L, R, SIDE (L − R) / 2 — what cancels in a mono fold: reverb "
               "tails and wideners light up, centred sound vanishes.";
        return;
      case kScalePart:
        title = "Frequency scale";
        body = "Click to cycle: LOG (every octave the same height; from 0 Hz linear below 40 Hz), MEL (near-linear below "
               "1 kHz), LIN (the FFT's own spacing). The picture starts over.";
        return;
      case kMapPart:
        title = "Colormap";
        body = "Click to cycle the ten maps (Shift: back): Magma, Inferno, Viridis, Grayscale, Ice, Gold, Silver, Pastel, "
               "Neon, Copper. The picture is recoloured, not recomputed.";
        return;
      case kFreezePart:
        title = "Freeze";
        body = frozen_ ? "Frozen: the picture holds (the signal still passes). Click to follow again."
                       : "Click to hold the picture (the signal still passes).";
        return;
      case kSetPart:
        title = "Settings";
        body = sheet_ ? "Click to close the settings."
                      : "Click for every option: span, window, reassignment, playhead, level mapping, visual gate, range, "
                        "colours, grid, ruler, keyboard, the track tuning's degrees.";
        return;
      case kPlotPart:
        title = "Spectrogram";
        body = feed_ != nullptr
                   ? "The signal passing through, as it sounds over time (it is not changed): reassigned, so partials are "
                     "thin lines and transients are sharp. Point at it for the frequency and its nearest note."
                   : "The signal passing through, over time (it is not changed). Shown when the module plays in a track's "
                     "chain.";
        return;
      case sheet::kTabBase:
        title = "Analysis";
        body = "The options of what is analysed: span, window, channel, reassignment, playhead, frequency axis.";
        return;
      case sheet::kTabBase + 1:
        title = "Display";
        body = "Only how it looks: level range, gamma, fade, tilt, the visual gate, colours, grid, ruler, keyboard.";
        return;
      case sheet::kColoursTab:
        title = "Colours";
        body = "The colormap and the Custom ramp's stop colours (each its base's until chosen; the Silence colour is what "
               "the fade blends toward).";
        return;
      case sheet::kSave:
        title = "Save as default";
        body = "New Spectrograms start with these options (every tab). Saved with pqdaw's settings; existing ones keep theirs.";
        return;
      case sheet::kReset:
        title = "Reset";
        body = "Every option back to the factory default.";
        return;
      default:
        if (part >= kRowBase && static_cast<size_t>(part - kRowBase) < rows_.size()) {
          const Opt& op = kOpts[rows_[static_cast<size_t>(part - kRowBase)]];
          title = op.label;
          body = op.kind == Opt::Colour ? "Click to choose the colour; double-click: back to the display's own."
                 : sheet::numeric(op)   ? "Drag up / down to set (Shift: fine); double-click resets."
                                        : "Click to change (Shift: back); double-click resets.";
          return;
        }
        if (sheet::pickerDescribe(part, title, body)) return;
        MetaFace::describe(part, title, body);
    }
  }

  // ---- tests ----
  void shown(GramShown& out) const {
    out.acquired = acquired_;
    out.frozen = frozen_;
    out.texture = tex_ != 0;
    out.cols = pic_.cols();
    out.texCols = pic_.texCols();
    out.texRows = pic_.texRows();
    out.read = lastRead_;
    out.head = head_;
    out.display = disp_;
    out.hop = state_.hop;
    out.mapping = state_.mapping;
    out.loop = opts_.loop();
    out.loopHead = loopHead_;
    out.requests = requests_;
    out.request = sent_;
    out.uploads = uploads_;
    out.uploadBytes = uploadBytes_;
    out.rebuilds = rebuilds_;
    out.coloured = pic_.coloured();
    out.smooth = smooth_;
  }
  bool texel(uint64_t column, uint32_t y, Rgba& rgba, float& db, int& row) const {
    if (!pic_.sized() || y >= pic_.texRows() || column >= lastRead_ || lastRead_ - column > kColMap) return false;
    const int64_t b = colBucket_[column % kColMap];
    if (b < 0 || head_ - b > static_cast<int64_t>(pic_.texCols()) - 2) return false;
    const auto s = static_cast<uint32_t>(b % static_cast<int64_t>(pic_.texCols()));
    rgba = pic_.texel(s, y);
    row = pic_.sourceRow(s, y);
    db = pic_.levelDb(s, y);
    return true;
  }
  bool slotTexel(uint32_t slot, uint32_t y, Rgba& rgba) const {
    if (!pic_.sized() || y >= pic_.texRows() || slot >= pic_.texCols()) return false;
    rgba = pic_.texel(slot, y);
    return true;
  }
  float noiseDb(uint32_t y) const { return pic_.noiseDb(y); }
  size_t colourMismatches() const { return pic_.mismatches(); }
  void setOptionForTest(std::string_view key, double v) {
    for (uint32_t i = 0; i < oCount; ++i)
      if (key == kOpts[i].key) setOption(i, v);
  }
  void setFrozenForTest(bool f) { frozen_ = f; }
  void setSheetForTest(bool s) { sheet_ = s; }
  void setHoverForTest(Vec2 l) { hover_ = l; }
  const ToneGesture& tone() const noexcept { return tone_; }
  const sheet::Sheet& sheetForTest() const noexcept { return panel_; }
  const sheet::Values& optionsForTest() const noexcept { return opts_; }
  const std::vector<uint32_t>& rowsForTest() const noexcept { return rows_; }

private:
  // ---- options ----
  void syncOptions(bool force = false) {
    const meta::DataPtr d = bound_ ? target().data() : nullptr;
    if (!force && d == data_ && optionsLoaded_) return;
    data_ = d;
    optionsLoaded_ = true;
    if (!local_) opts_.load(d.get());
    applyOptions();
  }
  void applyOptions() {
    visibleRows(opts_, panel_.tab, rows_);
    const bool loop = opts_.loop();
    if (loop != wasLoop_) {  // the columns are addressed another way: start over
      wasLoop_ = loop;
      pic_.clear();
      reread();
    }
    applyTone();
    sendRequest();
  }
  void applyTone() {
    Tone t;
    t.floorDb = opts_.floorDb();
    t.ceilDb = opts_.ceilDb();
    t.gamma = static_cast<float>(opts_[oGamma]);
    t.fade = static_cast<float>(opts_[oFade]);
    t.tilt = static_cast<float>(opts_[oTilt]);
    t.gate = opts_.on(oGate);
    t.depth = static_cast<float>(opts_[oDepth]);
    t.thresh = static_cast<float>(opts_[oThresh]);
    t.knee = static_cast<float>(opts_[oKnee]);
    t.expand = static_cast<float>(opts_[oExpand]);
    t.map = opts_.choice(oMap);
    t.source = opts_.choice(oSource);
    t.base = opts_.choice(oBase);
    for (int i = 0; i < 4; ++i) t.stops[i] = static_cast<float>(opts_[oStop2 + static_cast<uint32_t>(i)]);
    t.colours = sheet::stopColours(opts_, oColS1, t.base);
    t.silence = static_cast<float>(opts_[oSilence]);
    t.scale = opts_.scale();
    // The axis the analysis maps (its fMax is clamped to the Nyquist frequency): the rows' frequencies.
    t.fMin = state_.running ? state_.fMin : opts_.fMin();
    t.fMax = state_.running ? state_.fMax : opts_.fMax();
    pic_.setTone(t);
  }
  void setOption(uint32_t o, double v) {
    opts_.set(o, opts_.fenced(o, v));
    if (bound_ && target().editable()) {
      data_ = opts_.data();
      target().setData(data_);
      data_ = target().data();
    } else {
      local_ = true;
    }
    applyOptions();
    if (wakeHost_) wakeHost_();
  }
  void resetOptions() {
    opts_.reset();
    if (bound_ && target().editable()) {
      target().setData(opts_.data());
      data_ = target().data();
    } else {
      local_ = true;
    }
    applyOptions();
  }
  bool rowDown(uint32_t row, const FacePointer& e) {
    if (row >= rows_.size()) return false;
    const uint32_t o = rows_[row];
    const Opt& op = kOpts[o];
    if (e.clicks >= 2) {
      setOption(o, op.def);
      return true;
    }
    if (op.kind == Opt::Choice || op.kind == Opt::Toggle) {
      setOption(o, sheet::cycled(opts_, o, (e.mods & ui::mod::kShift) ? -1 : 1));
      return true;
    }
    if (op.kind == Opt::Colour) {
      panel_.openPicker(o, row, rows_.size(), opts_);
      return true;
    }
    drag_ = true;
    dragOpt_ = o;
    pressY_ = e.device.y;
    pressTravel_ = sheet::toTravel(op, opts_[o]);
    if (bound_ && target().editable()) {
      target().begin(op.label);
      editing_ = true;
    }
    return true;
  }

  // ---- the picker's edits ----
  void pickSet(uint32_t o, double v) override { setOption(o, v); }
  void pickBegin(const char* label) override {
    if (hasTarget() && target().editable()) {
      target().begin(label);
      editing_ = true;
    }
  }
  void pickEnd() override {
    if (!editing_) return;
    target().end();
    editing_ = false;
  }
  void pickCancel() override {
    if (!editing_) return;
    target().cancel();
    editing_ = false;
    syncOptions(true);
  }

  // ---- the feed ----
  bool syncFeed() {
    SpectrumFeed* f = feedOf_ ? feedOf_() : nullptr;
    // By serial too: a new feed can be allocated where the released, freed one was (a held feed is never freed).
    const uint64_t serial = f != nullptr ? f->serial() : 0;
    if (f != feed_ || serial != feedSerial_) {
      feedSerial_ = serial;
      letGo();
      feed_ = f;
      state_ = {};
      pic_.clear();
      reread();
    }
    return feed_ != nullptr;
  }
  void acquire() {
    if (acquired_ || feed_ == nullptr) return;
    feed_->acquire(devices::kWantSpectrogram);
    feed_->addWaker(this, [this] {
      frames_.live_ = true;
      if (wakeHost_) wakeHost_();
    });
    acquired_ = true;
    sent_ = {};
    sendRequest();
  }
  void letGo() {
    if (!acquired_) return;
    feed_->removeWaker(this);
    feed_->clearSpectrogram(this);
    feed_->release(devices::kWantSpectrogram);
    acquired_ = false;
  }
  // What the analysis must compute for this display: the options, the hop that puts the span (Loop: the beat span at the
  // tempo the columns show) across the picture's columns.
  void sendRequest() {
    if (!acquired_ || feed_ == nullptr || pic_.cols() == 0) return;
    const devices::SpectrogramRequest q = requestFor(opts_, pic_.cols(), feed_->config().sampleRate, beatRate_);
    if (q == sent_) return;
    sent_ = q;
    ++requests_;
    feed_->setSpectrogram(this, q);
  }
  // BR.P: Scroll — the samples one column of the picture (a time BUCKET) covers: the span across the columns. Analysis
  // columns are placed by their centre's time, so the picture is right whatever hop the feed runs (this display's
  // request, another display's finer one, the hop before a zoom or a span change): a finer hop's columns share a
  // bucket (the loudest per texel), a coarser one's fill the buckets between.
  double bucketWanted() const noexcept {
    const double sr = feed_ != nullptr ? feed_->config().sampleRate : 48000.0;
    return std::max(1.0, opts_[oSpan] * sr / static_cast<double>(std::max<uint32_t>(1, pic_.cols())));
  }
  int64_t bucketOf(double centre) const noexcept { return static_cast<int64_t>(std::floor(std::max(0.0, centre) / bucket_)); }
  // The picture is read again from what the feed holds (a new geometry, span, playhead or feed), placed anew.
  void reread() {
    lastRead_ = 0;
    head_ = -1;
    loopHead_ = -1;
    disp_ = servoPrev_ = -1.0;
    std::fill(colBucket_.begin(), colBucket_.end(), int64_t{-1});
  }
  // VZ.1 (PQ Meter f3cacd6's rule: never a whole-picture repaint in one frame of a gesture): a new geometry rebuilds the
  // picture — a new texture, the feed's ring re-read, reduced, recoloured and uploaded. While the plot's device size
  // moves (a zoom, a resize) the picture is stretched instead; the rebuild waits until the size has rested kSettle
  // seconds (the face keeps asking for frames meanwhile: geomPending_). BR.P: and it happens only when the size crosses
  // a resolution step (kColSteps, kRowSteps), with everything the feed holds kept (placed by time, so the history
  // analysed at the old hop stays where it was).
  void sizeFor(float wPx, float hPx) {
    constexpr double kSettle = 0.2;
    if (pic_.sized()) {
      const double now = clockNow();
      if (std::fabs(wPx - lastW_) > 0.5f || std::fabs(hPx - lastH_) > 0.5f) {
        lastW_ = wPx;
        lastH_ = hPx;
        sizeMoved_ = now;
      }
      geomPending_ = false;
      if (now - sizeMoved_ < kSettle) {
        // Still moving: decide once it rests (nothing pending when the geometry would not change anyway).
        geomPending_ = wantGeometry(wPx, hPx) != std::pair{pic_.cols(), pic_.texRows()};
        return;
      }
    } else {
      lastW_ = wPx;
      lastH_ = hPx;
    }
    const auto [cols, rows] = wantGeometry(wPx, hPx);
    if (pic_.resize(cols, rows)) {
      ++rebuilds_;
      const uint64_t held = lastRead_;
      reread();
      sendRequest();
      if (frozen_ && acquired_) (void)ingest(held);  // a frozen picture is rebuilt as it stood
    }
  }
  // The geometry a plot of wPx × hPx device px wants from the current one (a step is kept until it is outgrown or
  // twice too fine).
  std::pair<uint32_t, uint32_t> wantGeometry(float wPx, float hPx) const noexcept {
    return {stepFor(kColSteps, wPx, pic_.cols()), stepFor(kRowSteps, hPx, pic_.texRows())};
  }

  // Reads the columns not seen yet (up to `limit`) into the picture (UI thread, at most once per displayed frame). True:
  // it changed.
  bool ingest(uint64_t limit = ~uint64_t{0}) {
    if (feed_ == nullptr || !pic_.sized()) return false;
    const devices::GramState st = feed_->gramState();
    settled_ = st.settled;
    const bool axisChanged = st.running && (!state_.running || st.fMin != state_.fMin || st.fMax != state_.fMax);
    if (st.running && state_.running && st.mapping != state_.mapping) {
      pic_.clear();  // the rows map other frequencies: start over (what the feed holds is the old mapping's)
      loopHead_ = -1;
    }
    state_ = st;
    if (axisChanged) applyTone();
    const bool loop = opts_.loop();
    if (!loop) {
      const double b = bucketWanted();
      if (b != bucket_) {  // another span or column count: every column lands elsewhere
        bucket_ = b;
        if (lastRead_ != 0) {
          pic_.clear();
          reread();
        }
      }
    }
    const uint64_t end = std::min(st.end, limit);
    if (!st.running || end <= lastRead_) return false;
    const uint64_t texCols = pic_.texCols();
    uint64_t from = std::max(lastRead_, st.oldest);
    if (loop) {
      from = std::max(from, end > texCols - 2 ? end - (texCols - 2) : uint64_t{0});
    } else if (lastRead_ == 0 && end - from > 1) {
      // A rebuild: start at the first column the ring can still show (the centres ascend: a bisection of info reads).
      devices::GramColumn c;
      if (feed_->gramRead(end - 1, 1, nullptr, &c) == 1) {
        const int64_t keep = bucketOf(c.centre) - static_cast<int64_t>(texCols - 2);
        uint64_t lo = from, hi = end - 1;
        while (lo < hi) {
          const uint64_t mid = lo + (hi - lo) / 2;
          if (feed_->gramRead(mid, 1, nullptr, &c) != 1) break;
          if (bucketOf(c.centre) < keep) lo = mid + 1;
          else hi = mid;
        }
        from = lo;
      }
    }
    bool any = false;
    const double spanBeats = kBeatSpans[std::clamp(opts_.choice(oLoopSpan), 0, 4)];
    constexpr uint32_t kBatch = 16;
    buf_.resize(static_cast<size_t>(kBatch) * kRows);
    info_.resize(kBatch);
    while (from < end) {
      const auto want = static_cast<uint32_t>(std::min<uint64_t>(kBatch, end - from));
      const uint32_t got = feed_->gramRead(from, want, buf_.data(), info_.data());
      if (got == 0) break;
      for (uint32_t i = 0; i < got; ++i) {
        const float* rows = buf_.data() + static_cast<size_t>(i) * kRows;
        const devices::GramColumn& ci = info_[i];
        trackBeat(ci);
        if (loop) {
          placeLoop(rows, ci, spanBeats);
          pic_.columnsAdded(1);
        } else {
          placeScroll(rows, ci, from + i);
        }
      }
      from += got;
      any = true;
    }
    lastRead_ = end;
    if (loop) sendRequest();  // the tempo may have moved the hop
    return any;
  }
  // Scroll: a column lands in the bucket of its centre. A bucket that already holds one (a finer hop) keeps the louder
  // per texel; buckets a coarser hop stepped over show the newer column (a long gap — the stream restarted — stays empty).
  void placeScroll(const float* rows, const devices::GramColumn& ci, uint64_t column) {
    const int64_t b = bucketOf(ci.centre);
    const auto texCols = static_cast<int64_t>(pic_.texCols());
    auto slot = [texCols](int64_t k) { return static_cast<uint32_t>(k % texCols); };
    colBucket_[column % kColMap] = std::max(b, head_);
    if (head_ >= 0 && b <= head_) {
      pic_.put(slot(head_), rows, true);
      return;
    }
    pic_.put(slot(b), rows);
    if (head_ >= 0) {
      const bool fill = b - head_ - 1 <= kMaxFill;
      for (int64_t k = std::max(head_ + 1, b - (texCols - 1)); k < b; ++k) {
        if (fill) pic_.copySlot(slot(b), slot(k));
        else pic_.put(slot(k), nullptr);
      }
    }
    pic_.put(slot(b + 1), nullptr);  // the next slot shows nothing yet
    pic_.columnsAdded(head_ < 0 ? 1u : static_cast<uint32_t>(std::min<int64_t>(b - head_, pic_.cols())));
    head_ = b;
    headCentre_ = ci.centre;
  }
  void trackBeat(const devices::GramColumn& ci) {
    // The tempo the columns show, in beats per analysis sample (from consecutive columns' tapped beats).
    if (std::isfinite(ci.beat) && std::isfinite(lastBeat_) && ci.centre > lastCentre_) {
      const double rate = (static_cast<double>(ci.beat) - lastBeat_) / (ci.centre - lastCentre_);
      if (rate > 1e-7 && rate < 1e-2) {
        if (beatRate_ <= 0.0 || std::fabs(rate - beatRate_) > 0.03 * beatRate_) beatRate_ = rate;  // moved: follow at once
        else beatRate_ += (rate - beatRate_) * 0.05;
      }
    }
    lastBeat_ = ci.beat;
    lastCentre_ = ci.centre;
  }
  // Loop: a column lands on the slot of its beat's phase in the span; a small forward jump fills the slots between.
  void placeLoop(const float* rows, const devices::GramColumn& ci, double spanBeats) {
    if (!std::isfinite(ci.beat)) return;  // no clock: nothing to place by
    const uint32_t cols = pic_.cols();
    double ph = std::fmod(static_cast<double>(ci.beat), spanBeats);
    if (ph < 0.0) ph += spanBeats;
    const auto slot = static_cast<int64_t>(std::min<double>(static_cast<double>(cols) - 1.0, std::floor(ph / spanBeats * cols)));
    pic_.put(static_cast<uint32_t>(slot), rows);
    if (loopHead_ >= 0) {
      const auto n = static_cast<int64_t>(cols);
      const int64_t d = ((slot - loopHead_) % n + n) % n;
      if (d > 1 && d <= n / 2)
        for (int64_t k = 1; k < d; ++k) pic_.copySlot(static_cast<uint32_t>(slot), static_cast<uint32_t>((loopHead_ + k) % cols));
    }
    loopHead_ = slot;
    loopPhase_ = ph / spanBeats;
  }

  // The smooth scroll (PQ Meter's servo): the drawn position advances at a smoothed estimate of the column rate, leans
  // one column short of the measured position and never passes it. True: it moved.
  // `measured`: the feed was just read (a poll): the column rate is measured against the last poll. Without it (BR.P:
  // the display-rate steps between two polls, update()) the picture only coasts on at the smoothed rate.
  bool servo(double now, bool measured = true) {
    if (opts_.loop() || !state_.running || head_ < 0) {
      moving_ = false;
      return false;
    }
    // Where the picture's right edge is, in buckets: the newest bucket's end, and on by the time that has passed since
    // that bucket began (the feed's fractional position past its newest column; at most the one blank bucket).
    const double hop = std::max<double>(1.0, state_.hop);
    const double since = (lastCentre_ - headCentre_ + std::clamp(state_.position - static_cast<double>(state_.end), 0.0, 1.0) * hop) / bucket_;
    const double target = static_cast<double>(head_ + 1) + std::clamp(since, 0.0, 1.0);
    const double dt = std::clamp(lastServo_ > 0.0 ? now - lastServo_ : 1.0 / 60.0, 1.0 / 1000.0, 0.1);
    lastServo_ = now;
    const double before = disp_;
    const double sr = feed_ != nullptr ? feed_->config().sampleRate : 48000.0;
    // PQ Meter eases across a jump of up to 0.25 s; here at most kMaxLag columns (the ring keeps kSpare spare slots).
    const double snapAhead = std::min(kMaxLag, std::max(6.0, 0.25 * sr / bucket_));
    if (disp_ < 0.0 || servoPrev_ < 0.0 || target < disp_ - 1.0 || target > disp_ + snapAhead) {
      disp_ = target;
      vel_ = 0.0;
      pollGap_ = 0.0;
    } else {
      if (measured) {
        const double gap = std::clamp(now - lastMeasure_, 1.0 / 1000.0, 0.1);
        const double vMeas = std::max(0.0, (target - servoPrev_) / gap);
        vel_ += (vMeas - vel_) * (1.0 - std::exp(-gap / 0.25));
        pollGap_ += (gap - pollGap_) * 0.25;
      }
      // One column short of the measured position — and, while it steps at the display's rate, short by what arrives
      // between two polls (the position is only known at a poll: the picture runs that far behind it, evenly, instead
      // of running into it and waiting).
      if (!measured) lastCoast_ = now;
      const double lean = now - lastCoast_ < 0.1 ? std::clamp(vel_ * pollGap_ * 1.25, 1.0, 0.5 * kMaxLag) : 1.0;  // (only under a host that steps it)
      double next = disp_ + vel_ * dt;
      next += (target - lean - next) * (1.0 - std::exp(-dt / 0.12));
      disp_ = std::clamp(next, disp_, target);
    }
    if (measured) {
      servoPrev_ = target;
      lastMeasure_ = now;
      moving_ = disp_ != before && vel_ > 1e-3;
      // BR.P: a picture that scrolls more than kSmoothPxPerSecond device px a second steps at the display's rate
      // between the polls (the readout grid is 30 Hz by default: zoomed in, a column is several px and the picture
      // moved 6 – 13 px a step — "stuttery"); a slower one keeps the readout rate (a step is a px or two).
      const double pxPerSecond = vel_ * static_cast<double>(lastW_) / static_cast<double>(std::max<uint32_t>(1, pic_.cols()));
      const bool smooth = moving_ && pxPerSecond > kSmoothPxPerSecond;
      if (smooth && !smooth_) nextStep_ = 0.0;
      if (smooth && !smooth_ && host_ != nullptr) host_->faceNeedsUpdate(*this);
      smooth_ = smooth;
    }
    return disp_ != before;
  }

  // Colours what changed and uploads it (once per paint; the first paint after a new texture uploads everything).
  void flush() {
    if (!pic_.sized()) return;
    if (pic_.noiseDue()) {
      visibleSlots();
      pic_.estimateNoise(slots_, opts_.loop() ? 0 : std::max<int64_t>(0, head_ + 1 - static_cast<int64_t>(pic_.cols())));
    }
    const std::vector<uint32_t>& changed = pic_.colour();
    const std::vector<uint32_t>& rows = pic_.colourMovedRows();
    if ((changed.empty() && rows.empty()) || tex_ == 0 || !pool_ || !pool_->attached()) return;
    const uint64_t before = pool_->bytesUpdated();
    pic_.upload(*pool_, tex_, changed);
    pic_.uploadRows(*pool_, tex_, rows);
    uploadBytes_ += pool_->bytesUpdated() - before;
    ++uploads_;
  }
  void visibleSlots() {
    slots_.clear();
    const uint32_t texCols = pic_.texCols();
    if (opts_.loop()) {
      for (uint32_t s = 0; s < pic_.cols(); ++s) slots_.push_back(s);
      return;
    }
    for (int64_t c = std::max<int64_t>(0, head_ + 1 - static_cast<int64_t>(pic_.cols())); c <= head_; ++c)
      slots_.push_back(static_cast<uint32_t>(c % static_cast<int64_t>(texCols)));
  }
  void makeTexture() {
    if (!pool_ || !pool_->attached() || !pic_.sized()) return;
    if (tex_ != 0) pool_->destroy(tex_);
    tex_ = 0;
    auto t = pool_->create(pic_.texCols(), pic_.texRows(), ui::TextureFilter::Linear);
    if (!t) return;
    tex_ = *t;
    texW_ = pic_.texCols();
    texH_ = pic_.texRows();
    pic_.markAllChanged();
  }
  void dropTexture() {
    if (tex_ != 0 && pool_) pool_->destroy(tex_);
    tex_ = 0;
  }

  // ---- painting ----
  void paintPicture(ui::DrawList& dl, const Rect& r, bool texHere) {
    if (!pic_.sized() || !state_.running) return;
    // The ground: silence (G2: at the Silence opacity; the see-through texels are un-blended from it).
    dl.addRectFilled(r, pic_.seeThrough() ? ui::setAlpha(pic_.ground(), pic_.tone().silence) : pic_.ground());
    if (tex_ == 0 || !texHere) return;
    const uint32_t texCols = pic_.texCols();
    const float tw = static_cast<float>(texCols);
    if (opts_.loop()) {
      dl.addImage(tex_, r, {0.0f, 0.0f}, {static_cast<float>(pic_.cols()) / tw, 1.0f});
      return;
    }
    if (head_ < 0) return;
    const uint32_t cols = pic_.cols();
    const float w = r.x1 - r.x0, px = w / static_cast<float>(cols);
    const double d = disp_ >= 0.0 ? disp_ : static_cast<double>(head_ + 1);
    const auto c1 = static_cast<int64_t>(std::min<double>(std::ceil(d) - 1.0, static_cast<double>(head_ + 1)));  // newest drawn
    const int64_t c0 = std::max<int64_t>(0, static_cast<int64_t>(std::floor(d)) - static_cast<int64_t>(cols) - 1);
    if (c1 < c0) return;
    auto bx = [&](double c) { return r.x1 - static_cast<float>((d - c) * px); };
    // Up to two runs (the ring wraps).
    int64_t c = c0;
    while (c <= c1) {
      const auto s = static_cast<uint32_t>(c % texCols);
      const int64_t run = std::min<int64_t>(c1 - c + 1, static_cast<int64_t>(texCols - s));
      dl.addImage(tex_, {bx(static_cast<double>(c)), r.y0, bx(static_cast<double>(c + run)), r.y1},
                  {static_cast<float>(s) / tw, 0.0f}, {static_cast<float>(s + run) / tw, 1.0f});
      c += run;
    }
  }

  // ---- VZ.3: the tone preview ----
  TonePort* tonePort() const noexcept { return hasTarget() ? target().tonePort() : nullptr; }
  bool onKeys(Vec2 l) const noexcept {
    const float kw = opts_.keysW();
    if (kw <= 0.0f || l.y < kPlot.y0 || l.y > kPlot.y1) return false;
    return opts_.choice(oKeys) == 1 ? l.x >= kPlot.x0 && l.x <= kPlot.x0 + kw : l.x >= kPlot.x1 - kw && l.x <= kPlot.x1;
  }
  void playAt(float localY) {
    tone_.hold(tonePort(), this, hasTarget() ? &target() : nullptr, static_cast<ToneSnap>(std::clamp(opts_.choice(oToneSnap), 0, 2)),
               hzAt(std::clamp(localY, kPlot.y0, kPlot.y1)), static_cast<float>(opts_[oToneDb]),
               static_cast<dsp::ToneWave>(std::clamp(opts_.choice(oToneWave), 0, dsp::kToneWaveCount - 1)));
    if (wakeHost_) wakeHost_();
  }
  void stopTone() {
    if (!tone_.held()) return;
    tone_.release(tonePort(), this);
    if (wakeHost_) wakeHost_();
  }

  float yOf(float hz) const noexcept {
    const Tone& t = pic_.tone();
    const float u = pic_.axis().unit(std::clamp(hz, t.fMin, t.fMax));
    return kPlot.y1 - u * (kPlot.y1 - kPlot.y0);
  }
  float hzAt(float y) const noexcept {
    const Tone& t = pic_.tone();
    (void)t;
    return pic_.axis().hz((kPlot.y1 - y) / (kPlot.y1 - kPlot.y0));
  }

  void paintOverlays(ui::FacePainter& p, bool labels) {
    const Tone& tone = pic_.tone();
    const float px1 = 1.0f / std::max(1e-3f, p.transform().scale);  // one device px in world units
    const float keysW = opts_.keysW();
    const bool keysLeft = opts_.choice(oKeys) == 1;
    // The frequency rules and labels: the decade ladder on log / mel (on a short plot only 100, 1k, 5k labelled),
    // round steps on linear.
    if (opts_.on(oGrid)) {
      // The shared ladder (pq/dsp/freq_axis.h freqGridLines), in frequency order here (the sparse test walks it).
      dsp::FreqGridLine gl[24];
      const int n = dsp::freqGridLines(tone.scale, tone.fMin, tone.fMax, gl, 24);
      std::sort(gl, gl + n, [](const dsp::FreqGridLine& x, const dsp::FreqGridLine& y) { return x.hz < y.hz; });
      float f[24];
      const char* lab[24];
      for (int i = 0; i < n; ++i) {
        f[i] = gl[i].hz;
        lab[i] = gl[i].label;
      }
      bool sparse = false;
      if (tone.scale != FreqScale::Linear) {
        float prev = -1e9f;
        for (int i = n - 1; i >= 0; --i) {
          if (f[i] < tone.fMin * 1.02f || f[i] > tone.fMax * 0.98f) continue;
          const float y = yOf(f[i]);
          if (y - prev < kLabelPx + 2.0f) {
            sparse = true;
            break;
          }
          prev = y;
        }
      }
      for (int i = 0; i < n; ++i) {
        if (f[i] < tone.fMin * 1.02f || f[i] > tone.fMax * 0.98f) continue;
        const float y = yOf(f[i]);
        p.line({kPlot.x0, y}, {kPlot.x1, y}, px1, kGrid);
        if (!labels) continue;
        if (sparse && f[i] != 100.0f && f[i] != 1000.0f && f[i] != 5000.0f) continue;
        float ty = y - 0.5f * kLabelPx - 1.5f;
        if (ty - 0.5f * kLabelPx < kChipY + kChipH + 1.0f) {
          if (!sparse) continue;
          ty = y + 0.5f * kLabelPx + 1.5f;
        }
        if (ty + 0.5f * kLabelPx > kPlot.y1 - 1.0f) continue;
        // On a backing pad: a label over a bright line stays legible (the spectrum display's labels do the same).
        const float lx = kPlot.x0 + 3.0f + (keysLeft ? keysW : 0.0f);
        const float lw = 0.55f * kLabelPx * static_cast<float>(std::strlen(lab[i]));
        p.roundedRect({lx - 1.5f, ty - 0.5f * kLabelPx - 1.0f, lx + lw + 1.5f, ty + 0.5f * kLabelPx + 1.0f}, 2.0f, kPad);
        p.textAligned({lx, ty}, lab[i], kLabelPx, ui::rgba(255, 255, 255, 120), 0.0f);
      }
    }
    // The track tuning's degrees (pqdaw's extra): a faint rule per degree, the equave's (degree 0) brighter; degrees
    // closer than 3 device px to the last drawn are skipped (a 53-EDO far out shows its equaves).
    if (opts_.on(oTuning) && bound_) {
      const uint64_t key = target().guidesKey() ^ (static_cast<uint64_t>(std::bit_cast<uint32_t>(tone.fMax)) << 1) ^
                           std::bit_cast<uint32_t>(tone.fMin);
      if (key != guidesKey_ || !guidesValid_) {
        target().pitchGuides(std::max(tone.fMin, 8.0f), tone.fMax, guides_);
        guidesKey_ = key;
        guidesValid_ = true;
      }
      float last = 1e9f;
      for (const PitchGuide& g : guides_) {
        const float y = yOf(g.hz);
        const bool equave = g.degree == 0;
        if (!equave && std::fabs(last - y) < 3.0f * px1) continue;
        p.line({kPlot.x0 + (keysLeft ? keysW : 0.0f), y}, {kPlot.x1 - (opts_.choice(oKeys) == 2 ? keysW : 0.0f), y}, px1,
               equave ? ui::rgba(150, 230, 255, 70) : ui::rgba(150, 230, 255, 30));
        last = y;
      }
    }
    // The time axis: Scroll, the seconds ruler along the bottom; Loop, the span's beat rules (bars brighter) and the
    // write head.
    const float plotW = kPlot.x1 - kPlot.x0;
    if (opts_.loop()) {
      if (opts_.on(oRuler)) {
        const int beats = static_cast<int>(kBeatSpans[std::clamp(opts_.choice(oLoopSpan), 0, 4)]);
        for (int bt = 1; bt < beats; ++bt) {
          const float x = kPlot.x0 + static_cast<float>(bt) / static_cast<float>(beats) * plotW;
          const bool bar = beats >= 4 && bt % 4 == 0;
          p.line({x, kPlot.y0}, {x, kPlot.y1}, px1, ui::rgba(255, 255, 255, bar ? 55 : 26));
        }
      }
      if (loopHead_ >= 0) {
        const float x = kPlot.x0 + static_cast<float>(loopPhase_) * plotW;
        p.line({x, kPlot.y0}, {x, kPlot.y1}, px1, ui::rgba(255, 255, 255, frozen_ || settled_ ? 70 : 190));
      }
    } else if (opts_.on(oRuler) && state_.running && pic_.cols() > 0 && labels) {
      const double sr = feed_ != nullptr ? feed_->config().sampleRate : 48000.0;
      const double secPerCol = bucketWanted() / sr;
      const double spanSec = secPerCol * static_cast<double>(pic_.cols());
      double step = 1.0;
      while (spanSec / step > 8.0) step *= 2.0;
      while (spanSec / step <= 3.0 && step > 0.05) step *= 0.5;  // (≤: a 3 s span is exact now, and wants its half seconds)
      const float colW = plotW / static_cast<float>(std::max<uint32_t>(1, pic_.cols()));
      const float baseY = kPlot.y1 - 1.5f, textY = kPlot.y1 - 2.5f - 0.5f * kLabelPx - 3.0f;
      float claimed = kPlot.x1;
      char buf[16];
      for (double s = step; s < spanSec; s += step) {
        const float x = kPlot.x1 - static_cast<float>(s / secPerCol) * colW;
        if (x < kPlot.x0) break;
        p.line({x, baseY - 4.0f}, {x, baseY}, px1, kGridLabel);
        std::snprintf(buf, sizeof buf, "-%.2gs", s);
        const float tw = 0.55f * kLabelPx * static_cast<float>(std::strlen(buf));
        if (x + 2.0f + tw + 3.0f > claimed || x + 2.0f + tw > kPlot.x1) continue;
        claimed = x + 2.0f;
        p.roundedRect({x + 0.5f, textY - 0.5f * kLabelPx - 1.0f, x + 3.5f + tw, textY + 0.5f * kLabelPx + 1.0f}, 2.0f, kPad);
        p.textAligned({x + 2.0f, textY}, buf, kLabelPx, ui::rgba(255, 255, 255, 120), 0.0f);
      }
    }
    if (tone_.held()) {  // VZ.3: the sounding pitch
      const float y = yOf(tone_.hz());
      p.line({kPlot.x0, y}, {kPlot.x1, y}, 1.0f / std::max(1e-3f, p.transform().scale), ui::rgba(255, 200, 120, 210));
    }
    // The keyboard (12-EDO keys at their pitch on this axis; the hovered key lit).
    const bool hovering = hover_.x >= 0.0f;
    const float hz = hovering ? hzAt(hover_.y) : 0.0f;
    if (opts_.choice(oKeys) != 0) paintKeys(p, keysLeft, hovering ? hz : 0.0f, labels);
    // Hover: the line, its frequency, nearest note and (with the scale lines) the nearest degree.
    if (hovering) {
      p.line({kPlot.x0, hover_.y}, {kPlot.x1, hover_.y}, px1, ui::rgba(255, 255, 255, 60));
      if (labels) {
        char buf[64];
        if (hz >= 1000.0f) std::snprintf(buf, sizeof buf, "%.2f kHz", hz / 1000.0f);
        else std::snprintf(buf, sizeof buf, "%.1f Hz", hz);
        const bool below = hover_.y - 2.0f * kLabelPx - 4.0f < kPlot.y0;
        const float y0 = below ? hover_.y + 0.5f * kLabelPx + 3.0f : hover_.y - 1.5f * kLabelPx - 4.0f;
        const float x0 = std::min(hover_.x + 8.0f, kPlot.x1 - 60.0f);
        int lines = 1;
        char note[32] = "", deg[48] = "";
        if (opts_.on(oNote)) {
          noteName(hz, note, sizeof note);
          if (note[0] != '\0') ++lines;
        }
        if (opts_.on(oTuning) && !guides_.empty()) {
          const auto it = std::min_element(guides_.begin(), guides_.end(), [&](const PitchGuide& a, const PitchGuide& b) {
            return std::fabs(std::log2(a.hz / hz)) < std::fabs(std::log2(b.hz / hz));
          });
          const int cents = static_cast<int>(std::lround(1200.0 * std::log2(hz / it->hz)));
          std::snprintf(deg, sizeof deg, "deg %d.%d %+d", it->equave, it->degree, cents);
          ++lines;
        }
        const float lh = kLabelPx + 2.0f;
        p.roundedRect({x0 - 2.0f, y0 - 0.5f * lh, x0 + 56.0f, y0 - 0.5f * lh + lh * static_cast<float>(lines)}, 2.0f, kPad);
        p.textAligned({x0, y0}, buf, kLabelPx, ui::rgba(255, 255, 255, 210), 0.0f);
        float y = y0 + lh;
        if (note[0] != '\0') {
          p.textAligned({x0, y}, note, kLabelPx, ui::rgba(160, 220, 255, 200), 0.0f);
          y += lh;
        }
        if (deg[0] != '\0') p.textAligned({x0, y}, deg, kLabelPx, ui::rgba(150, 230, 255, 200), 0.0f);
      }
    }
    if (feed_ != nullptr && acquired_ && state_.running && lastRead_ == 0 && labels)
      p.textAligned({kPlot.x0 + 6.0f, kChipY + kChipH + 8.0f}, "waiting for audio", kLabelPx, kGridLabel, 0.0f);
  }

  // PQ Meter's drawKeyboard: every MIDI key at its true pitch on the axis (white keys tile it between the black keys'
  // centres), C keys tinted green, the hovered key lit, C labels where they fit.
  void paintKeys(ui::FacePainter& p, bool left, float hoverHz, bool labels) const {
    const float back = left ? kPlot.x0 : kPlot.x1, dir = left ? 1.0f : -1.0f;
    const float kw = opts_.keysW();
    const float front = back + dir * kw, blackEnd = back + dir * kw * 0.6f;
    const float xw0 = std::min(back, front), xw1 = std::max(back, front);
    const float xb0 = std::min(back, blackEnd), xb1 = std::max(back, blackEnd);
    const float px1 = 1.0f / std::max(1e-3f, p.transform().scale);
    auto yOfMidi = [&](float m) { return yOf(440.0f * std::exp2((m - 69.0f) / 12.0f)); };
    auto isBlack = [](int pc) { return pc == 1 || pc == 3 || pc == 6 || pc == 8 || pc == 10; };
    const int hoverMidi = hoverHz > 0.0f ? static_cast<int>(std::lround(69.0 + 12.0 * std::log2(hoverHz / 440.0))) : -1;
    const auto kA = static_cast<float>(opts_[oKeysOpacity]);  // PQ Meter's keyboard opacity (0.85)
    auto col = [kA](uint32_t r, uint32_t g, uint32_t b, float a) { return ui::rgba(r, g, b, static_cast<uint32_t>(a * kA * 255.0f + 0.5f)); };
    const Rgba lit = ui::withAlpha(ui::signal_theme::kAccent, static_cast<uint32_t>(kA * 255.0f));
    const Rgba white = col(232, 232, 226, 1.0f);
    // C tint: 45 % toward PQ Meter's default green (0.35, 0.85, 0.45).
    const Rgba cKey = col(static_cast<uint32_t>(232 + (89 - 232) * 0.45f), static_cast<uint32_t>(232 + (217 - 232) * 0.45f),
                          static_cast<uint32_t>(226 + (115 - 226) * 0.45f), 1.0f);
    for (int m = 0; m <= 143; ++m) {
      const int pc = m % 12;
      if (isBlack(pc)) continue;
      const float lo = isBlack((pc + 11) % 12) ? static_cast<float>(m) - 1.0f : static_cast<float>(m) - 0.5f;
      const float hi = isBlack((pc + 1) % 12) ? static_cast<float>(m) + 1.0f : static_cast<float>(m) + 0.5f;
      const float yt = yOfMidi(hi), yb = yOfMidi(lo);
      if (yb - yt < px1) continue;
      box(p, {xw0, yt, xw1, yb}, m == hoverMidi ? lit : pc == 0 && opts_.on(oKeysTintC) ? cKey : white);
      if (yb - yt >= 3.0f * px1) p.line({xw0, yb}, {xw1, yb}, px1, col(0, 0, 0, 0.35f));
    }
    for (int m = 0; m <= 143; ++m) {
      if (!isBlack(m % 12)) continue;
      const float yt = yOfMidi(static_cast<float>(m) + 0.5f), yb = yOfMidi(static_cast<float>(m) - 0.5f);
      if (yb - yt < px1) continue;
      box(p, {xb0, yt, xb1, yb}, m == hoverMidi ? lit : col(22, 22, 26, 1.0f));
    }
    if (labels) {
      char buf[8];
      for (int m = 0; m <= 143; m += 12) {
        const float sh = yOfMidi(static_cast<float>(m) - 0.5f) - yOfMidi(static_cast<float>(m) + 0.5f);
        const float fs = std::min(6.0f, sh * 1.4f);
        if (fs * p.transform().scale < 6.0f) continue;
        std::snprintf(buf, sizeof buf, "C%d", m / 12 - 2);  // C3 = MIDI 60 (pqdaw's naming)
        p.textAligned({left ? front - 1.5f : front + 1.5f, yOfMidi(static_cast<float>(m))}, buf, fs,
                      m == hoverMidi ? col(255, 255, 255, 1.0f) : col(70, 70, 80, 1.0f), left ? 1.0f : 0.0f);
      }
    }
    p.line({front, kPlot.y0}, {front, kPlot.y1}, px1, col(0, 0, 0, 0.5f));
  }

  // ---- the settings sheet (option_sheet.h: two tabs beside the face, or over the plot) ----
  bool coversPlot() const noexcept { return sheet_ && !panel_.beside(); }
  void paintSheet(ui::FacePainter& p, const ui::Theme& th) const {
    Options saved;
    const bool isSaved = sheet::savedDefault(type().id, saved) && saved == opts_;
    panel_.paint(p, th, opts_, rows_, hovered_, isSaved);
  }

  static void box(ui::FacePainter& p, const Rect& r, Rgba col) {
    const Vec2 pts[4] = {{r.x0, r.y0}, {r.x1, r.y0}, {r.x1, r.y1}, {r.x0, r.y1}};
    p.convex(pts, col);
  }
  static void outline(ui::FacePainter& p, Rgba col) {
    const Vec2 pts[5] = {{1.0f, 1.0f}, {kW - 1.0f, 1.0f}, {kW - 1.0f, kH - 1.0f}, {1.0f, kH - 1.0f}, {1.0f, 1.0f}};
    p.polyline(pts, 1.25f, col);
  }
  // TMM.13-fix2 (MM review contrast table: 2.92:1, the keyboard covered "MID"): the left chips start right of a keyboard
  // on the left, on a solid backing (the picture's streaks ran through the translucent one), their text lifted.
  Rect leftChip(const Rect& r) const noexcept {
    const float dx = opts_.choice(oKeys) == 1 ? opts_.keysW() : 0.0f;
    return {r.x0 + dx, r.y0, r.x1 + dx, r.y1};
  }
  void chip(ui::FacePainter& p, const Rect& r, const char* label, bool on, const ui::Theme& th, Rgba onCol = 0) const {
    const Rgba c = onCol != 0 ? onCol : th.face.on;
    p.roundedRect(r, 3.0f, ui::rgba(11, 17, 22));
    if (on) p.roundedRect(r, 3.0f, ui::mulAlpha(c, 0.3f));
    else p.roundedRect(r, 3.0f, 0);  // the same primitives either way
    p.text({0.5f * (r.x0 + r.x1), 0.5f * (r.y0 + r.y1)}, label, 6.0f, on ? c : ui::rgba(255, 255, 255, 176));
  }

  SpectrumFeed* feed_ = nullptr;
  bool acquired_ = false, settled_ = true, moving_ = false;
  mutable FeedFrames frames_;
  std::function<SpectrumFeed*()> feedOf_;
  uint64_t feedSerial_ = 0;
  std::function<void()> wakeHost_;
  double lastPaint_ = 0.0, probe_ = 0.0;
  bool bound_ = false;

  Options opts_;
  meta::DataPtr data_;
  bool optionsLoaded_ = false, local_ = false, wasLoop_ = false;
  std::vector<uint32_t> rows_;

  devices::GramState state_;
  devices::SpectrogramRequest sent_;
  uint64_t requests_ = 0;
  Picture pic_;
  uint64_t lastRead_ = 0;
  // Scroll: the bucket width in samples, the newest bucket written (−1: none), the centre of the first column in it,
  // and the bucket of each recent feed column (tests).
  double bucket_ = 1.0, headCentre_ = 0.0;
  int64_t head_ = -1;
  std::vector<int64_t> colBucket_ = std::vector<int64_t>(kColMap, int64_t{-1});
  std::vector<float> buf_;
  std::vector<devices::GramColumn> info_;
  std::vector<uint32_t> slots_;
  // Loop.
  int64_t loopHead_ = -1;
  double loopPhase_ = 0.0, beatRate_ = 0.0, lastBeat_ = std::nan(""), lastCentre_ = -1.0;
  // The servo.
  double disp_ = -1.0, vel_ = 0.0, servoPrev_ = -1.0, lastServo_ = 0.0;
  double lastMeasure_ = 0.0, pollGap_ = 0.0, lastCoast_ = -1.0;  // BR.P: the last poll's time, the smoothed time between polls
  bool smooth_ = false;                       // BR.P: stepping at the display's rate (update / nextWake)
  double nextStep_ = 0.0;                     // BR.U: its next step on the host's clock (0: the next frame)
  FaceHost* host_ = nullptr;
  // The texture.
  std::shared_ptr<ui::TexturePool> pool_;
  ui::TextureId tex_ = 0;
  uint32_t texW_ = 0, texH_ = 0;
  uint64_t uploads_ = 0, uploadBytes_ = 0, rebuilds_ = 0;
  // VZ.1: the plot's device size last painted, when it last moved, and a rebuild waiting for it to rest.
  float lastW_ = 0.0f, lastH_ = 0.0f;
  double sizeMoved_ = 0.0;
  bool geomPending_ = false;
  // Guides.
  std::vector<PitchGuide> guides_;
  uint64_t guidesKey_ = 0;
  bool guidesValid_ = false;

  bool frozen_ = false, sheet_ = false, hostOver_ = false;
  sheet::Sheet panel_{{kPlot.x0 + 1.0f, kChipY + kChipH + 3.0f, kPlot.x1 - 1.0f, kPlot.y1 - 1.0f}, 5.5f};
  Vec2 hover_{-1.0f, -1.0f};
  ToneGesture tone_;  // VZ.3
  bool drag_ = false, editing_ = false;
  uint32_t dragOpt_ = 0;
  float pressY_ = 0.0f;
  double pressTravel_ = 0.0;
};

}  // namespace

std::unique_ptr<MetaFace> makeSpectrogramFace(const meta::Type& t) { return std::make_unique<SpectrogramFace>(t); }

devices::SpectrogramRequest gramRequest(const meta::DataValue* data, float plotDevicePx, double sampleRate) {
  Options o;
  o.load(data);
  return requestFor(o, columnsFor(plotDevicePx), sampleRate, 0.0);
}

bool gramShown(const MetaFace& f, GramShown& out) {
  const auto* s = dynamic_cast<const SpectrogramFace*>(&f);
  if (s == nullptr) return false;
  s->shown(out);
  return true;
}

bool gramTexel(const MetaFace& f, uint64_t column, uint32_t y, ui::Rgba& rgba, float& db, int& row) {
  const auto* s = dynamic_cast<const SpectrogramFace*>(&f);
  return s != nullptr && s->texel(column, y, rgba, db, row);
}

bool gramSlotTexel(const MetaFace& f, uint32_t slot, uint32_t y, ui::Rgba& rgba) {
  const auto* s = dynamic_cast<const SpectrogramFace*>(&f);
  return s != nullptr && s->slotTexel(slot, y, rgba);
}

size_t gramColourCheck(const MetaFace& f) {
  const auto* s = dynamic_cast<const SpectrogramFace*>(&f);
  return s != nullptr ? s->colourMismatches() : ~size_t{0};
}

float gramNoiseDb(const MetaFace& f, uint32_t y) {
  const auto* s = dynamic_cast<const SpectrogramFace*>(&f);
  return s != nullptr ? s->noiseDb(y) : 0.0f;
}

bool gramTestControl(MetaFace& f, std::string_view key, double value) {
  auto* s = dynamic_cast<SpectrogramFace*>(&f);
  if (s == nullptr) return false;
  if (key == "freeze") s->setFrozenForTest(value != 0.0);
  else if (key == "sheet") s->setSheetForTest(value != 0.0);
  else s->setOptionForTest(key, value);
  return true;
}

bool gramTestHover(MetaFace& f, ui::Vec2 local) {
  auto* s = dynamic_cast<SpectrogramFace*>(&f);
  if (s == nullptr) return false;
  s->setHoverForTest(local);
  return true;
}

}  // namespace pq::views
