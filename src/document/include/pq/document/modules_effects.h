#pragma once

// Built-in modules (BS.4: one part of them; what a module is, the catalogue: modules.h).

#include <cstdint>
#include <span>
#include <string>
#include <string_view>

#include "pq/document/modules.h"
#include "pq/dsp/curve.h"

namespace pq::doc {

inline constexpr std::string_view kDefaultInstrumentName = "Basic Synth";
// RD.1: the default instrument's definition key (model.h Device::module; it is no catalogue module).
inline constexpr std::string_view kDefaultInstrumentKey = "basic_synth";
BlockSet utilityBlocks(IdSource& ids, const StockModuleOptions& o = {});
BlockSet saturatorBlocks(IdSource& ids, const StockModuleOptions& o = {});
// ---- LFO (LF.1; docs/plans/LX.md "LF.1": Live 12's LFO) ---------------------------------------------------------------
// Controls (value blocks; S = structural, a recompile when it changes, what it switches off is not lowered):
//   Shape S      Sine, Triangle, Saw Up, Saw Down, Square, Random (a value drawn at each wrap, held: noise_step), Wander
//                (the same, gliding over the cycle by a smoothstep).
//   Sync S       Hz (Rate: a free phasor, 0 … 40 Hz, BR21.A: 0 freezes the phase) or ♪ (Sync Rate S: a note value of
//                kLfoSyncRates, 1/64 … 16/1 with triplets and dotted: frac(beats since the last trigger / its length),
//                locked to the song). BR21.A: while the transport is stopped the synced phase runs on from where it
//                stopped at the rate the note value implies at the tempo (a phasor from that phase; a trigger restarts it
//                at 0); Play locks it to the song again.
//   Range S      (LF.3) Hz's range: LFO (Rate) or Audio (Audio Rate, 0 … 20 kHz: an oscillator). At Audio the Saw and
//                Square jumps are band-limited by a polyBLEP of width Hz / sr (after the Wave group: the drawn curve is
//                the ideal shape); the Sine needs none, the Triangle stays naive (its harmonics fall 12 dB / octave). At
//                LFO none of it is lowered.
//   Depth, Offset, Phase   out = Offset + Depth · shape(phase + Phase), in the Wave group (In: the phase 0 … 1).
//   Jitter       (off at zero: model.h kValueOffAtZeroSetting — structural only at 0, where it compiles nothing; a
//                runtime param above it) + Jitter · Depth · a gliding random value stepping 16 times per cycle.
//   Smooth       (off at zero) a one-pole (`follow`) of time constant Smooth · 0.2 cycles after the jitter.
//   Hold         (a runtime switch) free: the phasor's rate × (1 − Hold); synced: a latch holds the phase. The jitter's
//                steps and the smoothing's time follow the held rate (0: they stop).
//   Retrigger S  Off / Note / Bar (transport.barPhase wrapping): resets the phasor, or restarts the synced count. Note:
//                voice.trigger (per voice inside an instrument) or the rising edge of a cable into the Trigger block
//                (the panel's Trig jack: a track's note gate, any gate) — a global LFO sees no voices of its own.
// Cost: the default (Sine, free, no Jitter / Smooth) is a phasor and three element-wise ops per sample; Jitter and
// Smooth at 0 are not lowered (each a stateful kernel when on); synced Hold is one latch. Measured (release, 64-frame
// blocks, an LFO into a Utility's Gain): the circuit costs what the old LFO did; the display's trace tap adds ≈ 70 ns a
// block unwatched (it keeps the phase computed when nothing is wired).
// The panel (lfoPanel, kLfoPanelW × kLfoPanelH, reusable: an effect embeds it): the shape icons (a `tabs`, look icons),
// the display (a `plot` bound to Wave's In and the LFO's out: the static curve through GroupTransfer, the dot live),
// Depth, Offset, Rate / Sync Rate over the Hz / ♪ tabs, Phase, Jitter, Smooth, Hold, Retrigger, the jack (the panel's
// centre stays plate: a press there drags the block).
inline constexpr size_t kLfoShapeCount = 7;
inline constexpr size_t kLfoSyncRateCount = 23;
inline constexpr size_t kLfoSyncRateDefault = 11;  // 1/4: one beat
inline constexpr float kLfoPanelW = 416.0f, kLfoPanelH = 152.0f;
inline constexpr uint32_t kLfoShapesId = 2, kLfoPlotId = 3;  // its panel's shape icons and display
std::string_view lfoSyncRateName(size_t index) noexcept;
double lfoSyncRateBeats(size_t index) noexcept;
struct LfoRoles {
  DeviceId group, wave;  // the module, its Wave group
  DeviceId shape, sync, rate, syncRate, depth, offset, phase, jitter, smooth, hold, retrigger;  // value blocks
  DeviceId range, audioRate;  // LF.3: the Hz range (LFO / Audio) and the Audio range's rate
  DeviceId trigger;        // a `max` block: what is cabled into its `b` retriggers it (Retrigger Note; the Trig jack)
  DeviceId phaseOut, out;  // the phase (Wave's In) and the LFO's output (what feeds Out: the jack's signal)
  std::string phasePort, outPort;
  // FX.1: a STEREO LFO (lfoBlocks' `stereo`) also has a right channel: its phase the left's + Stereo Phase (0 … 1, default
  // 1/2), or with Spin above 0 (off at zero: model.h kValueOffAtZeroSetting) its own phasor at Rate · (1 + Spin); the
  // same shape, Depth, Offset, Jitter and Smooth in a second group "Wave R". BR22.E: Random, Wander and the Jitter are one
  // draw for both channels at Stereo Phase 0, the right one's moving toward its own as it rises (independent from 1/2 on,
  // and with Spin). Out stays the left channel; outR is read by the module that embeds it (Auto Pan, Auto Filter).
  // AQ.14: both are off at zero: with Stereo Phase and Spin at 0 outR is the left channel, and the right one's own circuit
  // is not lowered. `apart` (a gate, port "out"): whether it is.
  DeviceId stereoPhase, spin, waveR, outR, apart;
  std::string outRPort;
};
// `stereoPhaseDefault`: a stereo LFO's Stereo Phase default (BR21.A: 0 in the sweep effects, Phaser-Flanger and Auto
// Filter; 1/2 in Auto Pan and Chorus-Ensemble).
BlockSet lfoBlocks(IdSource& ids, const StockModuleOptions& o = {}, LfoRoles* roles = nullptr, bool stereo = false,
                   double stereoPhaseDefault = 0.5);

// ---- FX.1: Auto Pan and Auto Filter (docs/plans/LX.md "FX.1"; Live 12's) ----------------------------------------------
// Both are groups of existing modules and atoms, their panels composed the way the panel editor composes one (Embed
// Panel, Copy / Paste from the pieces' own panels: doc::appendPanelElements; Add for their own controls).
// AUTO PAN: a stereo LFO module inside (lfoBlocks' `stereo`: Stereo Phase default 1/2, Spin off at zero); In stereo;
//   Mode (structural) Panning (FX.1b): each channel × clip(1 − Amount · m, 0, 1) from its own LFO channel m — at Stereo
//   Phase 1/2 (the default) m_R = −m_L: the balance law, a classic pan; Tremolo: each channel × (1 − Amount · (1 − m) / 2) (1 at the top,
//   1 − Amount at the foot). Invert (runtime) flips the LFO's sign. Panel: the LFO's panel embedded, Mode tabs, Amount,
//   Invert, Stereo Phase, Spin. Cost: the LFO's two channels and a handful of element-wise ops per sample.
// AUTO FILTER: In (stereo) → Drive (0 … 24 dB, off at zero: a soft clip of the input pushed by it) → an EQ Band module
//   "Filter" (low pass, 1 kHz, Q 0.707, 2 stages; its Type / Frequency / Q / Stages, its curve) → Dry/Wet (a smoothed
//   gain_add). The cutoff moves by a bipolar Depth cable of depth kAutoFilterModTravel (≈ ±4 octaves of the Frequency
//   knob's travel) from clip(LFO Amount · LFO + Env Amount · Env, −1, 1) PER CHANNEL (FX.1b: a stereo LFO module inside, L
//   from its left channel, R from its right — Stereo Phase / Spin on the panel): the band filters the left channel, a
//   second svf the right one, reading the band's Type, Stages, Q and Gain and its Frequency moved by R − L in the curve's
//   terms ((f + 10) · 2001^(travel · (R − L)) − 10: where the knob would put it) — its own cost: one svf) and an
//   Envelope Follower module on In (its Attack / Release, its sidechain picker); LFO Amount (0 … 100 %) and Env Amount
//   (−100 … 100 %) are off at zero — at 0 their path is not compiled. Panel (BR21.E, 240 wide): the band's curve, its types
//   as icons and stages, Frequency, Q, Drive (and Gain), the LFO as a compact section (its shapes, drawing, Rate and LFO
//   Amount; the rest in an "LFO" fold; its own Depth only on its own panel), Env Amount, the follower's Attack, Release
//   and sidechain in an "Envelope" fold. No Morph type: the svf's mode is a
//   const (one mode per instance), so a morph is three bands crossfaded (3× the filter) — Q?-FX.1-a.
inline constexpr double kAutoFilterModTravel = 0.36;
struct AutoPanRoles {
  DeviceId group, mode, amount, invert;
  LfoRoles lfo;
};
BlockSet autoPanBlocks(IdSource& ids, const StockModuleOptions& o = {}, AutoPanRoles* roles = nullptr);
struct AutoFilterRoles {
  DeviceId group, drive, lfoAmount, envAmount, dryWet;
  DeviceId filter, frequency;  // the EQ Band module, its Frequency
  DeviceId envelope;           // the Envelope Follower module
  LfoRoles lfo;
};
BlockSet autoFilterBlocks(IdSource& ids, const StockModuleOptions& o = {}, AutoFilterRoles* roles = nullptr);
// ---- FX.2: Chorus-Ensemble, Phaser-Flanger, EQ Three (docs/plans/LX.md "FX.2") ------------------------------------------
// Chorus-Ensemble: per channel a `delay_cubic` line read at Delay + Amount · 5 ms · (1 + m) / 2 (m the embedded stereo
//   LFO's channel); Mode (a uniform branch: the other modes are not computed) Classic = that tap, Ensemble = the mean of
//   three taps at m, −m and the other channel's m (three phases), Vibrato = the tap alone (Dry/Wet forced to 1);
//   Feedback (off at zero: no loop compiled) feeds the first tap back into its line (Invert: its sign); Width scales the
//   wet's side; a one-stage high pass and Warmth (off at zero: a soft clip and a low pass 20 → 2.5 kHz) on the wet;
//   Dry/Wet a smoothed gain_add. Panel: Chorus (BR21.E) as Auto Filter's, 240 wide; Phaser the LFO's embedded.
// Phaser-Flanger: m = clip(LFO Amount · LFO + Env Amount · Env, −1, 1) per channel (the embedded stereo LFO, an
//   Envelope Follower on the input with its sidechain section); Mode Phaser = (x + allpass chain) / 2, the chain one `svf`
//   of Notches allpass sections (one notch each) at Center · 2^(2m), Q = Spread, Feedback (off at zero) round it through
//   a z⁻¹; Flanger = (x + delay) / 2, the line read at Time · 2^m with Feedback through it; Doubler = the same at 12 ms +
//   Time · (1 + m / 5), no feedback. Safe Bass (a high pass) and Warmth on the wet; Dry/Wet. Its LFO's Stereo Phase is 0
//   by default (BR21.A: one sweep per cycle, as drawn).
// BR21.A: both modules' feedback adds Feedback · 2·tanh(y / 2) (bounded: a fast-swept allpass chain or delay read has a
//   gain above 1, and the linear loop diverged at an audio-rate LFO); Delay (Chorus) and Time (Flanger / Doubler) start at
//   0 ms (Exp0 curves; the line reads its newest frame there).
// EQ Three: the Multiband Split's `crossover` (three bands at FreqLow / FreqHigh, 12 | 24 dB/oct: LR2 | LR4; they sum to
//   an allpass, so all at 0 dB is flat) and Low / Mid / High gains (−70 … +6 dB) with kill switches (gain 0).
BlockSet chorusEnsembleBlocks(IdSource& ids, const StockModuleOptions& o = {});
BlockSet phaserFlangerBlocks(IdSource& ids, const StockModuleOptions& o = {});
BlockSet eqThreeBlocks(IdSource& ids, const StockModuleOptions& o = {});
Panel lfoPanel(const LfoRoles& r);
BlockSet operatorBlocks(IdSource& ids, const StockModuleOptions& o = {});
// The default instrument (an instrument group, its polyphony written out, and its blocks; the group first).
BlockSet defaultInstrumentBlocks(IdSource& ids, const StockModuleOptions& o = {});

// ---- DT.1: the Delay Tap (docs/plans/DT.md, SPEC §15 2026-11-12 "a delay tap meta module") ----------------------
// A group In → delay_fade → Out: the input delayed, nothing else (feedback is a wire from its Out back into its In
// through something that scales: a VCA). Stereo when the input is. Its value blocks (found by role, kDelayRoleSetting):
//   Time   the knob position x through the curve 62.5 ms · (e^(k·x) − 1), k = 2·ln 9 (Exp0: one Exp segment of bend
//          ln 81): 0 at 0, 500 ms at 0.5, 5 s at 1, in SECONDS (dsp::CurveUnit::Seconds: it reads "375 ms" / "1.25 s";
//          a wire adds seconds, the delay atom's own unit)
//   Sync   a stepped index into noteValues() (ascending duration); seconds = beats · 60 / transport.bpm (the block's
//          tempo), at most 5 s
//   Mode   0 = Time (ms), 1 = Sync (♪); stepped, automatable
//   Glide  DT.4: 0 = Repitch (default: every time change glides the read head, a tape bend), 1 = Crossfade (DT.2: a
//          change beyond the octave bound crossfades two heads); stepped, automatable; delay_fade's `crossfade` input
//          (param rate, read per block: no recompile)
// The delay = lerp(Time, Sync seconds, Mode) → delay_fade's time (max 5 s: its ring sized and allocated off-thread by
// the scheduler; per-voice lanes inside instrument groups). The read is ≥ 1 sample (DT.2: linear in [1, 2)). The
// note value's beats are arithmetic on the index, and Mode a lerp, not muxes: a stepped block reaching a mux index
// would lower as a literal choice (lower.h "Structural value blocks"), so a sync step or a mode switch would recompile
// the unit (and a compile per step of a sync drag). As written all three are runtime params. DT.2: delay_fade moves
// its read head itself (its time is not param-ramped): a change it can glide within an octave of pitch over
// kDelayTapFadeSeconds (automation, drags, tempo drift) glides; a larger one (a mode switch, a sync step, a click that
// jumps the slider) crossfades the old and the new time, equal power over the same 30 ms (pq/dsp/atoms.h
// "delay_fade"). An audio-rate wire into Time is followed sample by sample (a step beyond the octave bound fades).
// DT.4: that is Glide's Crossfade; its default, Repitch, glides every change instead (pq/dsp/atoms.h "delay_fade").
// Its panel: one `temposlider` element (the reusable tempo-marked slider, pq/views/panel) bound to Time, Sync, Mode
// and Glide.
enum class DelayRole : uint8_t { None = 0, Time, Sync, Mode, Glide };
inline constexpr std::string_view kDelayRoleSetting = "delayRole";
inline constexpr double kDelayTapMaxSeconds = 5.0;
inline constexpr double kDelayTapFadeSeconds = 0.030;  // DT.2: delay_fade's glide / crossfade
// A sync note value: its duration in beats (a quarter = 1 beat; in ticks beats · pq::kPpq), its label (DT.3: the reduced
// fraction of a whole note: "1/4", "3/16" for a dotted eighth, "1/6" for a quarter triplet) and its kind.
enum class NoteValueKind : uint8_t { Straight, Dotted, Triplet };
struct NoteValue {
  double beats = 1.0;
  std::string_view label;
  NoteValueKind kind = NoteValueKind::Straight;
};
// 1/64 … 1/1, straight, dotted and triplet: 21 values in ascending duration.
std::span<const NoteValue> noteValues() noexcept;
inline constexpr uint32_t kNoteValueQuarter = 13;  // noteValues()[13] is 1/4
// noteValues()[index] (clamped) in seconds at `bpm`, at most kDelayTapMaxSeconds.
double noteValueSeconds(uint32_t index, double bpm) noexcept;
dsp::Curve delayTimeCurve();
DelayRole delayRole(const Device& d) noexcept;
struct DelayTapRoles {
  DeviceId group, time, sync, mode, delay, glide;
};
struct DelayTapOptions {
  DeviceId id;       // the group's (invalid: a fresh one)
  DeviceId inGroup;  // the group it sits in, or none
  std::string name;  // "" = "Delay Tap"
  double time = 0.5;                       // the Time knob position (0.5: 500 ms)
  uint32_t sync = kNoteValueQuarter;       // the Sync index
  uint32_t mode = 0;                       // 0 Time, 1 Sync
  uint32_t glide = 0;                      // DT.4: 0 Repitch, 1 Crossfade
  bool active = true;
};
BlockSet delayTapBlocks(IdSource& ids, const DelayTapOptions& o = {}, DelayTapRoles* roles = nullptr);

}  // namespace pq::doc
