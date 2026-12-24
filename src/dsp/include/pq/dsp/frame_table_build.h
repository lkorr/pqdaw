#pragma once

// The frame-table builder (TMM.1; docs/plans/MM.md Decisions → DSP). Off the audio thread: keyframes (2048-sample
// cycles at positions in [0, 1]) → F dense frames (spectral morph or crossfade per gap) → optional baked warp /
// fold / sync (wave_warp.h, at 16× resolution with analytic corrections) → band-limited mip levels (frame_table.h).
// Everything is computed in double. The builder keeps its scratch arenas between builds: once they are sized for
// the largest spec seen (keyframes, frames, sample rate, bake resolution), build() into a preallocated FrameTable
// performs no heap allocation.
//
// ---- Steps ------------------------------------------------------------------------------------------------------
// 1. Keyframes: each cycle's spectrum c_h, h = 0 … 1023 (x(φ) = Σ_h c_h·e^(2πihφ), c_−h = conj c_h; the 2048-point
//    cycle's Nyquist bin is dropped). `normalise` first scales each keyframe's cycle to a peak of 1 (the samples as
//    given; a band-limited cycle may overshoot it slightly, as any band-limited edge does).
// 2. Dense frame d sits at u_d = d / (F − 1) (u = 0 for F = 1). Between keyframes a and b (u_a ≤ u ≤ u_b, t = the
//    position in the gap): Spectral (default) interpolates each harmonic's magnitude linearly and its phase along the
//    shorter arc (a zero magnitude takes the other side's phase; exactly opposite phases — within
//    kOppositePhaseTol, the float cycles' rounding — turn counter-clockwise);
//    DC is interpolated linearly. Crossfade interpolates the complex coefficients (= the samples) linearly. Before
//    the first and after the last keyframe the frames hold that keyframe.
// 3. Bake (when any of warp / fold / sync is non-zero): each dense frame's cycle is sampled through the shared
//    formulas at M = 2048·R points on a half-sample grid (x read from an M-point upsampled copy through the same
//    6-point interpolator), and its harmonics 0 … 1023 come from an M-point FFT (WT.5: eight frames per transform pair, the taps shared by them, the value stage four
//    frames per AVX2 register). The composed read jumps or kinks at
//    known phases (wave_warp.h warpBreakpoints); their value, slope and curvature jumps (from 2nd-order jets through
//    the same formulas) are subtracted as periodic Bernoulli polynomials before the FFT and added back exactly after
//    it, so the sampled remainder is C2 and its aliasing is negligible. R = frameBakeResolution(spec): 16 for any
//    single control (≤ −126 dB from a 64× bake over sweeps of every control), raised for combinations.
//    A SWEEP (AQ.11, FrameSweep below): every dense frame is the ONE cycle at the sweep's position (step 2 at that u),
//    and the bake gives each its own value of the swept control.
// 4. `removeDc` zeroes every dense frame's DC (after the bake, which can create DC).
// 5. Levels: harmonic h of level j is c_h / H(h / len_j) (frameInterpResponse) for h ≤ H_j; an inverse FFT of
//    len_j points gives the row; eight frames share one transform (four AVX2 lanes × real and imaginary). With
//    `antiderivative` (TMM.8, Shape mode) the same again for P (c_h / (2πih), no DC), plus each frame's DC and each
//    level's value at phase 0.
// 6. Sine tables (TMM.12-fix1; frame_table.h "Sine tables"): when every dense frame is DC + harmonic 1 (the RMS of
//    harmonics 2 … 1023 ≤ 1e-7 of the frame's peak), each frame's {dc, amplitude, θ} for the readers' sine path.
// 7. Exact curves (WS.1; with `antiderivative` only: frame_table.h "Exact curves"). Each keyframe's exact description
//    is its Keyframe::exact, else the basic cycle (BasicCycle except Noise) its samples are; either is used only when
//    it reproduces every sample within 1e-6 of max(1, peak), and is scaled by `normalise`'s gain. A dense frame is
//    exact when it copies an exact keyframe, crossfades two (the descriptions merged: breakpoints united, the
//    polynomials re-centred and blended, the sines' phasors blended), or lies in a Spectral gap between two equal
//    ones; `removeDc` subtracts the exact mean. A sine table (step 6) is exact as its {dc, a, θ}. Only SMOOTH frames
//    are kept: C1 inside (0, 1) (value and slope continue at every interior breakpoint). A jump or a kink read exactly
//    through first-order ADAA aliases far more at ×2 than the band-limited table curve (measured: square −41 vs −90
//    dBFS, triangle −60 vs −107; QUESTIONS WS.1-a), so the square, the pulse, the triangle and the node tool's
//    polygons stay on the table; the saw (one piece: the clamped identity) and the sine qualify. A bake, a spectral
//    morph between different shapes, a non-polynomial or non-smooth keyframe, or more than kExactMaxPieces merged
//    pieces leave the table without exact curves (every frame or none).
// Every level of a baked frame is its one full-band spectrum truncated (WT.5: the Wavetable's Phase mode included; the
// TMM.8-fix live-band bake, which shaped a duller source per level, is gone), so a baked table's timbre does not depend
// on the pitch and a printed cycle (pq/meta/wavetable.h wavetablePrint) is the same table at every level.
// Build time (bench/RESULTS.md WT.5): 64 frames ≈ 10 ms unbaked; baked, one thread, see RESULTS (the Wavetable's
// TableBuilder splits a bake over its helper threads).

#include <array>
#include <complex>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>

#include "pq/core/result.h"
#include "pq/dsp/curve.h"
#include "pq/dsp/frame_table.h"
#include "pq/dsp/wave_warp.h"

namespace pq::dsp {

inline constexpr uint32_t kKeyframeCycle = 2048;
// TMM.13-fix1 M6: the largest |sample| a keyframe cycle may hold (+36 dBFS). A cycle is audio (drawn, imported, ±1
// in practice); beyond about 1e10 the float build loses the waveform and near FLT_MAX it overflows to NaN / Inf, so
// the builder refuses larger values (and the Wavetable's data check refuses them when a file is read, naming it).
inline constexpr float kMaxKeyframeSample = 64.0f;
// TMM.16: two keyframes' phases of a harmonic this close to opposite (radians) count as exactly opposite (step 2).
inline constexpr double kOppositePhaseTol = 1e-3;
inline constexpr uint32_t kMaxKeyframes = 256;

enum class GapMode : uint8_t { Spectral, Crossfade };
// Basic cycles (TMM.1; basicCycle below).
enum class BasicCycle : uint8_t { Sine, Triangle, Saw, Square, Pulse25, Noise };

// WS.1: a cycle that is exactly a piecewise polynomial of degree ≤ 3 plus at most one sine (step 7): on
// [start[k], start[k + 1]) it is Σ_j c[k][j]·(u − start[k])^j + sineAmp·sin(2π(u + sineTheta)), u ∈ [0, 1).
struct ExactCycle {
  uint32_t pieces = 0;  // 1 … kExactMaxPieces (0: none)
  std::array<double, kExactMaxPieces + 1> start{};  // start[0] = 0 < start[1] < … < start[pieces] = 1
  std::array<std::array<double, 4>, kExactMaxPieces> c{};
  double sineAmp = 0, sineTheta = 0;
  friend bool operator==(const ExactCycle&, const ExactCycle&) = default;
};
// The value at u ∈ [0, 1) (the piece whose start ≤ u). RT-safe.
double exactCycleValue(const ExactCycle& e, double u) noexcept;
// The basic cycle's description (basicCycle's samples are it at u = i / n); none for Noise.
std::optional<ExactCycle> basicCycleExact(BasicCycle shape) noexcept;
// A node curve's (pq/meta/wavetable.h wavetableNodeData: a Clip-mode curve, no step, no output conversion, value in
// its units) description when every segment is a polynomial: Linear (or any shape with a straight bend) and Power
// with q = 2^bend an integer 1 … 3. Exp, Log, SCurve, Joined and other powers have none (they stay on the table).
std::optional<ExactCycle> curveExact(const Curve& c) noexcept;

struct Keyframe {
  float position = 0;               // [0, 1], non-decreasing along the spec
  std::span<const float> cycle;     // kKeyframeCycle samples (finite)
  const ExactCycle* exact = nullptr;  // WS.1: the cycle's exact form when the caller knows one (step 7; verified)
};

// Static warp / fold / sync (WT.3: and phase distortion, drive, bias) baked into the table; 0 = not applied
// (wave_warp.h for the ranges and the order).
struct FrameBake {
  WarpMode warpMode = WarpMode::Bend;
  float warp = 0;   // [−1, 1]
  float fold = 0;   // [0, 1]
  float sync = 0;   // [0, 1]
  float pd = 0;     // [−1, 1] (WT.3)
  float drive = 0;  // [0, 1]
  float bias = 0;   // [−1, 1] (WT.6: its own asymmetry, and the offset into the fold)
  bool active() const noexcept {
    return warp != 0.0f || fold != 0.0f || sync != 0.0f || pd != 0.0f || drive != 0.0f || bias != 0.0f;
  }
  Shaping shaping() const noexcept { return {warpMode, warp, fold, sync, pd, drive, bias}; }
};

// AQ.11: a table SWEPT over one control of the value stage. Dense frame d is the cycle at `position` with the control at
// d / (F − 1) of its range (fold and drive 0 … 1, bias −1 … 1); the bake's own value of it is not read, its other
// controls apply to every frame. Read with the control as the frame position (0 … 1 over that range), it plays a control
// that moves at audio rate for the price of a table read: what each value of it sounds like was baked band-limited, so
// nothing is oversampled (pq/meta/wavetable.h "Swept").
//   Between two frames the reader blends linearly. Every harmonic of a folded wave is a smooth function of θ = 12π·fold,
//   so the blend is off by at most (Δθ)²/8 of it, Δθ = 12π / (F − 1): −51 dB at the peak, −55 dB in power, with 256
//   frames; only in the wave's own harmonics, and nothing at the frames themselves. A static drive on top multiplies the
//   error by about 1 + g² (audible from drive ½ on), a static fold under a swept bias by its θ: whoever builds one keeps
//   the other controls of the value stage at 0. kSweepFrames…: what keeps each control alone below −55 dB (the drive and
//   the bias: −65 and −80 dB).
enum class SweepControl : uint8_t { None, Fold, Drive, Bias };
struct FrameSweep {
  SweepControl control = SweepControl::None;
  float position = 0;  // [0, 1]: where on the keyframes its cycle is
  bool active() const noexcept { return control != SweepControl::None; }
};
inline constexpr uint32_t kSweepFramesFold = 256;
inline constexpr uint32_t kSweepFramesDrive = 64;
inline constexpr uint32_t kSweepFramesBias = 65;  // odd: a frame at bias 0 exactly (its normalisation has a corner there)
inline constexpr uint32_t sweepFrames(SweepControl c) noexcept {
  return c == SweepControl::Fold ? kSweepFramesFold : c == SweepControl::Drive ? kSweepFramesDrive : kSweepFramesBias;
}

struct FrameTableSpec {
  std::span<const Keyframe> keyframes;  // 1 … 256
  std::span<const GapMode> gaps;        // keyframes − 1 entries, or empty (all Spectral)
  uint32_t denseFrames = 64;            // 1 … 256
  FrameBake bake;
  bool removeDc = false;
  bool normalise = false;
  double sampleRate = 48000;
  uint32_t bakeResolution = 16;         // minimum bake samples per keyframe-cycle sample: a power of two in [4, 128]
  // TMM.8: also build the Shape-mode antiderivative arrays (frame_table.h FrameTableView::adData; the table must be
  // allocated with them). Step 5 writes, per level, the rows of P (harmonics c_h / (2πih), pre-emphasised like the
  // value rows), the frame's DC and the level's value at phase 0.
  bool antiderivative = false;
  FrameSweep sweep;  // AQ.11: none, or what the dense frames run over (not with `antiderivative`)
  bool baked() const noexcept { return bake.active() || sweep.active(); }
};
// AQ.11: the bake of dense frame d (< denseFrames): the spec's, with a sweep's control at the frame's value.
FrameBake frameBakeAt(const FrameTableSpec& spec, uint32_t d) noexcept;

// The bake resolution actually used: spec.bakeResolution, doubled (up to kMaxAutoBakeResolution, never above what
// was asked for when that is higher) while M = 2048·R is below twice the composed read's estimated bandwidth
// (1023 × the read slope × max(1, the fold's θ)). Every single control at any value needs no more than 16×;
// combinations (sync with pulse width or fold) raise it. Beyond the cap, combinations whose bandwidth exceeds M / 2
// keep an in-band error (measured in tests/dsp/test_frame_table.cpp; QUESTIONS Q?-TMM.1-a): the table is still
// band-limited, so playback never aliases; its harmonics deviate from the ideal waveform's.
inline constexpr uint32_t kMaxAutoBakeResolution = 64;
uint32_t frameBakeResolution(const FrameTableSpec& spec) noexcept;

// A 64-bit hash of everything that determines the table (identical specs → identical tables): for sharing.
uint64_t frameTableSpecHash(const FrameTableSpec& spec) noexcept;

class FrameTableBuilder {
public:
  FrameTableBuilder();
  ~FrameTableBuilder();
  FrameTableBuilder(const FrameTableBuilder&) = delete;
  FrameTableBuilder& operator=(const FrameTableBuilder&) = delete;

  // Builds into `out`, which must have been allocated for spec.sampleRate, spec.denseFrames and
  // spec.antiderivative (FrameTable::allocate with frameTableLayout(spec.sampleRate)). Sizes the arenas on first use of a larger spec (allocates then only).
  Status buildInto(const FrameTableSpec& spec, FrameTable& out);
  // Allocates the table (one allocation of its storage) and builds it.
  Result<FrameTable> build(const FrameTableSpec& spec);
  // TMM.16 (focused preview builds, pq/meta/table_builder.h): builds only the dense frames listed (ascending,
  // distinct, < spec.denseFrames) into `out`, which must be allocated for the spec as above; every other frame of
  // `out` is left as it was (a copy of an earlier table: FrameTable::clone). The listed frames equal a full build's
  // (to float rounding: the transforms pack frames in other groups). The sine path is switched off (the other frames'
  // spectra are unknown; their rows stay valid). Allocation-free once the arenas are sized, as buildInto.
  // WT.1: several builders may build disjoint frame sets into one table at once (pq/meta/table_builder.h's parallel
  // bake): each writes only its frames' rows, and the table-wide sine flag only when it is set.
  Status buildFramesInto(const FrameTableSpec& spec, FrameTable& out, std::span<const uint32_t> frames);

  // WT.5: frees the bake's M-point arenas when sized for more than 16× (a 64× bake of warp / sync / pd holds ≈ 18 MB;
  // a bake of fold / drive / bias alone needs none); the next such bake allocates them again. The threads of
  // pq/meta/table_builder.h call it for their builders once they have built nothing for a while, so that a drag's steps
  // find them and an idle builder keeps at most ≈ 4.5 MB of them.
  // Not RT-safe (frees).
  void releaseLargeArenas() noexcept;

  // The last successful build's dense-frame spectra (after bake and removeDc): c_h, h = 0 … 1023 (after
  // buildFramesInto: only the frames it built).
  std::span<const std::complex<double>> frameSpectrum(uint32_t frame) const noexcept;
  uint32_t frames() const noexcept;

  // Tests (BR24). A bake's last group of one to four frames (a table of one frame: a Wavetable of one keyframe) fills its
  // transforms with more of its own work instead of empty frames, bit for bit the same table. bakeWideOnly(true): not so,
  // every group computes eight frames; bakeTransforms(): the vector transforms (four lanes, 2048 points) of all bakes so far.
  void bakeWideOnly(bool on) noexcept;
  uint64_t bakeTransforms() const noexcept;
  // The memory the M-point arenas hold (what releaseLargeArenas frees), in bytes (meta::TableBuilder::Stats, tests).
  std::size_t bakeArenaBytes() const noexcept;

private:
  Status validate(const FrameTableSpec& spec, const FrameTable& out);
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

// Basic cycles (TMM.1, the Wavetable module's Basic Shapes): n samples, amplitude 1, phase 0 at the start (saw rises
// −1 → 1; square and pulse are +1 first). Noise is uniform white noise from `seed`, mean removed, peak 1. Naive (not
// band-limited): the builder band-limits. Not RT-safe.
AlignedBuffer<float> basicCycle(BasicCycle shape, uint32_t n = kKeyframeCycle, uint64_t seed = 1);

}  // namespace pq::dsp
