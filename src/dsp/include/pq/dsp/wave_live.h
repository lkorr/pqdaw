#pragma once

// The Wavetable's live path and Shape mode (TMM.8; docs/plans/MM.md Decisions → DSP, SPEC §15 2026-11-01 "absolutely
// no aliasing"). Two atoms over a live frame-table slot (frame_table_slot.h; swaps crossfade over kFrameTableFadeSeconds and the
// slot's voice tap is written exactly as wavetable_pos does), meant to run inside an `oversample(n)` region:
//
// ---- wavetable_live (phase, position, warp, fold, sync, pd, drive, bias; table, mode, corr) ----------------------
// Warp / fold / sync applied per sample with the shared formulas (wave_warp.h, evaluated in float):
//   ψ = frac(φ·s), s = 1 + 15·sync;  taps a (and b, Mirror) = warpPhase(mode, ψ, warp), then (WT.3) pdPhase(·, pd);
//   v = (1 − m)·x(a) + m·x(b) (m = |warp| in Mirror, else 0);  y = shapeValue(v, valueShape(fold, drive, bias)).
// WT.3: pd multiplies a tap's slope by 1 + pd·cos(2πa) (its level speed) and, modulated, moves the read by
// ∂a/∂pd·Δpd; the value stage widens the band by (1 + θ·(1 + |bias|))·(1 + g)·(1 + |bias|) (liveSpeedScale; WT.6: the
// last factor is the bias's own quadratic). Each of pd, drive and
// bias costs nothing in a block where it is a param that is 0 and was 0 (the fold's rule). Neither adds an event: the
// corrections evaluate them through liveValueAtPsi.
// Controls are clamped to their ranges (warp [−1, 1], fold and sync [0, 1]); `mode` is a const (0 Bend, 1 Mirror,
// 2 Pulse width). A param-rate (Spl) control ramps linearly from its previous block's value over the block (a
// lane's first block starts at the value; AU.fold: the previous block's LAST value, also when that block had it per
// sample — the compiler's param ramp, TX.smooth — so the end of a ramp never jumps back), so automation and macros
// never step the waveform; an audio-rate one is used per sample.
//
// Level choice (TMM.8-fix; since WT.5 the baked table is full-band, so a static control moved onto the live path may
// change the high notes: tests/dsp/test_wave_live.cpp measures it): per sample from each tap's
// instantaneous BASE-RATE speed |a′·ψ′ + ∂a/∂warp·Δwarp| with ψ′ = e·s + φ·Δs, where e is the representative
// increment of the base level the phase increment falls in (FrameTableView::bucketTop of n × the region-rate
// increment, the smaller of the last two |Δφ|; e is constant over a mip level, so within a level the band depends
// only on the controls), the deltas taken per base sample (Mirror's second tap: |ψ′|), times liveSpeedScale (½ ·
// the fold's spread 1 + θ). A level then keeps harmonics whose instantaneous frequency stays below 2·(sr − P)/sr·sr
// (56 kHz at 48 kHz) at any factor n ≥ 2: far above 20 kHz and far below n·sr − 20 kHz, where the warp's and fold's
// spread would fold back. Each read crossfades the bucket's level j with the next richer level j − 1 by a weight linear in the speed,
// 1 where the buckets switch to level j and 0 where they switch to j + 1 (FrameTableView::bucketRich / bucketTop /
// bucketInvSpan), so a speed that changes inside a cycle (bend, pulse width, a modulated control) changes the harmonic
// content continuously instead of in steps.
// Cost: two reads per tap (Mirror: four). CP.2 (KernelInfo::readsLanes): a voice group with at most 6 occupied lanes
// runs each lane alone, 8 consecutive frames per vector, bit for bit the 8-lane run's lane (≈ 1/8 of the 8-lane form's
// cost per voice); a free lane outputs 0 and starts from the initial state when a voice takes it again.
//
// Corrections (`corr` 1; the expansion sets it when warp or sync is live): the composed read has jumps and kinks at
// known places — a sync reset (φ wraps while s is not an integer: a value jump and a slope jump), the cycle wrap of
// ψ (Bend and Pulse width have different slopes at its two ends; Mirror's second tap turns), Mirror's turn at ½ and
// Pulse width's at w (slope jumps). Each one found between two samples is corrected with band-limited residuals:
// value jump J·r1 + slope jump K·r2 over the 2·kLiveCorrHalf samples around it (r1 / r2: a Kaiser-windowed sinc,
// cutoff 0.495, β = 9.5, half-width 4, integrated once / twice, minus the ideal step / ramp: linear phase, so the
// step's in-band content stays aligned with the waveform), J and K evaluated in double at the event (the left side at
// the previous sample's level pair, the right side at this sample's: a band change at a kink is corrected too; and
// Mirror's corner where the warp crosses 0). For this the output is delayed by kLiveCorrHalf samples
// (inside a region: kLiveCorrHalf / n base samples). With `corr` 0 there is no ring and no delay.
// TMM.18: φ may run backwards (a negative frequency): the speeds are signed by the direction of the wrapped Δφ, a
// wrap is either way, a kink is crossed either way, and each event steps from the value just before it in time to
// the value just after it (backwards: from the right limit to the left one), so a backward phase at static controls
// gives the forward output time-reversed (equal spectra within −130 dB).
//
// Stride (WV.1): an automatic factor (×8, ×16) is chosen for the worst note a patch can play; most notes need less. With
// kLiveAutomatic added to `mode` (the Wavetable's body does so when the user set no factor), a call of whole base frames
// computes each lane at every 1st, 2nd or 4th region frame — never below ×4 — and leaves the frames between at 0, times
// the stride: the region's half-band cascade takes the images away (−130 dB). The stride comes from bounds over the call,
// read once per base frame: the fastest read (|Δφ|·s + Δs, times the warp's and pd's steepest slope), times the value
// stage's spread, and how fast each control and the position move (an event's error is first order in it; a position's
// blend has an uncorrected corner at every table frame it passes). A lane goes to a shorter stride at once and to a
// longer one a quarter below the limits, once no table crossfade runs. A stride reads the last frame of its group, so all
// strides meet at the end of a call and a change needs no new start: both run for up to 512 region frames and crossfade.
// With corrections the output is then kLiveCorrHalf·(n / 4) region samples late at EVERY stride (1 base sample at ×16;
// kLiveCorrHalf / n without kLiveAutomatic): the shorter strides hold their outputs back. A loop must not
// have it (the delay would be the loop's; its sub-blocks need not be whole base frames): graph's infer takes
// kLiveAutomatic out of `mode` there. A call that is not whole base frames runs every frame with the plain delay.
//
// ---- wavetable_shape (x, position; table) ----------------------------------------------------------------------
// Shape mode: the table as a transfer curve. u = (x + 1)/2, the curve g(u) = T(clamp(u, 0, 1)) (T the frame's cycle;
// T(1) = T(0): the reader's phase wraps, so the curve is continuous where the clamp takes over). First-order ADAA:
//   y = (G(u₁) − G(u₀)) / (u₁ − u₀),  G(u) = c₀·cu + P(cu) + T(0)·(u − cu),  cu = clamp(u, 0, 1),
// with c₀ the frame's DC and P the periodic part of its antiderivative (FrameTableView::adData, built with
// FrameTableSpec::antiderivative). ΔG is formed from the parts (c₀·Δcu + ΔP + T(0)·(Δu − Δcu)), so the DC and the
// clamped ramps are exact; both endpoints are read with the same level pair and frame. |u₁ − u₀| < kShapeAdaaMin:
// the midpoint read T(clamp((u₀ + u₁)/2)) instead. Level: from the held speed h = max(|Δcu|, h·e^(−1/(τ·sr))),
// τ = kShapeHoldSeconds, crossfaded as wavetable_live does, so a steady input keeps a steady level (a level that
// followed |Δu| through every cycle of a sine would step its content twice per cycle). Cost: four P reads (two
// levels × two endpoints) + one value read when a lane falls back.
//
// wavetable_live chooses levels from base-rate speeds × liveSpeedScale; wavetable_shape from its held speed × liveHeadroom.
// WS.1, exact curves: over a table with FrameTableView::exact (a smooth piecewise-polynomial / sine curve per frame:
// frame_table.h "Exact curves" — the saw, the sine, sine tables, crossfades between them) the kernel reads no rows. Per
// lane and sample, with [lo, hi] = the sorted u₀, u₁ and [clo, chi] them clamped to [0, 1], the output is the mean of
// the curve extended by its LIMITS g(0⁺) below 0 and g(1⁻) above 1 (so the saw is the clamped identity, not T(0) = 0
// past the clamp): the pieces under clo and chi are counted from the frame's breakpoints; one piece gives the
// polynomial's mean in closed form, c0 + c1·(a + b)/2 + c2·(a² + ab + b²)/3 + c3·(a + b)(a² + b²)/4 in the piece's
// local x (its value when a = b: a fresh lane, a still input, no kShapeAdaaMin fallback); two pieces give the parts of
// the outer ones plus the stored integrals of the whole pieces between, over the width (no difference of large
// antiderivatives: a tiny step keeps its precision); the sine term adds a·sin(2π(m + θ))·sinc(π(chi − clo)) (m the
// midpoint; fastSinPi); the parts outside [0, 1] add g(0⁺)·(below) + g(1⁻)·(above) over hi − lo. Frames blend by
// evaluating both (the blend of exact curves is exact). Within ≈ 3e-7 of the double evaluation (tests). Cost: a saw
// or sine table ≈ 1/10 resp. 1/6 of the table read (bench/RESULTS.md WS.1). The held speed is still kept for the voice
// tap. Every other table reads as above, with the held-speed level: the richest level (level 0) measured worse
// aliasing on rough curves and at the wrap edge (QUESTIONS WS.1-a).
// RT: both kernels are RT-safe (no allocation; the residual tables are built at static initialisation).

#include <cmath>
#include <cstdint>

#include "pq/dsp/frame_table.h"
#include "pq/dsp/kernel.h"
#include "pq/dsp/wave_warp.h"

namespace pq::dsp {

inline constexpr uint32_t kLiveCorrHalf = 4;         // residual half-width (samples) = the output delay with corr
inline constexpr uint32_t kLiveResidualSteps = 1024;  // residual table resolution per sample
inline constexpr float kShapeAdaaMin = 1.0f / 4096.0f;  // |Δu| below which Shape mode reads the midpoint
inline constexpr double kShapeHoldSeconds = 0.05;
inline constexpr float kLiveAutomatic = 0.25f;  // WV.1: added to `mode`: the region's factor is automatic ("Stride")
inline constexpr uint32_t kLiveStrideRate = 4;  // WV.1: a stride leaves at least this factor

// With `corr`: how late the output is, in the samples of a region at factor n (graph's latency rule reports it).
constexpr uint32_t liveCorrDelay(uint32_t n, bool automatic) noexcept {  // RT-safe
  return automatic && n >= 2 * kLiveStrideRate ? kLiveCorrHalf * (n / kLiveStrideRate) : kLiveCorrHalf;
}

// Shape mode's input → table position: u = clamp((x + 1)/2, 0, 1) (NaN → 0). The one mapping the kernel's voice tap
// writes and the Wavetable face draws its x axis with (x = −1 … 1 spans the display; BR.wt).
inline float shapeTablePosition(float x) noexcept {  // RT-safe
  return std::fmin(std::fmax(std::fma(x, 0.5f, 0.5f), 0.0f), 1.0f);
}


// The level pair a read at `speed` (cycles per sample, ≥ 0) uses: the bucket's level info, the richer level's info
// and the richer level's weight in [0, 1]. Exactly as the kernels compute it (float). RT-safe.
struct LiveLevels {
  uint32_t info = 0;
  uint32_t rich = 0;
  float wRich = 0;
};
LiveLevels liveLevels(const FrameTableView& t, float speed) noexcept;

// One read in double at a level pair: value and derivative per cycle of the read phase. The frame pair and weight
// come from the float position as the readers choose them. RT-safe.
double liveRead(const FrameTableView& t, float position, const LiveLevels& lv, double phase, double* slope) noexcept;

struct LiveControls {
  WarpMode mode = WarpMode::Bend;
  double warp = 0, fold = 0, sync = 0;  // clamped by the functions
  double pd = 0, drive = 0, bias = 0;   // WT.3 (wave_warp.h pdPhase, shapeValue)
};

// The live path's value at input phase φ ∈ [0, 1) in double (tests' reference, and what the kernel's corrections
// evaluate): ψ, the taps, each tap read at the level pair for speed inc·s·|tap′|, the fold. *dydphi: dy/dφ (side:
// −1 = the left limit, +1 = the right limit at a breakpoint; ψ itself is passed as computed, so a caller asks for the
// left limit at a wrap with phase → 1). RT-safe.
double liveValue(const FrameTableView& t, float position, const LiveControls& c, double phase, double inc,
                 int side = 0, double* dydphi = nullptr) noexcept;
// The same from ψ (after sync) instead of φ, with s given: what the corrections use at a reset (ψ = frac(s) from the
// left, 0 from the right). dydpsi: dy/dψ.
// `inc` is the BASE-rate phase increment (the default speeds use its representative liveRepIncrement); speedA /
// speedB ≥ 0: the taps' level speeds as given (what the kernel chose for the sample, scaled by liveSpeedScale).
double liveValueAtPsi(const FrameTableView& t, float position, const LiveControls& c, double psi, double inc,
                      int side, double* dydpsi, double speedA = -1, double speedB = -1) noexcept;

// The warp's taps at ψ ∈ [0, 1] with their slopes (side −1 / +1: the left / right branch at a breakpoint).
struct LiveTaps {
  double a = 0, da = 1, b = 0, db = 1, m = 0;
  double dadw = 0;  // ∂a/∂warp (a modulated warp moves the read: part of its speed)
  double dadp = 0;  // WT.3: ∂a/∂pd (a modulated phase distortion moves the read too)
};
// WT.3: with phase distortion `pd` applied to each tap (its slope and ∂a/∂warp through pdPhase′).
LiveTaps liveTaps(WarpMode mode, double psi, double warp, int side, double pd = 0.0) noexcept;
// The factor a tap's base-rate speed is multiplied by before its level is chosen: kLiveBandScale times the value
// stage's spread — the fold's 1 + θ·(1 + |bias|) (a sine folder widens its input's band about θ times its input's
// range) times the drive's 1 + g (WT.3: tanh(g·u) about that much) times the bias's 1 + |bias| (WT.6: its quadratic).
inline constexpr double kLiveBandScale = 0.5;
double liveSpeedScale(double fold, double drive = 0.0, double bias = 0.0) noexcept;
inline double liveSpeedScale(const LiveControls& c) noexcept { return liveSpeedScale(c.fold, c.drive, c.bias); }
// The representative increment of the base mip level `baseInc` falls in (the top of its last bucket). RT-safe.
float liveRepIncrement(const FrameTableView& t, float baseInc) noexcept;
// Shape mode's band headroom at an oversampling factor: log2(n) (1 at n ≤ 2), on its region-rate held speed.
float liveHeadroom(uint32_t factor) noexcept;
// The oversampling factor a kernel runs at: its state's rate over the table's (1, 2, 4, 8, 16).
uint32_t liveFactor(float stateRate, const FrameTableView& t) noexcept;

// Mirror only: the output's slope jump (per unit of warp change) where the warp crosses 0 at ψ — the mix |warp| has
// a corner there and the second tap changes side: K = Δwarp·sign(new)·(x(b_new) + x(b_old) − 2·x(a))·fold′, the
// taps read at the given level speeds. RT-safe.
double liveMirrorCrossing(const FrameTableView& t, float position, const LiveControls& c, double psi, bool toPositive,
                          double speedA, double speedB) noexcept;

// The residuals at offset k + d from an event (k ∈ [−kLiveCorrHalf, kLiveCorrHalf), d ∈ [0, 1]): the band-limited
// step minus the ideal step (r1) and the band-limited ramp minus the ideal ramp (r2), per unit jump / unit slope
// jump per sample. RT-safe.
void liveResidual(int32_t k, double d, double* r1, double* r2) noexcept;

// AQ.1: wavetable_live's lanes form (8 voices a step, one frame at a time; the 1-lane op on one lane) at any call
// length. The kernel runs it for calls of fewer than 8 frames; longer ones run each occupied lane 8 frames a step, bit
// for bit the same (the tests' reference for that).
void wavetableLiveLanesForm(const KernelArgs& k, uint32_t lanes) noexcept;

// Shape mode's curve at u (clamped) in double at a level pair (the reference). RT-safe.
double shapeCurve(const FrameTableView& t, float position, const LiveLevels& lv, double u) noexcept;

}  // namespace pq::dsp
