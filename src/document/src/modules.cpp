// GU.4: the built-in modules (group presets): pq/document/modules.h.
#include "pq/document/lanes.h"
#include "pq/document/modules.h"
#include "pq/document/modules_dynamics.h"
#include "pq/document/modules_effects.h"
#include "pq/document/modules_eq.h"
#include "pq/document/modules_imager.h"
#include "pq/document/modules_instruments.h"
#include "pq/document/modules_lanes.h"
#include "pq/document/modules_math.h"
#include "pq/document/modules_reverb.h"
#include "pq/document/item_strip.h"
#include "pq/dsp/crossover.h"
#include "pq/dsp/transient.h"
#include "pq/document/math_plot.h"

#include <deque>
#include <algorithm>
#include <filesystem>
#include <array>
#include <bit>
#include <cassert>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <numbers>
#include <string>
#include <tuple>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "pq/document/meta.h"
#include "pq/document/panel.h"
#include "pq/document/racks.h"
#include "pq/document/scan_count.h"
#include "pq/dsp/svf_design.h"
#include "pq/meta/convolver.h"
#include "pq/meta/imager.h"
#include "pq/meta/noise.h"
#include "pq/meta/registry.h"
#include "pq/meta/user_defaults.h"
#include "pq/meta/wavetable.h"

namespace pq::doc {

namespace {

constexpr std::array<ModuleInfo, 51> kModules = {{
    {ModuleKind::PhaseAccumulator, "phase_acc", "Phase Accumulator",
     "A phase ramp 0 … 1 at its frequency (plus the note's Hz in an instrument group), transposed by its pitch, offset by "
     "its phase, scaled by its amplitude: hz + freq → × 2^(pitch/1200) → phasor → + phase → frac → × amp. Feed it into a "
     "Wavetable, or use it as a slow modulation source."},
    {ModuleKind::Vca, "vca", "VCA",
     "One input, one output, one knob: out = in × value. The knob's curve is the VCA's law: fine between −1 and +1 in "
     "the middle of its travel, logarithmic out to ±20000 (edit it with the curve editor)."},
    {ModuleKind::Wavetable, "wavetable", "Wavetable",
     "A wavetable oscillator read by its phase input (feed it a Phase Accumulator): keyframes drawn or built from "
     "harmonics, blended by the position, shaped by fold, warp and sync. Its engine is a native block; its face is a "
     "panel of the harmonic editor, the table display, the draw tools and knobs."},
    {ModuleKind::Envelope, "envelope", "Envelope",
     "Attack, decay, sustain and release with a curve per segment, multiplying its input (a VCA) or, unwired, the "
     "envelope itself. Drag the breakpoints and bends on its display."},
    {ModuleKind::Oscilloscope, "oscilloscope", "Oscilloscope",
     "Shows the signal passing through it as a scope (fixed, pitch-locked or beat-locked timebase); changes nothing."},
    {ModuleKind::Spectrum, "spectrum", "Spectrum", "Shows the spectrum of the signal passing through it; changes nothing."},
    {ModuleKind::Spectrogram, "spectrogram", "Spectrogram",
     "Shows the signal passing through it as a scrolling spectrogram; changes nothing."},
    // VZ.4: the loudness analysers (pq/meta/loudness.h).
    {ModuleKind::LevelMeter, "level_meter", "Level Meter",
     "L / R peak and RMS bars with peak hold and latched clip lamps (sample peak, dBFS); changes nothing."},
    {ModuleKind::LufsMeter, "lufs_meter", "LUFS Meter",
     "Momentary, short-term and integrated loudness (ITU-R BS.1770-4), LRA, true peak and correlation against a target; "
     "changes nothing."},
    {ModuleKind::LoudnessHistory, "loudness_history", "Loudness History",
     "Momentary, short-term and integrated loudness over time against the target and its tolerance band; changes "
     "nothing."},
    // VZ.5: the stereo analysers (pq/meta/stereo.h).
    {ModuleKind::StereoField, "stereo_field", "Stereo Field",
     "A goniometer (mid up, side across) with the L / R correlation, optionally in three bands; changes nothing."},
    {ModuleKind::StereoImage, "stereo_image", "Stereo Image",
     "Where each frequency sits between left and right and how wide it is (ribbon, glow or heat map); changes nothing."},
    {ModuleKind::PhaseScope, "phase_scope", "Phase Scope",
     "What each frequency gains or loses when the channels are summed to mono; changes nothing."},
    // VZ.6 (pq/meta/band_wave.h).
    {ModuleKind::BandLevels, "band_levels", "Band Levels",
     "The lows, mids and highs (3, 4 or 5 bands) as RMS levels over time; changes nothing."},
    {ModuleKind::Waveform, "waveform", "Waveform",
     "The scrolling peak and RMS envelope (mid / side or L / R), or a loop locked to the beat; changes nothing."},
    // VZ.7: the 3D analysers (pq/meta/view3d.h).
    {ModuleKind::Waterfall, "waterfall", "Waterfall",
     "Frequency x level x time as a lit 3D terrain; drag to orbit, double-click to snap to a view; changes nothing."},
    {ModuleKind::StereoSpectrogram, "stereo_spectrogram", "Stereo Spectrogram",
     "Time x frequency x pan: every partial of both channels as a point in 3D (or the stereo ribbon); changes nothing."},
    {ModuleKind::WavetableSynth, "wavetable_synth", "Wavetable Synth",
     "An instrument built from the modules: Phase Accumulator → Wavetable → Envelope per note, with two LFOs (each a "
     "Phase Accumulator into a Wavetable) on the wavetable position and the pitch. Tabs for the oscillator, the "
     "envelope and each LFO; open it to see and rewire the circuit.",
     true},
    // GU.10: the stock devices, rebuilt as group presets.
    {ModuleKind::Utility, "utility", "Utility",
     "Channel mode, phase invert, width or mid/side balance, mono, balance, gain and mute: one 2 x 2 matrix computed at "
     "param rate, applied through smoothed gains."},
    {ModuleKind::Saturator, "saturator", "Saturator",
     "Drive into one of seven curves (Analog Clip, Soft Sine, Bass Shaper, Medium, Hard, Sinoid Fold, Digital Clip), "
     "output gain, soft clip and dry/wet."},
    {ModuleKind::Lfo, "lfo", "LFO",
     "A low-frequency oscillator (sine, triangle, saws, square), free-running or synced to the song; wire its output (or "
     "drag from its jack) onto any control."},
    {ModuleKind::Operator, "operator", "Operator",
     "Four FM operators (Phase Accumulator, Wavetable, Envelope each), D into C into B into A: an instrument group.",
     true},
    // EQ.3: the filter / EQ (docs/plans/EQ.md).
    {ModuleKind::EqBand, "eq_band", "EQ Band",
     "One filter band: a state-variable filter (bell, cuts, shelves, band pass, notch, all pass) with frequency, Q, gain "
     "and up to 64 stages. Open it to rebuild the circuit; an EQ's chains are made of these."},
    {ModuleKind::Eq, "eq", "EQ",
     "A parametric EQ: bands in series (four to start), stereo, left/right or mid/side with a second chain, and an "
     "output gain."},
    // DT.1 (docs/plans/DT.md).
    {ModuleKind::DelayTap, "delay_tap", "Delay Tap",
     "Delays its input by a time (0 … 5 s, free in ms or synced to a note value at the tempo), nothing else: no dry, no "
     "feedback. Feed its output back into its input through a VCA for echoes."},
    // NZ.1: every kind of randomness (docs/plans/NZ.md).
    {ModuleKind::Noise, "noise", "Noise",
     "Noise and random modulation in one: a value drawn per step at a rate (its top: every sample, plain noise), on the "
     "song's grid, per note or by a clock into its In; coloured (brown, pink, white, blue, violet: a random walk when "
     "slow), sparse (density), stepped, glided (smooth), in a range. On play it repeats every playback."},
    // DY.4: dynamics (docs/plans/DY.md).
    {ModuleKind::Compressor, "compressor", "Compressor",
     "Peak, RMS or downward-expanding gain reduction with a soft knee, attack / release (log or linear envelope, auto "
     "release), lookahead, makeup and dry/wet; its sidechain is a cable from any track (Pre or Post FX) through an EQ "
     "band and a gain. The gain reduction is an output you can cable anywhere."},
    {ModuleKind::Limiter, "limiter", "Limiter",
     "A lookahead brickwall limiter: input gain, a ceiling no sample passes, release (auto: fast after a transient, slow "
     "under sustained limiting), lookahead 1.5 / 3 / 6 ms, stereo linked, left / right or mid / side, and true-peak "
     "detection (the peaks between samples, BS.1770)."},
    // EF.1: the level of a signal as a modulation source (sidechain ducking).
    {ModuleKind::EnvelopeFollower, "envelope_follower", "Envelope Follower",
     "Follows the level of its input, or of a sidechain cable from any track (Pre or Post FX), and gives it as a "
     "modulation source, Env (0 … 1): peak or RMS, gain, attack / release, linear or dB. Cable Env to any knob; a negative "
     "depth on a gain ducks it. Lookahead (1 … 20 ms) delays the audio passing through, so the duck starts before the "
     "kick."},
    // MX.2 (docs/plans/MX.md).
    {ModuleKind::Math, "math", "Math",
     "One typed equation of up to 26 inputs: every letter A–Z it uses is an input jack with a typed value (X, else A, is "
     "the chain input). A * (1 - B) ducks A by an envelope in B; comparisons and logic give a 0 / 1 gate. Functions: sin "
     "cos tan tanh exp log sqrt abs sign floor ceil round frac min max mod pow atan2 hypot avg absdiff clip wrap fold "
     "softclip lerp if db todb. The scope shows the output."},
    // SM.3 (docs/plans/SM.md).
    {ModuleKind::Sampler, "sampler", "Sampler",
     "Plays one sample per note: Classic (looped while held), One-Shot or Slice (a slice per key from C1), at the note's "
     "pitch over the sample's root. A filter, an envelope and an LFO after it; open it to see and rewire the circuit.",
     true},
    // FD.2: lane cables (docs/plans/FD.md).
    {ModuleKind::Lanes, "lanes", "Lanes",
     "Fans a stereo signal out to a lane cable of N lanes (1 to 16): left to the even lanes, right to the odd "
     "ones, a mono signal to all. Every module on a lane cable runs once per lane (one Delay Tap is N delay lines)."},
    {ModuleKind::Merge, "merge", "Merge",
     "Sums a lane cable back to stereo: the even lanes to the left, the odd ones to the right, scaled so N lanes keep "
     "their power. A lane cable into a mixer or into a module that takes a stereo signal is merged like this by itself."},
    {ModuleKind::Unpack, "unpack", "Unpack",
     "Splits a lane cable into its N lanes, one mono output each, to patch them one by one."},
    {ModuleKind::Pack, "lane_pack", "Pack",
     "Joins N mono inputs into one lane cable (each input's first channel is one lane)."},
    // FD.3 (docs/plans/FD.md).
    {ModuleKind::Spread, "spread", "Spread",
     "A source with a different value on each lane of a lane cable, spread between Min and Max: evenly, at random (a "
     "seed) or scattered so that no two lanes are in a simple ratio. Into a Delay Tap's time it gives N delay lengths, "
     "into a phase N phases."},
    // FD.4 (docs/plans/FD.md).
    {ModuleKind::Matrix, "matrix", "Matrix",
     "Mixes the lanes of a lane cable into each other without changing their energy (an orthogonal matrix at every "
     "setting), so a feedback loop through it never gains: Mix 0 keeps the lanes apart, Mix 1 is the Hadamard matrix. "
     "Stages adds short per-lane delays between mixes (Smear): a dense diffuser. Guard is a soft clip that is exactly "
     "linear up to ±1. Open it to see the stages and patch between them. It is not a splitter: a note's pitch through it "
     "is mixed and clipped, not copied — to play a note on N lanes (unison) use Lanes, then spread a control per lane."},
    // FD.6 (docs/plans/FD.md).
    {ModuleKind::Reverb, "reverb", "Reverb",
     "A reverb built from the lane modules: the input is smeared over 8 lanes (a Matrix), which circulate through "
     "delays of scattered lengths, a damping shelf and a second Matrix. Size sets the delay lengths, Decay the time "
     "the tail takes to fall 60 dB, Damp how much faster the highs die, Mod a slow wobble of the delay times. Room, "
     "Hall and Plate are three patches behind the same panel; open the group to see and change the modules."},
    // CV.1 (docs/plans/CV.md).
    {ModuleKind::Convolution, "convolution", "Convolution Reverb",
     "A reverb that plays back a recorded space: the input convolved with an impulse response (a sample, or the "
     "built-in one), with no added latency. Predelay before it, Low Cut, High Cut, Width and Gain on the wet signal, and "
     "an equal-power dry / wet."},
    // SI.1 (docs/plans/SI.md).
    {ModuleKind::StereoImager, "stereo_imager", "Stereo Imager",
     "Shapes the stereo image: Swap exchanges left and right; a pan curve over frequency moves each band between the "
     "sides (an L/R EQ, linear or minimum phase, Scale turns it up, down or around); Wide spreads a mono signal with a "
     "decorrelated copy that cancels in mono; Pan balances the result. Its displays show the output's image and phase."},
    // TD.1 (docs/plans/TD.md).
    {ModuleKind::TransientDetector, "transient_detector", "Transient Detector",
     "Finds the transients of its input (or of a sidechain cable from any track): Out gives a one-sample bang at each "
     "hit, Amount how strongly the signal is attacking (0 … 1, a modulation source). Threshold sets how strong a "
     "transient must be, Retrigger the shortest time between bangs, Focus the frequency it listens around. Lookahead "
     "(up to 10 ms) delays the audio it meets, so the bang lands on the hit. Cable Out into an Envelope's gate in "
     "Trigger mode to play an envelope per hit."},
    // MB.1 (docs/plans/TD.md).
    {ModuleKind::MultibandSplit, "multiband_split", "Multiband Split",
     "Splits its input into 2 to 5 frequency bands, each a stereo output of its own (Low, Mid, High …): cable a band "
     "into any chain to process it alone. The crossovers are Linkwitz-Riley (24 or 12 dB/oct) or one-pole (6 dB/oct) "
     "and phase compensated, so the bands add back up to the input with a flat response. Per band: Gain, Mute and "
     "Solo; Out is the sum of the bands."},
    // MC.1 (modules_eq.h "the Multiband Compressor").
    {ModuleKind::MultibandCompressor, "multiband_compressor", "Multiband Compressor",
     "Multiband dynamics: splits its input into 2 to 5 bands and in each one turns down what is over one threshold and lifts "
     "what is under another, both at once (downward and upward compression, the OTT sound), or expands and gates with the "
     "ratios the other way. Per band: Input, thresholds, ratios, Attack, Release, Gain, Solo and an output of its own; for all "
     "of them Amount, Time, Knee, Peak or RMS and Output. Every band's Dynamics is a module of its own you can open."},
    // DR.1 (docs/plans/DR.md; pq/document/drum_kit.h).
    {ModuleKind::DrumSampler, "drum_sampler", "Drum Sampler",
     "Sixteen pads, each a one-shot Sampler on its own key (C1 up) with volume and pan: drop a sample on a pad, click it "
     "to hear it. A pad has a role (Kick, Snare, Hat …), guessed from the file name, and a choke "
     "group (a closed hat cuts the open hat). Open it: every pad is a rack chain you can rewire.",
     true},
    // FX.1 (docs/plans/LX.md "FX.1"): Live's modulation effects, each with the LFO inside.
    {ModuleKind::AutoPan, "auto_pan", "Auto Pan",
     "Pans or tremolos the sound with an LFO inside (every LFO control: shape, rate in Hz or note values, phase, jitter, "
     "smooth, hold, retrigger): Amount, Invert, and the right channel's Stereo Phase and Spin."},
    {ModuleKind::AutoFilter, "auto_filter", "Auto Filter",
     "A filter (an EQ Band: low / high / band pass, notch, shelves, its curve) swept by an LFO and an envelope of the input "
     "(or a sidechain from another track), with drive and dry/wet. The LFO's and the Envelope Follower's own controls are "
     "on its panel."},
    // FX.2 (docs/plans/LX.md "FX.2"): Live's Chorus-Ensemble, Phaser-Flanger and EQ Three.
    {ModuleKind::ChorusEnsemble, "chorus", "Chorus-Ensemble",
     "Chorus (Classic), a three-voice Ensemble or Vibrato from modulated short delays, the LFO inside: Amount, Delay, "
     "Feedback (and Invert), Width, a high pass and Warmth on the wet (dry / wet: the strip's Mix)."},
    {ModuleKind::PhaserFlanger, "phaser", "Phaser-Flanger",
     "A phaser (1 … 12 notches swept round Center), a flanger or a doubler (a swept short delay), moved by the LFO inside "
     "and an envelope of the input: Spread, Time, Feedback (and Invert), Safe Bass, Warmth."},
    {ModuleKind::EqThree, "eq_three", "EQ Three",
     "A DJ-style three-band EQ: Low, Mid and High from -70 to +6 dB, each with a kill switch, the two crossover "
     "frequencies and a 12 or 24 dB/oct slope. Flat at 0 dB."},
    {ModuleKind::Tuner, "tuner", "Tuner",
     "Names the pitch passing through it as the nearest note of the track's tuning, with the cents off it, the Hz and "
     "a short pitch history; changes nothing."},
    // From here on: not offered (kShelvedModules of them).
    // DR.4 (docs/plans/DR.md "DR.4").
    {ModuleKind::DrumMachine, "drum_machine", "Drum Machine",
     "A Drum Sequencer in front of a Drum Sampler whose pads already have roles (Kick, Snare, Hat, Open Hat, three "
     "Toms, Crash, Ride, Bell, two Percs, Shaker): drop samples on the pads and hold a note: the sequencer plays the "
     "kit in the rhythm of the track's groove.",
     true, "drum_sequencer"},
}};
constexpr size_t kShelvedModules = 1;  // the table's last ones (pq/views/shelved.h drumMachine)

struct Builder {
  IdSource& ids;
  BlockSet set;
  DeviceId group;
  DeviceId add(std::string patch, std::string name, DeviceId id = {}) {
    if (!id.valid()) id = ids.device();
    auto d = std::make_shared<Device>(*makeDevice(id, std::move(patch), DeviceKind::AudioEffect));
    d->name = std::move(name);
    d->group = group;
    set.devices.push_back(std::move(d));
    return id;
  }
  DeviceId value(std::string name, const dsp::Curve& c, double position) {
    const DeviceId id = add(std::string(kValueDevice), std::move(name));
    auto d = std::make_shared<Device>(*set.devices.back());
    d->params = {DeviceValue{std::string(kValueParam), std::clamp(position, 0.0, 1.0)}};
    d->defaultPosition = d->params.front().value;  // TX.reset-default: the module's default
    d->curves = {ControlCurve{std::string(kValueParam), c}};
    set.devices.back() = std::move(d);
    return id;
  }
  DeviceId atom(std::string_view atomName, std::string name) {
    return add(std::string(kAtomDevicePrefix) + std::string(atomName), std::move(name));
  }
  void wire(DeviceId from, std::string_view port, DeviceId to, std::string_view param) {
    Wire w;
    w.id = ids.wire();
    w.from = from;
    w.port = std::string(port);
    w.to = to;
    w.param = std::string(param);
    w.law = WireLaw::Raw;
    set.wires.push_back(std::move(w));
  }
};

DevicePtr groupDevice(DeviceId id, DeviceId inGroup, std::string name, bool active, Panel panel) {
  auto g = std::make_shared<Device>(*makeGroup(id));
  g->name = std::move(name);
  g->group = inGroup;
  g->active = active;
  g->panel = std::make_shared<const Panel>(std::move(panel));
  return g;
}

// FD.5 (lanes.h kStereoInputSetting): `g` declared a module whose input is a left / right pair (a linked detector).
DevicePtr stereoInput(DevicePtr g) {
  auto c = std::make_shared<Device>(*g);
  c->settings.push_back(DeviceValue{std::string(kStereoInputSetting), 1.0});
  std::sort(c->settings.begin(), c->settings.end(), [](const DeviceValue& x, const DeviceValue& y) { return x.name < y.name; });
  return c;
}

// RD.1 (model.h Device::module): `s`'s group — its first device, every builder's — stamped with its definition's key.
BlockSet stamped(BlockSet s, std::string_view key) {
  if (!s.devices.empty() && isGroupDevice(*s.devices.front())) {
    auto g = std::make_shared<Device>(*s.devices.front());
    g->module = std::string(key);
    s.devices.front() = std::move(g);
  }
  return s;
}
std::string_view keyOf(ModuleKind k) noexcept {
  for (const ModuleInfo& m : kModules)
    if (m.kind == k) return m.key;
  return {};
}
BlockSet stamped(BlockSet s, ModuleKind k) { return stamped(std::move(s), keyOf(k)); }
ModuleKind laneModuleKind(LaneModule k) noexcept {
  switch (k) {
    case LaneModule::Merge: return ModuleKind::Merge;
    case LaneModule::Unpack: return ModuleKind::Unpack;
    case LaneModule::Pack: return ModuleKind::Pack;
    default: return ModuleKind::Lanes;
  }
}

PanelElement element(uint32_t id, const char* kind, float x, float y, float w, float h, Binding b) {
  PanelElement e;
  e.id = id;
  e.kind = kind;
  e.x = x, e.y = y, e.w = w, e.h = h;
  e.bindings = {std::move(b)};
  return e;
}

dsp::Curve withUnit(dsp::Curve c, dsp::CurveUnit u) {
  c.unit = u;
  return c;
}


}  // namespace

std::span<const ModuleInfo> moduleInfos() noexcept { return std::span<const ModuleInfo>(kModules).first(kModules.size() - kShelvedModules); }
std::span<const ModuleInfo> shelvedModuleInfos() noexcept { return std::span<const ModuleInfo>(kModules).last(kShelvedModules); }

const ModuleInfo* findModule(std::string_view key) noexcept {
  for (const ModuleInfo& m : kModules)
    if (m.key == key || m.name == key) return &m;
  return nullptr;
}

dsp::Curve phaseAccumulatorCurve(std::string_view control) {
  // The old Phase accumulator meta module's declared curves, written out.
  if (control == kPaFrequency) {
    dsp::Curve c = withUnit(dsp::curvePreset(dsp::CurvePreset::Exp0, 0.0, 20000.0, 14.0), dsp::CurveUnit::Hz);
    c.mode = dsp::CurveMode::Signed;
    return c;
  }
  if (control == kPaPhase) {
    dsp::Curve c = dsp::curvePreset(dsp::CurvePreset::Linear, 0.0, 1.0);
    c.mode = dsp::CurveMode::Wrap;
    return c;
  }
  if (control == kPaAmplitude) {
    // TX.detent: ×1 at the centre of the travel, a detent: 0 … 1 over the first half, 1 … 4 over the second, both
    // straight (a piecewise-linear curve: a wire still adds in amplitude). The point's value is exactly 1 (0.25 · 4).
    dsp::Curve c = dsp::curvePreset(dsp::CurvePreset::Linear, 0.0, 4.0);
    c.segments = 2;
    c.points[0] = {0.0, 0.0};
    c.points[1] = {0.5, 0.25, true};
    c.points[2] = {1.0, 1.0};
    c.shapes[0] = c.shapes[1] = {dsp::CurveShape::Linear, 0.0};
    c.preset = dsp::CurvePreset::Custom;
    return c;
  }
  if (control == kPaPitch) {
    // GU.5b: the old face's pitch arc scale — ±12 semitones over the middle half of the travel, the rest of ±96
    // semitones (±8 octaves) over the outer quarters (straight segments: a wire still adds in cents). The points hold
    // shares of the ±9600 range: ∓1200 cents = 0.5 ∓ 1200 / 19200.
    dsp::Curve c = withUnit(dsp::curvePreset(dsp::CurvePreset::Linear, -9600.0, 9600.0), dsp::CurveUnit::Cents);
    c.segments = 3;
    c.points[0] = {0.0, 0.0};
    c.points[1] = {0.25, 0.4375};
    c.points[2] = {0.75, 0.5625};
    c.points[3] = {1.0, 1.0};
    c.shapes[0] = c.shapes[1] = c.shapes[2] = {dsp::CurveShape::Linear, 0.0};
    c.preset = dsp::CurvePreset::Custom;
    (void)dsp::setCurveDetent(c, 0.5);  // TX.detent: 0 cents (the middle segment split there: still straight)
    return c;
  }
  return dsp::curvePreset(dsp::CurvePreset::Linear, 1.0, 1.0);  // kPaReference: a constant 1
}

BlockSet phaseAccumulatorBlocks(IdSource& ids, const PhaseAccumulatorOptions& o, PhaseAccumulatorRoles* roles) {
  PhaseAccumulatorRoles r;
  r.group = o.id.valid() ? o.id : ids.device();
  Builder b{ids, {}, r.group};
  r.freq = b.value(std::string(kPaFrequency), o.freqCurve.value_or(phaseAccumulatorCurve(kPaFrequency)), o.freq);
  r.phase = b.value(std::string(kPaPhase), o.phaseCurve.value_or(phaseAccumulatorCurve(kPaPhase)), o.phase);
  r.amp = b.value(std::string(kPaAmplitude), o.ampCurve.value_or(phaseAccumulatorCurve(kPaAmplitude)), o.amp);
  r.pitch = b.value(std::string(kPaPitch), o.pitchCurve.value_or(phaseAccumulatorCurve(kPaPitch)), o.pitch);
  r.ref = b.value(std::string(kPaReference), phaseAccumulatorCurve(kPaReference), 1.0);
  // The meta module's expansion, atom for atom and operand for operand (its renders: diff 0).
  r.sum = b.atom("add", "hz + freq");
  r.ratio = b.atom("cents_to_hz", "2^(pitch/1200)");
  r.pitched = b.atom("mul", "× ratio");
  r.phasor = b.atom("phasor", "phasor");
  r.addPhase = b.atom("add", "+ phase");
  r.frac = b.atom("frac", "frac");
  r.out = b.atom("mul", "× amp");
  const std::string y(kValueOutput);
  if (o.feed == PhaseAccumulatorOptions::Feed::Hz) b.wire(r.group, kGroupInPort, r.sum, "a");
  b.wire(r.freq, y, r.sum, "b");
  b.wire(r.pitch, y, r.ratio, "cents");
  b.wire(r.ref, y, r.ratio, "ref");
  b.wire(r.sum, "out", r.pitched, "a");
  b.wire(r.ratio, "out", r.pitched, "b");
  b.wire(r.pitched, "out", r.phasor, "hz");
  b.wire(r.phasor, "out", r.addPhase, "a");
  b.wire(r.phase, y, r.addPhase, "b");
  b.wire(r.addPhase, "out", r.frac, "x");
  b.wire(r.amp, y, r.out, "a");
  b.wire(r.frac, "out", r.out, "b");
  b.wire(r.out, "out", r.group, kGroupOutPort);
  // The panel (GU.5b: the old face, element for element): the body circle, the four controls as arcs round it —
  // Frequency up the left side, Amplitude over the top, Pitch down the right (0 cents at 3 o'clock), Phase along the
  // bottom — and the phase orbit in the middle (its hub lit by the amplitude; voices on it where the output is tapped).
  Panel panel;
  panel.width = 120.0f;
  panel.height = 120.0f;
  const std::string vp(kValueParam);
  PanelElement body = element(1, "shape", 12, 16, 96, 96, {});
  body.bindings.clear();
  body.setField(styleText("shape", "circle"));
  body.setField(styleText("fill", "body"));
  body.setField(styleText("stroke", "frame"));
  body.setField(styleNumber("thickness", 1.25));
  auto arc = [&](uint32_t id, DeviceId block, double start, double sweep, double from, double to, const char* drag) {
    PanelElement e = element(id, "arc", 0, 0, 120, 120, controlBinding(block, vp));
    e.setField(styleNumber("start", start));
    e.setField(styleNumber("sweep", sweep));
    e.setField(styleNumber("hitFrom", from));
    e.setField(styleNumber("hitTo", to));
    e.setField(styleText("drag", drag));
    return e;
  };
  PanelElement f = arc(2, r.freq, 150.0, 90.0, 140.0, 246.0, "vertical");
  f.setField(styleText("ticks", "100|1000|10000"));
  PanelElement a = arc(3, r.amp, 252.0, 40.0, 246.0, 299.0, "diagonal");
  a.setField(styleText("ticks", "1|2|3"));
  PanelElement p = arc(4, r.pitch, 36.0, -72.0, 315.0, 43.0, "vertical");
  p.setField(styleNumber("origin", 0.5));
  p.setField(styleText("ticks", "-7200|-4800|-2400|-1200|0|1200|2400|4800|7200"));  // 0, ±1, ±2, ±4, ±6 octaves
  {
    std::string minor;
    for (int st = -11; st <= 11; ++st)
      if (st != 0) minor += (minor.empty() ? "" : "|") + std::to_string(100 * st);
    p.setField(styleText("minor", minor));
  }
  p.setField(styleNumber("dragPx", 300.0));
  p.setField(styleText("zoom", "1200|100"));  // BR22.E: ±12 and ±1 semitones, by the button at its lower end
  p.setField(styleText("readout", "corner"));
  PanelElement ph = arc(5, r.phase, 130.0, -80.0, 43.0, 140.0, "horizontal");
  ph.setField(styleText("ticks", "0.25|0.5|0.75"));
  // (GU.7: the orbit shows the phase each voice reads — frac's output, what the old module tapped — through the tap
  // the lowering puts on it while the orbit is placed.)
  PanelElement orbit = element(6, "orbit", 0, 0, 120, 120, signalBinding(r.frac, "out"));
  orbit.bindings.push_back(controlBinding(r.amp, vp));
  panel.elements = {std::move(body), std::move(f), std::move(a), std::move(p), std::move(ph), std::move(orbit)};
  BlockSet out;
  out.devices.push_back(groupDevice(r.group, o.inGroup, o.name.empty() ? std::string("Phase Accumulator") : o.name, o.active, std::move(panel)));
  for (DevicePtr& d : b.set.devices) out.devices.push_back(std::move(d));
  out.wires = std::move(b.set.wires);
  std::sort(out.wires.begin(), out.wires.end(), [](const Wire& x, const Wire& y) { return x.id < y.id; });
  if (roles != nullptr) *roles = r;
  return stamped(std::move(out), ModuleKind::PhaseAccumulator);
}

dsp::Curve vcaCurve(double min, double max, double zone) { return dsp::curvePreset(dsp::CurvePreset::Vca, min, max, zone); }

BlockSet vcaBlocks(IdSource& ids, const VcaOptions& o, VcaRoles* roles) {
  VcaRoles r;
  r.group = o.id.valid() ? o.id : ids.device();
  Builder b{ids, {}, r.group};
  r.value = b.value(std::string(kVcaValueName), o.curve.value_or(vcaCurve()), o.value);
  r.mul = b.atom("mul", "×");
  if (o.plugged) b.wire(r.group, kGroupInPort, r.mul, "a");
  b.wire(r.value, kValueOutput, r.mul, "b");
  b.wire(r.mul, "out", r.group, kGroupOutPort);
  // VC.1 (modules.h "DC IN"): the constant 1, the normal of the multiplier's signal input; switched off until wanted.
  r.dc = b.value(std::string(kVcaDcName), dsp::curvePreset(dsp::CurvePreset::Linear, 1.0, 1.0), 1.0);
  if (!o.dcIn) {
    auto d = std::make_shared<Device>(*b.set.devices.back());
    d->active = false;
    b.set.devices.back() = std::move(d);
  }
  b.wire(r.dc, kValueOutput, r.mul, "a");
  b.set.wires.back().normal = true;
  // The panel (GU.5b: the old face): the dial — a round 360° knob with its value inside, the curve's points as markers
  // on its track (±1, ±10, ±100: dragging one edits the curve) and its range and curve in a popup under the chevron.
  Panel panel;
  panel.width = 120.0f;
  panel.height = 120.0f;
  panel.elements = {element(1, "dial", 0, 0, 120, 120, controlBinding(r.value, std::string(kValueParam)))};
  {  // VC.1: the DC toggle inside the dial's disc, under its chevron (the dial stays the first element: the round shape)
    PanelElement dc = element(kVcaDcElement, "toggle", 49, 90, 22, 11, activeBinding(r.dc));
    dc.setField(styleText("look", "button"));
    dc.setField(styleText("text", "DC"));
    panel.elements.push_back(std::move(dc));
  }
  BlockSet out;
  out.devices.push_back(groupDevice(r.group, o.inGroup, o.name.empty() ? std::string("VCA") : o.name, o.active, std::move(panel)));
  for (DevicePtr& d : b.set.devices) out.devices.push_back(std::move(d));
  out.wires = std::move(b.set.wires);
  std::sort(out.wires.begin(), out.wires.end(), [](const Wire& x, const Wire& y) { return x.id < y.id; });
  if (roles != nullptr) *roles = r;
  return stamped(std::move(out), ModuleKind::Vca);
}

// ---- GU.7: engine modules -----------------------------------------------------------------------------------------

std::string_view moduleEngineType(ModuleKind k) noexcept {
  switch (k) {
    case ModuleKind::Wavetable: return "wavetable";
    case ModuleKind::Envelope: return "envelope";
    case ModuleKind::Oscilloscope: return "oscilloscope";
    case ModuleKind::Spectrum: return "spectrum";
    case ModuleKind::Spectrogram: return "spectrogram";
    case ModuleKind::Noise: return "noise";
    case ModuleKind::LevelMeter: return "level_meter";
    case ModuleKind::LufsMeter: return "lufs_meter";
    case ModuleKind::LoudnessHistory: return "loudness_history";
    case ModuleKind::StereoField: return "stereo_field";
    case ModuleKind::StereoImage: return "stereo_image";
    case ModuleKind::PhaseScope: return "phase_scope";
    case ModuleKind::BandLevels: return "band_levels";
    case ModuleKind::Waveform: return "waveform";
    case ModuleKind::Waterfall: return "waterfall";
    case ModuleKind::StereoSpectrogram: return "stereo_spectrogram";
    case ModuleKind::Tuner: return "tuner";  // FX.3
    case ModuleKind::PhaseAccumulator:
    case ModuleKind::Vca:
    case ModuleKind::WavetableSynth:
    case ModuleKind::Utility:
    case ModuleKind::Saturator:
    case ModuleKind::Lfo:
    case ModuleKind::Operator:
    case ModuleKind::EqBand:
    case ModuleKind::Eq:
    case ModuleKind::DelayTap:
    case ModuleKind::Compressor:
    case ModuleKind::Limiter:
    case ModuleKind::EnvelopeFollower:
    case ModuleKind::Math:
    case ModuleKind::Sampler:
    case ModuleKind::Lanes:
    case ModuleKind::Merge:
    case ModuleKind::Unpack:
    case ModuleKind::Pack:
    case ModuleKind::Spread:
    case ModuleKind::Matrix:
    case ModuleKind::Reverb:
    case ModuleKind::Convolution:
    case ModuleKind::StereoImager:
    case ModuleKind::TransientDetector:
    case ModuleKind::MultibandSplit:
    case ModuleKind::MultibandCompressor:
    case ModuleKind::DrumSampler:
    case ModuleKind::DrumMachine:
    case ModuleKind::AutoPan:
    case ModuleKind::AutoFilter:
    case ModuleKind::ChorusEnsemble:
    case ModuleKind::PhaserFlanger:
    case ModuleKind::EqThree: break;
  }
  return {};
}

const ModuleInfo* moduleOfEngine(std::string_view typeId) noexcept {
  if (typeId.empty()) return nullptr;
  for (const ModuleInfo& m : kModules)
    if (moduleEngineType(m.kind) == typeId) return &m;
  // SMU: the Sampler is a group of its own around `meta:sampler` (samplerBlocks), not an engine module, but it is that
  // engine's module all the same: the catalogues offer it in the engine's place (one Sampler).
  if (typeId == "sampler") return findModule("sampler");
  return nullptr;
}

namespace {

// A generic element drawn as the old face's control: no label, no readout.
PanelElement plainControl(uint32_t id, const char* kind, float x, float y, float w, float h, DeviceId engine, const char* param) {
  PanelElement e = element(id, kind, x, y, w, h, controlBinding(engine, param));
  e.setField(styleText("label", "-"));
  e.setField(styleText("readout", "none"));
  return e;
}
// The bottom element giving the panel the old face's corner (the views: a "shape" with plate 1 is the plate's outline).
PanelElement plate(float w, float h, double radius) {
  PanelElement e = element(1, "shape", 0, 0, w, h, {});
  e.bindings.clear();
  e.setField(styleNumber("plate", 1.0));
  e.setField(styleText("fill", "none"));
  e.setField(styleText("stroke", "none"));
  e.setField(styleNumber("radius", radius));
  return e;
}

}  // namespace

Panel enginePanel(ModuleKind k, DeviceId engine) {
  Panel p;
  const Binding data = dataBinding(engine);
  auto rich = [&](uint32_t id, const char* kind, float x, float y, float w, float h) { return element(id, kind, x, y, w, h, data); };
  switch (k) {
    case ModuleKind::Wavetable: {  // the old face: 204 × 286 (views wavetable_face.cpp; WT.6: + the second knob row)
      p.width = 204.0f;
      p.height = 286.0f;
      p.elements.push_back(plate(p.width, p.height, 12.0));
      p.elements.push_back(rich(2, "drawtools", 8, 13, 188, 21));
      p.elements.push_back(rich(3, "harmonics", 10, 34, 184, 42));
      p.elements.push_back(rich(4, "wavetable", 8, 76, 192, 100));
      PanelElement phase = plainControl(5, "slider", 12, 176, 154, 12, engine, "phase");
      phase.setField(styleText("orientation", "horizontal"));
      p.elements.push_back(std::move(phase));
      constexpr float kKnobX[3] = {38.0f, 89.0f, 140.0f};
      constexpr const char* kKnobs[3] = {"fold", "warp", "sync"};
      for (uint32_t i = 0; i < 3; ++i) {
        PanelElement kn = plainControl(6 + i, "knob", kKnobX[i] - 17.75f, 212.0f - 17.75f, 35.5f, 35.5f, engine, kKnobs[i]);
        kn.setField(styleNumber("track", 3.5));
        p.elements.push_back(std::move(kn));
      }
      p.elements.push_back(rich(9, "warpmode", 20, 225, 136, 16));
      p.elements.push_back(rich(10, "wtbuttons", 158, 194, 44, 33));  // WT.4: Print, oversampling
      // WT.6: the second knob row, pd / drive / bias (the shapers: plain controls as fold / warp / sync are, so they take
      // cables and show their rings alike), a caption under each.
      constexpr const char* kShapers[3] = {"pd", "drive", "bias"};
      for (uint32_t i = 0; i < 3; ++i) {
        PanelElement kn = plainControl(11 + i, "knob", kKnobX[i] - 17.75f, 256.0f - 17.75f, 35.5f, 35.5f, engine, kShapers[i]);
        kn.setField(styleNumber("track", 3.5));
        p.elements.push_back(std::move(kn));
        PanelElement cap = element(14 + i, "label", kKnobX[i] - 20.0f, 271.5f, 40.0f, 10.0f, {});
        cap.bindings.clear();
        cap.setField(styleText("text", kShapers[i]));
        p.elements.push_back(std::move(cap));
      }
      break;
    }
    case ModuleKind::Envelope: {  // 208 × 208 (views envelope_face.cpp; TD.2: + the Mode chips under the shape; EV.1:
                                  // + the A · D · S · R knobs)
      p.width = 208.0f;
      p.height = 208.0f;
      p.elements.push_back(plate(p.width, p.height, 12.0));
      p.elements.push_back(rich(2, "envelope", 6, 6, 178, 116));
      PanelElement amt = plainControl(3, "slider", 184, 12, 16, 104, engine, "amount");
      amt.setField(styleText("orientation", "vertical"));
      p.elements.push_back(std::move(amt));
      // TD.2: Mode Gate | Trigger (the engine's setting: Trigger plays a one-shot per rising edge of the gate).
      PanelElement mode = element(4, "tabs", 6, 124, 178, 16, settingBinding(engine, "mode"));
      mode.setField(styleText("items", "Gate|Trigger"));
      p.elements.push_back(std::move(mode));
      // EV.1: Attack · Decay · Sustain · Release as knobs under the chips, each with its value underneath (the knob
      // element's name and readout: fine drags, typed values, a cable dropped on one wires that param, its ring and
      // depth arcs as every knob's). They are the params the shape's breakpoints move: either moves both.
      constexpr const char* kStages[4] = {"attack", "decay", "sustain", "release"};
      for (uint32_t i = 0; i < 4; ++i)
        p.elements.push_back(element(5 + i, "knob", 6.0f + 49.0f * static_cast<float>(i), 144.0f, 49.0f, 58.0f,
                                     controlBinding(engine, kStages[i])));
      break;
    }
    case ModuleKind::Oscilloscope:
    case ModuleKind::Spectrum:
    case ModuleKind::Spectrogram: {  // the display fills the panel (260 × 160, 240 × 150, 300 × 170)
      const char* kind = k == ModuleKind::Oscilloscope ? "scope" : k == ModuleKind::Spectrum ? "spectrum" : "spectrogram";
      p.width = k == ModuleKind::Oscilloscope ? 260.0f : k == ModuleKind::Spectrum ? 240.0f : 300.0f;
      p.height = k == ModuleKind::Oscilloscope ? 160.0f : k == ModuleKind::Spectrum ? 150.0f : 170.0f;
      p.elements.push_back(plate(p.width, p.height, 10.0));
      p.elements.push_back(rich(2, kind, 0, 0, p.width, p.height));
      break;
    }
    case ModuleKind::Noise: {  // NZ.1: 236 × 248 — the display, the clock / distribution chips, eight knobs, the
                               // restart / voices chips (pq/document/modules.h "Noise")
      p.width = 236.0f;
      p.height = 248.0f;
      p.elements.push_back(plate(p.width, p.height, 10.0));
      p.elements.push_back(rich(2, "noise", 8, 8, 220, 44));
      auto caption = [&](uint32_t id, float x, float y, float w, const char* text) {
        PanelElement e = element(id, "label", x, y, w, 10, {});
        e.bindings.clear();
        e.setField(styleText("text", text));
        e.setField(styleText("align", "left"));
        p.elements.push_back(std::move(e));
      };
      auto chips = [&](uint32_t id, float x, float y, float w, const char* setting, const char* items) {
        PanelElement e = element(id, "tabs", x, y, w, 16, settingBinding(engine, setting));
        e.setField(styleText("items", items));
        p.elements.push_back(std::move(e));
      };
      auto knob = [&](uint32_t id, float x, float y, const char* param) {
        p.elements.push_back(element(id, "knob", x, y, 52, 58, controlBinding(engine, param)));
      };
      caption(3, 8, 56, 112, "Clock");
      chips(4, 8, 68, 112, "clock", "Rate|Sync|Note");
      caption(5, 124, 56, 104, "Distribution");
      chips(6, 124, 68, 104, "dist", "Uniform|Gauss");
      PanelElement rate = element(7, "knob", 8, 90, 52, 58, controlBinding(engine, "rate"));
      rate.when = Visibility{4, {0.0}};  // Rate clock
      p.elements.push_back(std::move(rate));
      PanelElement sync = element(8, "menu", 8, 112, 52, 18, controlBinding(engine, "sync"));  // Sync clock: a note value
      sync.setField(styleText("items", meta::kNoiseSyncItems));
      sync.when = Visibility{4, {1.0}};
      p.elements.push_back(std::move(sync));
      caption(20, 8, 98, 52, "Sync");  // above the menu, where the Rate knob's name is
      p.elements.back().setField(styleText("align", "centre"));
      p.elements.back().setField(styleNumber("size", 7.5));  // a knob's name's size
      p.elements.back().when = Visibility{4, {1.0}};
      knob(9, 64, 90, "smooth");
      knob(10, 120, 90, "colour");
      knob(11, 176, 90, "density");
      knob(12, 8, 150, "steps");
      knob(13, 64, 150, "min");
      knob(14, 120, 150, "max");
      knob(15, 176, 150, "seed");
      caption(16, 8, 212, 120, "Restart");
      chips(17, 8, 224, 120, "restart", "Play|Free|Note");
      caption(18, 132, 212, 96, "Voices");
      chips(19, 132, 224, 96, "voices", "Voice|Shared");
      break;
    }
    case ModuleKind::LevelMeter:
    case ModuleKind::LufsMeter:
    case ModuleKind::LoudnessHistory: {  // VZ.4: the display fills the panel (100 × 160, 200 × 160, 300 × 160)
      const char* kind = k == ModuleKind::LevelMeter ? "levelmeter" : k == ModuleKind::LufsMeter ? "lufsmeter" : "loudnesshistory";
      p.width = k == ModuleKind::LevelMeter ? 100.0f : k == ModuleKind::LufsMeter ? 200.0f : 300.0f;
      p.height = 160.0f;
      p.elements.push_back(plate(p.width, p.height, 10.0));
      p.elements.push_back(rich(2, kind, 0, 0, p.width, p.height));
      break;
    }
    case ModuleKind::StereoField:
    case ModuleKind::StereoImage:
    case ModuleKind::PhaseScope: {  // VZ.5: the display fills the panel (180 × 170, 220 × 170, 280 × 150)
      const char* kind = k == ModuleKind::StereoField ? "stereofield" : k == ModuleKind::StereoImage ? "stereoimage" : "phasescope";
      p.width = k == ModuleKind::StereoField ? 180.0f : k == ModuleKind::StereoImage ? 220.0f : 280.0f;
      p.height = k == ModuleKind::PhaseScope ? 150.0f : 170.0f;
      p.elements.push_back(plate(p.width, p.height, 10.0));
      p.elements.push_back(rich(2, kind, 0, 0, p.width, p.height));
      break;
    }
    case ModuleKind::BandLevels:
    case ModuleKind::Waveform: {  // VZ.6: the display fills the panel (300 × 160)
      p.width = 300.0f;
      p.height = 160.0f;
      p.elements.push_back(plate(p.width, p.height, 10.0));
      p.elements.push_back(rich(2, k == ModuleKind::BandLevels ? "bandlevels" : "waveform", 0, 0, p.width, p.height));
      break;
    }
    case ModuleKind::Tuner: {  // FX.3: the display fills the panel (240 x 150)
      p.width = 240.0f;
      p.height = 150.0f;
      p.elements.push_back(plate(p.width, p.height, 10.0));
      p.elements.push_back(rich(2, "tuner", 0, 0, p.width, p.height));
      break;
    }
    case ModuleKind::Waterfall:
    case ModuleKind::StereoSpectrogram: {  // VZ.7: the display fills the panel (320 x 190, 300 x 200)
      const bool wf = k == ModuleKind::Waterfall;
      p.width = wf ? 320.0f : 300.0f;
      p.height = wf ? 190.0f : 200.0f;
      p.elements.push_back(plate(p.width, p.height, 10.0));
      p.elements.push_back(rich(2, wf ? "waterfall" : "stereospectrogram", 0, 0, p.width, p.height));
      break;
    }
    case ModuleKind::PhaseAccumulator:
    case ModuleKind::Vca:
    case ModuleKind::WavetableSynth:
    case ModuleKind::Utility:
    case ModuleKind::Saturator:
    case ModuleKind::Lfo:
    case ModuleKind::Operator:
    case ModuleKind::EqBand:
    case ModuleKind::Eq:
    case ModuleKind::DelayTap:
    case ModuleKind::Compressor:
    case ModuleKind::Limiter:
    case ModuleKind::EnvelopeFollower:
    case ModuleKind::Math:
    case ModuleKind::Sampler:
    case ModuleKind::Lanes:
    case ModuleKind::Merge:
    case ModuleKind::Unpack:
    case ModuleKind::Pack:
    case ModuleKind::Spread:
    case ModuleKind::Matrix:
    case ModuleKind::Reverb:
    case ModuleKind::Convolution:
    case ModuleKind::StereoImager:
    case ModuleKind::TransientDetector:
    case ModuleKind::MultibandSplit:
    case ModuleKind::MultibandCompressor:
    case ModuleKind::DrumSampler:
    case ModuleKind::DrumMachine:
    case ModuleKind::AutoPan:
    case ModuleKind::AutoFilter:
    case ModuleKind::ChorusEnsemble:
    case ModuleKind::PhaserFlanger:
    case ModuleKind::EqThree: break;
  }
  return p;
}

BlockSet engineModuleBlocks(IdSource& ids, ModuleKind k, const EngineModuleOptions& o, EngineRoles* roles) {
  const std::string_view type = moduleEngineType(k);
  const meta::Type* t = meta::findType(type);
  EngineRoles r;
  r.group = o.id.valid() ? o.id : ids.device();
  Builder b{ids, {}, r.group};
  r.engine = b.add(std::string(kMetaDevicePrefix) + std::string(type), t != nullptr ? std::string(t->name) : std::string(type));
  // VZ.9 (M4): the user's SAVE DEFAULT for the type, as a new instance's data (without one the instance is the type's
  // factory state, which a missing instance already reads as).
  if (t != nullptr && meta::userDefaultData(t->id) != nullptr) {
    auto d = std::make_shared<Device>(*b.set.devices.back());
    d->meta = std::make_shared<const MetaMap>(MetaMap{MetaEntry{"", defaultMetaInstance(*t)}});
    b.set.devices.back() = std::move(d);
  }
  if (t != nullptr && t->chainInput >= 0) b.wire(r.group, kGroupInPort, r.engine, t->inputs[static_cast<size_t>(t->chainInput)].name);
  b.wire(r.engine, "out", r.group, kGroupOutPort);
  const ModuleInfo* info = nullptr;
  for (const ModuleInfo& m : kModules)
    if (m.kind == k) info = &m;
  BlockSet out;
  out.devices.push_back(groupDevice(r.group, o.inGroup, o.name.empty() ? std::string(info != nullptr ? info->name : type) : o.name,
                                    o.active, enginePanel(k, r.engine)));
  for (DevicePtr& d : b.set.devices) out.devices.push_back(std::move(d));
  out.wires = std::move(b.set.wires);
  if (roles != nullptr) *roles = r;
  return stamped(std::move(out), k);
}

// ---- GU.8: the Wavetable Synth -------------------------------------------------------------------------------------

namespace {

// `d` with setting `name` = `v`.
DevicePtr withSetting(const Device& d, std::string_view name, double v) {
  auto c = std::make_shared<Device>(d);
  c->settings.push_back(DeviceValue{std::string(name), v});
  std::sort(c->settings.begin(), c->settings.end(), [](const DeviceValue& x, const DeviceValue& y) { return x.name < y.name; });
  return c;
}
// How many keyframes the table of Wavetable engine `engine` in `set` has (its factory table: one, a sine).
size_t tableFrames(const BlockSet& set, DeviceId engine) {
  for (const DevicePtr& d : set.devices)
    if (d->id == engine)
      if (const MetaInstance* in = d->metaAt(""); in != nullptr && in->data != nullptr)
        if (const auto t = meta::parseWavetableData(*in->data); t.ok()) return t->keyframes.size();
  return 1;
}

}  // namespace

BlockSet wavetableSynthBlocks(IdSource& ids, DeviceId inGroup, WavetableSynthRoles* roles) {
  WavetableSynthRoles r;
  r.group = ids.device();
  BlockSet out;
  {
    auto g = std::make_shared<Device>(*makeInstrumentGroup(r.group));
    g->name = "Wavetable Synth";
    g->group = inGroup;
    out.devices.push_back(std::move(g));
  }
  auto take = [&](BlockSet set) {
    for (DevicePtr& d : set.devices) out.devices.push_back(std::move(d));
    for (Wire& w : set.wires) out.wires.push_back(std::move(w));
  };
  auto wire = [&](DeviceId from, std::string_view port, DeviceId to, std::string_view param, WireLaw law = WireLaw::Raw) {
    Wire w;
    w.id = ids.wire();
    w.from = from;
    w.port = std::string(port);
    w.to = to;
    w.param = std::string(param);
    w.law = law;
    out.wires.push_back(std::move(w));
  };
  // The voice: In → PA → Wavetable → Envelope → Out (module to module through their main ports).
  {
    PhaseAccumulatorOptions o;
    o.inGroup = r.group;
    o.name = "Osc";
    take(phaseAccumulatorBlocks(ids, o, &r.osc));
  }
  take(engineModuleBlocks(ids, ModuleKind::Wavetable, {DeviceId{}, r.group, {}, true}, &r.wavetable));
  {  // the Envelope's amount at 0.3 (−10 dB): a few voices of full-scale sines stay below full scale
    BlockSet env = engineModuleBlocks(ids, ModuleKind::Envelope, {DeviceId{}, r.group, {}, true}, &r.envelope);
    for (DevicePtr& d : env.devices)
      if (d->id == r.envelope.engine) {
        auto e = std::make_shared<Device>(*d);
        e->params = {DeviceValue{"amount", 0.3}};
        d = std::move(e);
      }
    take(std::move(env));
  }
  wire(r.group, kGroupInPort, r.osc.group, kMainPort);
  wire(r.osc.group, kMainPort, r.wavetable.group, kMainPort);
  wire(r.wavetable.group, kMainPort, r.envelope.group, kMainPort);
  wire(r.envelope.group, kMainPort, r.group, kGroupOutPort);
  // The LFOs: a free PA (the rate on its Frequency; it restarts with each note) → a Wavetable (the shape; ×2
  // oversampling, the least there is, is plenty at LFO rates) → × Depth → a Raw wire (adds in the target's linear
  // curve's units: position, cents).
  constexpr double kRate[2] = {0.5, 5.0};         // Hz
  constexpr double kDepthMax[2] = {1.0, 1200.0};  // position, cents
  // A quarter of the table when it has several frames (a saved default may), else off: one frame has no position to sweep.
  // Vibrato off. An LFO at Depth 0 (off at zero: model.h kValueOffAtZeroSetting) is not compiled.
  const double kDepth[2] = {tableFrames(out, r.wavetable.engine) > 1 ? 0.25 : 0.0, 0.0};
  for (int i = 0; i < 2; ++i) {
    PhaseAccumulatorOptions o;
    o.inGroup = r.group;
    o.name = i == 0 ? "LFO 1" : "LFO 2";
    o.feed = PhaseAccumulatorOptions::Feed::None;
    o.freq = dsp::curvePosition(phaseAccumulatorCurve(kPaFrequency), kRate[i], 0.0);
    take(phaseAccumulatorBlocks(ids, o, &r.lfo[i]));
    BlockSet shape = engineModuleBlocks(ids, ModuleKind::Wavetable, {DeviceId{}, r.group, i == 0 ? "LFO 1 Shape" : "LFO 2 Shape", true},
                                        &r.lfoShape[i]);
    for (DevicePtr& d : shape.devices)
      if (d->id == r.lfoShape[i].engine) {
        auto e = std::make_shared<Device>(*d);
        e->settings = {DeviceValue{"os", 1.0}};
        d = std::move(e);
      }
    take(std::move(shape));
    Builder b{ids, {}, r.group};
    dsp::Curve dc = dsp::curvePreset(dsp::CurvePreset::Linear, 0.0, kDepthMax[i]);
    if (i == 1) dc = withUnit(dc, dsp::CurveUnit::Cents);
    r.depth[i] = b.value("Depth", dc, kDepth[i] / kDepthMax[i]);
    b.set.devices.back() = withSetting(*b.set.devices.back(), kValueOffAtZeroSetting, 1.0);
    r.mul[i] = b.atom("mul", "× depth");
    for (DevicePtr& d : b.set.devices) out.devices.push_back(std::move(d));
    wire(r.lfo[i].group, kMainPort, r.lfoShape[i].group, kMainPort);
    wire(r.lfoShape[i].group, kMainPort, r.mul[i], "a");
    wire(r.depth[i], kValueOutput, r.mul[i], "b");
    if (i == 0) wire(r.mul[i], "out", r.wavetable.engine, "position");  // (Raw: adds in the linear curve's units)
    else wire(r.mul[i], "out", r.osc.pitch, kValueParam);
  }
  std::sort(out.wires.begin(), out.wires.end(), [](const Wire& x, const Wire& y) { return x.id < y.id; });
  // The panel: the tabs, the Pitch knob (always shown), each tab's child panels embedded.
  Panel panel;
  panel.width = 316.0f;
  panel.height = 326.0f;  // WT.6: the Wavetable's panel is 286 tall
  panel.elements.push_back(plate(panel.width, panel.height, 12.0));
  r.tabs = 2;
  PanelElement tabs = element(r.tabs, "tabs", 8, 8, 232, 18, {});
  tabs.bindings.clear();
  tabs.setField(styleText("items", kSynthTabs));
  tabs.setField(styleText("help", "Which part of the synth the panel shows: the oscillator, the envelope or one of the two LFOs"));  // SW.U2
  panel.elements.push_back(std::move(tabs));
  const std::string vp(kValueParam);
  r.pitchKnob = 3;
  PanelElement pitch = element(r.pitchKnob, "knob", 250, 34, 58, 76, controlBinding(r.osc.pitch, vp));
  pitch.setField(styleText("label", "Pitch"));
  panel.elements.push_back(std::move(pitch));
  auto onTab = [&](PanelElement e, double tab) {
    e.when = Visibility{r.tabs, {tab}};
    panel.elements.push_back(std::move(e));
  };
  uint32_t id = 4;
  onTab(element(id++, "panel", 8, 32, 204, 286, panelBinding(r.wavetable.group)), 0.0);
  onTab(element(id++, "panel", 8, 40, 232, 143, panelBinding(r.envelope.group)), 1.0);
  for (int i = 0; i < 2; ++i) {
    const double tab = 2.0 + i;
    onTab(element(id++, "panel", 8, 40, 104, 104, panelBinding(r.lfo[i].group)), tab);
    onTab(element(id++, "panel", 116, 32, 128, 180, panelBinding(r.lfoShape[i].group)), tab);  // (204 × 286 at 128 wide)
    PanelElement depth = element(id++, "knob", 32, 160, 56, 76, controlBinding(r.depth[i], vp));
    depth.setField(styleText("label", "Depth"));
    onTab(std::move(depth), tab);
  }
  {
    auto g = std::make_shared<Device>(*out.devices.front());
    g->panel = std::make_shared<const Panel>(std::move(panel));
    out.devices.front() = std::move(g);
  }
  if (roles != nullptr) *roles = r;
  return stamped(std::move(out), ModuleKind::WavetableSynth);
}

static BlockSet blocksOf(ModuleKind k) {
  IdSource ids;
  if (k == ModuleKind::PhaseAccumulator) return phaseAccumulatorBlocks(ids);
  if (k == ModuleKind::Vca) return vcaBlocks(ids);
  if (k == ModuleKind::WavetableSynth) return wavetableSynthBlocks(ids);
  if (k == ModuleKind::Utility) return utilityBlocks(ids);
  if (k == ModuleKind::Saturator) return saturatorBlocks(ids);
  if (k == ModuleKind::Lfo) return lfoBlocks(ids);
  if (k == ModuleKind::Operator) return operatorBlocks(ids);
  if (k == ModuleKind::EqBand) return eqBandBlocks(ids);
  if (k == ModuleKind::Eq) return eqBlocks(ids);
  if (k == ModuleKind::DelayTap) return delayTapBlocks(ids);
  if (k == ModuleKind::Compressor) return compressorBlocks(ids);
  if (k == ModuleKind::Limiter) return limiterBlocks(ids);
  if (k == ModuleKind::EnvelopeFollower) return envelopeFollowerBlocks(ids);
  if (k == ModuleKind::Math) return mathBlocks(ids);
  if (k == ModuleKind::Sampler) return samplerBlocks(ids);
  if (k == ModuleKind::Lanes) return laneModuleBlocks(ids, LaneModule::Lanes);
  if (k == ModuleKind::Merge) return laneModuleBlocks(ids, LaneModule::Merge);
  if (k == ModuleKind::Unpack) return laneModuleBlocks(ids, LaneModule::Unpack);
  if (k == ModuleKind::Pack) return laneModuleBlocks(ids, LaneModule::Pack);
  if (k == ModuleKind::Spread) return spreadBlocks(ids);
  if (k == ModuleKind::Matrix) return matrixBlocks(ids);
  if (k == ModuleKind::Reverb) return reverbBlocks(ids);
  if (k == ModuleKind::Convolution) return convolutionBlocks(ids);
  if (k == ModuleKind::StereoImager) return stereoImagerBlocks(ids);
  if (k == ModuleKind::TransientDetector) return transientDetectorBlocks(ids);
  if (k == ModuleKind::MultibandSplit) return multibandSplitBlocks(ids);
  if (k == ModuleKind::MultibandCompressor) return multibandCompressorBlocks(ids);  // MC.1
  if (k == ModuleKind::DrumSampler) return drumSamplerBlocks(ids);
  if (k == ModuleKind::AutoPan) return autoPanBlocks(ids);        // FX.1
  if (k == ModuleKind::AutoFilter) return autoFilterBlocks(ids);  // FX.1
  if (k == ModuleKind::ChorusEnsemble) return chorusEnsembleBlocks(ids);  // FX.2
  if (k == ModuleKind::PhaserFlanger) return phaserFlangerBlocks(ids);    // FX.2
  if (k == ModuleKind::EqThree) return eqThreeBlocks(ids);                // FX.2
  if (k == ModuleKind::DrumMachine) {
    DrumSamplerOptions o;
    o.machine = true;
    return drumSamplerBlocks(ids, o);
  }
  return engineModuleBlocks(ids, k);
}

BlockSet moduleBlocks(ModuleKind k) {
  BlockSet set = blocksOf(k);
  CurveTable curves;  // OPT H6: its bands, its LFOs, its constants have the same ones
  for (DevicePtr& d : set.devices) d = curves.shared(std::move(d));
  return set;
}

bool hasModuleDefinition(std::string_view key) noexcept {
  if (key.empty()) return false;
  if (key == kDefaultInstrumentKey) return true;
  return std::any_of(std::begin(kModules), std::end(kModules), [&](const ModuleInfo& m) { return m.key == key; });
}

std::optional<BlockSet> moduleDefinition(std::string_view key) {
  if (key.empty()) return std::nullopt;
  if (key == kDefaultInstrumentKey) {
    IdSource ids;
    return defaultInstrumentBlocks(ids);
  }
  for (const ModuleInfo& m : kModules)
    if (m.key == key) return moduleBlocks(m.kind);
  return std::nullopt;
}

// ---- GU.10: the stock devices as group presets --------------------------------------------------------------------

namespace {

// A signal: a block's output port.
struct Sig {
  DeviceId dev;
  std::string port;
};

// Builds a circuit of atom and value blocks inside one group (Builder above) from expressions: op("mul", {{"a", x},
// {"b", y}}) is one atom block with its inputs wired; k(0.5) a constant (a value block with a flat curve, made once per
// value); val(…) a control.
struct Kit {
  Builder b;
  std::vector<std::pair<double, Sig>> constants;
  Kit(IdSource& ids, DeviceId group) : b{ids, {}, group} {}
  Sig in() const { return {b.group, std::string(kGroupInPort)}; }
  void out(const Sig& s) { b.wire(s.dev, s.port, b.group, kGroupOutPort); }
  // `value` in the curve's units (dB for a gain).
  Sig val(std::string name, const dsp::Curve& c, double value) {
    return {b.value(std::move(name), c, dsp::curvePosition(c, dsp::curveOutput(c, value), 0.0)), std::string(kValueOutput)};
  }
  Sig k(double v) {
    for (const auto& [c, s] : constants)
      if (c == v && groupOf(s.dev) == b.group) return s;
    char label[32];
    std::snprintf(label, sizeof label, "%g", v);
    const Sig s{b.value(label, dsp::curvePreset(dsp::CurvePreset::Linear, v, v), 1.0), std::string(kValueOutput)};
    constants.emplace_back(v, s);
    return s;
  }
  DeviceId groupOf(DeviceId d) const {
    for (const DevicePtr& x : b.set.devices)
      if (x->id == d) return x->group;
    return {};
  }
  DeviceId block(std::string_view atom, std::string name, std::initializer_list<std::pair<const char*, Sig>> ins) {
    const DeviceId id = b.atom(atom, std::move(name));
    for (const auto& [port, s] : ins) b.wire(s.dev, s.port, id, port);
    return id;
  }
  Sig op(std::string_view atom, std::string name, std::initializer_list<std::pair<const char*, Sig>> ins,
         const char* outPort = "out") {
    return {block(atom, std::move(name), ins), outPort};
  }
  // A const input of an atom block (a setting).
  void setting(DeviceId id, std::string name, double v) {
    for (DevicePtr& d : b.set.devices)
      if (d->id == id) {
        auto c = std::make_shared<Device>(*d);
        c->settings.push_back(DeviceValue{std::move(name), v});
        std::sort(c->settings.begin(), c->settings.end(), [](const DeviceValue& x, const DeviceValue& y) { return x.name < y.name; });
        d = std::move(c);
      }
  }
  // One of `choices` by the stepped index `index` (0 … n − 1): a chain of two-input muxes (in[clamp(floor(i))]).
  Sig choose(const Sig& index, std::span<const Sig> choices, const std::string& name) {
    Sig r = choices.back();
    for (size_t i = choices.size() - 1; i-- > 0;) {
      const Sig at = i == 0 ? index : op("sub", name + " - " + std::to_string(i), {{"a", index}, {"b", k(static_cast<double>(i))}});
      r = op("mux", name + (i == 0 ? std::string() : " " + std::to_string(i)), {{"index", at}, {"in0", choices[i]}, {"in1", r}});
    }
    return r;
  }
  // BR21.B (model.h kGroupMixSetting): the module's Mix (the strip's dry / wet bar), default `value` (0 … 1): a value
  // block of its own, read by the lowering (lower.h "Group Mix"), never wired here. Every audio effect module calls it
  // once (its default; a source, an analyser, a lane utility does not: its strip shows OS alone).
  Sig mix(double value) {
    if (!mixBlock.valid()) {
      mixBlock = b.ids.device();
      b.set.devices.push_back(makeGroupMixBlock(mixBlock, b.group, value));
    }
    return {mixBlock, std::string(kValueOutput)};
  }
  DeviceId mixBlock;
  BlockSet finish(DevicePtr group) {
    BlockSet out;
    out.devices.push_back(std::move(group));
    for (DevicePtr& d : b.set.devices) out.devices.push_back(std::move(d));
    out.wires = std::move(b.set.wires);
    std::sort(out.wires.begin(), out.wires.end(), [](const Wire& x, const Wire& y) { return x.id < y.id; });
    return out;
  }
};

dsp::Curve linear(double min, double max, dsp::CurveUnit unit = dsp::CurveUnit::None) {
  return withUnit(dsp::curvePreset(dsp::CurvePreset::Linear, min, max), unit);
}
dsp::Curve stepped(double count) {  // 0 … count − 1, whole numbers (a menu, a switch)
  dsp::Curve c = dsp::curvePreset(dsp::CurvePreset::Linear, 0.0, count - 1.0);
  c.step = 1.0;
  return c;
}
dsp::Curve octave(double min, double max, dsp::CurveUnit unit = dsp::CurveUnit::None) {
  return withUnit(dsp::curvePreset(dsp::CurvePreset::Octave, min, max), unit);
}
// BR21.A: a rate from exactly 0 Hz (0 freezes the phase) up to `max`, exponential above it (Exp0, bend k · ln 2: about k
// octaves of fine travel, as the octave law it replaces). Every LFO-like rate uses it.
dsp::Curve rateFromZero(double max, double k) { return withUnit(dsp::curvePreset(dsp::CurvePreset::Exp0, 0.0, max, k), dsp::CurveUnit::Hz); }
// BR21.A: a delay time from exactly 0 s (the line reads its newest sample: delay_cubic clamps to one frame), exponential
// above it. Every delay-time control starts at 0.
dsp::Curve delayFromZero(double max, double k) {
  return withUnit(dsp::curvePreset(dsp::CurvePreset::Exp0, 0.0, max, k), dsp::CurveUnit::Seconds);
}
// The time constant of a follower from exactly 0 s (instant: a retention of 0) up to `max`: fine * ((1 + max / fine)^t - 1), so
// `fine` is where it turns from straight to exponential; far above it the knob stands where octave(fine, max) has it.
dsp::Curve timeFromZero(double fine, double max) {
  return withUnit(dsp::curvePreset(dsp::CurvePreset::Exp0, 0.0, max, std::log2(1.0 + max / fine)), dsp::CurveUnit::Seconds);
}
dsp::Curve attackCurve() { return timeFromZero(0.00001, 1.0); }
dsp::Curve releaseCurve() { return timeFromZero(0.001, 3.0); }
// A gain in dB (the knob's units), the block giving the linear gain.
dsp::Curve gainDb(double min, double max) {
  dsp::Curve c = linear(min, max, dsp::CurveUnit::Db);
  c.output = dsp::CurveOutput::DbToGain;
  return c;
}

// TX.detent: `c` with a detent where it has `value` (in its units: dB for a gain), its neutral value.
dsp::Curve detent(dsp::Curve c, double value) {
  (void)dsp::setCurveDetent(c, dsp::curvePosition(c, dsp::curveOutput(c, value), 0.5));
  return c;
}

// Elements: a control bound to a value block (labelled by the block's name unless a style field says otherwise).
PanelElement control(uint32_t id, const char* kind, float x, float y, float w, float h, const Sig& v) {
  return element(id, kind, x, y, w, h, controlBinding(v.dev, std::string(kValueParam)));
}
PanelElement caption(uint32_t id, float x, float y, float w, float h, const char* s) {
  PanelElement e = element(id, "label", x, y, w, h, {});
  e.bindings.clear();
  e.setField(styleText("text", s));
  e.setField(styleText("align", "left"));
  return e;
}
PanelElement menu(PanelElement e, const char* items) {
  e.setField(styleText("items", items));
  e.setField(styleText("label", "-"));
  return e;
}
PanelElement shownWhen(PanelElement e, uint32_t element, std::vector<double> values) {
  e.when = Visibility{element, std::move(values)};
  return e;
}
PanelElement button(PanelElement e, const char* t) {
  e.setField(styleText("look", "button"));
  e.setField(styleText("text", t));
  return e;
}
PanelElement styled(PanelElement e, std::initializer_list<StyleField> fields) {
  for (const StyleField& f : fields) e.setField(f);
  return e;
}

}  // namespace

BlockSet utilityBlocks(IdSource& ids, const StockModuleOptions& o) {
  const DeviceId group = o.id.valid() ? o.id : ids.device();
  Kit k(ids, group);
  // The controls (the old device's params; the panel's labels are the blocks' names).
  const Sig chan = k.val("Channel Mode", stepped(4), 0.0);
  const Sig invL = k.val("Phase L", stepped(2), 0.0), invR = k.val("Phase R", stepped(2), 0.0);
  const Sig width = k.val("Width", detent(linear(0.0, 4.0, dsp::CurveUnit::Percent), 1.0), 1.0);
  const Sig msMode = k.val("Mid/Side Mode", stepped(2), 0.0);
  const Sig ms = k.val("Mid/Side", detent(linear(-1.0, 1.0), 0.0), 0.0);
  const Sig mono = k.val("Mono", stepped(2), 0.0);
  const Sig balance = k.val("Balance", detent(linear(-1.0, 1.0), 0.0), 0.0);
  const Sig gain = k.val("Gain", detent(linear(-70.0, 35.0, dsp::CurveUnit::Db), 0.0), 0.0);
  const Sig mute = k.val("Mute", stepped(2), 0.0);
  // The matrix, at param rate (the old patch's Control region, term for term): channel mode, phase, mid / side
  // (width, the Mid/Side balance, mono), balance, gain and mute.
  const Sig one = k.k(1.0), zero = k.k(0.0), half = k.k(0.5);
  // AQ.14: the switches are reals 0 / 1 and choose by arithmetic, in0 + index (in1 - in0). They went through muxes: a
  // choice's index is structural (lower.h "Structural value blocks"), so Mute, Phase, Mono, Mid/Side and the channel mode each
  // compiled the track anew and were heard 60 to 200 ms after the press. Now they are params: the next block, over the
  // ramp every param has. (All of it param rate: a few operations per block.)
  auto mux = [&](const Sig& index, const Sig& in0, const Sig& in1, std::string n) {
    return k.op("muladd", n, {{"a", index}, {"b", k.op("sub", n + " 1 - 0", {{"a", in1}, {"b", in0}})}, {"c", in0}});
  };
  auto mul = [&](const Sig& a, const Sig& b, std::string n) { return k.op("mul", std::move(n), {{"a", a}, {"b", b}}); };
  auto add = [&](const Sig& a, const Sig& b, std::string n) { return k.op("add", std::move(n), {{"a", a}, {"b", b}}); };
  auto sub = [&](const Sig& a, const Sig& b, std::string n) { return k.op("sub", std::move(n), {{"a", a}, {"b", b}}); };
  // cLL = mux(chan, 1, 1, 0, 0), cLR = 1 − cLL, cRL = mux(chan, 0, 1, 0, 1) = chan mod 2, cRR = 1 − cRL
  const Sig cLR = k.op("floor", "cLR = floor(chan / 2)", {{"x", mul(chan, half, "chan / 2")}}), cLL = sub(one, cLR, "cLL");
  const Sig cRL = k.op("mod", "cRL = chan mod 2", {{"a", chan}, {"b", k.k(2.0)}});
  const Sig cRR = sub(one, cRL, "cRR");
  const Sig pL = mux(invL, one, k.k(-1.0), "pL"), pR = mux(invR, one, k.k(-1.0), "pR");
  const Sig m = mux(mono, mux(msMode, one, k.op("min", "min(1, 1 - ms)", {{"a", one}, {"b", sub(one, ms, "1 - ms")}}), "m (M/S)"), one, "m");
  const Sig s = mux(mono, mux(msMode, width, k.op("min", "min(1, 1 + ms)", {{"a", one}, {"b", add(one, ms, "1 + ms")}}), "s (M/S)"), zero, "s");
  const Sig hm = mul(half, m, "0.5 m"), hs = mul(half, s, "0.5 s");
  const Sig aL = mul(pL, cLL, "pL cLL"), bL = mul(pR, cRL, "pR cRL"), aR = mul(pL, cLR, "pL cLR"), bR = mul(pR, cRR, "pR cRR");
  const Sig mL = mul(hm, add(aL, bL, "pL cLL + pR cRL"), "mL"), mR = mul(hm, add(aR, bR, "pL cLR + pR cRR"), "mR");
  const Sig sL = mul(hs, sub(aL, bL, "pL cLL - pR cRL"), "sL"), sR = mul(hs, sub(aR, bR, "pL cLR - pR cRR"), "sR");
  // −70 dB and below is silence: floor(clip(−69 − gain, 0, 1)) is 1 exactly at the range's −70 dB.
  const Sig floorDb = k.op("clip", "at -70 dB", {{"x", sub(k.k(-69.0), gain, "-69 - gain")}, {"lo", zero}, {"hi", one}});
  const Sig muted = k.op("max", "mute or -70 dB", {{"a", mute}, {"b", floorDb}});
  const Sig g = mux(muted, k.op("db_to_gain", "dB to gain", {{"db", gain}}), zero, "g");
  const Sig oL = mul(g, k.op("min", "min(1, 1 - balance)", {{"a", one}, {"b", sub(one, balance, "1 - balance")}}), "oL");
  const Sig oR = mul(g, k.op("min", "min(1, 1 + balance)", {{"a", one}, {"b", add(one, balance, "1 + balance")}}), "oR");
  // Per sample: out L = aLL·L + aLR·R, out R = aRL·L + aRR·R through smoothed gains (2 ms, from their first value).
  const DeviceId chL = k.block("channel", "L", {{"x", k.in()}}), chR = k.block("channel", "R", {{"x", k.in()}});
  k.setting(chL, "index", 0.0);
  k.setting(chR, "index", 1.0);
  const Sig L{chL, "out"}, R{chR, "out"};
  auto smoothed = [&](const Sig& gx, const Sig& gy, const char* n) {
    const DeviceId a = k.block("gain", std::string(n) + " L", {{"x", L}, {"g", gx}});
    k.setting(a, "start", 1.0);
    const DeviceId b = k.block("gain_add", std::string(n) + " + R", {{"acc", Sig{a, "out"}}, {"x", R}, {"g", gy}});
    k.setting(b, "start", 1.0);
    return Sig{b, "out"};
  };
  const Sig outL = smoothed(mul(oL, add(mL, sL, "mL + sL"), "aLL"), mul(oL, add(mR, sR, "mR + sR"), "aLR"), "out L =");
  const Sig outR = smoothed(mul(oR, sub(mL, sL, "mL - sL"), "aRL"), mul(oR, sub(mR, sR, "mR - sR"), "aRR"), "out R =");
  k.out(k.op("pack", "(L, R)", {{"in0", outL}, {"in1", outR}}));
  // The panel (BR21.E): the channel controls with Width under them, beside Gain over Balance over Mute.
  Panel p;
  p.width = 136.0f;
  p.height = 176.0f;
  p.elements.push_back(plate(p.width, p.height, 6.0));
  p.elements.push_back(caption(2, 8, 8, 60, 12, "Channel"));
  p.elements.push_back(menu(control(3, "menu", 8, 20, 56, 18, chan), "Stereo|Left|Right|Swap"));
  p.elements.push_back(button(control(4, "toggle", 8, 44, 26, 18, invL), "\xC3\x98 L"));
  p.elements.push_back(button(control(5, "toggle", 38, 44, 26, 18, invR), "\xC3\x98 R"));
  p.elements.push_back(button(control(6, "toggle", 8, 66, 56, 18, mono), "Mono"));
  // Mono takes the mid alone (m 1, s 0), so Width, Mid/Side and its switch do nothing then: greyed (BR21.E, the user:
  // not hidden), still editable.
  auto greyInMono = [](PanelElement e) { return styled(std::move(e), {styleNumber(std::string(kGreyByField), 6.0)}); };
  p.elements.push_back(greyInMono(button(control(7, "toggle", 8, 88, 56, 18, msMode), "Mid/Side")));
  p.elements.push_back(shownWhen(greyInMono(styled(control(8, "knob", 8, 110, 56, 58, width), {styleText("icon", "width")})), 7, {0.0}));
  p.elements.push_back(shownWhen(greyInMono(control(9, "knob", 8, 110, 56, 58, ms)), 7, {1.0}));
  p.elements.push_back(control(11, "knob", 72, 8, 56, 58, gain));
  p.elements.push_back(styled(control(10, "knob", 72, 74, 56, 58, balance), {styleText("icon", "pan")}));
  p.elements.push_back(button(control(12, "toggle", 72, 150, 56, 18, mute), "Mute"));
  (void)k.mix(1.0);  // BR21.B: the strip's Mix
  return stamped(k.finish(groupDevice(group, o.inGroup, o.name.empty() ? std::string("Utility") : o.name, o.active, std::move(p))), ModuleKind::Utility);
}

BlockSet saturatorBlocks(IdSource& ids, const StockModuleOptions& o) {
  const DeviceId group = o.id.valid() ? o.id : ids.device();
  Kit k(ids, group);
  const Sig drive = k.val("Drive", detent(gainDb(-36.0, 36.0), 0.0), 0.0);
  const Sig type = k.val("Type", stepped(7), 0.0);
  const Sig output = k.val("Output", detent(gainDb(-36.0, 36.0), 0.0), 0.0);
  const Sig softClip = k.val("Soft Clip", stepped(2), 0.0);
  const Sig dryWet = k.mix(1.0);  // BR21.B: the strip's Mix
  // u = drive · x (smoothed, from its first value)
  const DeviceId driven = k.block("gain", "x drive", {{"x", k.in()}, {"g", drive}});
  k.setting(driven, "start", 1.0);
  const Sig u{driven, "out"};
  // The curves (the old sat_shape, atom for atom; Waveshaper and Shaper not rebuilt), one nested group each: its In is
  // u, its Out the curve.
  std::vector<Sig> curves;
  auto curve = [&](const char* name, auto&& body) {
    const DeviceId sub = ids.device();
    auto g = std::make_shared<Device>(*makeGroup(sub));
    g->name = name;
    g->group = group;
    k.b.set.devices.push_back(std::move(g));
    k.b.wire(u.dev, u.port, sub, kMainPort);  // (its main input)
    const DeviceId outer = k.b.group;
    k.b.group = sub;
    const Sig y = body(Sig{sub, std::string(kGroupInPort)});
    k.b.wire(y.dev, y.port, sub, kGroupOutPort);
    k.b.group = outer;
    curves.push_back(Sig{sub, std::string(kMainPort)});
  };
  curve("Analog Clip", [&](const Sig& v) {
    const Sig c = k.op("clip", "clip 1.5", {{"x", v}, {"lo", k.k(-1.5)}, {"hi", k.k(1.5)}});
    const Sig c3 = k.op("mul", "c^3", {{"a", k.op("mul", "c^2", {{"a", c}, {"b", c}})}, {"b", c}});
    return k.op("sub", "c - 4/27 c^3", {{"a", c}, {"b", k.op("mul", "4/27 c^3", {{"a", k.k(0.14814814814814814)}, {"b", c3}})}});
  });
  curve("Soft Sine", [&](const Sig& v) {
    const Sig t = k.op("mul", "/ 2pi", {{"a", v}, {"b", k.k(0.15915494309189535)}});
    return k.op("sine", "sine", {{"phase", k.op("clip", "clip 1/4", {{"x", t}, {"lo", k.k(-0.25)}, {"hi", k.k(0.25)}})}});
  });
  curve("Bass Shaper", [&](const Sig& v) {
    const Sig av = k.op("abs", "|v|", {{"x", v}});
    const Sig num = k.op("mul", "v (|v| + 2)", {{"a", v}, {"b", k.op("add", "|v| + 2", {{"a", av}, {"b", k.k(2.0)}})}});
    const Sig den = k.op("add", "v^2 + |v| + 1", {{"a", k.op("add", "v^2 + |v|", {{"a", k.op("mul", "v^2", {{"a", v}, {"b", v}})}, {"b", av}})}, {"b", k.k(1.0)}});
    return k.op("div", "/", {{"a", num}, {"b", den}});
  });
  curve("Medium Curve", [&](const Sig& v) { return k.op("fast_tanh", "tanh", {{"x", v}}); });
  curve("Hard Curve", [&](const Sig& v) {
    const Sig v2 = k.op("mul", "v^2", {{"a", v}, {"b", v}});
    const Sig v4 = k.op("mul", "v^4", {{"a", v2}, {"b", v2}});
    const Sig r = k.op("sqrt", "4th root", {{"x", k.op("sqrt", "sqrt", {{"x", k.op("add", "1 + v^4", {{"a", k.k(1.0)}, {"b", v4}})}})}});
    return k.op("div", "v /", {{"a", v}, {"b", r}});
  });
  curve("Sinoid Fold", [&](const Sig& v) { return k.op("sine", "sine", {{"phase", k.op("mul", "/ 2pi", {{"a", v}, {"b", k.k(0.15915494309189535)}})}}); });
  curve("Digital Clip", [&](const Sig& v) { return k.op("clip", "clip 1", {{"x", v}, {"lo", k.k(-1.0)}, {"hi", k.k(1.0)}}); });
  const Sig c = k.choose(type, curves, "type");
  const DeviceId outGain = k.block("gain", "x output", {{"x", c}, {"g", output}});
  k.setting(outGain, "start", 1.0);
  const Sig gOut{outGain, "out"};
  const Sig wet = k.op("mux", "soft clip?", {{"index", softClip}, {"in0", gOut}, {"in1", k.op("fast_tanh", "tanh", {{"x", gOut}})}});
  k.out(wet);  // (BR21.B: the dry / wet is the strip's Mix)
  // The panel: the old face's left half (Drive, Type, Soft Clip, Output), 8 px in from the plate.
  Panel p;
  p.width = 172.0f;
  p.height = 144.0f;
  p.elements.push_back(plate(p.width, p.height, 6.0));
  // PU.3: every curve reads all five controls (nothing to hide per Type); Drive, Soft Clip and Dry/Wet carry their glyphs.
  p.elements.push_back(styled(control(2, "knob", 8, 20, 60, 100, drive), {styleText("icon", "saturate")}));
  p.elements.push_back(caption(3, 76, 8, 88, 14, "Type"));
  p.elements.push_back(menu(control(4, "menu", 76, 22, 88, 18, type),
                            "Analog Clip|Soft Sine|Bass Shaper|Medium Curve|Hard Curve|Sinoid Fold|Digital Clip"));
  p.elements.push_back(styled(button(control(5, "toggle", 76, 48, 88, 18, softClip), "Soft Clip"), {styleText("icon", "clip")}));
  p.elements.push_back(control(6, "knob", 76, 76, 42, 60, output));
  (void)dryWet;
  return stamped(k.finish(groupDevice(group, o.inGroup, o.name.empty() ? std::string("Saturator") : o.name, o.active, std::move(p))), ModuleKind::Saturator);
}

namespace {

// LF.1: the synced rates, shortest first (note values: 1/4 = one beat; T triplet, D dotted), and their lengths in beats.
struct SyncRate {
  const char* name;
  double beats;
};
constexpr SyncRate kLfoSyncRates[] = {
    {"1/64", 1.0 / 16.0}, {"1/32T", 1.0 / 12.0}, {"1/32", 1.0 / 8.0}, {"1/16T", 1.0 / 6.0}, {"1/32D", 3.0 / 16.0},
    {"1/16", 1.0 / 4.0},  {"1/8T", 1.0 / 3.0},   {"1/16D", 3.0 / 8.0}, {"1/8", 1.0 / 2.0},  {"1/4T", 2.0 / 3.0},
    {"1/8D", 3.0 / 4.0},  {"1/4", 1.0},          {"1/2T", 4.0 / 3.0},  {"1/4D", 3.0 / 2.0}, {"1/2", 2.0},
    {"1/1T", 8.0 / 3.0},  {"1/2D", 3.0},         {"1/1", 4.0},         {"1/1D", 6.0},       {"2/1", 8.0},
    {"4/1", 16.0},        {"8/1", 32.0},         {"16/1", 64.0}};
static_assert(std::size(kLfoSyncRates) == kLfoSyncRateCount);
// The LFO reads transport.beatMod: each rate must go into its period a whole number of times.
static_assert([] {
  for (const SyncRate& s : kLfoSyncRates) {
    const double cycles = graph::kBeatMod / s.beats, off = cycles - static_cast<double>(static_cast<int64_t>(cycles + 0.5));
    if (off > 1e-9 || off < -1e-9) return false;
  }
  return true;
}());

// A 0 … 100 % control that is OFF AT ZERO (model.h kValueOffAtZeroSetting): at 0 the circuit it switches in (a branch
// it chooses) is not lowered — a Jitter or Smooth at 0 costs nothing — and above 0 it is a runtime param (a drag
// recompiles only when it crosses 0).
Sig offAtZero(Kit& k, std::string name) {
  const Sig v = k.val(std::move(name), linear(0.0, 1.0, dsp::CurveUnit::Percent), 0.0);
  k.setting(v.dev, std::string(kValueOffAtZeroSetting), 1.0);
  return v;
}

}  // namespace

std::string_view lfoSyncRateName(size_t index) noexcept { return kLfoSyncRates[std::min(index, kLfoSyncRateCount - 1)].name; }
double lfoSyncRateBeats(size_t index) noexcept { return kLfoSyncRates[std::min(index, kLfoSyncRateCount - 1)].beats; }

// LF.1 (modules.h "LFO"; docs/plans/LX.md "LF.1"): Live 12's LFO from atoms.
BlockSet lfoBlocks(IdSource& ids, const StockModuleOptions& o, LfoRoles* roles, bool stereo, double stereoPhaseDefault) {
  const DeviceId group = o.id.valid() ? o.id : ids.device();
  Kit k(ids, group);
  LfoRoles r;
  r.group = group;
  const Sig shape = k.val("Shape", stepped(static_cast<double>(kLfoShapeCount)), 0.0);
  const Sig sync = k.val("Sync", stepped(2), 0.0);
  const Sig rate = k.val("Rate", rateFromZero(40.0, 12.0), 1.0);  // BR21.A: 0 … 40 Hz
  // LF.3: the Hz range — LFO (Rate, 0 … 40 Hz) or Audio (Audio Rate, 0 … 20 kHz: an oscillator); a structural switch.
  const Sig range = k.val("Range", stepped(2), 0.0);
  const Sig audioRate = k.val("Audio Rate", rateFromZero(20000.0, 14.0), 110.0);
  const Sig division = k.val("Sync Rate", stepped(static_cast<double>(kLfoSyncRateCount)), static_cast<double>(kLfoSyncRateDefault));
  const Sig depth = k.val("Depth", linear(0.0, 1.0, dsp::CurveUnit::Percent), 1.0);
  const Sig offset = k.val("Offset", detent(linear(-1.0, 1.0), 0.0), 0.0);
  const Sig phase = k.val("Phase", linear(0.0, 1.0), 0.0);
  const Sig jitter = offAtZero(k, "Jitter");
  const Sig smooth = offAtZero(k, "Smooth");
  const Sig hold = k.val("Hold", stepped(2), 0.0);
  const Sig retrig = k.val("Retrigger", stepped(3), 0.0);
  r.shape = shape.dev, r.sync = sync.dev, r.rate = rate.dev, r.syncRate = division.dev, r.depth = depth.dev;
  r.offset = offset.dev, r.phase = phase.dev, r.jitter = jitter.dev, r.smooth = smooth.dev, r.hold = hold.dev;
  r.retrigger = retrig.dev;
  r.range = range.dev, r.audioRate = audioRate.dev;
  // (Hold reaches no choice's index: a runtime switch, so the phasor and the latch keep their state through it.)
  const Sig running = k.op("sub", "1 - hold", {{"a", k.k(1.0)}, {"b", hold}});
  std::vector<Sig> invBeats;
  for (const SyncRate& s : kLfoSyncRates) invBeats.push_back(k.k(1.0 / s.beats));
  const Sig perBeat = k.choose(division, invBeats, "1 / beats");
  // The cycle's rate in Hz (param rate; 0 while held): the jitter's steps and the smoothing's time follow it.
  const Sig bps = k.op("mul", "bpm / 60", {{"a", k.op("transport.bpm", "bpm", {})}, {"b", k.k(1.0 / 60.0)}});
  const Sig syncHz = k.op("mul", "bpm / 60 / beats", {{"a", bps}, {"b", perBeat}});
  const Sig freeHz = k.choose(range, std::array<Sig, 2>{rate, audioRate}, "range");
  const Sig cycleHz = k.op("mul", "cycle Hz", {{"a", k.choose(sync, std::array<Sig, 2>{freeHz, syncHz}, "Hz?")}, {"b", running}});
  // Retrigger: Off / Note / Bar.
  const Sig never = k.op("lt", "false", {{"a", k.k(1.0)}, {"b", k.k(0.0)}});
  // Note: a voice's start in a voice context (an LFO inside an instrument), and the rising edge of what is cabled into
  // the Trigger block's `b` (the panel's Trig jack: a track's note gate, any gate) anywhere.
  const DeviceId trigger = k.block("max", "Trigger", {{"a", k.k(0.0)}, {"b", k.k(0.0)}});  // (b: 0 + what is cabled in)
  const Sig cabled = k.op("rise", "trigger rises", {{"x", k.op("gt", "trigger > 1/2", {{"a", Sig{trigger, "out"}}, {"b", k.k(0.5)}})}});
  const Sig note = k.op("or", "note on", {{"a", k.op("voice.trigger", "voice starts", {})}, {"b", cabled}});
  const Sig barWrap = k.op("lt", "bar wrapped", {{"a", k.op("transport.barPhase", "bar phase", {})}, {"b", k.k(0.5)}});
  const Sig bar = k.op("rise", "bar starts", {{"x", barWrap}});
  const Sig trig = k.choose(retrig, std::array<Sig, 3>{never, note, bar}, "retrigger");
  // Free: the phasor, reset by the trigger.
  const Sig free = k.op("phasor", "free phase", {{"hz", k.op("mul", "rate x running", {{"a", freeHz}, {"b", running}})}, {"reset", trig}});
  // Sync: the song's beat (counted from the last trigger) in cycles, held by a latch while Hold is on. transport.beatMod,
  // not transport.beat: far into a song that moves in steps (a 1/16 sine at bar 1300 was off by -50 dB); its jumps by 192
  // beats are whole cycles of every rate.
  auto beatsFrom = [&](const Sig& beat, const std::string& n) {
    const Sig sinceNote = k.op("sub", "since note" + n, {{"a", beat}, {"b", k.op("samplehold", "note beat" + n, {{"x", beat}, {"trig", note}})}});
    const Sig sinceBar = k.op("sub", "since bar" + n, {{"a", beat}, {"b", k.op("samplehold", "bar beat" + n, {{"x", beat}, {"trig", bar}})}});
    return k.choose(retrig, std::array<Sig, 3>{beat, sinceNote, sinceBar}, "beats from" + n);
  };
  const Sig fromTrig = beatsFrom(k.op("transport.beatMod", "beat", {}), "");
  const Sig song = k.op("frac", "song phase", {{"x", k.op("mul", "beats x rate", {{"a", fromTrig}, {"b", perBeat}})}});
  // BR21.A (ticket 2026-12-21_08-19-03): while the transport is stopped the synced phase runs on from where it stopped at
  // the rate the sync implies (bpm / 60 / beats, 0 while held), so a stopped LFO plays what it will sound like; a
  // trigger restarts it at 0; Play locks it to the song again. (Lowered only in the synced branch.)
  const Sig playing = k.op("transport.playing", "playing", {});
  const Sig stops = k.op("rise", "stops", {{"x", k.op("not", "stopped", {{"x", playing}})}});
  const Sig restart = k.op("or", "stops or trigger", {{"a", stops}, {"b", trig}});
  auto runOn = [&](const Sig& songPh, const Sig& hz, const std::string& n) {
    const Sig from = k.op("samplehold", "stopped at" + n, {{"x", k.op("select", "song or 0" + n, {{"cond", stops}, {"a", songPh}, {"b", k.k(0.0)}})}, {"trig", restart}});
    const Sig since = k.op("phasor", "since stop" + n, {{"hz", hz}, {"reset", restart}});
    const Sig stoppedPh = k.op("frac", "stopped phase" + n, {{"x", k.op("add", "from + since" + n, {{"a", from}, {"b", since}})}});
    return k.op("select", "playing?" + n, {{"cond", playing}, {"a", songPh}, {"b", stoppedPh}});
  };
  const Sig held = k.op("latch", "hold", {{"x", runOn(song, cycleHz, "")}, {"enable", k.op("lt", "not held", {{"a", hold}, {"b", k.k(0.5)}})}});
  const Sig ph = k.choose(sync, std::array<Sig, 2>{free, held}, "sync?");
  // One channel's wave from a phase: the Wave group (In = the phase, Out = Offset + Depth · shape(phase + Phase)), Random
  // / Wander after it, then Jitter and Smooth. FX.1: a stereo LFO runs it twice (the right channel's phase offset).
  const Sig sr = k.op("sr", "sr", {});  // (LF.3: the band-limiting's phase step)
  // BR22.E (ticket 2026-12-21_22-49-09): what is random — Random / Wander's draws, Jitter's noise — is the SAME in both
  // channels at Stereo Phase 0 without Spin, and each channel's own from half a cycle on (where the periodic shapes are
  // opposed) or with Spin: the right one is left + apart · (its own − left), its own drawn at `drawPh`'s wraps (the right
  // phase before Stereo Phase: both step together).
  struct Draws {
    Sig drawn, noise;  // Random or Wander; the jitter's noise
  };
  struct Apart {
    const Draws* left;
    Sig amount;  // 0 … 1
    Sig drawPh;
  };
  auto channel = [&](const Sig& chPh, const Sig& chHz, const std::string& suffix, DeviceId& waveOutGroup, Draws& draws,
                     const Apart* apart) -> Sig {
    auto decorrelated = [&](const Sig& own, const Sig& left, const std::string& n) {
      return k.op("muladd", n + " L ... R", {{"a", apart->amount}, {"b", k.op("sub", n + " R - L", {{"a", own}, {"b", left}})}, {"c", left}});
    };
    const DeviceId wave = ids.device();
    {
      auto g = std::make_shared<Device>(*makeGroup(wave));
      g->name = "Wave" + suffix;
      g->group = group;
      k.b.set.devices.push_back(std::move(g));
    }
    waveOutGroup = wave;
    k.b.wire(chPh.dev, chPh.port, wave, kMainPort);
    k.b.group = wave;
    const Sig in{wave, std::string(kGroupInPort)};
    const Sig at = k.op("add", "+ phase", {{"a", in}, {"b", phase}});
    const Sig u = k.op("frac", "frac", {{"x", at}});
    const Sig sine = k.op("sine", "Sine", {{"phase", at}});
    const Sig q = k.op("frac", "frac 3/4", {{"x", k.op("add", "+ phase + 3/4", {{"a", in}, {"b", k.op("add", "phase + 3/4", {{"a", phase}, {"b", k.k(0.75)}})}})}});
    const Sig tri = k.op("muladd", "Triangle", {{"a", k.k(4.0)}, {"b", k.op("abs", "|.|", {{"x", k.op("sub", "- 1/2", {{"a", q}, {"b", k.k(0.5)}})}})}, {"c", k.k(-1.0)}});
    const Sig h = k.op("frac", "frac 1/2", {{"x", k.op("add", "+ phase + 1/2", {{"a", in}, {"b", k.op("add", "phase + 1/2", {{"a", phase}, {"b", k.k(0.5)}})}})}});
    const Sig sawUp = k.op("muladd", "Saw Up", {{"a", k.k(2.0)}, {"b", h}, {"c", k.k(-1.0)}});
    const Sig sawDown = k.op("muladd", "Saw Down", {{"a", k.k(-2.0)}, {"b", h}, {"c", k.k(1.0)}});
    // (floor, not a mux: a choice's index would make every stepped control before it structural — Hold among them)
    const Sig half = k.op("floor", "2nd half", {{"x", k.op("mul", "2 u", {{"a", k.k(2.0)}, {"b", u}})}});
    const Sig square = k.op("muladd", "Square", {{"a", k.k(-2.0)}, {"b", half}, {"c", k.k(1.0)}});
    // Random and Wander are not here: they hold state (noise_step), and the static curve (GroupTransfer) needs a
    // memoryless circuit between In and Out made of pure kernels. For them the group gives 0 / 0 (NaN: no curve, the plot
    // shows its sweep) and the module picks them after it. The choice is a chain of selects on Shape < i + 1/2 (a select
    // is a pure kernel, a mux is not); Shape a literal, the optimiser folds it to the chosen wave.
    const Sig noCurve = k.op("div", "no curve", {{"a", k.k(0.0)}, {"b", k.k(0.0)}});
    const std::array<Sig, 6> waves = {sine, tri, sawUp, sawDown, square, noCurve};
    Sig w = waves.back();
    for (size_t i = waves.size() - 1; i-- > 0;) {
      const Sig below = k.op("lt", "shape < " + std::to_string(i + 1), {{"a", shape}, {"b", k.k(static_cast<double>(i) + 0.5)}});
      w = k.op("select", "shape " + std::to_string(i), {{"cond", below}, {"a", waves[i]}, {"b", w}});
    }
    const Sig shaped = k.op("muladd", "offset + depth x", {{"a", depth}, {"b", w}, {"c", offset}});
    k.b.wire(shaped.dev, shaped.port, wave, kGroupOutPort);
    k.b.group = group;
    // Random / Wander: a value drawn at each wrap of the phase (+ Phase), held or gliding over the cycle.
    const Sig wrapped = k.op("lt", "wrapped" + suffix, {{"a", k.op("frac", "frac", {{"x", k.op("add", "+ phase", {{"a", apart != nullptr ? apart->drawPh : chPh}, {"b", phase}})}})}, {"b", k.k(0.5)}});
    const Sig random = k.op("noise_step", "Random" + suffix, {{"rate", k.k(0.0)}, {"trig", wrapped}});
    const Sig wander = k.op("noise_step", "Wander" + suffix, {{"rate", k.k(0.0)}, {"trig", wrapped}, {"smooth", k.k(1.0)}});
    draws.drawn = k.op("select", "random?", {{"cond", k.op("lt", "shape < 6", {{"a", shape}, {"b", k.k(5.5)}})}, {"a", random}, {"b", wander}});
    if (apart != nullptr) draws.drawn = decorrelated(draws.drawn, apart->left->drawn, "drawn");
    const Sig randomOut = k.op("muladd", "offset + depth x random", {{"a", depth}, {"b", draws.drawn}, {"c", offset}});
    const Sig naive = k.op("select", "periodic?", {{"cond", k.op("lt", "shape < 5", {{"a", shape}, {"b", k.k(4.5)}})}, {"a", Sig{wave, std::string(kMainPort)}}, {"b", randomOut}});
    // LF.3: at the Audio range the Saw and Square jumps are band-limited by a polyBLEP (the two-sample polynomial residual
    // of a band-limited step) at each jump of the naive wave: with x the signed distance to the jump in phase steps
    // dt = Hz / sr, the residual is −sgn(x) · max(0, 1 − |x|)² (−(1 − x)² just after, (1 + x)² just before). The Sine
    // needs none; the Triangle's corners (harmonics falling 12 dB / octave) stay naive. Outside the Wave group, so the
    // drawn curve is the ideal shape; lowered only at the Audio range (the choice below is structural). (Atoms, not a
    // kernel of its own: ~38 blocks a channel in the document, none of them lowered at the LFO range.)
    const Sig dt = k.op("max", "dt" + suffix, {{"a", k.op("div", "Hz / sr" + suffix, {{"a", chHz}, {"b", sr}})}, {"b", k.k(1e-9)}});
    auto blep = [&](const Sig& from, const std::string& n) {  // from: the phase measured from half a cycle before the jump
      const Sig x = k.op("div", n + " x", {{"a", k.op("sub", n + " - 1/2", {{"a", from}, {"b", k.k(0.5)}})}, {"b", dt}});
      const Sig w = k.op("max", n + " window", {{"a", k.op("sub", n + " 1 - |x|", {{"a", k.k(1.0)}, {"b", k.op("abs", n + " |x|", {{"x", x}})}})}, {"b", k.k(0.0)}});
      const Sig w2 = k.op("mul", n + " w^2", {{"a", w}, {"b", w}});
      // (the sign arithmetically, not a select: a runtime signal into a choice would make Hold, upstream of dt, structural)
      const Sig before = k.op("gate_to_real", n + " before?", {{"gate", k.op("lt", n + " x < 0", {{"a", x}, {"b", k.k(0.0)}})}});
      return k.op("mul", n, {{"a", w2}, {"b", k.op("muladd", n + " +-1", {{"a", before}, {"b", k.k(2.0)}, {"c", k.k(-1.0)}})}});
    };
    const Sig u0 = k.op("frac", "jump 0" + suffix, {{"x", k.op("add", "+ phase (jumps)" + suffix, {{"a", chPh}, {"b", phase}})}});
    const Sig u5 = k.op("frac", "jump 1/2" + suffix, {{"x", k.op("add", "+ 1/2" + suffix, {{"a", u0}, {"b", k.k(0.5)}})}});
    const Sig b0 = blep(u5, "blep 0" + suffix), b5 = blep(u0, "blep 1/2" + suffix);
    // (per shape: Sine, Triangle none; Saw Up falls at 1/2 past its jump point, Saw Down rises there; Square rises at 0
    // and falls at 1/2)
    const std::array<Sig, 5> fixes = {k.k(0.0), k.k(0.0), k.op("neg", "saw up fix" + suffix, {{"x", b5}}), b5,
                                      k.op("sub", "square fix" + suffix, {{"a", b0}, {"b", b5}})};
    Sig fix = k.k(0.0);  // (Random, Wander: none)
    for (size_t i = fixes.size(); i-- > 0;) {
      const Sig below = k.op("lt", "fix shape < " + std::to_string(i + 1) + suffix, {{"a", shape}, {"b", k.k(static_cast<double>(i) + 0.5)}});
      fix = k.op("select", "fix " + std::to_string(i) + suffix, {{"cond", below}, {"a", fixes[i]}, {"b", fix}});
    }
    const Sig limited = k.op("muladd", "band-limited" + suffix, {{"a", depth}, {"b", fix}, {"c", naive}});
    const Sig waveOut = k.choose(range, std::array<Sig, 2>{naive, limited}, "audio?" + suffix);
    // Jitter and Smooth, each switched in by its control above 0 (a structural choice).
    draws.noise = k.op("noise_step", "jitter noise" + suffix, {{"rate", k.op("mul", "16 per cycle", {{"a", cycleHz}, {"b", k.k(16.0)}})}, {"smooth", k.k(1.0)}});
    if (apart != nullptr) draws.noise = decorrelated(draws.noise, apart->left->noise, "jitter");
    const Sig jittered = k.op("muladd", "+ jitter", {{"a", k.op("mul", "jitter x depth", {{"a", jitter}, {"b", depth}})}, {"b", draws.noise}, {"c", waveOut}});
    const Sig j = k.op("select", "jitter?", {{"cond", k.op("gt", "jitter > 0", {{"a", jitter}, {"b", k.k(0.0)}})}, {"a", jittered}, {"b", waveOut}});
    const Sig cycleS = k.op("div", "1 / cycle Hz", {{"a", k.k(1.0)}, {"b", k.op("max", "> 0", {{"a", cycleHz}, {"b", k.k(1e-3)}})}});
    const Sig time = k.op("mul", "smooth time", {{"a", k.op("mul", "smooth / 5", {{"a", smooth}, {"b", k.k(0.2)}})}, {"b", cycleS}});
    const Sig smoothed = k.op("follow", "smoothed" + suffix, {{"x", j}, {"attack", time}, {"release", time}});
    return k.op("select", "smooth?", {{"cond", k.op("gt", "smooth > 0", {{"a", smooth}, {"b", k.k(0.0)}})}, {"a", smoothed}, {"b", j}});
  };
  Draws left, own;
  const Sig lfo = channel(ph, cycleHz, "", r.wave, left, nullptr);
  k.out(lfo);
  if (stereo) {
    // FX.1: the right channel's phase: the left's, or (Spin above 0: off at zero) its own at the rate · (1 + Spin),
    // then + Stereo Phase.
    const Sig stereoPhase = k.val("Stereo Phase", linear(0.0, 1.0), stereoPhaseDefault);
    k.setting(stereoPhase.dev, std::string(kValueOffAtZeroSetting), 1.0);
    const Sig spin = offAtZero(k, "Spin");
    r.stereoPhase = stereoPhase.dev, r.spin = spin.dev;
    const Sig faster = k.op("add", "1 + spin", {{"a", k.k(1.0)}, {"b", spin}});
    const Sig hzR = k.op("mul", "rate x running x spin", {{"a", k.op("mul", "rate x running R", {{"a", freeHz}, {"b", running}})}, {"b", faster}});
    const Sig freeR = k.op("phasor", "free phase R", {{"hz", hzR}, {"reset", trig}});
    // (Spin: 192 beats are no whole cycles at rate x (1 + Spin): the unwrapped beat. Lowered only with Spin above 0.)
    const Sig fromTrigR = beatsFrom(k.op("transport.beat", "song beat R", {}), " R");
    const Sig songR = k.op("frac", "song phase R", {{"x", k.op("mul", "x spin", {{"a", k.op("mul", "beats x rate R", {{"a", fromTrigR}, {"b", perBeat}})}, {"b", faster}})}});
    const Sig hzSyncR = k.op("mul", "cycle Hz x spin", {{"a", cycleHz}, {"b", faster}});
    const Sig heldR = k.op("latch", "hold R", {{"x", runOn(songR, hzSyncR, " R")}, {"enable", k.op("lt", "not held R", {{"a", hold}, {"b", k.k(0.5)}})}});
    const Sig spun = k.choose(sync, std::array<Sig, 2>{freeR, heldR}, "sync R?");
    const Sig base = k.op("select", "spin?", {{"cond", k.op("gt", "spin > 0", {{"a", spin}, {"b", k.k(0.0)}})}, {"a", spun}, {"b", ph}});
    const Sig phR = k.op("frac", "right phase", {{"x", k.op("add", "+ stereo phase", {{"a", base}, {"b", stereoPhase}})}});
    const Sig half = k.op("min", "2 x stereo phase, <= 1", {{"a", k.op("mul", "2 x stereo phase", {{"a", stereoPhase}, {"b", k.k(2.0)}})}, {"b", k.k(1.0)}});
    const Sig amount = k.op("select", "apart", {{"cond", k.op("gt", "spin > 0 (apart)", {{"a", spin}, {"b", k.k(0.0)}})}, {"a", k.k(1.0)}, {"b", half}});
    const Apart apart{&left, amount, base};
    const Sig own2 = channel(phR, k.op("mul", "cycle Hz R", {{"a", cycleHz}, {"b", faster}}), " R", r.waveR, own, &apart);
    // AQ.14: with both at 0 the right channel is the left one, and none of its own is lowered (it was computed again).
    const Sig apartOn = k.op("gt", "channels apart?", {{"a", k.op("max", "stereo phase or spin", {{"a", stereoPhase}, {"b", spin}})}, {"b", k.k(0.0)}});
    const Sig right = k.op("select", "right", {{"cond", apartOn}, {"a", own2}, {"b", lfo}});
    r.outR = right.dev;
    r.outRPort = right.port;
  }
  r.trigger = trigger;
  r.phaseOut = ph.dev;
  r.phasePort = ph.port;
  r.out = lfo.dev;
  r.outPort = lfo.port;
  Panel p = lfoPanel(r);
  if (roles != nullptr) *roles = r;
  return stamped(k.finish(groupDevice(group, o.inGroup, o.name.empty() ? std::string("LFO") : o.name, o.active, std::move(p))), ModuleKind::Lfo);
}

Panel lfoPanel(const LfoRoles& r) {
  auto ctl = [](uint32_t id, const char* kind, float x, float y, float w, float h, DeviceId d) {
    return element(id, kind, x, y, w, h, controlBinding(d, std::string(kValueParam)));
  };
  std::string rates;
  for (size_t i = 0; i < kLfoSyncRateCount; ++i) rates += (i == 0 ? "" : "|") + std::string(lfoSyncRateName(i));
  Panel p;
  p.width = kLfoPanelW;
  p.height = kLfoPanelH;
  p.elements.push_back(plate(p.width, p.height, 6.0));
  PanelElement shapes = ctl(kLfoShapesId, "tabs", 8, 8, 168, 16, r.shape);
  shapes.setField(styleText("items", "sine|triangle|saw up|saw down|square|random|wander"));
  shapes.setField(styleText("look", "icons"));
  p.elements.push_back(std::move(shapes));
  PanelElement plot = element(kLfoPlotId, "plot", 8, 28, 168, 116, signalBinding(r.wave, std::string(kGroupInPort)));
  plot.bindings.push_back(signalBinding(r.out, r.outPort));
  plot.setField(styleNumber("ymin", -1.15));  // (a full-depth wave clear of the edges)
  plot.setField(styleNumber("ymax", 1.15));
  p.elements.push_back(std::move(plot));
  PanelElement mode = ctl(4, "tabs", 298, 68, 48, 14, r.sync);
  mode.setField(styleText("items", "Hz|note"));
  mode.setField(styleText("look", "icons"));
  p.elements.push_back(std::move(mode));
  // LF.3: Hz shows Rate at the LFO range, Audio Rate at the Audio range (element 18, the Audio toggle).
  PanelElement hzRate = ctl(5, "knob", 296, 8, 52, 58, r.rate);
  hzRate.when = Visibility{4, {0.0}, {VisibilityTerm{18, {0.0}}}, true};
  p.elements.push_back(std::move(hzRate));
  PanelElement audio = ctl(19, "knob", 296, 8, 52, 58, r.audioRate);
  audio.setField(styleText("label", "Rate"));
  audio.when = Visibility{4, {0.0}, {VisibilityTerm{18, {1.0}}}, true};
  p.elements.push_back(std::move(audio));
  PanelElement synced = ctl(6, "knob", 296, 8, 52, 58, r.syncRate);
  synced.setField(styleText("items", rates));
  synced.setField(styleText("label", "Rate"));
  p.elements.push_back(shownWhen(std::move(synced), 4, {1.0}));
  p.elements.push_back(ctl(7, "knob", 184, 8, 52, 58, r.depth));
  p.elements.push_back(ctl(8, "knob", 240, 8, 52, 58, r.offset));
  p.elements.push_back(ctl(9, "knob", 184, 86, 52, 58, r.phase));
  p.elements.push_back(ctl(10, "knob", 240, 86, 52, 58, r.jitter));
  p.elements.push_back(ctl(11, "knob", 296, 86, 52, 58, r.smooth));
  p.elements.push_back(button(ctl(12, "toggle", 356, 8, 52, 16, r.hold), "Hold"));
  // LF.3: the Hz range: Audio takes Rate to 20 kHz (an oscillator); only in Hz (a synced rate has no range).
  p.elements.push_back(shownWhen(button(ctl(18, "toggle", 356, 28, 52, 16, r.range), "Audio"), 4, {0.0}));
  p.elements.push_back(caption(13, 356, 48, 52, 12, "Retrigger"));
  p.elements.push_back(menu(ctl(14, "menu", 356, 60, 52, 18, r.retrigger), "Off|Note|Bar"));
  p.elements.push_back(caption(16, 356, 84, 30, 12, "Trig"));  // the note gate's way in (Retrigger Note)
  p.elements.push_back(element(17, "jack", 392, 85, 10, 10, inputBinding(r.trigger, "b")));
  p.elements.push_back(element(15, "modsource", 370, 106, 24, 36, signalBinding(r.out, r.outPort)));
  return p;
}

namespace {

// A meta engine's param position for `value` (its declared curve).
double enginePosition(std::string_view type, std::string_view param, double value) {
  const meta::Type* t = meta::findType(type);
  const int32_t i = t != nullptr ? t->paramIndex(param) : -1;
  if (i < 0) return 0.0;
  return dsp::curvePosition(meta::paramCurve(t->params[static_cast<size_t>(i)]), value, 0.0);
}
void setParam(BlockSet& set, DeviceId id, std::string name, double position) {
  for (DevicePtr& d : set.devices)
    if (d->id == id) {
      auto c = std::make_shared<Device>(*d);
      std::erase_if(c->params, [&](const DeviceValue& v) { return v.name == name; });
      c->params.push_back(DeviceValue{std::move(name), position});
      std::sort(c->params.begin(), c->params.end(), [](const DeviceValue& x, const DeviceValue& y) { return x.name < y.name; });
      d = std::move(c);
    }
}
void append(BlockSet& to, BlockSet&& from) {
  for (DevicePtr& d : from.devices) to.devices.push_back(std::move(d));
  for (Wire& w : from.wires) to.wires.push_back(std::move(w));
}
void sortWires(BlockSet& s) {
  std::sort(s.wires.begin(), s.wires.end(), [](const Wire& x, const Wire& y) { return x.id < y.id; });
}

// One voice: In → [× Coarse] → Phase Accumulator → Wavetable (its default table, a sine) → Envelope (Amount = `level`)
// → Out, inside group `group` (an operator of Operator, or the default instrument).
struct VoiceRoles {
  DeviceId coarse, pa, pitch, phase, wavetable, wavetableGroup, envelope, envelopeGroup;
};
BlockSet voiceChain(IdSource& ids, DeviceId group, bool coarse, double level, VoiceRoles& r, std::string_view suffix = {},
                    bool toOut = true) {
  Kit k(ids, group);
  const std::string sfx = suffix.empty() ? std::string() : " " + std::string(suffix);
  Sig feed = k.in();
  if (coarse) {
    dsp::Curve cv = dsp::curvePreset(dsp::CurvePreset::Linear, 1.0, 16.0);
    cv.step = 1.0;
    cv.digits = 0;
    const Sig c = k.val("Coarse" + sfx, cv, 1.0);
    r.coarse = c.dev;
    feed = k.op("mul", "x coarse" + sfx, {{"a", feed}, {"b", c}});
  }
  PhaseAccumulatorRoles pr;
  PhaseAccumulatorOptions po;
  po.inGroup = group;
  if (!sfx.empty()) po.name = "Phase Accumulator" + sfx;
  BlockSet pa = phaseAccumulatorBlocks(ids, po, &pr);
  r.pa = pr.group;
  r.pitch = pr.pitch;
  r.phase = pr.phase;
  EngineRoles wr, er;
  EngineModuleOptions eo;
  eo.inGroup = group;
  if (!sfx.empty()) eo.name = "Wavetable" + sfx;
  BlockSet wt = engineModuleBlocks(ids, ModuleKind::Wavetable, eo, &wr);
  if (!sfx.empty()) eo.name = "Envelope" + sfx;
  BlockSet env = engineModuleBlocks(ids, ModuleKind::Envelope, eo, &er);
  r.wavetable = wr.engine;
  r.wavetableGroup = wr.group;
  r.envelope = er.engine;
  r.envelopeGroup = er.group;
  setParam(env, er.engine, "amount", enginePosition("envelope", "amount", level));
  k.b.wire(feed.dev, feed.port, pr.group, kMainPort);  // (groups: their main input and output)
  k.b.wire(pr.group, kMainPort, wr.group, kMainPort);
  k.b.wire(wr.group, kMainPort, er.group, kMainPort);
  if (toOut) k.b.wire(er.group, kMainPort, group, kGroupOutPort);
  BlockSet out;
  for (DevicePtr& d : k.b.set.devices) out.devices.push_back(std::move(d));
  for (Wire& w : k.b.set.wires) out.wires.push_back(std::move(w));
  append(out, std::move(pa));
  append(out, std::move(wt));
  append(out, std::move(env));
  return out;
}

DevicePtr instrumentGroup(DeviceId id, const StockModuleOptions& o, std::string_view name) {
  auto g = std::make_shared<Device>(*makeInstrumentGroup(id));
  g->name = o.name.empty() ? std::string(name) : o.name;
  g->group = o.inGroup;
  g->active = o.active;
  return g;
}

}  // namespace

BlockSet operatorBlocks(IdSource& ids, const StockModuleOptions& o) {
  const DeviceId group = o.id.valid() ? o.id : ids.device();
  BlockSet out;
  out.devices.push_back(instrumentGroup(group, o, "Operator"));
  // Four operators A … D, each a row of blocks in the group: In (the note's Hz) → × Coarse → Phase Accumulator (its Pitch
  // = the old Fine) → Wavetable (its default table: a sine) → Envelope (its Amount = the operator's level). The FM matrix
  // is wires: the old device's algorithm 1, D → C → B → A, each modulator's Envelope into the next one's Phase
  // Accumulator Phase (phase modulation in cycles: the Phase control wraps); only A's Envelope reaches Out (and ends the
  // voices). B, C and D start at Level 0 (the old default: A alone). (Operators as nested groups would read better, but
  // a cable into a nested group on the path to Out keeps the lowering from finding the Envelope that ends the voices:
  // QUESTIONS Q?-GU.10-a.)
  constexpr std::array<const char*, 4> kOps = {"A", "B", "C", "D"};
  std::array<VoiceRoles, 4> roles{};
  for (size_t i = 0; i < 4; ++i) append(out, voiceChain(ids, group, true, 1.0, roles[i], kOps[i], i == 0));
  // A's level is its Envelope's Amount (it is the voice's amplitude). B, C and D have a Level of their own, off at zero
  // (model.h kValueOffAtZeroSetting): at 0 the product is that 0 and the operator, with all that only it hears, is not
  // compiled; moved, automated or modulated off 0 it plays.
  std::array<Binding, 4> level;
  level[0] = controlBinding(roles[0].envelope, "amount");
  Kit k(ids, group);
  // GU.f7: a plain per-voice cable into the Phase control (GU.f5: a modulation tap never ends a voice).
  for (size_t i = 3; i > 0; --i) {
    const std::string n = std::string(" ") + kOps[i];
    const Sig v = k.val("Level" + n, linear(0.0, 1.0), 0.0);
    k.setting(v.dev, std::string(kValueOffAtZeroSetting), 1.0);
    level[i] = controlBinding(v.dev, std::string(kValueParam));
    const Sig pm = k.op("mul", "x level" + n, {{"a", Sig{roles[i].envelopeGroup, std::string(kMainPort)}}, {"b", v}});
    k.b.wire(pm.dev, pm.port, roles[i - 1].phase, kValueParam);
  }
  append(out, std::move(k.b.set));
  sortWires(out);
  // The panel: the old face's oscillator rows (A … D: Coarse, Fine, Level) and its envelope display under the A … D
  // tabs (each operator's Envelope panel embedded, shown under its tab).
  Panel p;
  p.width = 470.0f;
  p.height = 172.0f;
  p.elements.push_back(plate(p.width, p.height, 6.0));
  uint32_t id = 2;
  constexpr std::array<std::pair<const char*, float>, 3> kHeads = {{{"Coarse", 34.0f}, {"Fine", 88.0f}, {"Level", 142.0f}}};
  for (const auto& [h, x] : kHeads) {
    PanelElement e = caption(id++, x, 8, 50, 12, h);
    e.setField(styleText("align", "centre"));
    p.elements.push_back(std::move(e));
  }
  for (size_t i = 0; i < 4; ++i) {
    const float y = 26.0f + 36.0f * static_cast<float>(i);
    PanelElement name = caption(id++, 10, y + 4, 18, 16, kOps[i]);
    name.setField(styleNumber("size", 11.0));
    p.elements.push_back(std::move(name));
    const std::array<Binding, 3> bound = {controlBinding(roles[i].coarse, std::string(kValueParam)),
                                          controlBinding(roles[i].pitch, std::string(kValueParam)),
                                          level[i]};
    for (size_t c = 0; c < 3; ++c) {
      PanelElement e = element(id++, "number", kHeads[c].second, y + 2, 50, 20, bound[c]);
      e.setField(styleText("label", "-"));
      p.elements.push_back(std::move(e));
    }
  }
  const uint32_t tabs = id++;
  PanelElement t = element(tabs, "tabs", 204, 8, 258, 16, {});
  t.bindings.clear();
  t.setField(styleText("items", "A|B|C|D"));
  t.setField(styleText("help", "Which operator's envelope is shown under the tabs (A … D)"));  // SW.U2
  p.elements.push_back(std::move(t));
  for (size_t i = 0; i < 4; ++i)
    p.elements.push_back(shownWhen(element(id++, "panel", 204, 30, 258, 136, panelBinding(roles[i].envelopeGroup)), tabs,
                                   {static_cast<double>(i)}));
  auto g = std::make_shared<Device>(*out.devices.front());
  g->panel = std::make_shared<const Panel>(std::move(p));
  out.devices.front() = std::move(g);
  return stamped(std::move(out), ModuleKind::Operator);
}

BlockSet defaultInstrumentBlocks(IdSource& ids, const StockModuleOptions& o) {
  const DeviceId group = o.id.valid() ? o.id : ids.device();
  BlockSet out;
  out.devices.push_back(instrumentGroup(group, o, kDefaultInstrumentName));
  // In (the note's Hz) → Phase Accumulator → Wavetable (a sine) → Envelope (level 0.25: a few voices on a few tracks
  // stay below 0 dBFS, as Basic Synth's 0.2 did) → Out. The Envelope ends the voices.
  VoiceRoles r;
  append(out, voiceChain(ids, group, false, 0.25, r));
  sortWires(out);
  return stamped(std::move(out), kDefaultInstrumentKey);
}

// ---- EQ.3: the band and the EQ (modules.h; docs/plans/EQ.md "Structure") ------------------------------------------

namespace {

double settingOf(const Device& d, std::string_view name) noexcept {
  const DeviceValue* v = d.setting(name);
  return v != nullptr ? v->value : 0.0;
}

// The panel's tags (a style text "eq"): what layEqStrip finds or replaces.
constexpr const char* kEqTag = "eq";
constexpr std::string_view kTagStrip = "strip", kTagChains = "chains", kTagDisplay = "display", kTagBands = "bands";
constexpr std::string_view kTagDynamic = "dynamic";  // VS.11: a band's own panel: the part only a dynamic one has
constexpr float kBandDynamicH = 98.0f;               // its height

// EQ.4b: a band's Q box reads "Q 0.71", its Stages box "×16" (the number element's format fields).
PanelElement qBox(PanelElement e) {
  e.setField(styleNumber("decimals", 2.0));
  e.setField(styleText("prefix", "Q "));
  return e;
}
PanelElement stagesBox(PanelElement e) {
  e.setField(styleNumber("decimals", 0.0));
  e.setField(styleText("prefix", "\xC3\x97"));
  return e;
}

// VS.11: a dynamic band's Stages box is of another kind: "×1", held there, it says why.
constexpr const char* stagesKind(const BandInfo& b) noexcept { return b.isDynamic ? "bandstages" : "number"; }

PanelElement tagged(PanelElement e, std::string_view tag) {
  e.setField(styleText(kEqTag, std::string(tag)));
  return e;
}

// The panel's geometry (world units): the controls on the left, the response display (EQ.4d: its magnitude, phase and
// delay areas stacked in it), the band strip on its right. BR.G: wide and short, one row — the Device view fits a panel
// to its height (at most 1:1), so the old 384-unit stack (display over strip) showed at ~0.4 in a default-height view.
constexpr float kStripTop = 12.0f, kEqHeight = kStripTop + 164.0f;  // a column's plate: kStripTop − 4 … + 156
constexpr float kResponseX = 88.0f, kResponseY = 8.0f, kResponseW = 456.0f, kResponseH = kEqHeight - 16.0f;
constexpr float kStripX = kResponseX + kResponseW + 10.0f, kColumnStep = 60.0f, kColumnW = 56.0f;
constexpr uint32_t kMinColumns = 6;
// VS.45, EQ.7 (item_strip.h): the strip shows the selected band alone until it is opened, then kShownColumns at most.
constexpr uint32_t kShownColumns = 8;

void addRole(Kit& k, const Sig& v, std::string_view setting, double role) { k.setting(v.dev, std::string(setting), role); }

// Block `d` of a band (directly in its group) into `info`; `on` and `type` collect what BandInfo::isDynamic is made of.
void noteBandBlock(const Device& d, BandInfo& info, bool& on, double& type) {
  if (isAtomDevice(d)) {
    if (atomDeviceName(d) == "band_dynamics") info.dynamics = d.id;
    return;
  }
  const BandRole r = bandRole(d);
  if (isGroupDevice(d) != (r == BandRole::Listen || r == BandRole::Sidechain)) return;
  switch (r) {
    case BandRole::Frequency: info.frequency = d.id; break;
    case BandRole::Q: info.q = d.id; break;
    case BandRole::Gain: info.gain = d.id; break;
    case BandRole::Stages: info.stages = d.id; break;
    case BandRole::Type: info.type = d.id, type = valueBlockUnits(d); break;
    case BandRole::Dynamic: info.dynamic = d.id, on = valueBlockUnits(d) >= 0.5; break;
    case BandRole::Threshold: info.threshold = d.id; break;
    case BandRole::Ratio: info.ratio = d.id; break;
    case BandRole::Attack: info.attack = d.id; break;
    case BandRole::Release: info.release = d.id; break;
    case BandRole::Listen: info.listen = d.id; break;
    case BandRole::Sidechain: info.sidechain = d.id; break;
    case BandRole::None: break;
  }
}
bool answersToSound(const BandInfo& b, bool on, double type) noexcept {
  return on && b.dynamics.valid() && bandTypeHasGain(static_cast<uint32_t>(std::clamp(type, 0.0, 7.0)));
}

BandInfo bandOfSet(const BlockSet& b) {
  BandInfo info;
  info.group = b.devices.front()->id;
  bool on = false;
  double type = 0.0;
  for (const DevicePtr& dv : b.devices)
    if (dv->group == info.group) noteBandBlock(*dv, info, on, type);
  info.isDynamic = answersToSound(info, on, type);
  return info;
}

}  // namespace

BandRole bandRole(const Device& d) noexcept {
  const double v = settingOf(d, kBandRoleSetting);
  return v >= 1.0 && v <= static_cast<double>(BandRole::Sidechain) && v == std::floor(v) ? static_cast<BandRole>(static_cast<uint8_t>(v))
                                                                                        : BandRole::None;
}
EqRole eqRole(const Device& d) noexcept {
  const double v = settingOf(d, kEqRoleSetting);
  return v >= 1.0 && v <= 3.0 && v == std::floor(v) ? static_cast<EqRole>(static_cast<uint8_t>(v)) : EqRole::None;
}
uint32_t bandChainOf(const Device& d) noexcept {
  if (!isGroupDevice(d)) return 0;
  const double v = settingOf(d, kBandChainSetting);
  return v == 1.0 ? 1u : v == 2.0 ? 2u : 0u;
}
bool bandTypeHasGain(uint32_t type) noexcept { return type == 4 || type == 5 || type == 6; }
bool bandTypeHasStages(uint32_t type) noexcept { return type != 3 && type != 4 && type <= 7; }
std::optional<float> bandTypeOpenAt(uint32_t type) noexcept { return type == 0 ? std::optional(1.0f) : type == 1 ? std::optional(0.0f) : std::nullopt; }
bool bandOpen(uint32_t type, double position) noexcept {
  const std::optional<float> open = bandTypeOpenAt(type);
  return open && std::fabs(position - static_cast<double>(*open)) < 1e-6;
}

dsp::Curve bandFrequencyCurve() {
  // One Exp segment from 0 of bend ln(1 + 20 kHz / 10 Hz): f = 20 kHz · (2001^t − 1) / 2000 = 10 Hz · (2001^t − 1), so
  // the knob travel is the display's x = log(1 + f / 10 Hz) / log(2001) exactly.
  return withUnit(dsp::curvePreset(dsp::CurvePreset::Exponential, 0.0, kBandMaxHz, std::log(1.0 + kBandMaxHz / kBandAxisHz)),
                  dsp::CurveUnit::Hz);
}

dsp::Curve bandThresholdCurve() { return linear(kBandThresholdMinDb, 0.0, dsp::CurveUnit::Db); }
dsp::Curve bandRatioCurve() { return octave(1.0, 100.0); }
dsp::Curve bandAttackCurve() { return attackCurve(); }
dsp::Curve bandReleaseCurve() { return releaseCurve(); }
dsp::Curve bandStagesCurve(bool dynamic) {
  dsp::Curve c = linear(1.0, dynamic ? 1.0 : 64.0);
  c.step = 1.0;
  return c;
}

double valueBlockUnits(const Device& v) noexcept {
  const dsp::Curve* c = v.curve(kValueParam);
  const DeviceValue* pos = v.param(kValueParam);
  if (c == nullptr) return pos != nullptr ? pos->value : 0.0;
  const double y = dsp::evalCurve(*c, pos != nullptr ? pos->value : 0.0);
  if (c->output == dsp::CurveOutput::DbToGain) return y > 0.0 ? 20.0 * std::log10(y) : c->min;
  return y;
}

std::optional<BandInfo> bandInfo(const Project& p, DeviceId band) {
  const DeviceLoc loc = findDevice(p, band);
  if (loc.device == nullptr || !isGroupDevice(*loc.device)) return std::nullopt;
  BandInfo b;
  b.group = band;
  b.painted = loc.device->setting(kBandStrokesSetting) != nullptr;
  bool on = false;
  double type = 0.0;
  for (const DevicePtr& d : loc.list())
    if (d->group == band) noteBandBlock(*d, b, on, type);
  if (!b.frequency.valid()) return std::nullopt;
  b.isDynamic = answersToSound(b, on, type);
  return b;
}

std::optional<EqInfo> eqInfo(const Project& p, DeviceId eq) {
  const DeviceLoc loc = findDevice(p, eq);
  if (loc.device == nullptr || !isGroupDevice(*loc.device)) return std::nullopt;
  EqInfo e;
  e.group = eq;
  const std::vector<DevicePtr>& list = loc.list();
  for (const DevicePtr& d : list) {
    if (d->group != eq) continue;
    if (isValueDevice(*d)) {
      switch (eqRole(*d)) {
        case EqRole::Mode: e.mode = d->id; break;
        case EqRole::Output: e.output = d->id; break;
        case EqRole::EditChain: e.editChain = d->id; break;
        case EqRole::None: break;
      }
    } else if (const uint32_t c = bandChainOf(*d); c != 0 && !e.chain[c - 1].valid()) {
      e.chain[c - 1] = d->id;
    }
  }
  if (!e.chain[0].valid() || !e.chain[1].valid()) return std::nullopt;
  const WireList& wires = wiresOf(p);
  for (uint32_t c = 0; c < 2; ++c) {
    const DeviceId chain = e.chain[c];
    std::vector<BandInfo> members;
    for (const DevicePtr& d : list)
      if (d->group == chain && isGroupDevice(*d))
        if (std::optional<BandInfo> b = bandInfo(p, d->id)) members.push_back(*b);
    // The series: In → band → … (main ports), each band once.
    std::vector<BandInfo>& out = e.bands[c];
    auto taken = [&](DeviceId g) { return std::any_of(out.begin(), out.end(), [&](const BandInfo& x) { return x.group == g; }); };
    DeviceId at = chain;
    std::string_view port = kGroupInPort;
    for (size_t hop = 0; hop <= members.size(); ++hop) {
      const BandInfo* next = nullptr;
      for (const Wire& w : wires) {
        if (w.from != at || w.port != port || w.toMixer() || w.fromNoteSource() || w.param != kMainPort) continue;
        for (const BandInfo& b : members)
          if (b.group == w.to && !taken(b.group)) next = &b;
        if (next != nullptr) break;
      }
      if (next == nullptr) break;
      out.push_back(*next);
      at = next->group;
      port = kMainPort;
    }
    for (const BandInfo& b : members)  // (bands off the series: after it)
      if (!taken(b.group)) out.push_back(b);
  }
  return e;
}

std::optional<std::pair<EqInfo, uint32_t>> eqOfBand(const Project& p, DeviceId band) {
  const DeviceLoc loc = findDevice(p, band);
  if (loc.device == nullptr || !loc.device->group.valid()) return std::nullopt;
  const DeviceLoc chain = findDevice(p, loc.device->group);
  if (chain.device == nullptr || bandChainOf(*chain.device) == 0 || !chain.device->group.valid()) return std::nullopt;
  std::optional<EqInfo> e = eqInfo(p, chain.device->group);
  if (!e) return std::nullopt;
  for (uint32_t c = 0; c < 2; ++c)
    if (e->chain[c] == chain.device->id) return std::make_pair(std::move(*e), c);
  return std::nullopt;
}

namespace {

// VS.11: the pieces of a dynamic band both panels show. The switch (element kind "banddynamic") is bound to the band's In, not to
// a block: a band that never was dynamic has none, and turning it is ops::setBandDynamic. (No tap: panel.h elementTap.)
constexpr float kStagesW = 24.0f;
PanelElement dynamicSwitch(uint32_t id, float x, float y, float w, const BandInfo& b) {
  return element(id, "banddynamic", x, y, w, 18, signalBinding(b.group, std::string(kGroupInPort)));
}
// Which signal it hears: the EQ's input ("None" picked) or another track's.
PanelElement sidechainPicker(uint32_t id, float x, float y, float w, const BandInfo& b) {
  PanelElement e = element(id, "cablesource", x, y, w, 30, inputBinding(b.sidechain));
  e.setField(styleText("label", "Sidechain"));
  return e;
}
// What the band does now ("bandgain"): slot 0 the share (its tap is what every display of the band reads), slot 1 its Gain.
PanelElement gainNow(uint32_t id, float x, float y, float w, float h, const BandInfo& b) {
  PanelElement e = element(id, "bandgain", x, y, w, h, signalBinding(b.dynamics, std::string(kBandShareOutput)));
  e.bindings.push_back(controlBinding(b.gain, std::string(kValueParam)));
  return e;
}

}  // namespace

BlockSet eqBandBlocks(IdSource& ids, const EqBandOptions& o) {
  const DeviceId group = o.id.valid() ? o.id : ids.device();
  Kit k(ids, group);
  const uint32_t type = std::min<uint32_t>(o.type, 7);
  const Sig freq = k.val("Frequency", bandFrequencyCurve(), o.freqHz);
  const Sig q = k.val("Q", detent(octave(0.1, 40.0), std::numbers::sqrt2 / 2.0), o.q);  // TX.reset-default: Butterworth
  const Sig gain = k.val("Gain", detent(gainDb(-24.0, 24.0), 0.0), o.gainDb);
  const Sig stages = k.val("Stages", bandStagesCurve(false), static_cast<double>(std::clamp<uint32_t>(o.stages, 1, 64)));
  const Sig ty = k.val("Type", stepped(8.0), static_cast<double>(type));
  addRole(k, freq, kBandRoleSetting, static_cast<double>(BandRole::Frequency));
  addRole(k, q, kBandRoleSetting, static_cast<double>(BandRole::Q));
  addRole(k, gain, kBandRoleSetting, static_cast<double>(BandRole::Gain));
  addRole(k, stages, kBandRoleSetting, static_cast<double>(BandRole::Stages));
  addRole(k, ty, kBandRoleSetting, static_cast<double>(BandRole::Type));
  const DeviceId svf = k.block("svf", "svf", {{"x", k.in()}, {"cutoff", freq}, {"q", q}, {"gain", gain}, {"mode", ty}, {"stages", stages}});
  k.out(Sig{svf, "out"});
  // Its own panel (the band opened or placed alone): EQ.4b: its curve (the response display with the analyser on its
  // output, its input dimmed; EQ.4d: its phase and delay areas under the magnitude), then the strip's column laid flat.
  Panel p;
  p.width = 240.0f;
  p.height = 228.0f;
  p.elements.push_back(plate(p.width, p.height, 6.0));
  PanelElement display = element(7, "response", 8, 8, p.width - 16.0f, 138, signalBinding(group, "y"));
  display.bindings.push_back(signalBinding(group, std::string(kGroupInPort)));
  p.elements.push_back(std::move(display));
  constexpr float kRow = 154.0f;
  p.elements.push_back(menu(control(2, "menu", 8, kRow, 96, 18, ty), kBandTypeItems));
  p.elements.push_back(control(3, "number", 110, kRow, 60, 18, freq));
  p.elements.push_back(qBox(control(4, "number", 174, kRow, 58, 18, q)));
  p.elements.push_back(shownWhen(control(5, "knob", 8, kRow + 22, 58, 44, gain), 2, {4.0, 5.0, 6.0}));
  p.elements.push_back(shownWhen(stagesBox(control(6, "number", 110, kRow + 22, 60, 18, stages)), 2, {0.0, 1.0, 2.0, 5.0, 6.0, 7.0}));
  BandInfo own;
  own.group = group;
  p.elements.push_back(shownWhen(dynamicSwitch(8, 174, kRow + 22, 58, own), 2, {4.0, 5.0, 6.0}));  // VS.11
  // (BR21.B: its oversampling is the strip's OS, panel.h "The strip")
  (void)k.mix(1.0);  // BR21.B: the strip's Mix
  return stamped(k.finish(groupDevice(group, o.inGroup, o.name.empty() ? std::string("Band") : o.name, o.active, std::move(p))), ModuleKind::EqBand);
}

Panel layBandPanel(const Panel& panel, const BandInfo& b) {
  Panel p = panel;
  float cut = 0.0f;  // the height the dynamic part had
  std::erase_if(p.elements, [&](const PanelElement& e) {
    if (e.text(kEqTag, "") != kTagDynamic) return false;
    cut = std::max(cut, e.y + e.h);
    return true;
  });
  uint32_t menuId = 0;  // the Type menu: the part is shown for the types with a gain
  for (PanelElement& e : p.elements) {
    if (e.binding(0) == nullptr) continue;
    if (e.binding(0)->device == b.type && e.kind == "menu") menuId = e.id;
    if (e.binding(0)->device == b.stages && (e.kind == "number" || e.kind == "bandstages")) e.kind = stagesKind(b);
  }
  if (cut > 0.0f) p.height -= kBandDynamicH;
  if (b.isDynamic) {
    uint32_t id = panel.nextId();
    const float y = p.height;
    auto bound = [](DeviceId v) { return Sig{v, std::string(kValueOutput)}; };
    auto put = [&](PanelElement e) {
      if (menuId != 0) e = shownWhen(std::move(e), menuId, {4.0, 5.0, 6.0});
      p.elements.push_back(tagged(std::move(e), kTagDynamic));
    };
    put(control(id++, "knob", 8, y, 52, 58, bound(b.threshold)));
    put(styled(control(id++, "knob", 64, y, 52, 58, bound(b.ratio)), {styleText("icon", "compress")}));
    put(styled(control(id++, "knob", 120, y, 52, 58, bound(b.attack)), {styleText("icon", "attack")}));
    put(styled(control(id++, "knob", 176, y, 52, 58, bound(b.release)), {styleText("icon", "release")}));
    put(sidechainPicker(id++, 8, y + 62, 116, b));
    put(gainNow(id++, 132, y + 62, 100, 30, b));
    p.height += kBandDynamicH;
  }
  for (PanelElement& e : p.elements)
    if (e.number("plate", 0.0) != 0.0) e.h = p.height;
  return p;
}

bool eqStripCannotFold(const Panel& p) noexcept {
  bool strip = false;
  for (const PanelElement& e : p.elements) {
    if (e.kind == kItemsKind) return false;
    strip = strip || e.text(kEqTag, "") == kTagStrip;
  }
  return strip;
}

Panel layEqStrip(const Panel& panel, const std::vector<BandInfo> (&bands)[2]) {
  Panel p;
  p.height = panel.height;
  uint32_t chains = 0;  // the chain tabs every column follows (0: none)
  uint32_t fold = 0;    // the strip's fold (its user's choice stays with it)
  DeviceId eq;
  for (const PanelElement& e : panel.elements) {
    if (e.text(kEqTag, "") == kTagStrip) continue;
    if (e.text(kEqTag, "") == kTagChains) chains = e.id;
    if (e.text(kEqTag, "") == kTagBands) fold = e.id;
    if (e.text(kEqTag, "") == kTagDisplay && e.binding() != nullptr) eq = e.binding()->device;
    p.elements.push_back(e);
  }
  // (VS.11: a dynamic band takes two columns, a static one exactly its one)
  auto columnsOf = [](const std::vector<BandInfo>& v) {
    return v.size() + static_cast<size_t>(std::count_if(v.begin(), v.end(), [](const BandInfo& b) { return b.isDynamic; }));
  };
  const size_t columns = std::max<size_t>({kMinColumns, columnsOf(bands[0]), columnsOf(bands[1])});
  p.width = kStripX + kColumnStep * static_cast<float>(columns) + 4.0f;
  uint32_t id = panel.nextId();
  if (fold == 0) {
    fold = id++;
    PanelElement f = element(fold, kItemsKind.data(), 8, kStripTop + 130, 72, 20, dataBinding(eq));
    f.setField(styleText("title", "Bands"));
    f.setField(styleNumber(std::string(kItemsWidestField), static_cast<double>(kColumnStep * kShownColumns)));
    if (!eq.valid()) f.bindings.clear();  // (its display is gone: the fold is view state)
    p.elements.push_back(tagged(std::move(f), kTagBands));
  }
  const size_t firstColumn = p.elements.size();
  uint32_t item = 0;
  for (uint32_t c = 0; c < 2; ++c) {
    size_t column = 0;
    for (size_t i = 0; i < bands[c].size(); ++i) {
      const size_t firstOfBand = p.elements.size();
      ++item;
      const BandInfo& b = bands[c][i];
      const float x = kStripX + kColumnStep * static_cast<float>(column);
      column += b.isDynamic ? 2 : 1;
      auto bound = [](DeviceId v) { return Sig{v, std::string(kValueOutput)}; };
      const std::vector<double> chainValues = c == 0 ? std::vector<double>{0.0, kWhenHidden} : std::vector<double>{1.0};
      // The column's plate: bound to the band (a Panel binding on a shape: it lights up while the band is selected on
      // the response display), shown with its chain.
      PanelElement plate = element(id++, "shape", x - 2.0f, kStripTop - 4.0f, kColumnW + 4.0f + (b.isDynamic ? kColumnStep : 0.0f), 160.0f,
                                   panelBinding(b.group));
      plate.setField(styleText("fill", "track"));
      plate.setField(styleNumber("opacity", b.painted ? 0.15 : 0.45));  // (a painted band steps back behind the user's own)
      plate.setField(styleText("stroke", "none"));
      plate.setField(styleNumber("radius", 4.0));
      plate.setField(styleNumber("band", static_cast<double>(i)));
      if (chains != 0) plate.when = Visibility{chains, chainValues};
      p.elements.push_back(tagged(std::move(plate), kTagStrip));
      const uint32_t typeMenu = id;
      if (b.type.valid()) {
        // The type as its glyph and short code (LP, PK …) in the band's colour (`band`: its index in the chain).
        PanelElement m = menu(control(id++, "bandtype", x, kStripTop, kColumnW, 18, bound(b.type)), kBandTypeItems);
        m.setField(styleNumber("band", static_cast<double>(i)));
        m = tagged(std::move(m), kTagStrip);
        if (chains != 0) m.when = Visibility{chains, chainValues};
        p.elements.push_back(std::move(m));
      }
      // The rest follow the Type menu (shown with it for these types), or the tabs when the band has no Type block.
      auto follow = [&](PanelElement e, std::vector<double> types) {
        if (b.type.valid()) e.when = Visibility{typeMenu, std::move(types)};
        else if (chains != 0) e.when = Visibility{chains, chainValues};
        return tagged(std::move(e), kTagStrip);
      };
      const std::vector<double> all{0, 1, 2, 3, 4, 5, 6, 7};
      PanelElement f = control(id++, "number", x, kStripTop + 22, kColumnW, 18, bound(b.frequency));
      f.setField(styleText("label", "-"));
      p.elements.push_back(follow(std::move(f), all));
      if (b.q.valid()) {
        PanelElement q = qBox(control(id++, "number", x, kStripTop + 44, kColumnW, 18, bound(b.q)));
        q.setField(styleText("label", "-"));
        p.elements.push_back(follow(std::move(q), all));
      }
      if (b.gain.valid()) {
        PanelElement g = control(id++, "slider", x, kStripTop + 66, kColumnW, 64, bound(b.gain));
        g.setField(styleText("orientation", "vertical"));
        p.elements.push_back(follow(std::move(g), b.type.valid() ? std::vector<double>{4, 5, 6} : all));
      }
      // The last row: Stages, and for the types with a gain the Dynamic switch (VS.11), beside each other for the shelves.
      auto stages = [&](float w, std::vector<double> types) {
        PanelElement s = stagesBox(control(id++, stagesKind(b), x, kStripTop + 134, w, 18, bound(b.stages)));
        s.setField(styleText("label", "-"));
        p.elements.push_back(follow(std::move(s), std::move(types)));
      };
      if (b.stages.valid() && b.type.valid()) {
        stages(kColumnW, {0, 1, 2, 7});
        stages(kStagesW, {5, 6});
      } else if (b.stages.valid()) {
        stages(b.gain.valid() ? kStagesW : kColumnW, all);
      }
      if (b.gain.valid() && b.type.valid())
        p.elements.push_back(follow(dynamicSwitch(id++, x + kStagesW + 2.0f, kStripTop + 134, kColumnW - kStagesW - 2.0f, b), {4, 5, 6}));
      if (b.isDynamic) {
        const float x2 = x + kColumnStep;
        auto row = [&](float y, DeviceId v, const char* field, const char* text, bool tenths) {
          PanelElement n = control(id++, "number", x2, kStripTop + y, kColumnW, 18, bound(v));
          n.setField(styleText("label", "-"));
          n.setField(styleText(field, text));
          if (tenths) n.setField(styleNumber("decimals", 1.0));
          p.elements.push_back(follow(std::move(n), {4, 5, 6}));
        };
        row(0, b.threshold, "prefix", "T ", true);
        row(22, b.ratio, "suffix", ":1", true);
        row(44, b.attack, "prefix", "A ", false);
        row(66, b.release, "prefix", "R ", false);
        p.elements.push_back(follow(sidechainPicker(id++, x2, kStripTop + 87, kColumnW, b), {4, 5, 6}));
        p.elements.push_back(follow(gainNow(id++, x2, kStripTop + 122, kColumnW, 30, b), {4, 5, 6}));
      }
      for (size_t k = firstOfBand; k < p.elements.size(); ++k) {
        p.elements[k].setField(styleNumber(std::string(kItemField), item));
        p.elements[k].setField(styleNumber(std::string(kItemRowField), c));
      }
    }
  }
  PanelElement bar = element(id++, kItemBarKind.data(), kStripX - 2.0f, kStripTop + 157.0f, kColumnStep * static_cast<float>(columns), 6, {});
  bar.bindings.clear();
  p.elements.push_back(tagged(std::move(bar), kTagStrip));
  for (size_t k = firstColumn; k < p.elements.size(); ++k) p.elements[k].setField(styleNumber(std::string(kFoldSectionField), fold));
  for (PanelElement& e : p.elements) {
    if (e.number("plate", 0.0) != 0.0) {
      e.w = p.width;
      e.h = p.height;
    }
  }
  return p;
}

BlockSet eqBlocks(IdSource& ids, const StockModuleOptions& o) {
  const DeviceId group = o.id.valid() ? o.id : ids.device();
  Kit k(ids, group);
  const Sig mode = k.val("Mode", stepped(3.0), 0.0);
  const Sig output = k.val("Output", detent(gainDb(-24.0, 24.0), 0.0), 0.0);
  const Sig edit = k.val("Edit Chain", stepped(2.0), 0.0);
  addRole(k, mode, kEqRoleSetting, static_cast<double>(EqRole::Mode));
  addRole(k, output, kEqRoleSetting, static_cast<double>(EqRole::Output));
  addRole(k, edit, kEqRoleSetting, static_cast<double>(EqRole::EditChain));
  // The chains: groups of bands in series.
  auto chainGroup = [&](const char* name, uint32_t which) {
    const DeviceId c = ids.device();
    auto g = std::make_shared<Device>(*makeGroup(c));
    g->name = name;
    g->group = group;
    g->settings = {DeviceValue{std::string(kBandChainSetting), static_cast<double>(which)}};
    k.b.set.devices.push_back(std::move(g));
    return c;
  };
  const DeviceId chainA = chainGroup("Chain A", 1), chainB = chainGroup("Chain B", 2);
  std::vector<BandInfo> bands[2];
  struct Default {
    uint32_t type;
    double hz;
  };
  constexpr Default kDefaults[] = {{5, 100.0}, {4, 400.0}, {4, 2500.0}, {6, 8000.0}};
  DeviceId at = chainA;
  std::string_view port = kGroupInPort;
  uint32_t n = 0;
  for (const Default& d : kDefaults) {
    EqBandOptions bo;
    bo.inGroup = chainA;
    bo.type = d.type;
    bo.freqHz = d.hz;
    bo.name = "Band " + std::to_string(++n);
    BlockSet b = eqBandBlocks(ids, bo);
    const BandInfo info = bandOfSet(b);
    bands[0].push_back(info);
    for (DevicePtr& dv : b.devices) k.b.set.devices.push_back(std::move(dv));
    for (Wire& w : b.wires) k.b.set.wires.push_back(std::move(w));
    k.b.wire(at, port, info.group, kMainPort);
    at = info.group;
    port = kMainPort;
  }
  k.b.wire(at, port, chainA, kGroupOutPort);
  k.b.wire(chainB, kGroupInPort, chainB, kGroupOutPort);  // (empty: In → Out)
  // The matrix (literal muxes on Mode: lower.h "Structural value blocks"). Stereo folds every op of it and of chain B
  // away; A's input is chosen before type inference, so A runs mono in L/R and M/S.
  const DeviceId chL = k.block("channel", "L", {{"x", k.in()}}), chR = k.block("channel", "R", {{"x", k.in()}});
  k.setting(chL, "index", 0.0);
  k.setting(chR, "index", 1.0);
  const Sig L{chL, "out"}, R{chR, "out"}, half = k.k(0.5);
  const Sig m1 = k.op("sub", "Mode - 1", {{"a", mode}, {"b", k.k(1.0)}});
  const Sig mid = k.op("mul", "M = (L + R) / 2", {{"a", k.op("add", "L + R", {{"a", L}, {"b", R}})}, {"b", half}});
  const Sig side = k.op("mul", "S = (L - R) / 2", {{"a", k.op("sub", "L - R", {{"a", L}, {"b", R}})}, {"b", half}});
  const Sig x = k.op("mux", "L or M", {{"index", m1}, {"in0", L}, {"in1", mid}});
  const Sig inA = k.op("mux", "into A", {{"index", mode}, {"in0", k.in()}, {"in1", x}});
  const Sig inB = k.op("mux", "into B", {{"index", m1}, {"in0", R}, {"in1", side}});
  k.b.wire(inA.dev, inA.port, chainA, kMainPort);
  k.b.wire(inB.dev, inB.port, chainB, kMainPort);
  const Sig outA{chainA, std::string(kMainPort)}, outB{chainB, std::string(kMainPort)};
  const DeviceId chA0 = k.block("channel", "A", {{"x", outA}});
  k.setting(chA0, "index", 0.0);
  const Sig a0{chA0, "out"};
  const Sig lr = k.op("pack", "(A, B)", {{"in0", a0}, {"in1", outB}});
  const Sig ms = k.op("pack", "(A + B, A - B)", {{"in0", k.op("add", "A + B", {{"a", a0}, {"b", outB}})},
                                                  {"in1", k.op("sub", "A - B", {{"a", a0}, {"b", outB}})}});
  const Sig y = k.op("mux", "L/R or M/S", {{"index", m1}, {"in0", lr}, {"in1", ms}});
  const Sig z = k.op("mux", "out", {{"index", mode}, {"in0", outA}, {"in1", y}});
  const DeviceId outGain = k.block("gain", "x output", {{"x", z}, {"g", output}});
  k.setting(outGain, "start", 1.0);
  k.out(Sig{outGain, "out"});
  // The panel: the controls on the left, the response display (the analyser on the EQ's output, its input dimmed; its
  // magnitude, phase and delay areas), the band strip on its right.
  Panel p;
  p.width = kStripX + kColumnStep * kMinColumns + 4.0f;
  p.height = kEqHeight;
  p.elements.push_back(plate(p.width, p.height, 6.0));
  PanelElement display = element(2, "response", kResponseX, kResponseY, kResponseW, kResponseH, signalBinding(group, "y"));
  display.bindings.push_back(signalBinding(group, std::string(kGroupInPort)));
  p.elements.push_back(tagged(std::move(display), kTagDisplay));
  p.elements.push_back(caption(3, 8, kStripTop - 2, 72, 12, "Mode"));
  p.elements.push_back(menu(control(4, "menu", 8, kStripTop + 12, 72, 18, mode), kEqModeItems));
  // The chain tabs: one bound to Edit Chain that the columns follow (shown when Mode ≠ Stereo; while it is hidden chain
  // A's columns show: kWhenHidden), under the two the user sees (the same block: L | R, M | S).
  PanelElement chains = shownWhen(control(5, "tabs", 8, kStripTop + 34, 72, 16, edit), 4, {1.0, 2.0});
  chains.setField(styleText("items", "A|B"));
  p.elements.push_back(tagged(std::move(chains), kTagChains));
  PanelElement lrTabs = shownWhen(control(6, "tabs", 8, kStripTop + 34, 72, 16, edit), 4, {1.0});
  lrTabs.setField(styleText("items", "L|R"));
  p.elements.push_back(std::move(lrTabs));
  PanelElement msTabs = shownWhen(control(7, "tabs", 8, kStripTop + 34, 72, 16, edit), 4, {2.0});
  msTabs.setField(styleText("items", "M|S"));
  p.elements.push_back(std::move(msTabs));
  p.elements.push_back(control(8, "knob", 8, kStripTop + 56, 72, 64, output));
  // (BR21.B: the EQ's oversampling — its group's setting, one up / down conversion for every band — is the strip's OS)
  p = layEqStrip(p, bands);
  (void)k.mix(1.0);  // BR21.B: the strip's Mix
  return stamped(k.finish(groupDevice(group, o.inGroup, o.name.empty() ? std::string("EQ") : o.name, o.active, std::move(p))), ModuleKind::Eq);
}

// ---- DT.1: the Delay Tap --------------------------------------------------------------------------------------------

namespace {

using NK = NoteValueKind;
// Straight s, triplet 2/3 s, dotted 3/2 s for s = 1/64 … 1/1 note (1/16 … 4 beats), in ascending duration: T(n) < S(n) <
// T(n+1) < D(n) < S(n+1) (4/3 s < 3/2 s). DT.3: each named as the reduced fraction of a whole note it lasts ("1/12", not
// "1/8T"; "3/16", not "1/8.").
constexpr std::array<NoteValue, 21> kNoteValues = {{
    {1.0 / 24.0, "1/96", NK::Triplet}, {1.0 / 16.0, "1/64", NK::Straight}, {1.0 / 12.0, "1/48", NK::Triplet},
    {3.0 / 32.0, "3/128", NK::Dotted}, {1.0 / 8.0, "1/32", NK::Straight},  {1.0 / 6.0, "1/24", NK::Triplet},
    {3.0 / 16.0, "3/64", NK::Dotted},  {1.0 / 4.0, "1/16", NK::Straight},  {1.0 / 3.0, "1/12", NK::Triplet},
    {3.0 / 8.0, "3/32", NK::Dotted},   {1.0 / 2.0, "1/8", NK::Straight},   {2.0 / 3.0, "1/6", NK::Triplet},
    {3.0 / 4.0, "3/16", NK::Dotted},   {1.0, "1/4", NK::Straight},         {4.0 / 3.0, "1/3", NK::Triplet},
    {3.0 / 2.0, "3/8", NK::Dotted},    {2.0, "1/2", NK::Straight},         {8.0 / 3.0, "2/3", NK::Triplet},
    {3.0, "3/4", NK::Dotted},          {4.0, "1/1", NK::Straight},         {6.0, "3/2", NK::Dotted},
}};

}  // namespace

std::span<const NoteValue> noteValues() noexcept { return kNoteValues; }

double noteValueSeconds(uint32_t index, double bpm) noexcept {
  const NoteValue& v = kNoteValues[std::min<size_t>(index, kNoteValues.size() - 1)];
  const double s = v.beats * 60.0 / std::max(bpm, 1e-6);
  return std::min(s, kDelayTapMaxSeconds);
}

dsp::Curve delayTimeCurve() {
  // ms(x) = 62.5 · (e^(k·x) − 1), k = 2·ln 9 = ln 81: Exp0's bend is arg · ln 2, so arg = log2(81).
  dsp::Curve c = withUnit(dsp::curvePreset(dsp::CurvePreset::Exp0, 0.0, kDelayTapMaxSeconds, std::log2(81.0)), dsp::CurveUnit::Seconds);
  return c;
}

DelayRole delayRole(const Device& d) noexcept {
  const double v = settingOf(d, kDelayRoleSetting);
  return v >= 1.0 && v <= 4.0 && v == std::floor(v) ? static_cast<DelayRole>(static_cast<uint8_t>(v)) : DelayRole::None;
}

BlockSet delayTapBlocks(IdSource& ids, const DelayTapOptions& o, DelayTapRoles* roles) {
  DelayTapRoles r;
  r.group = o.id.valid() ? o.id : ids.device();
  Kit k(ids, r.group);
  const std::string y(kValueOutput);
  const Sig time{k.b.value("Time", delayTimeCurve(), o.time), y};
  const double syncCount = static_cast<double>(kNoteValues.size());
  const Sig sync{k.b.value("Sync", stepped(syncCount), std::min<double>(o.sync, syncCount - 1.0) / (syncCount - 1.0)), y};
  const Sig mode{k.b.value("Mode", stepped(2.0), o.mode != 0 ? 1.0 : 0.0), y};
  addRole(k, time, kDelayRoleSetting, static_cast<double>(DelayRole::Time));
  addRole(k, sync, kDelayRoleSetting, static_cast<double>(DelayRole::Sync));
  addRole(k, mode, kDelayRoleSetting, static_cast<double>(DelayRole::Mode));
  // DT.4: Repitch (0) / Crossfade (1), straight into delay_fade's `crossfade` (a param-rate input: no recompile).
  const Sig glide{k.b.value("Glide", stepped(2.0), o.glide != 0 ? 1.0 : 0.0), y};
  addRole(k, glide, kDelayRoleSetting, static_cast<double>(DelayRole::Glide));
  r.time = time.dev, r.sync = sync.dev, r.mode = mode.dev, r.glide = glide.dev;
  // The note value's beats, ARITHMETIC (not a mux chain: a stepped block reaching a mux index would lower as a literal
  // choice — lower.h "Structural value blocks" — so a sync step or a mode switch would recompile the unit instead of
  // gliding): a nested group "Note Value" (its In the Sync index i, its Out the beats). The ascending list is periodic
  // from i = 1: j = i − 1, g = floor(j / 3), r = j − 3g gives S(g), T(g+1), D(g) for r = 0, 1, 2, i.e. 2^g / 16 beats ×
  // f(r), f = 1 + r·(5 − r)/12 (1, 4/3, 3/2); its two ends corrected: i = 0 is 1/64T (not D(−1)), i = 20 is 1/1. (not
  // T(7)). Param rate: one Control-region evaluation per block in which Sync changes (tests/document/test_delay_tap.cpp
  // checks it against noteValues()).
  Sig beats;
  {
    const DeviceId sub = ids.device();
    auto g = std::make_shared<Device>(*makeGroup(sub));
    g->name = "Note Value";
    g->group = r.group;
    k.b.set.devices.push_back(std::move(g));
    k.b.wire(sync.dev, sync.port, sub, kMainPort);
    const DeviceId outer = k.b.group;
    k.b.group = sub;
    const Sig i{sub, std::string(kGroupInPort)};
    auto op2 = [&](const char* atom, const char* name, const Sig& a, const Sig& b) { return k.op(atom, name, {{"a", a}, {"b", b}}); };
    const Sig j = op2("sub", "j = i - 1", i, k.k(1.0));
    const Sig gi = k.op("floor", "g", {{"x", op2("div", "j / 3", j, k.k(3.0))}});
    const Sig rem = op2("sub", "r = j - 3g", j, op2("mul", "3g", gi, k.k(3.0)));
    const Sig straight = op2("mul", "2^g / 16", op2("pow", "2^g", k.k(2.0), gi), k.k(1.0 / 16.0));
    const Sig f = op2("add", "f(r)", k.k(1.0), op2("mul", "r (5 - r) / 12", rem, op2("mul", "(5 - r) / 12", op2("sub", "5 - r", k.k(5.0), rem), k.k(1.0 / 12.0))));
    const Sig base = op2("mul", "S(g) f(r)", straight, f);
    auto edge = [&](const Sig& x, const char* name) {  // clip(x, 0, 1): 1 at the end, 0 elsewhere (i whole)
      return k.op("clip", name, {{"x", x}, {"lo", k.k(0.0)}, {"hi", k.k(1.0)}});
    };
    const Sig top = op2("mul", "+ 2/3 at 1/1.", edge(op2("sub", "i - 19", i, k.k(19.0)), "i = 20"), k.k(6.0 - 16.0 / 3.0));
    const Sig bottom = op2("mul", "- 1/192 at 1/64T", edge(op2("sub", "1 - i", k.k(1.0), i), "i = 0"), k.k(1.0 / 24.0 - 3.0 / 64.0));
    const Sig b = op2("add", "beats", op2("add", "+ top", base, top), bottom);
    k.b.wire(b.dev, b.port, sub, kGroupOutPort);
    k.b.group = outer;
    beats = Sig{sub, std::string(kMainPort)};
  }
  // Sync seconds = min(beats · 60 / bpm, 5); the delay = lerp(time, sync, Mode) (arithmetic for the same reason; Mode
  // is 0 or 1). Param rate: a Control region, both computed per block in which an input changes (a few ops).
  const Sig bpm = k.op("transport.bpm", "tempo", {});
  const Sig synced = k.op("min", "≤ 5 s", {{"a", k.op("div", "· 60 / bpm", {{"a", k.op("mul", "beats · 60", {{"a", beats}, {"b", k.k(60.0)}})}, {"b", bpm}})},
                                           {"b", k.k(kDelayTapMaxSeconds)}});
  const Sig seconds = k.op("lerp", "ms / sync", {{"a", time}, {"b", synced}, {"t", mode}});
  r.delay = k.block("delay_fade", "delay", {{"x", k.in()}, {"time", seconds}, {"crossfade", glide}});
  k.setting(r.delay, "max", kDelayTapMaxSeconds);
  k.setting(r.delay, "fade", kDelayTapFadeSeconds);
  k.out(Sig{r.delay, "out"});
  // The panel: the plate and one tempo slider (its tempo markings above, the readout, the ms / ♪ and magnet buttons below).
  Panel p;
  p.width = 168.0f;
  p.height = 64.0f;
  p.elements.push_back(plate(p.width, p.height, 8.0));
  PanelElement s = element(2, "temposlider", 0, 0, p.width, p.height, controlBinding(time.dev, std::string(kValueParam)));
  s.bindings.push_back(controlBinding(sync.dev, std::string(kValueParam)));
  s.bindings.push_back(controlBinding(mode.dev, std::string(kValueParam)));
  s.bindings.push_back(controlBinding(glide.dev, std::string(kValueParam)));
  p.elements.push_back(std::move(s));
  if (roles != nullptr) *roles = r;
  (void)k.mix(1.0);  // BR21.B: the strip's Mix
  return stamped(k.finish(groupDevice(r.group, o.inGroup, o.name.empty() ? std::string("Delay Tap") : o.name, o.active, std::move(p))), ModuleKind::DelayTap);
}

// ---- DY.4: the Compressor (modules.h "the Compressor"; docs/plans/DY.md "DY.4") ------------------------------------

namespace {

// Three values a < b < c at the positions 0, ½, 1 (a chip each: tabs set index / 2), multiples of `step`: a stepped
// curve, so a block on it feeds a const input as a literal (lower.h "Structural value blocks": constFeeds). The
// Compressor's Lookahead is 0 / 1 / 10 ms in seconds (DY.6's Limiter: 1.5 / 3 / 6 ms).
dsp::Curve threeChoiceCurve(double a, double b, double c, double step, dsp::CurveUnit unit) {
  dsp::Curve k = linear(a, c, unit);
  k.segments = 2;
  k.points[0] = {0.0, 0.0};
  k.points[1] = {0.5, (b - a) / (c - a)};
  k.points[2] = {1.0, 1.0};
  k.shapes[0] = k.shapes[1] = dsp::CurveSegment{};
  k.step = step;
  k.preset = dsp::CurvePreset::Custom;
  return k;
}

// The same for n ascending values (2 ≤ n ≤ kMaxCurveSegments + 1) at the positions i / (n − 1) (EF.1: the Envelope
// Follower's Lookahead, 0 / 1 / 5 / 10 / 20 ms).
dsp::Curve choiceCurve(std::span<const double> values, double step, dsp::CurveUnit unit) {
  const size_t n = values.size();
  const double a = values.front(), c = values.back();
  dsp::Curve k = linear(a, c, unit);
  k.segments = static_cast<uint8_t>(n - 1);
  for (size_t i = 0; i < n; ++i) k.points[i] = {static_cast<double>(i) / static_cast<double>(n - 1), (values[i] - a) / (c - a)};
  for (size_t i = 0; i + 1 < n; ++i) k.shapes[i] = dsp::CurveSegment{};
  k.step = step;
  k.preset = dsp::CurvePreset::Custom;
  return k;
}

// A child group `name` of the Kit's current group (its members built by `body` while it is the Kit's group).
template <class F>
DeviceId childGroup(Kit& k, IdSource& ids, const char* name, F&& body) {
  const DeviceId g = ids.device();
  auto d = std::make_shared<Device>(*makeGroup(g));
  d->name = name;
  d->group = k.b.group;
  k.b.set.devices.push_back(std::move(d));
  const DeviceId outer = k.b.group;
  k.b.group = g;
  body(g);
  k.b.group = outer;
  return g;
}

// The dynamics follower (DY.4; DY.6's Limiter too): follow(x, attack, release), or with Auto on max(follow(x, a, rel / 4),
// follow(x, a, rel · 4) − 3 dB) — of reduction on a dB signal, × 10^(−3/20) on a linear level: a short transient
// recovers at rel / 4, a long stretch of reduction lets go of its last 3 dB at rel · 4. A mux on the literal Auto: one
// path computed. rel / 4 and rel · 4 are made once (with the follower), shared by every call.
struct Follower {
  Kit& k;
  Sig attack, release, autoRelease, relFast, relSlow;
  Follower(Kit& kit, Sig a, Sig rel, Sig on)
      : k(kit), attack(std::move(a)), release(std::move(rel)), autoRelease(std::move(on)) {
    relFast = k.op("mul", "release / 4", {{"a", release}, {"b", k.k(0.25)}});
    relSlow = k.op("mul", "release x 4", {{"a", release}, {"b", k.k(4.0)}});
  }
  Sig operator()(const Sig& x, bool linearLevel, const std::string& name) const {
    auto follow = [&](const Sig& rel, const std::string& n) {
      return k.op("follow", n, {{"x", x}, {"attack", attack}, {"release", rel}});
    };
    const Sig plain = follow(release, name);
    const Sig fast = follow(relFast, name + " fast"), slow = follow(relSlow, name + " slow");
    const Sig held = linearLevel
                         ? k.op("mul", "slow - 3 dB", {{"a", slow}, {"b", k.k(std::pow(10.0, -kCompressorAutoOffsetDb / 20.0))}})
                         : k.op("sub", "slow - 3 dB", {{"a", slow}, {"b", k.k(kCompressorAutoOffsetDb)}});
    const Sig both = k.op("max", name + " auto", {{"a", fast}, {"b", held}});
    return k.op("mux", name + " auto?", {{"index", autoRelease}, {"in0", plain}, {"in1", both}});
  }
};

// The SIDECHAIN section of a dynamics module (the Compressor, the Envelope Follower: one code): the value blocks
// Sidechain (set to 1 by the cablesource picker when a source is picked), Mix and Listen, and the child group
// "Sidechain" — its In is where a cable from another track lands (a compensated sidechain: lower.h "Sidechains");
// inside: In → [an EQ Band (High Pass 100 Hz), chosen by EQ On] → a smoothed Gain → Out. `det` is what the detector
// hears: In, or with Sidechain on lerp(In, SC, Mix) (a literal mux: off, nothing of the section is computed).
struct SidechainSection {
  Sig on, mix, listen, eqOn, eqFreq, gain, det;
  DeviceId group;
};
// `listen`: with the Listen switch (the Compressor's: its output becomes the detector; MX.5: the Envelope Follower has
// no audio output to put it on).
SidechainSection sidechainSection(Kit& k, IdSource& ids, bool listen = true) {
  SidechainSection s;
  const std::string y(kValueOutput);
  s.on = k.val("Sidechain", stepped(2), 0.0);
  s.mix = k.val("Mix", linear(0.0, 1.0, dsp::CurveUnit::Percent), 1.0);
  if (listen) s.listen = k.val("Listen", stepped(2), 0.0);
  auto mux = [&](const Sig& index, const Sig& in0, const Sig& in1, std::string n) {
    return k.op("mux", std::move(n), {{"index", index}, {"in0", in0}, {"in1", in1}});
  };
  s.group = childGroup(k, ids, "Sidechain", [&](DeviceId g) {
    s.eqOn = k.val("EQ On", stepped(2), 0.0);
    s.gain = k.val("Gain", detent(gainDb(-24.0, 24.0), 0.0), 0.0);
    EqBandOptions bo;
    bo.inGroup = g;
    bo.name = "EQ";
    bo.type = 1;  // High Pass
    bo.freqHz = 100.0;
    BlockSet band = eqBandBlocks(ids, bo);
    const BandInfo bi = bandOfSet(band);
    s.eqFreq = Sig{bi.frequency, y};
    for (DevicePtr& d : band.devices) k.b.set.devices.push_back(std::move(d));
    for (Wire& w : band.wires) k.b.set.wires.push_back(std::move(w));
    k.b.wire(g, kGroupInPort, bi.group, kMainPort);
    const Sig eqd = mux(s.eqOn, k.in(), Sig{bi.group, std::string(kMainPort)}, "EQ?");
    const DeviceId gd = k.block("gain", "x gain", {{"x", eqd}, {"g", s.gain}});
    k.setting(gd, "start", 1.0);
    k.out(Sig{gd, "out"});
  });
  const Sig in = k.in();
  const Sig mixed = k.op("lerp", "In / SC", {{"a", in}, {"b", Sig{s.group, std::string(kMainPort)}}, {"t", s.mix}});
  s.det = mux(s.on, in, mixed, "sidechain?");
  return s;
}

// Its panel part (PU.3, docs/plans/PU.md principle 2): a fold section "Sidechain" under what the panel holds so far,
// folded by default, its header lit while Sidechain (or Listen) is on: On and Listen, the cablesource picker, the Gain
// and Mix knobs, EQ and its frequency (shown while EQ is on), then a band closing the section (the folded panel keeps
// its bottom margin). Starts at p.height (p.width set); sets p.height, the plate's height and p.fit. Element ids id0 …
// id0 + 8: the fold id0, the band id0 + 1, On id0 + 2, Source id0 + 3 (what the Envelope Follower's hosts copy:
// efSidechainAt), Gain, Mix, EQ, its frequency, Listen. BR21.G: and kSidechainJackId, the SIDECHAIN INPUT's jack (panel.h
// "jack": the closed block's pin for the Sidechain group's input) at the right of the fold's header — always shown,
// folded or not, so a cable can be dragged onto it from any earlier point of the chain or another track (the picker
// shows what it brings).
constexpr uint32_t kSidechainJackId = 90;  // (above every dynamics panel's own ids; efSidechainAt copies it)
void sidechainPanel(Panel& p, const SidechainSection& s, uint32_t id0) {
  p.fit = true;
  const float fy = p.height, sy = fy + 18.0f;
  PanelElement fold = element(id0, std::string(kFoldKind).c_str(), 8, fy, p.width - 16.0f, 14, {});
  fold.bindings.clear();
  fold.setField(styleText("title", "Sidechain"));
  fold.setField(styleNumber("open", 0.0));
  fold.setField(styleText("lit", std::to_string(id0 + 2) + (s.listen.dev.valid() ? "|" + std::to_string(id0 + 8) : std::string())));
  p.elements.push_back(std::move(fold));
  p.elements.push_back(element(kSidechainJackId, "jack", p.width - 24.0f, fy + 2.0f, 10, 10, inputBinding(s.group)));  // BR21.G
  p.elements.push_back(button(control(id0 + 2, "toggle", 8, sy, 40, 18, s.on), "On"));
  if (s.listen.dev.valid()) p.elements.push_back(button(control(id0 + 8, "toggle", 52, sy, 72, 18, s.listen), "Listen"));
  PanelElement source = element(id0 + 3, "cablesource", 8, sy + 24, 116, 30, inputBinding(s.group));
  source.bindings.push_back(controlBinding(s.on.dev, std::string(kValueParam)));
  source.setField(styleText("label", "Source"));
  p.elements.push_back(std::move(source));
  p.elements.push_back(control(id0 + 4, "knob", 132, sy, 52, 58, s.gain));
  p.elements.push_back(styled(control(id0 + 5, "knob", 186, sy, 52, 58, s.mix), {styleText("icon", "mix")}));
  p.elements.push_back(styled(button(control(id0 + 6, "toggle", 242, sy + 4, 52, 18, s.eqOn), "EQ"), {styleText("icon", "highpass")}));
  p.elements.push_back(shownWhen(control(id0 + 7, "number", 242, sy + 28, 52, 18, s.eqFreq), id0 + 6, {1.0}));
  p.height = sy + 58.0f;
  PanelElement foot = element(id0 + 1, std::string(kFoldKind).c_str(), 8, p.height + 2.0f, 16, 1, {});
  foot.bindings.clear();
  foot.setField(styleText("look", "band"));
  p.elements.push_back(std::move(foot));
  p.height += 8.0f;
  p.elements.front().h = p.height;
}

// The linked level of the stereo signal `det` (the Compressor's and the Envelope Follower's detector): Peak
// max(|L|, |R|), or RMS sqrt(5 ms mean of max(L², R²)), by the literal `detector` (only the chosen one is computed).
Sig linkedLevel(Kit& k, const Sig& det, const Sig& detector) {
  auto mul = [&](const Sig& a, const Sig& b, std::string n) { return k.op("mul", std::move(n), {{"a", a}, {"b", b}}); };
  auto max = [&](const Sig& a, const Sig& b, std::string n) { return k.op("max", std::move(n), {{"a", a}, {"b", b}}); };
  const DeviceId chL = k.block("channel", "L", {{"x", det}}), chR = k.block("channel", "R", {{"x", det}});
  k.setting(chL, "index", 0.0);
  k.setting(chR, "index", 1.0);
  const Sig L{chL, "out"}, R{chR, "out"};
  const Sig peak = max(k.op("abs", "|L|", {{"x", L}}), k.op("abs", "|R|", {{"x", R}}), "peak");
  const DeviceId win = k.block("window", "5 ms mean", {{"x", max(mul(L, L, "L^2"), mul(R, R, "R^2"), "max(L^2, R^2)")}});
  k.setting(win, "time", kCompressorRmsSeconds);
  k.setting(win, "op", 2.0);
  const Sig rms = k.op("sqrt", "rms", {{"x", Sig{win, "out"}}});
  const std::array<Sig, 2> levels = {peak, rms};
  return k.choose(detector, levels, "level");
}

}  // namespace

// ---- VS.11: the dynamic part of an EQ band (modules_eq.h "DYNAMIC BAND"; docs/plans/VS.md) ---------------------------
//
//   Listen: In ─┐ (normal)                        In ───────────────────────────────┐
//   chain's In ─┴→ Listen → Sidechain → (L, R) → band_dynamics → share ─→ lerp(In, filtered, share) ─┐
//   other track ───────────┘                     filtered ───────────────────────────┴─ mux on Dynamic → Out
//
// The filter is the band's own svf, designed at the full Gain: nothing in it moves with the level. In and not the filter's
// input: they are the same signal.
BlockSet bandDynamicsBlocks(IdSource& ids, const BandInfo& band, DeviceId filtered, std::string_view port) {
  Kit k(ids, band.group);
  auto mux = [&](const Sig& index, const Sig& in0, const Sig& in1, std::string n) {
    return k.op("mux", std::move(n), {{"index", index}, {"in0", in0}, {"in1", in1}});
  };
  auto bound = [](DeviceId v) { return Sig{v, std::string(kValueOutput)}; };
  auto control = [&](const char* name, const dsp::Curve& c, double value, BandRole role) {
    const Sig s = k.val(name, c, value);
    addRole(k, s, kBandRoleSetting, static_cast<double>(role));
    return s;
  };
  const Sig on = control("Dynamic", stepped(2.0), 1.0, BandRole::Dynamic);
  const Sig threshold = control("Threshold", bandThresholdCurve(), kBandThresholdDb, BandRole::Threshold);
  const Sig ratio = control("Ratio", bandRatioCurve(), kBandRatio, BandRole::Ratio);
  const Sig attack = control("Attack", bandAttackCurve(), kBandAttackSeconds, BandRole::Attack);
  const Sig release = control("Release", bandReleaseCurve(), kBandReleaseSeconds, BandRole::Release);
  // What it hears: two groups that pass their input on, each a place for a cable (the picture above).
  auto place = [&](const char* name, BandRole role, const Sig& normal) {
    const DeviceId g = childGroup(k, ids, name, [&](DeviceId) { k.out(k.in()); });
    k.setting(g, std::string(kBandRoleSetting), static_cast<double>(role));
    k.b.wire(normal.dev, normal.port, g, kMainPort);
    k.b.set.wires.back().normal = true;
    return Sig{g, std::string(kMainPort)};
  };
  const Sig listen = place("EQ Input", BandRole::Listen, k.in());
  const Sig heard = place("Sidechain", BandRole::Sidechain, listen);
  // As a pair, whatever arrives: a mono signal (a chain in L/R or M/S) on both sides, a stereo one as it is.
  const Sig pair = k.op("add", "as a pair", {{"a", heard}, {"b", k.op("pack", "(0, 0)", {{"in0", k.k(0.0)}, {"in1", k.k(0.0)}})}});
  const DeviceId l = k.block("channel", "L", {{"x", pair}}), r = k.block("channel", "R", {{"x", pair}});
  k.setting(l, "index", 0.0);
  k.setting(r, "index", 1.0);
  for (const DeviceId c : {l, r}) k.setting(c, std::string(kChannelWholeSetting), 1.0);  // (mono lanes: each lane is both)
  const Sig share = k.op("band_dynamics", "how much of it", {{"x", Sig{l, "out"}},
                                                             {"xr", Sig{r, "out"}},
                                                             {"cutoff", bound(band.frequency)},
                                                             {"q", bound(band.q)},
                                                             {"gain", bound(band.gain)},
                                                             {"threshold", threshold},
                                                             {"ratio", ratio},
                                                             {"attack", attack},
                                                             {"release", release},
                                                             {"mode", bound(band.type)}});
  const Sig full{filtered, std::string(port)};
  const Sig now = k.op("lerp", "what it does now", {{"a", k.in()}, {"b", full}, {"t", share}});
  // Only the types with a gain (4, 5, 6) are ever dynamic: literals, folded (lower.h "Structural value blocks").
  const Sig type = bound(band.type), off = k.k(0.0);
  const Sig from4 = mux(k.op("sub", "Type - 3", {{"a", type}, {"b", k.k(3.0)}}), off, on, "Type >= 4?");
  const Sig acts = mux(k.op("sub", "Type - 6", {{"a", type}, {"b", k.k(6.0)}}), from4, off, "Type <= 6?");
  k.out(mux(acts, full, now, "dynamic?"));
  BlockSet set;
  set.devices = std::move(k.b.set.devices);
  set.wires = std::move(k.b.set.wires);
  return set;
}

BlockSet compressorBlocks(IdSource& ids, const StockModuleOptions& o) {
  const DeviceId group = o.id.valid() ? o.id : ids.device();
  Kit k(ids, group);
  auto mul = [&](const Sig& a, const Sig& b, std::string n) { return k.op("mul", std::move(n), {{"a", a}, {"b", b}}); };
  auto sub = [&](const Sig& a, const Sig& b, std::string n) { return k.op("sub", std::move(n), {{"a", a}, {"b", b}}); };
  auto max = [&](const Sig& a, const Sig& b, std::string n) { return k.op("max", std::move(n), {{"a", a}, {"b", b}}); };
  auto mux = [&](const Sig& index, const Sig& in0, const Sig& in1, std::string n) {
    return k.op("mux", std::move(n), {{"index", index}, {"in0", in0}, {"in1", in1}});
  };
  // The controls (the panel's labels are the blocks' names; the Gain Computer's own are inside it).
  const Sig attack = k.val("Attack", attackCurve(), 0.002);
  const Sig release = k.val("Release", releaseCurve(), 0.05);
  const Sig autoRelease = k.val("Auto", stepped(2), 0.0);
  const Sig makeup = k.val("Makeup", detent(linear(-24.0, 24.0, dsp::CurveUnit::Db), 0.0), 0.0);
  const Sig dryWet = k.mix(1.0);  // BR21.B: the strip's Mix
  const Sig detector = k.val("Detector", stepped(2), 0.0);  // Peak | RMS (Q261: the detector and the law are two switches)
  const Sig law = k.val("Law", stepped(2), 0.0);            // Compress | Expand
  const Sig envelope = k.val("Envelope", stepped(2), 0.0);  // Log | Lin
  const Sig lookahead = k.val("Lookahead", threeChoiceCurve(0.0, 0.001, 0.010, 0.001, dsp::CurveUnit::Seconds), 0.0);
  // The sidechain section (shared: sidechainSection) and the linked level (linkedLevel), either law with either.
  const SidechainSection sc = sidechainSection(k, ids);
  const Sig& listen = sc.listen;
  const Sig in = k.in();
  const Sig& det = sc.det;
  const Sig level = linkedLevel(k, det, detector);
  // The follower (Auto release: Follower above).
  const Follower follower(k, attack, release, autoRelease);
  // Envelope Lin: the follower on the linear level before the computer.
  const Sig levelEnv = mux(envelope, level, follower(level, true, "level env"), "lin?");
  const Sig db = k.op("fast_gain_to_db", "level dB", {{"gain", max(levelEnv, k.k(1e-6), ">= -120 dB")}});
  // The Gain Computer (memoryless: In = level dB, Out = reduction dB ≥ 0; the transfer display draws it).
  Sig threshold, ratio, knee;
  const DeviceId gc = childGroup(k, ids, "Gain Computer", [&](DeviceId) {
    threshold = k.val("Threshold", linear(-60.0, 0.0, dsp::CurveUnit::Db), -20.0);
    ratio = k.val("Ratio", octave(1.0, 100.0), 4.0);
    knee = k.val("Knee", linear(0.0, 24.0, dsp::CurveUnit::Db), 6.0);
    const Sig x = k.in();
    const Sig& expand = law;  // 1 for Expand (a literal: the muxes fold)
    const Sig s = mux(expand, sub(x, threshold, "over = x - T"), sub(threshold, x, "under = T - x"), "s");
    const Sig halfW = mul(knee, k.k(0.5), "W / 2");
    const Sig kn = k.op("clip", "k = clip(s + W/2, 0, W)",
                        {{"x", k.op("add", "s + W/2", {{"a", s}, {"b", halfW}})}, {"lo", k.k(0.0)}, {"hi", knee}});
    const Sig inv2W = k.op("div", "1 / 2W", {{"a", k.k(0.5)}, {"b", max(knee, k.k(1e-3), "max(W, 1e-3)")}});
    const Sig beyond = max(k.k(0.0), sub(s, halfW, "s - W/2"), "max(0, s - W/2)");
    const Sig body = k.op("muladd", "k^2 / 2W + max(0, s - W/2)", {{"a", mul(kn, kn, "k^2")}, {"b", inv2W}, {"c", beyond}});
    const Sig slope = mux(expand, sub(k.k(1.0), k.op("div", "1 / R", {{"a", k.k(1.0)}, {"b", ratio}}), "1 - 1/R"),
                          sub(ratio, k.k(1.0), "R - 1"), "slope");
    const Sig gr = mul(slope, body, "reduction");
    k.out(mux(expand, gr, k.op("min", "<= 70 dB", {{"a", gr}, {"b", k.k(kCompressorExpandCapDb)}}), "expand cap?"));
  });
  k.b.wire(db.dev, db.port, gc, kMainPort);
  const Sig computed{gc, std::string(kMainPort)};
  // Envelope Log: the follower on the reduction. GR (≥ 0) is the meter's, the jack's and the gain's.
  const Sig grEnv = mux(envelope, follower(computed, false, "GR env"), computed, "log?");
  const Sig gr = max(grEnv, k.k(0.0), "GR");
  // out = latency(In, 0, Lookahead) · gain_add(1, g − 1, Dry/Wet), g = 10^((Makeup − GR) / 20); Listen: the detector's In.
  const DeviceId lat = k.block("latency", "lookahead", {{"x", in}, {"time", lookahead}});
  k.setting(lat, "frames", 0.0);
  const Sig g = k.op("fast_db_to_gain", "gain", {{"db", sub(makeup, gr, "makeup - GR")}});
  // (BR21.B: the dry / wet is the strip's Mix, its dry aligned to the lookahead by the lowering)
  const Sig wet = mul(Sig{lat, "out"}, g, "x gain");
  const Sig out = mux(listen, wet, det, "listen?");
  k.out(out);
  // The panel: the curve, the GR and Out meters (labelled, dB scales: AU.dsp RB-DY L13) and the GR jack; the knobs
  // (Auto under Release, the Envelope chips under Knee; PU.3: Ratio, Attack, Release and Dry/Wet with their live glyphs);
  // the Lookahead, Detector and Law chips; the sidechain section folded under them (fit).
  Panel p;
  p.width = 394.0f;
  p.height = 182.0f;
  p.elements.push_back(plate(p.width, p.height, 6.0));
  p.elements.push_back(styled(element(2, "transfer", 8, 8, 124, 124, signalBinding(gc, std::string(kGroupInPort))),
                              {styleText("units", "db"), styleText("output", "reduction"), styleNumber("min", -60.0),
                               styleNumber("max", 6.0), styleNumber("dot", 1.0)}));
  p.elements.push_back(styled(element(3, "meter", 134, 8, 18, 124, signalBinding(gr.dev, gr.port)),
                              {styleText("mode", "reduction"), styleNumber("range", 24.0), styleNumber("scale", 7.0)}));
  p.elements.push_back(styled(element(31, "meter", 152, 8, 18, 124, signalBinding(out.dev, out.port)),
                              {styleNumber("floor", -48.0), styleNumber("scale", 7.0)}));
  auto meterLabel = [&](uint32_t id, float x0, const char* text) {
    PanelElement cap = caption(id, x0, 133, 18, 10, text);
    cap.setField(styleNumber("size", 7.5));
    cap.setField(styleText("align", "centre"));
    p.elements.push_back(std::move(cap));
  };
  meterLabel(32, 134, "GR");
  meterLabel(33, 152, "Out");
  p.elements.push_back(styled(element(4, "modsource", 142, 148, 20, 28, signalBinding(gr.dev, gr.port)), {styleText("label", "GR")}));
  constexpr float kCol = 54.0f, kX0 = 172.0f;
  p.elements.push_back(control(5, "knob", kX0, 8, 52, 58, threshold));
  p.elements.push_back(styled(control(6, "knob", kX0 + kCol, 8, 52, 58, ratio), {styleText("icon", "compress")}));
  p.elements.push_back(control(7, "knob", kX0 + 2 * kCol, 8, 52, 58, knee));
  p.elements.push_back(control(8, "knob", kX0 + 3 * kCol, 8, 52, 58, makeup));
  p.elements.push_back(styled(control(9, "knob", kX0, 68, 52, 58, attack), {styleText("icon", "attack")}));
  p.elements.push_back(styled(control(10, "knob", kX0 + kCol, 68, 52, 58, release), {styleText("icon", "release")}));
  p.elements.push_back(button(control(11, "toggle", kX0 + kCol + 4, 126, 44, 15, autoRelease), "Auto"));
  (void)dryWet;
  auto chips = [&](uint32_t id, float x, float yy, float w, const Sig& v, const char* label, const char* items) {
    PanelElement c = caption(id, x, yy, w, 10, label);
    c.setField(styleNumber("size", 7.5));
    p.elements.push_back(std::move(c));
    PanelElement t = control(id + 1, "tabs", x, yy + 12, w, 16, v);
    t.setField(styleText("items", items));
    p.elements.push_back(std::move(t));
  };
  chips(13, 8, 146, 124, lookahead, "Lookahead", "0 ms|1 ms|10 ms");
  chips(17, kX0 + 2 * kCol, 84, 52, envelope, "Envelope", "Log|Lin");
  chips(15, kX0, 146, 100, detector, "Detector", "Peak|RMS");
  chips(29, kX0 + 106, 146, 106, law, "Law", "Compress|Expand");
  sidechainPanel(p, sc, 19);
  return stamped(k.finish(stereoInput(groupDevice(group, o.inGroup, o.name.empty() ? std::string("Compressor") : o.name, o.active, std::move(p)))), ModuleKind::Compressor);
}

// ---- DY.6: the Limiter (modules.h "the Limiter"; docs/plans/DY.md "DY.6") ------------------------------------------

BlockSet limiterBlocks(IdSource& ids, const StockModuleOptions& o) {
  const DeviceId group = o.id.valid() ? o.id : ids.device();
  Kit k(ids, group);
  auto sub = [&](const Sig& a, const Sig& b, std::string n) { return k.op("sub", std::move(n), {{"a", a}, {"b", b}}); };
  auto max = [&](const Sig& a, const Sig& b, std::string n) { return k.op("max", std::move(n), {{"a", a}, {"b", b}}); };
  auto mul = [&](const Sig& a, const Sig& b, std::string n) { return k.op("mul", std::move(n), {{"a", a}, {"b", b}}); };
  auto mux = [&](const Sig& index, const Sig& in0, const Sig& in1, std::string n) {
    return k.op("mux", std::move(n), {{"index", index}, {"in0", in0}, {"in1", in1}});
  };
  auto channel = [&](const Sig& x, double index, std::string n) {
    const DeviceId c = k.block("channel", std::move(n), {{"x", x}});
    k.setting(c, "index", index);
    return Sig{c, "out"};
  };
  // The controls (the panel's labels are the blocks' names).
  const Sig gain = k.val("Gain", detent(gainDb(-12.0, 24.0), 0.0), 0.0);
  const Sig ceiling = k.val("Ceiling", linear(-24.0, 0.0, dsp::CurveUnit::Db), -0.3);
  const Sig release = k.val("Release", releaseCurve(), 0.3);
  const Sig autoRelease = k.val("Auto", stepped(2), 1.0);
  const Sig lookahead = k.val("Lookahead", threeChoiceCurve(0.0015, 0.003, 0.006, 0.0005, dsp::CurveUnit::Seconds), 0.003);
  const Sig link = k.val("Link", stepped(2), 0.0);  // Stereo | L-R (M-S removed: Q266, user 2026-11-13)
  const Sig truePeak = k.val("True Peak", stepped(2), 0.0);
  // src = In · Gain (smoothed).
  const DeviceId gd = k.block("gain", "x gain", {{"x", k.in()}, {"g", gain}});
  k.setting(gd, "start", 1.0);
  const Sig src{gd, "out"};
  // The detector, 7 frames behind src in both modes: |src| delayed 7, or truepeak (its group delay 6) delayed 1; Link
  // Stereo takes the larger channel (one gain for both), L-R keeps a gain per channel.
  auto linked = [&](const Sig& v, const std::string& n) {
    return mux(link, max(channel(v, 0.0, n + " 0"), channel(v, 1.0, n + " 1"), n + " linked"), v, n + " link?");
  };
  const Sig mag = linked(k.op("abs", "|src|", {{"x", src}}), "|src|");
  const Sig tp = linked(k.op("truepeak", "true peak", {{"x", src}}), "true peak");
  const DeviceId magLat = k.block("latency", "|src| 7", {{"x", mag}});
  k.setting(magLat, "frames", kLimiterDetectorDelay);
  const DeviceId tpLat = k.block("latency", "true peak 1", {{"x", tp}});
  k.setting(tpLat, "frames", kLimiterDetectorDelay - 6.0);
  const Sig det = mux(truePeak, Sig{magLat, "out"}, Sig{tpLat, "out"}, "true peak?");
  // (fast_gain_to_db / fast_db_to_gain: errors ≤ ~1e-6 relative (core/fast_math.h), as small as the float rounding the
  // clip trims anyway; the exact pair (SVML in double) cost ~4 ns more per stereo sample.)
  // r = max(0, dB(det) − Ceiling); h = window(r, la, max); g = follow(h, 0, Release) (Auto: Follower); b = window(g, la,
  // mean). Why b keeps the delayed sample under the ceiling: modules.h "the Limiter" (the mean of L values, each ≥ r[m]
  // because every max window covering the L frames holds r[m] and the attack is instant, is ≥ r[m]).
  const Sig over = max(k.k(0.0), sub(k.op("fast_gain_to_db", "det dB", {{"gain", det}}), ceiling, "det dB - ceiling"), "r");
  const DeviceId hold = k.block("window", "hold (max)", {{"x", over}, {"time", lookahead}});
  k.setting(hold, "op", 0.0);
  const Follower follower(k, k.k(0.0), release, autoRelease);
  const Sig env = follower(Sig{hold, "out"}, false, "release env");
  const DeviceId smooth = k.block("window", "GR (mean)", {{"x", env}, {"time", lookahead}});
  k.setting(smooth, "op", 2.0);
  const Sig gr{smooth, "out"};
  // out = latency(src, 6, la) · 10^(−b/20), then the safety clip at ±10^(Ceiling/20).
  const DeviceId lat = k.block("latency", "lookahead", {{"x", src}, {"time", lookahead}});
  k.setting(lat, "frames", 6.0);
  const Sig limited = mul(Sig{lat, "out"}, k.op("fast_db_to_gain", "gain", {{"db", k.op("neg", "-GR", {{"x", gr}})}}), "x gain");
  const Sig c = k.op("db_to_gain", "ceiling gain", {{"db", ceiling}});
  const Sig out = k.op("clip", "ceiling clip", {{"x", limited}, {"lo", k.op("neg", "-ceiling", {{"x", c}})}, {"hi", c}});
  k.out(out);
  // The panel: the reduction and output meters, the knobs, Auto, the chips.
  Panel p;
  p.width = 228.0f;
  p.height = 156.0f;
  p.elements.push_back(plate(p.width, p.height, 6.0));
  p.elements.push_back(styled(element(2, "meter", 4, 8, 23, 128, signalBinding(gr.dev, gr.port)),
                              {styleText("mode", "reduction"), styleNumber("range", 24.0), styleNumber("scale", 9.0)}));
  p.elements.push_back(styled(element(3, "meter", 27, 8, 23, 128, signalBinding(out.dev, out.port)),
                              {styleNumber("floor", -48.0), styleNumber("scale", 9.0)}));
  auto meterLabel = [&](uint32_t id, float x0, const char* text) {
    PanelElement cap = caption(id, x0, 138, 14, 10, text);
    cap.setField(styleNumber("size", 7.5));
    cap.setField(styleText("align", "centre"));
    p.elements.push_back(std::move(cap));
  };
  meterLabel(14, 13, "GR");  // centred under the bars (the scale is the meter's left 9 px)
  meterLabel(15, 36, "Out");
  constexpr float kCol = 54.0f, kX0 = 54.0f;
  p.elements.push_back(control(4, "knob", kX0, 8, 52, 58, gain));
  p.elements.push_back(styled(control(5, "knob", kX0 + kCol, 8, 52, 58, ceiling), {styleText("icon", "limit")}));  // PU.3
  p.elements.push_back(styled(control(6, "knob", kX0 + 2 * kCol, 8, 52, 58, release), {styleText("icon", "release")}));
  p.elements.push_back(button(control(7, "toggle", kX0 + 2 * kCol + 4, 68, 44, 18, autoRelease), "Auto"));
  auto chips = [&](uint32_t id, float x0, float yy, float w, const Sig& v, const char* label, const char* items) {
    PanelElement cap = caption(id, x0, yy, w, 10, label);
    cap.setField(styleNumber("size", 7.5));
    p.elements.push_back(std::move(cap));
    PanelElement t = control(id + 1, "tabs", x0, yy + 12, w, 16, v);
    t.setField(styleText("items", items));
    p.elements.push_back(std::move(t));
  };
  chips(8, kX0, 90, 2 * kCol + 52, lookahead, "Lookahead", "1.5 ms|3 ms|6 ms");
  chips(10, kX0, 120, kCol + 52, link, "Link", "Stereo|L-R");
  chips(12, kX0 + 2 * kCol, 120, 52, truePeak, "True Peak", "Off|On");
  (void)k.mix(1.0);  // BR21.B: the strip's Mix
  return stamped(k.finish(stereoInput(groupDevice(group, o.inGroup, o.name.empty() ? std::string("Limiter") : o.name, o.active, std::move(p)))), ModuleKind::Limiter);
}

// ---- EF.1: the Envelope Follower (modules.h "the Envelope Follower") ---------------------------------------------------

BlockSet envelopeFollowerBlocks(IdSource& ids, const StockModuleOptions& o) {
  const DeviceId group = o.id.valid() ? o.id : ids.device();
  Kit k(ids, group);
  auto mux = [&](const Sig& index, const Sig& in0, const Sig& in1, std::string n) {
    return k.op("mux", std::move(n), {{"index", index}, {"in0", in0}, {"in1", in1}});
  };
  // The controls (the panel's labels are the blocks' names). Gain's block gives the linear gain.
  const Sig gain = k.val("Gain", detent(gainDb(-24.0, 24.0), 0.0), 0.0);
  const Sig attack = k.val("Attack", attackCurve(), 0.005);
  const Sig release = k.val("Release", releaseCurve(), 0.15);
  const Sig detector = k.val("Detector", stepped(2), 0.0);  // Peak | RMS
  const Sig scale = k.val("Scale", stepped(2), 0.0);        // Lin | dB
  constexpr std::array<double, 5> kLookaheads = {0.0, 0.001, 0.005, 0.010, 0.020};
  const Sig lookahead = k.val("Lookahead", choiceCurve(kLookaheads, 0.001, dsp::CurveUnit::Seconds), 0.0);
  // The detector: In or the sidechain (the Compressor's section, without Listen), linked, Peak or RMS, times Gain (the
  // level is linear in the signal, so the gain is one mono multiply after it), then the follower.
  const SidechainSection sc = sidechainSection(k, ids, false);
  const Sig level = k.op("mul", "level x gain", {{"a", linkedLevel(k, sc.det, detector)}, {"b", gain}});
  const Sig followed = k.op("follow", "follower", {{"x", level}, {"attack", attack}, {"release", release}});
  // Env, 0 … 1: the level itself, or its dB over −60 … 0 dB (1 + dB / 60); clipped (the clip declares the range: MD.1).
  const Sig db = k.op("fast_gain_to_db", "level dB", {{"gain", k.op("max", ">= -60 dB", {{"a", followed}, {"b", k.k(1e-3)}})}});
  const Sig mapped = k.op("muladd", "1 + dB / 60", {{"a", db}, {"b", k.k(1.0 / kEnvelopeFollowerDbRange)}, {"c", k.k(1.0)}});
  const Sig env = k.op("clip", "Env", {{"x", mux(scale, followed, mapped, "dB?")}, {"lo", k.k(0.0)}, {"hi", k.k(1.0)}});
  // MX.5: the OUTPUT is Env, through a `lead` of Lookahead (pq/graph/atoms: x as it is, reporting the time as latency),
  // so every cable meeting it at a block is delayed by it (doc lower.h "Aligned cables"): Env leads what it ducks.
  const DeviceId lead = k.block("lead", "lookahead", {{"x", env}, {"time", lookahead}});
  k.setting(lead, "frames", 0.0);
  const Sig out{lead, "out"};
  k.out(out);
  // The panel: the scope (the level and Env on one tap, 0 at the bottom, 1 at the top) with the Env source (drag onto a
  // knob: a Depth cable) and the Out jack (the output: a plain cable) beside it; the knobs; the Detector and Scale
  // chips; the Lookahead chips; the sidechain section folded under them (PU.3, fit). (Attack / Release carry no glyph:
  // the Phaser-Flanger and the Auto Filter copy them and set their own.)
  Panel p;
  p.width = 302.0f;
  p.height = 182.0f;
  p.elements.push_back(plate(p.width, p.height, 6.0));
  PanelElement scope = element(2, "scope", 8, 8, 262, 64, signalBinding(level.dev, level.port));
  scope.bindings.push_back(signalBinding(env.dev, env.port));
  p.elements.push_back(styled(std::move(scope), {styleText("trace", "all"), styleText("scale", "gate")}));
  p.elements.push_back(styled(element(3, "modsource", 273, 8, 22, 30, signalBinding(out.dev, out.port)), {styleText("label", "Env")}));
  constexpr float kCol = 54.0f;
  p.elements.push_back(control(4, "knob", 8, 78, 52, 58, gain));
  p.elements.push_back(control(5, "knob", 8 + kCol, 78, 52, 58, attack));
  p.elements.push_back(control(6, "knob", 8 + 2 * kCol, 78, 52, 58, release));
  auto chips = [&](uint32_t id, float x, float yy, float w, const Sig& v, const char* label, const char* items) {
    PanelElement c = caption(id, x, yy, w, 10, label);
    c.setField(styleNumber("size", 7.5));
    p.elements.push_back(std::move(c));
    PanelElement t = control(id + 1, "tabs", x, yy + 12, w, 16, v);
    t.setField(styleText("items", items));
    p.elements.push_back(std::move(t));
  };
  chips(7, 178, 78, 116, detector, "Detector", "Peak|RMS");
  chips(9, 178, 110, 116, scale, "Scale", "Lin|dB");
  chips(11, 8, 146, 286, lookahead, "Lookahead", "0 ms|1 ms|5 ms|10 ms|20 ms");
  sidechainPanel(p, sc, 13);
  // MX.5: the Out jack (panel.h "jack": the project patch puts the closed block's output pin on it) and its caption.
  p.elements.push_back(element(22, "jack", 279, 46, 10, 10, signalBinding(group, "y")));
  p.elements.push_back(styled(caption(23, 272, 57, 24, 10, "Out"), {styleText("align", "centre"), styleNumber("size", 7.5)}));
  return stamped(k.finish(stereoInput(groupDevice(group, o.inGroup, o.name.empty() ? std::string("Envelope Follower") : o.name, o.active, std::move(p)))), ModuleKind::EnvelopeFollower);
}

// ---- FX.1: Auto Pan and Auto Filter (modules.h "Auto Pan", "Auto Filter") ----------------------------------------------

namespace {

// A module's BlockSet taken into `k`'s (its devices and wires; its group already names `k`'s group as its own).
void takeInto(Kit& k, BlockSet s) {
  for (DevicePtr& d : s.devices) k.b.set.devices.push_back(std::move(d));
  for (Wire& w : s.wires) k.b.set.wires.push_back(std::move(w));
}
// The panel a module's builder gave its group (the BlockSet's first device).
Panel panelOf(const BlockSet& s) { return s.devices.front()->panel ? *s.devices.front()->panel : Panel{}; }
// The elements `ids` of panel `from` (in that order), as the panel editor's Copy takes them.
std::vector<PanelElement> pick(const Panel& from, std::initializer_list<uint32_t> ids) {
  std::vector<PanelElement> out;
  for (const uint32_t id : ids)
    if (const PanelElement* e = from.find(id)) out.push_back(*e);
  return out;
}
// PU.3: the Envelope Follower's sidechain picker as its hosts show it beside their own controls — a "Sidechain" caption
// at (x + 2, y + 2), COPIES of the follower panel `ef`'s On (x + 72, y) and Source (x, y + 22) — appended to `p` (which
// grows to hold them, + `margin`). Returns the ids of the caption, On and Source. (The follower's own panel keeps them
// in its folded Sidechain section: sidechainPanel, id0 13.)
std::array<uint32_t, 4> efSidechainAt(Panel& p, const Panel& ef, float x, float y, float margin) {
  std::vector<PanelElement> els = pick(ef, {15, 16, kSidechainJackId});
  assert(els.size() == 3 && els[0].kind == "toggle" && els[1].kind == "cablesource" && els[2].kind == "jack");
  els.insert(els.begin(), caption(0, x + 2.0f, y + 2.0f, 64, 14, "Sidechain"));
  els[1].x = x + 72.0f;
  els[1].y = y;
  els[2].x = x;
  els[2].y = y + 22.0f;
  els[3].x = x + 120.0f;  // BR21.G: the sidechain input's jack (the host moves it where it is always shown)
  els[3].y = y + 32.0f;
  const std::vector<uint32_t> ids = appendPanelElements(p, els, 0.0f, 0.0f, margin);
  return {ids[0], ids[1], ids[2], ids[3]};
}
// Group `child`'s whole panel embedded at (x, y) at its own size (the editor's Embed Panel).
PanelElement embedAt(uint32_t id, float x, float y, DeviceId child, const Panel& childPanel) {
  return element(id, std::string(kEmbedKind).c_str(), x, y, childPanel.width, childPanel.height, panelBinding(child));
}
// An open band under the last section of a fit panel (its height so far), closing it: folded, the panel keeps its margin.
void foldFoot(Panel& pn) {
  PanelElement foot = element(pn.nextId(), std::string(kFoldKind).c_str(), 8, pn.height + 2.0f, 16, 1, {});
  foot.bindings.clear();
  foot.setField(styleText("look", "band"));
  pn.elements.push_back(std::move(foot));
  pn.height += 8.0f;
  pn.fit = true;
}
// BR21.E: a stereo LFO module `r` as a compact section of its host's 240-wide panel, from `y`: its shape icons and Hz |
// note, its drawing, Rate and `amount` (the host's own LFO amount: the LFO's Depth is left to its own panel, one depth
// knob is enough), then its other controls in an "LFO" fold (folded by default, lit while one of them is off its rest):
// Offset, Phase, Jitter, Smooth, Hold, Audio, Retrigger, the out handle, with `stereo` also Stereo Phase and Spin; the
// Trig jack on the fold's header (always shown). Copies of `face`'s elements (lfoPanel's ids), so their conditions hold.
// Returns the y under the section (where a next fold goes).
float lfoSection(Panel& pn, const LfoRoles& r, const Panel& face, float y, DeviceId amount, bool stereo) {
  struct At {
    uint32_t id;
    float x, y, w, h;
  };
  const float foldY = y + 82.0f, a = foldY + 18.0f, b = a + 62.0f;
  const float bx = stereo ? 120.0f : 8.0f;  // the switches' left
  const std::array<At, 16> at = {{{kLfoShapesId, 8, y, 168, 16}, {4, 180, y, 52, 16}, {kLfoPlotId, 8, y + 20, 108, 58},
                                  {5, 120, y + 20, 52, 58}, {19, 120, y + 20, 52, 58}, {6, 120, y + 20, 52, 58},
                                  {8, 8, a, 52, 58}, {9, 64, a, 52, 58}, {10, 120, a, 52, 58}, {11, 176, a, 52, 58},
                                  {12, bx, b, 52, 16}, {18, bx, b + 20, 52, 16}, {13, bx + 56, b, 56, 12}, {14, bx + 56, b + 14, 56, 18},
                                  {17, pn.width - 24.0f, foldY + 2, 10, 10}, {15, bx + 72, b + 34, 24, 24}}};
  PanelElement fold = element(pn.nextId(), std::string(kFoldKind).c_str(), 8, foldY, pn.width - 16.0f, 14, {});
  const uint32_t foldId = fold.id;
  fold.bindings.clear();
  fold.setField(styleText("title", "LFO"));
  fold.setField(styleNumber("open", 0.0));
  pn.elements.push_back(std::move(fold));
  std::vector<PanelElement> els;
  for (const At& p : at) {
    const PanelElement* e = face.find(p.id);
    assert(e != nullptr);
    els.push_back(*e);
    els.back().x = p.x, els.back().y = p.y, els.back().w = p.w, els.back().h = p.h;
  }
  pn.height = b + 58.0f;
  const std::vector<uint32_t> ids = appendPanelElements(pn, els, 0.0f, 0.0f, 0.0f);
  std::string lit;
  for (const size_t i : {6, 7, 8, 9, 10, 13}) lit += (lit.empty() ? "" : "|") + std::to_string(ids[i]);
  auto knob = [&](float x, float ky, DeviceId d, const char* icon) {
    const uint32_t id = pn.nextId();
    PanelElement e = element(id, "knob", x, ky, 52, 58, controlBinding(d, std::string(kValueParam)));
    if (icon != nullptr) e.setField(styleText("icon", icon));
    pn.elements.push_back(std::move(e));
    return id;
  };
  (void)knob(176, y + 20, amount, "depth");
  if (stereo) {
    lit += "|" + std::to_string(knob(8, b, r.stereoPhase, "phase"));
    lit += "|" + std::to_string(knob(64, b, r.spin, nullptr));
  }
  pn.elements[static_cast<size_t>(pn.indexOf(foldId))].setField(styleText("lit", std::move(lit)));
  return pn.height + 4.0f;
}
// PU.1 / PU.2 (docs/plans/PU.md "Secondary routing is folded"): the "Envelope" fold (element `foldId`) across the panel at
// `y`, folded by default: Env Amount (element `envId`), the Envelope Follower's Attack / Release and its sidechain caption /
// On / Source beside them (Copy / Paste from `efFace`: EF ids 5, 6; efSidechainAt); its header lit while Env Amount ≠ 0 or
// the sidechain is on; an open band closes the section (the folded panel keeps its margin under the header). The panel
// is fit; its width is set before, its height grows to hold the section.
void envelopeFold(Panel& pn, uint32_t foldId, uint32_t envId, float y, const Sig& envAmount, const Panel& efFace) {
  constexpr float kPitch = 56.0f;
  const float secY = y + 18.0f;
  PanelElement env = element(foldId, std::string(kFoldKind).c_str(), 8, y, pn.width - 16.0f, 14, {});
  env.bindings.clear();
  env.setField(styleText("title", "Envelope"));
  env.setField(styleNumber("open", 0.0));
  pn.elements.push_back(std::move(env));
  pn.elements.push_back(styled(control(envId, "knob", 8, secY, 52, 58, envAmount), {styleText("icon", "env")}));
  pn.height = secY;
  const std::vector<uint32_t> ar = appendPanelElements(pn, pick(efFace, {5, 6}), 8.0f + kPitch - 62.0f, secY - 78.0f, 0.0f);  // EF: x 62, 116; y 78
  for (size_t i = 0; i < ar.size(); ++i)
    pn.elements[static_cast<size_t>(pn.indexOf(ar[i]))].setField(styleText("icon", i == 0 ? "attack" : "release"));
  // "Sidechain", On, Source: beside the knobs (PU.3: the follower's own are in its folded Sidechain section).
  // BR21.E: under the knobs on a panel too narrow for them side by side.
  const bool beside = pn.width >= 8.0f + 3 * kPitch + 8.0f + 116.0f + 8.0f;
  const std::array<uint32_t, 4> sc = efSidechainAt(pn, efFace, beside ? 8.0f + 3 * kPitch + 8.0f : 8.0f, beside ? secY : secY + 62.0f, 0.0f);
  pn.elements[static_cast<size_t>(pn.indexOf(foldId))].setField(styleText("lit", std::to_string(envId) + "|" + std::to_string(sc.at(1))));
  {  // BR21.G: the sidechain input's jack on the Envelope fold's header (shown folded or not)
    PanelElement& jack = pn.elements[static_cast<size_t>(pn.indexOf(sc.at(3)))];
    jack.x = pn.width - 24.0f;
    jack.y = y + 2.0f;
  }
  foldFoot(pn);
}
DeviceId memberNamed(const BlockSet& s, std::string_view name) {
  for (const DevicePtr& d : s.devices)
    if (d->name == name) return d->id;
  return {};
}

}  // namespace

BlockSet autoPanBlocks(IdSource& ids, const StockModuleOptions& o, AutoPanRoles* roles) {
  const DeviceId group = o.id.valid() ? o.id : ids.device();
  Kit k(ids, group);
  AutoPanRoles r;
  r.group = group;
  const Sig mode = k.val("Mode", stepped(2), 0.0);  // Panning | Tremolo (structural)
  const Sig amount = k.val("Amount", linear(0.0, 1.0, dsp::CurveUnit::Percent), 1.0);
  const Sig invert = k.val("Invert", stepped(2), 0.0);  // (runtime: a sign)
  r.mode = mode.dev, r.amount = amount.dev, r.invert = invert.dev;
  // The stereo LFO inside: its left and right channels (Stereo Phase 1/2: the right half a cycle on).
  StockModuleOptions lo;
  lo.inGroup = group;
  BlockSet lfoSet = lfoBlocks(ids, lo, &r.lfo, true);
  const Panel lfoFace = panelOf(lfoSet);
  takeInto(k, std::move(lfoSet));
  const Sig sign = k.op("muladd", "1 - 2 invert", {{"a", invert}, {"b", k.k(-2.0)}, {"c", k.k(1.0)}});
  const Sig mL = k.op("mul", "left x sign", {{"a", Sig{r.lfo.out, r.lfo.outPort}}, {"b", sign}});
  const Sig mR = k.op("mul", "right x sign", {{"a", Sig{r.lfo.outR, r.lfo.outRPort}}, {"b", sign}});
  // FX.1b: Panning: each channel × clip(1 − Amount · m, 0, 1) from its own LFO channel — with the right channel half a
  // cycle on (Stereo Phase 1/2, the default) m_R = −m_L: the balance law, a classic pan (the far side keeps 1, the near
  // side loses |p|); other phases move the two sides apart as Live's Phase does.
  auto pan = [&](const Sig& m, const char* n) {
    return k.op("clip", std::string("pan ") + n,
                {{"x", k.op("sub", std::string("1 - amount m ") + n, {{"a", k.k(1.0)}, {"b", k.op("mul", std::string("amount x m ") + n, {{"a", amount}, {"b", m}})}})},
                 {"lo", k.k(0.0)}, {"hi", k.k(1.0)}});
  };
  const Sig panL = pan(mL, "L"), panR = pan(mR, "R");
  // Tremolo: each channel's gain 1 − Amount · (1 − m) / 2 from its own LFO channel (1 at the top, 1 − Amount at the foot).
  auto trem = [&](const Sig& m, const char* n) {
    const Sig dip = k.op("mul", std::string("dip ") + n, {{"a", amount}, {"b", k.op("muladd", std::string("(1 - m) / 2 ") + n, {{"a", m}, {"b", k.k(-0.5)}, {"c", k.k(0.5)}})}});
    return k.op("clip", std::string("tremolo ") + n, {{"x", k.op("sub", std::string("1 - dip ") + n, {{"a", k.k(1.0)}, {"b", dip}})}, {"lo", k.k(0.0)}, {"hi", k.k(1.0)}});
  };
  const Sig gL = k.choose(mode, std::array<Sig, 2>{panL, trem(mL, "L")}, "gain L");
  const Sig gR = k.choose(mode, std::array<Sig, 2>{panR, trem(mR, "R")}, "gain R");
  const DeviceId chL = k.block("channel", "L", {{"x", k.in()}}), chR = k.block("channel", "R", {{"x", k.in()}});
  k.setting(chL, "index", 0.0);
  k.setting(chR, "index", 1.0);
  const Sig outL = k.op("mul", "L x gain", {{"a", Sig{chL, "out"}}, {"b", gL}});
  const Sig outR = k.op("mul", "R x gain", {{"a", Sig{chR, "out"}}, {"b", gR}});
  k.out(k.op("pack", "L, R", {{"in0", outL}, {"in1", outR}}));
  // The panel, as the panel editor composes it: the LFO's whole panel embedded (Embed Panel) and beside it the module's
  // own controls (Add: tabs, knobs, a toggle) — Mode, Amount, Invert — and the stereo LFO's Stereo Phase and Spin.
  Panel pn;
  pn.width = 8.0f + lfoFace.width + 8.0f + 116.0f;
  pn.height = 8.0f + lfoFace.height + 8.0f;
  pn.elements.push_back(plate(pn.width, pn.height, 6.0));
  pn.elements.push_back(embedAt(2, 8, 8, r.lfo.group, lfoFace));
  const float x = 8.0f + lfoFace.width + 8.0f;
  PanelElement modeTabs = control(3, "tabs", x, 8, 108, 16, mode);
  modeTabs.setField(styleText("items", "Pan|Tremolo"));
  pn.elements.push_back(std::move(modeTabs));
  pn.elements.push_back(control(4, "knob", x, 30, 52, 58, amount));
  pn.elements.push_back(styled(button(control(5, "toggle", x + 56 + 15, 50, 22, 18, invert), "-"), {styleText("icon", "invert")}));
  pn.elements.push_back(styled(element(6, "knob", x, 92, 52, 58, controlBinding(r.lfo.stereoPhase, std::string(kValueParam))),
                               {styleText("icon", "phase")}));
  pn.elements.push_back(element(7, "knob", x + 56, 92, 52, 58, controlBinding(r.lfo.spin, std::string(kValueParam))));
  if (roles != nullptr) *roles = r;
  (void)k.mix(1.0);  // BR21.B: the strip's Mix
  return stamped(k.finish(stereoInput(groupDevice(group, o.inGroup, o.name.empty() ? std::string("Auto Pan") : o.name, o.active, std::move(pn)))),
                 ModuleKind::AutoPan);
}

BlockSet autoFilterBlocks(IdSource& ids, const StockModuleOptions& o, AutoFilterRoles* roles) {
  const DeviceId group = o.id.valid() ? o.id : ids.device();
  Kit k(ids, group);
  AutoFilterRoles r;
  r.group = group;
  dsp::Curve driveCurve = linear(0.0, 24.0, dsp::CurveUnit::Db);
  const Sig drive = k.val("Drive", driveCurve, 0.0);
  k.setting(drive.dev, std::string(kValueOffAtZeroSetting), 1.0);
  const Sig lfoAmount = offAtZero(k, "LFO Amount");
  const Sig envAmount = k.val("Env Amount", detent(linear(-1.0, 1.0, dsp::CurveUnit::Percent), 0.0), 0.0);
  k.setting(envAmount.dev, std::string(kValueOffAtZeroSetting), 1.0);
  const Sig dryWet = k.mix(1.0);  // BR21.B: the strip's Mix
  r.drive = drive.dev, r.lfoAmount = lfoAmount.dev, r.envAmount = envAmount.dev, r.dryWet = dryWet.dev;
  // Drive (above 0 dB, off at zero): a soft clip of the input pushed by it.
  const Sig pushed = k.op("mul", "x drive", {{"a", k.in()}, {"b", k.op("db_to_gain", "drive gain", {{"db", drive}})}});
  const Sig driven = k.op("select", "drive?", {{"cond", k.op("gt", "drive > 0", {{"a", drive}, {"b", k.k(0.0)}})}, {"a", k.op("fast_tanh", "soft clip", {{"x", pushed}})}, {"b", k.in()}});
  // The filter: an EQ Band module (low pass, 1 kHz, Q 0.707, 2 stages: 24 dB), its own curve on the panel.
  EqBandOptions bo;
  bo.inGroup = group;
  bo.name = "Filter";
  bo.type = static_cast<uint32_t>(dsp::SvfMode::Lowpass);
  bo.stages = 2;
  BlockSet band = eqBandBlocks(ids, bo);
  r.filter = band.devices.front()->id;
  r.frequency = memberNamed(band, "Frequency");
  const DeviceId bandQ = memberNamed(band, "Q");
  const Panel bandFace = panelOf(band);
  takeInto(k, std::move(band));
  k.setting(r.frequency, std::string(kValueStereoSetting), 1.0);  // (each channel its own cutoff: the modulation below)
  k.b.wire(driven.dev, driven.port, r.filter, kMainPort);
  // The envelope: an Envelope Follower module on the input (its sidechain section: another track instead).
  StockModuleOptions eo;
  eo.inGroup = group;
  BlockSet ef = envelopeFollowerBlocks(ids, eo);
  r.envelope = ef.devices.front()->id;
  const Panel efFace = panelOf(ef);
  takeInto(k, std::move(ef));
  k.b.wire(k.in().dev, k.in().port, r.envelope, kMainPort);
  // The LFO (stereo: L moves the left channel's cutoff, R the right one's).
  StockModuleOptions lo;
  lo.inGroup = group;
  // BR21.A: Stereo Phase 0 by default (a sweep: both channels follow the drawn shape, one sweep per cycle).
  BlockSet lfoSet = lfoBlocks(ids, lo, &r.lfo, true, 0.0);  // FX.1b: stereo (each channel's cutoff its own)
  const Panel lfoFace = panelOf(lfoSet);
  takeInto(k, std::move(lfoSet));
  // The cutoff's modulation, −1 … 1 of 36 % of the Frequency knob's travel (≈ ±4 octaves): LFO Amount · LFO + Env Amount
  // · Env, each off at zero (nothing of it compiled), into the band's Frequency by a bipolar Depth cable.
  // FX.1b: per channel (L from the LFO's left, R from its right: Stereo Phase / Spin): the one cable carries both and the
  // Frequency is a stereo control (model.h kValueStereoSetting), so each channel's cutoff is where the knob would put it, held
  // at the knob's ends by itself.
  const Sig envMod = k.op("select", "env?", {{"cond", k.op("ne", "env amount != 0", {{"a", envAmount}, {"b", k.k(0.0)}})},
                                            {"a", k.op("mul", "amount x env", {{"a", envAmount}, {"b", Sig{r.envelope, std::string(kMainPort)}}})}, {"b", k.k(0.0)}});
  auto channelMod = [&](const Sig& lfo, const std::string& n) {
    const Sig lfoMod = k.op("select", "lfo? " + n, {{"cond", k.op("gt", "lfo amount > 0 " + n, {{"a", lfoAmount}, {"b", k.k(0.0)}})},
                                                  {"a", k.op("mul", "amount x lfo " + n, {{"a", lfoAmount}, {"b", lfo}})}, {"b", k.k(0.0)}});
    return k.op("clip", "modulation " + n, {{"x", k.op("add", "lfo + env " + n, {{"a", lfoMod}, {"b", envMod}})}, {"lo", k.k(-1.0)}, {"hi", k.k(1.0)}});
  };
  const Sig modL = channelMod(Sig{r.lfo.out, r.lfo.outPort}, "L");
  const Sig modR = channelMod(Sig{r.lfo.outR, r.lfo.outRPort}, "R");
  const Sig mod = k.op("pack", "modulation L, R", {{"in0", modL}, {"in1", modR}});
  {
    Wire w;
    w.id = ids.wire();
    w.from = mod.dev;
    w.port = mod.port;
    w.to = r.frequency;
    w.param = std::string(kValueParam);
    w.law = WireLaw::Depth;
    w.amount = kAutoFilterModTravel;
    w.bipolar = true;
    k.b.set.wires.push_back(std::move(w));
  }
  // (BR21.B: the dry / wet is the strip's Mix, r.dryWet)
  k.out(Sig{r.filter, std::string(kMainPort)});
  // The panel (BR21.E: one 240-wide column): the Filter's curve; under it its types as icons (the EQ Band's Type) with
  // the stages box; Frequency, Q, Drive and (the types that have one) Gain; the LFO section (lfoSection: LFO Amount is
  // its depth) and the folded Envelope section.
  Panel pn;
  pn.width = 240.0f;
  pn.elements.push_back(plate(1.0f, 1.0f, 6.0));
  std::vector<PanelElement> bandEls = pick(bandFace, {7, 2, 5, 6});  // the curve, Type, Gain, Stages (their conditions on Type)
  assert(bandEls.size() == 4);
  auto place = [](PanelElement& e, float x, float y, float w, float h) { e.x = x, e.y = y, e.w = w, e.h = h; };
  constexpr float kTypesY = 130.0f, kKnobsY = 150.0f;
  place(bandEls[0], 8, 8, 224, 118);
  bandEls[1].kind = "tabs";
  bandEls[1].setField(styleText("look", "icons"));
  bandEls[1].setField(styleText("icons", "lowpass|highpass|bandpass|notch|bell|low shelf|high shelf|all pass"));
  place(bandEls[1], 8, kTypesY, 188, 16);
  place(bandEls[2], 176, kKnobsY, 52, 58);
  place(bandEls[3], 200, kTypesY, 32, 16);
  appendPanelElements(pn, bandEls, 0.0f, 0.0f, 0.0f);
  const std::string v(kValueParam);
  auto knobAt = [&](int slot, DeviceId dev, const char* icon) {
    PanelElement e = element(pn.nextId(), "knob", 8.0f + 56.0f * static_cast<float>(slot), kKnobsY, 52, 58, controlBinding(dev, v));
    if (icon != nullptr) e.setField(styleText("icon", icon));
    pn.elements.push_back(std::move(e));
  };
  knobAt(0, r.frequency, nullptr);
  knobAt(1, bandQ, "q");
  knobAt(2, drive.dev, "saturate");
  const float envY = lfoSection(pn, r.lfo, lfoFace, kKnobsY + 62.0f, lfoAmount.dev, true);
  const uint32_t fold = pn.nextId();
  envelopeFold(pn, fold, fold + 1, envY, envAmount, efFace);
  pn.elements.front().w = pn.width;
  pn.elements.front().h = pn.height;
  if (roles != nullptr) *roles = r;
  return stamped(k.finish(stereoInput(groupDevice(group, o.inGroup, o.name.empty() ? std::string("Auto Filter") : o.name, o.active, std::move(pn)))),
                 ModuleKind::AutoFilter);
}

// ---- FX.2: Chorus-Ensemble, Phaser-Flanger, EQ Three (modules.h "Chorus-Ensemble", "Phaser-Flanger", "EQ Three") ----------

namespace {

// A mode's branch: select(mode == i, a, b) — a uniform branch (pq/graph/schedule.h "Uniform branches"): the side the
// mode does not pick is not computed.
Sig byMode(Kit& k, const Sig& mode, double i, const Sig& a, const Sig& b, const std::string& name) {
  return k.op("select", name, {{"cond", k.op("eq", name + " ?", {{"a", mode}, {"b", k.k(i)}})}, {"a", a}, {"b", b}});
}
// `x` when the off-at-zero control `v` is 0 (nothing of `on` compiled), else `on`.
Sig whenOn(Kit& k, const Sig& v, const Sig& on, const Sig& x, const std::string& name) {
  return k.op("select", name, {{"cond", k.op("gt", name + " ?", {{"a", v}, {"b", k.k(0.0)}})}, {"a", on}, {"b", x}});
}
// Warmth (off at zero): a soft clip pushed by it, then a low pass falling from 20 kHz (w 0) to 2.5 kHz (w 1).
Sig warmth(Kit& k, const Sig& w, const Sig& x, const std::string& n) {
  const Sig pushed = k.op("fast_tanh", "warm clip " + n, {{"x", k.op("mul", "warm push " + n, {{"a", x}, {"b", k.op("muladd", "1 + 2w " + n, {{"a", w}, {"b", k.k(2.0)}, {"c", k.k(1.0)}})}})}});
  const Sig cutoff = k.op("mul", "warm cutoff " + n, {{"a", k.k(20000.0)}, {"b", k.op("fast_exp", "2^-3w " + n, {{"x", k.op("mul", "-3 ln2 w " + n, {{"a", w}, {"b", k.k(-3.0 * std::numbers::ln2)}})}})}});
  const Sig lp = k.op("svf", "warm LP " + n, {{"x", pushed}, {"cutoff", cutoff}, {"q", k.k(0.70710678118654752)}, {"gain", k.k(1.0)}, {"mode", k.k(0.0)}, {"stages", k.k(1.0)}});
  return whenOn(k, w, lp, x, "warmth " + n);
}
// A high pass of one stage at `hz`.
Sig highPass(Kit& k, const Sig& hz, const Sig& x, const std::string& n) {
  return k.op("svf", "high pass " + n, {{"x", x}, {"cutoff", hz}, {"q", k.k(0.70710678118654752)}, {"gain", k.k(1.0)}, {"mode", k.k(1.0)}, {"stages", k.k(1.0)}});
}
// BR21.A (ticket 2026-12-21_07-52-37): what a feedback loop of these modules adds to its input: Feedback · 2·tanh(y / 2)
// (fb2 = 2 · Feedback, signed) — y near ±1 almost as is (8 % less at 1), never more than 2·|Feedback|. A swept allpass
// chain or delay read has a gain above 1 while it moves fast (an audio-rate LFO: the TPT sections' states and a cubic
// read both overshoot), so a linear loop at Feedback ~0.9 grew without bound (to 1e30); bounded here, the loop's input
// stays within |x| + 2, so the module's output is bounded at any LFO rate up to Nyquist.
Sig fedBack(Kit& k, const Sig& y, const Sig& fb2, const Sig& x, const std::string& n) {
  const Sig soft = k.op("fast_tanh", n + " tanh(y/2)", {{"x", k.op("mul", n + " y/2", {{"a", y}, {"b", k.k(0.5)}})}});
  return k.op("muladd", n + " x + fb y", {{"a", soft}, {"b", fb2}, {"c", x}});
}
// One channel of the input.
Sig channelOf(Kit& k, double index, const char* name) {
  const DeviceId c = k.block("channel", name, {{"x", k.in()}});
  k.setting(c, "index", index);
  return {c, "out"};
}
// A modulated read of a delay line of `x` (time in seconds), the line sized for `maxSeconds`.
Sig delayTap(Kit& k, const Sig& x, const Sig& time, double maxSeconds, const std::string& name) {
  const DeviceId d = k.block("delay_cubic", name, {{"x", x}, {"time", time}});
  k.setting(d, "max", maxSeconds);
  return {d, "out"};
}

}  // namespace

BlockSet chorusEnsembleBlocks(IdSource& ids, const StockModuleOptions& o) {
  const DeviceId group = o.id.valid() ? o.id : ids.device();
  Kit k(ids, group);
  const Sig mode = k.val("Mode", stepped(3), 0.0);  // Classic | Ensemble | Vibrato
  const Sig amount = k.val("Amount", linear(0.0, 1.0, dsp::CurveUnit::Percent), 0.5);
  const Sig delay = k.val("Delay", delayFromZero(0.02, 5.0), 0.007);  // BR21.A: from 0 ms
  const Sig feedback = offAtZero(k, "Feedback");
  const Sig invert = k.val("Invert", stepped(2), 0.0);
  const Sig width = k.val("Width", linear(0.0, 1.0, dsp::CurveUnit::Percent), 1.0);
  const Sig hp = k.val("High-pass", octave(20.0, 2000.0, dsp::CurveUnit::Hz), 20.0);
  const Sig warm = offAtZero(k, "Warmth");
  const Sig dryWet = k.mix(0.5);  // BR21.B: the strip's Mix
  StockModuleOptions lo;
  lo.inGroup = group;
  LfoRoles lfo;
  BlockSet lfoSet = lfoBlocks(ids, lo, &lfo, true);
  const Panel lfoFace = panelOf(lfoSet);
  takeInto(k, std::move(lfoSet));
  const Sig lfoL{lfo.out, lfo.outPort}, lfoR{lfo.outR, lfo.outRPort};
  // A tap's time: Delay + Amount · 5 ms · (1 + m) / 2 (m the LFO, −1 … 1): the swing above the Delay.
  auto tapTime = [&](const Sig& m, const std::string& n) {
    return k.op("muladd", "time " + n, {{"a", k.op("mul", "amount swing " + n, {{"a", amount}, {"b", k.op("muladd", "(1 + m) / 2 " + n, {{"a", m}, {"b", k.k(0.0025)}, {"c", k.k(0.0025)}})}})}, {"b", k.k(2.0)}, {"c", delay}});
  };
  const Sig fbSigned = k.op("mul", "2 feedback x sign", {{"a", feedback}, {"b", k.op("muladd", "2 - 4 invert", {{"a", invert}, {"b", k.k(-4.0)}, {"c", k.k(2.0)}})}});
  auto channel = [&](const Sig& x, const Sig& m, const Sig& other, const std::string& n) {
    // The first tap's line hears the input plus Feedback · its own read (off at zero: no loop compiled).
    const DeviceId line = k.b.atom("delay_cubic", "chorus " + n);
    k.setting(line, "max", 0.05);
    const Sig tap1{line, "out"};
    const Sig fed = whenOn(k, feedback, fedBack(k, tap1, fbSigned, x, "tap " + n), x, "feedback " + n);
    k.b.wire(fed.dev, fed.port, line, "x");
    k.b.wire(tapTime(m, n + " 1").dev, "out", line, "time");
    // Ensemble: two more taps, at the inverted and the other channel's LFO (three phases), averaged.
    const Sig tap2 = delayTap(k, fed, tapTime(k.op("neg", "-m " + n, {{"x", m}}), n + " 2"), 0.05, "ensemble " + n + " 2");
    const Sig tap3 = delayTap(k, fed, tapTime(other, n + " 3"), 0.05, "ensemble " + n + " 3");
    const Sig ensemble = k.op("mul", "ensemble " + n, {{"a", k.op("add", "taps " + n, {{"a", k.op("add", "taps 12 " + n, {{"a", tap1}, {"b", tap2}})}, {"b", tap3}})}, {"b", k.k(1.0 / 3.0)}});
    return byMode(k, mode, 1.0, ensemble, tap1, "wet " + n);
  };
  const Sig xL = channelOf(k, 0.0, "L"), xR = channelOf(k, 1.0, "R");
  const Sig wL = channel(xL, lfoL, lfoR, "L"), wR = channel(xR, lfoR, lfoL, "R");
  // Width: the wet side signal scaled (M + w·S, M − w·S).
  const Sig mid = k.op("mul", "wet mid", {{"a", k.op("add", "wet L + R", {{"a", wL}, {"b", wR}})}, {"b", k.k(0.5)}});
  const Sig side = k.op("mul", "wet side x width", {{"a", k.op("mul", "wet side", {{"a", k.op("sub", "wet L - R", {{"a", wL}, {"b", wR}})}, {"b", k.k(0.5)}})}, {"b", width}});
  auto post = [&](const Sig& w, const std::string& n) { return warmth(k, warm, highPass(k, hp, w, n), n); };
  const Sig wet = k.op("pack", "wet L, R", {{"in0", post(k.op("add", "M + S", {{"a", mid}, {"b", side}}), "L")}, {"in1", post(k.op("sub", "M - S", {{"a", mid}, {"b", side}}), "R")}});
  // Dry / Wet (Vibrato: the wet alone, a pitch wobble).
  // (BR21.B: the dry / wet is the strip's Mix — Vibrato is a Mix of 100 %)
  k.out(wet);
  // The panel (BR21.E: one 240-wide column): the mode tabs, the module's knobs, the LFO section (lfoSection: Amount is its
  // depth).
  (void)dryWet;
  Panel pn;
  pn.width = 240.0f;
  pn.elements.push_back(plate(1.0f, 1.0f, 6.0));
  constexpr float kRowA = 28.0f, kRowB = 90.0f;
  PanelElement modeTabs = control(3, "tabs", 8, 8, 224, 16, mode);
  modeTabs.setField(styleText("items", "Classic|Ensemble|Vibrato"));
  pn.elements.push_back(std::move(modeTabs));
  auto knobAt = [&](uint32_t id, int slot, float y, Binding b, const char* icon) {
    PanelElement e = element(id, "knob", 8.0f + 56.0f * static_cast<float>(slot), y, 52, 58, std::move(b));
    if (icon != nullptr) e.setField(styleText("icon", icon));
    pn.elements.push_back(std::move(e));
  };
  auto of = [](DeviceId d) { return controlBinding(d, std::string(kValueParam)); };
  knobAt(5, 0, kRowA, of(delay.dev), "delay");
  knobAt(7, 1, kRowA, of(feedback.dev), "feedback");
  pn.elements.push_back(styled(button(control(8, "toggle", 120 + 15, kRowA + 20, 22, 18, invert), "-"), {styleText("icon", "invert")}));
  knobAt(9, 3, kRowA, of(width.dev), "width");
  knobAt(10, 0, kRowB, of(hp.dev), "highpass");
  knobAt(11, 1, kRowB, of(warm.dev), "saturate");
  knobAt(12, 2, kRowB, of(lfo.stereoPhase), "phase");
  knobAt(13, 3, kRowB, of(lfo.spin), nullptr);
  pn.height = lfoSection(pn, lfo, lfoFace, kRowB + 62.0f, amount.dev, false);
  foldFoot(pn);
  pn.elements.front().w = pn.width;
  pn.elements.front().h = pn.height;
  return stamped(k.finish(stereoInput(groupDevice(group, o.inGroup, o.name.empty() ? std::string("Chorus-Ensemble") : o.name, o.active, std::move(pn)))),
                 ModuleKind::ChorusEnsemble);
}

BlockSet phaserFlangerBlocks(IdSource& ids, const StockModuleOptions& o) {
  const DeviceId group = o.id.valid() ? o.id : ids.device();
  Kit k(ids, group);
  const Sig mode = k.val("Mode", stepped(3), 0.0);  // Phaser | Flanger | Doubler
  dsp::Curve notchCurve = linear(1.0, 12.0);
  notchCurve.step = 1.0;
  const Sig notches = k.val("Notches", notchCurve, 4.0);
  const Sig center = k.val("Center", octave(50.0, 10000.0, dsp::CurveUnit::Hz), 800.0);
  const Sig spread = k.val("Spread", octave(0.1, 4.0), 0.5);  // the allpass sections' Q (low: wide notches)
  const Sig time = k.val("Time", delayFromZero(0.02, 6.6), 0.0025);  // BR21.A: from 0 ms
  const Sig feedback = offAtZero(k, "Feedback");
  const Sig invert = k.val("Invert", stepped(2), 0.0);
  const Sig lfoAmount = k.val("LFO Amount", linear(0.0, 1.0, dsp::CurveUnit::Percent), 0.5);
  const Sig envAmount = k.val("Env Amount", detent(linear(-1.0, 1.0, dsp::CurveUnit::Percent), 0.0), 0.0);
  k.setting(envAmount.dev, std::string(kValueOffAtZeroSetting), 1.0);
  const Sig safeBass = k.val("Safe Bass", octave(5.0, 3000.0, dsp::CurveUnit::Hz), 5.0);
  const Sig warm = offAtZero(k, "Warmth");
  const Sig dryWet = k.mix(1.0);  // BR21.B: the strip's Mix
  StockModuleOptions lo;
  lo.inGroup = group;
  LfoRoles lfo;
  // BR21.A (ticket 2026-12-21_07-55-54): Stereo Phase 0 by default. At 1/2 the right channel's sweep ran half a cycle after
  // the left's, so a Saw (even a positive-only one) was heard as two sweeps per cycle; now one, as drawn.
  BlockSet lfoSet = lfoBlocks(ids, lo, &lfo, true, 0.0);
  const Panel lfoFace = panelOf(lfoSet);
  takeInto(k, std::move(lfoSet));
  StockModuleOptions eo;
  eo.inGroup = group;
  BlockSet ef = envelopeFollowerBlocks(ids, eo);
  const DeviceId envelope = ef.devices.front()->id;
  const Panel efFace = panelOf(ef);
  takeInto(k, std::move(ef));
  k.b.wire(k.in().dev, k.in().port, envelope, kMainPort);
  const Sig envMod = whenOn(k, k.op("abs", "|env amount|", {{"x", envAmount}}),
                            k.op("mul", "amount x env", {{"a", envAmount}, {"b", Sig{envelope, std::string(kMainPort)}}}), k.k(0.0), "env?");
  const Sig fbSigned = k.op("mul", "2 feedback x sign", {{"a", feedback}, {"b", k.op("muladd", "2 - 4 invert", {{"a", invert}, {"b", k.k(-4.0)}, {"c", k.k(2.0)}})}});
  // m: −1 … 1 from the LFO (× LFO Amount) and the envelope (× Env Amount).
  auto modOf = [&](const Sig& lfoCh, const std::string& n) {
    return k.op("clip", "mod " + n, {{"x", k.op("muladd", "lfo amount x lfo + env " + n, {{"a", lfoCh}, {"b", lfoAmount}, {"c", envMod}})}, {"lo", k.k(-1.0)}, {"hi", k.k(1.0)}});
  };
  auto channel = [&](const Sig& x, const Sig& m, const std::string& n) {
    // Phaser: Notches second-order allpass sections at Center · 2^(2m) (±2 octaves), Q = Spread; half the input plus half
    // the chain: a notch where the chain turns the phase by an odd multiple of 180° — one per section.
    const Sig cutoff = k.op("clip", "phaser cutoff " + n, {{"x", k.op("mul", "center x 2^2m " + n, {{"a", center}, {"b", k.op("fast_exp", "2^2m " + n, {{"x", k.op("mul", "2 ln2 m " + n, {{"a", m}, {"b", k.k(2.0 * std::numbers::ln2)}})}})}})},
                                                            {"lo", k.k(20.0)}, {"hi", k.k(20000.0)}});
    const DeviceId chain = k.b.atom("svf", "allpass chain " + n);
    const Sig ap{chain, "out"};
    const Sig apIn = whenOn(k, feedback, fedBack(k, k.op("z1", "ap[-1] " + n, {{"x", ap}}), fbSigned, x, "ap " + n), x, "phaser feedback " + n);
    k.b.wire(apIn.dev, apIn.port, chain, "x");
    k.b.wire(cutoff.dev, cutoff.port, chain, "cutoff");
    k.b.wire(spread.dev, spread.port, chain, "q");
    k.b.wire(k.k(1.0).dev, std::string(kValueOutput), chain, "gain");
    k.b.wire(k.k(7.0).dev, std::string(kValueOutput), chain, "mode");  // allpass
    k.b.wire(notches.dev, notches.port, chain, "stages");
    const Sig phaser = k.op("mul", "phaser " + n, {{"a", k.op("add", "x + ap " + n, {{"a", x}, {"b", ap}})}, {"b", k.k(0.5)}});
    // Flanger / Doubler: half the input plus half a delayed copy, Time swept by m (Flanger: Time · 2^m; Doubler: 12 ms
    // more, ± a fifth of Time), with Feedback (off at zero) through the line.
    auto comb = [&](const Sig& t, double maxSeconds, bool fb, const std::string& name) {
      const DeviceId line = k.b.atom("delay_cubic", name + " " + n);
      k.setting(line, "max", maxSeconds);
      const Sig y{line, "out"};
      const Sig in = fb ? whenOn(k, feedback, fedBack(k, y, fbSigned, x, name + " " + n), x, name + " feedback " + n) : x;
      k.b.wire(in.dev, in.port, line, "x");
      k.b.wire(t.dev, t.port, line, "time");
      return k.op("mul", name + " out " + n, {{"a", k.op("add", name + " x + y " + n, {{"a", x}, {"b", y}})}, {"b", k.k(0.5)}});
    };
    const Sig flangeTime = k.op("mul", "flanger time " + n, {{"a", time}, {"b", k.op("fast_exp", "2^m " + n, {{"x", k.op("mul", "ln2 m " + n, {{"a", m}, {"b", k.k(std::numbers::ln2)}})}})}});
    const Sig doubleTime = k.op("add", "doubler time " + n, {{"a", k.k(0.012)}, {"b", k.op("muladd", "time + time m / 5 " + n, {{"a", time}, {"b", k.op("muladd", "1 + m / 5 " + n, {{"a", m}, {"b", k.k(0.2)}, {"c", k.k(1.0)}})}, {"c", k.k(0.0)}})}});
    const Sig flanger = comb(flangeTime, 0.05, true, "flanger");
    const Sig doubler = comb(doubleTime, 0.05, false, "doubler");
    const Sig wet = byMode(k, mode, 0.0, phaser, byMode(k, mode, 1.0, flanger, doubler, "flanger or doubler " + n), "wet " + n);
    return warmth(k, warm, highPass(k, safeBass, wet, n), n);
  };
  const Sig xL = channelOf(k, 0.0, "L"), xR = channelOf(k, 1.0, "R");
  const Sig wet = k.op("pack", "wet L, R", {{"in0", channel(xL, modOf(Sig{lfo.out, lfo.outPort}, "L"), "L")}, {"in1", channel(xR, modOf(Sig{lfo.outR, lfo.outRPort}, "R"), "R")}});
  k.out(wet);  // (BR21.B: the dry / wet is the strip's Mix)
  // The panel (PU.1, docs/plans/PU.md): the mode tabs (glyph + name), the mode's knobs packed left (alternatives share a
  // slot: hidden by `when`), the common knobs, the LFO's whole panel, then the folded Envelope section (Env Amount, the
  // Envelope Follower's Attack / Release and sidechain picker, Copy / Paste from its panel) whose header lights while Env
  // Amount ≠ 0 or the sidechain is on. `fit`: folded, the panel is that much shorter.
  Panel pn;
  pn.fit = true;
  pn.elements.push_back(plate(1.0f, 1.0f, 6.0));
  constexpr uint32_t kTabs = 2;
  constexpr float kPitch = 56.0f, kRowB = 30.0f, kRowC = 92.0f;
  PanelElement modeTabs = control(kTabs, "tabs", 8, 8, 228, 18, mode);
  modeTabs.setField(styleText("items", "Phaser|Flanger|Doubler"));
  modeTabs.setField(styleText("icons", "notches|comb|double"));
  modeTabs.setField(styleText("look", "both"));
  pn.elements.push_back(std::move(modeTabs));
  // Phaser: Notches, Center, Spread, Feedback, Ø; Flanger: Time, Feedback, Ø; Doubler: Time (its comb has no feedback).
  auto knob = [&](uint32_t id, int slot, float y, const Sig& v, const char* icon) {
    return styled(control(id, "knob", 8 + kPitch * static_cast<float>(slot), y, 52, 58, v), {styleText("icon", icon)});
  };
  auto inModes = [&](PanelElement e, std::vector<double> modes) { return shownWhen(std::move(e), kTabs, std::move(modes)); };
  auto invertAt = [&](uint32_t id, int slot) {  // a small Ø button centred on the row's dials
    return styled(button(control(id, "toggle", 8 + kPitch * static_cast<float>(slot) + 2, kRowB + 20, 22, 18, invert), "-"),
                  {styleText("icon", "invert")});
  };
  pn.elements.push_back(inModes(knob(3, 0, kRowB, notches, "notches"), {0.0}));
  pn.elements.push_back(inModes(knob(4, 1, kRowB, center, "notch"), {0.0}));
  pn.elements.push_back(inModes(knob(5, 2, kRowB, spread, "q"), {0.0}));
  pn.elements.push_back(inModes(knob(6, 3, kRowB, feedback, "feedback"), {0.0}));
  pn.elements.push_back(inModes(invertAt(7, 4), {0.0}));
  pn.elements.push_back(inModes(knob(8, 0, kRowB, time, "delay"), {1.0, 2.0}));
  pn.elements.push_back(inModes(knob(9, 1, kRowB, feedback, "feedback"), {1.0}));
  pn.elements.push_back(inModes(invertAt(10, 2), {1.0}));
  // Every mode: the LFO's amount and stereo phase, Safe Bass, Warmth, Dry/Wet.
  pn.elements.push_back(knob(11, 0, kRowC, lfoAmount, "depth"));
  pn.elements.push_back(styled(element(12, "knob", 8 + kPitch, kRowC, 52, 58, controlBinding(lfo.stereoPhase, std::string(kValueParam))),
                               {styleText("icon", "phase")}));
  pn.elements.push_back(knob(13, 2, kRowC, safeBass, "highpass"));
  pn.elements.push_back(knob(14, 3, kRowC, warm, "saturate"));
  (void)dryWet;
  const float lfoY = kRowC + 58.0f + 6.0f;
  pn.elements.push_back(embedAt(16, 8, lfoY, lfo.group, lfoFace));
  const float foldY = lfoY + lfoFace.height + 4.0f;
  pn.width = std::max(8.0f + 5 * kPitch + 4.0f, 8.0f + lfoFace.width + 8.0f);
  envelopeFold(pn, 17, 18, foldY, envAmount, efFace);
  pn.elements.front().w = pn.width;
  pn.elements.front().h = pn.height;
  return stamped(k.finish(stereoInput(groupDevice(group, o.inGroup, o.name.empty() ? std::string("Phaser-Flanger") : o.name, o.active, std::move(pn)))),
                 ModuleKind::PhaserFlanger);
}

BlockSet eqThreeBlocks(IdSource& ids, const StockModuleOptions& o) {
  const DeviceId group = o.id.valid() ? o.id : ids.device();
  Kit k(ids, group);
  const dsp::Curve gain = detent(gainDb(-70.0, 6.0), 0.0);
  const Sig low = k.val("Low", gain, 0.0), mid = k.val("Mid", gain, 0.0), high = k.val("High", gain, 0.0);
  const Sig killLow = k.val("Kill Low", stepped(2), 0.0), killMid = k.val("Kill Mid", stepped(2), 0.0), killHigh = k.val("Kill High", stepped(2), 0.0);
  const Sig freqLow = k.val("FreqLow", octave(30.0, 3000.0, dsp::CurveUnit::Hz), 250.0);
  const Sig freqHigh = k.val("FreqHigh", octave(300.0, 18000.0, dsp::CurveUnit::Hz), 2500.0);
  dsp::Curve slopeCurve = linear(12.0, 24.0);
  slopeCurve.step = 12.0;
  const Sig slope = k.val("Slope", slopeCurve, 24.0);  // 12 | 24 dB/oct (the crossover's LR2 | LR4; structural)
  // The bands: the Multiband Split's crossover (three bands: they sum to an allpass of the input — flat at 0 dB).
  const DeviceId xo = k.block("crossover", "crossover", {{"x", channelOf(k, 0.0, "L")}, {"xr", channelOf(k, 1.0, "R")}, {"slope", slope}, {"f1", freqLow}, {"f2", freqHigh}});
  k.setting(xo, "bands", 3.0);
  auto g = [&](const Sig& v, const Sig& kill, const char* n) {
    // AQ.14: by arithmetic, not a select (a choice is structural: a kill compiled the track anew, heard 60 to 200 ms later).
    return k.op("mul", std::string("gain ") + n, {{"a", v}, {"b", k.op("sub", std::string("1 - kill ") + n, {{"a", k.k(1.0)}, {"b", kill}})}});
  };
  const Sig gl = g(low, killLow, "low"), gm = g(mid, killMid, "mid"), gh = g(high, killHigh, "high");
  auto sum = [&](const char* b1, const char* b2, const char* b3, const char* n) {
    const Sig s = k.op("mul", std::string("low x g ") + n, {{"a", Sig{xo, b1}}, {"b", gl}});
    const Sig s2 = k.op("muladd", std::string("+ mid x g ") + n, {{"a", Sig{xo, b2}}, {"b", gm}, {"c", s}});
    return k.op("muladd", std::string("+ high x g ") + n, {{"a", Sig{xo, b3}}, {"b", gh}, {"c", s2}});
  };
  k.out(k.op("pack", "L, R", {{"in0", sum("b1", "b2", "b3", "L")}, {"in1", sum("b1r", "b2r", "b3r", "R")}}));
  Panel pn;
  pn.width = 8.0f + 3 * 56.0f + 4.0f;
  pn.height = 8.0f + 62.0f + 22.0f + 62.0f + 24.0f;
  pn.elements.push_back(plate(pn.width, pn.height, 6.0));
  pn.elements.push_back(control(2, "knob", 8, 8, 52, 58, high));
  pn.elements.push_back(control(3, "knob", 64, 8, 52, 58, mid));
  pn.elements.push_back(control(4, "knob", 120, 8, 52, 58, low));
  pn.elements.push_back(button(control(5, "toggle", 8, 70, 52, 16, killHigh), "H"));
  pn.elements.push_back(button(control(6, "toggle", 64, 70, 52, 16, killMid), "M"));
  pn.elements.push_back(button(control(7, "toggle", 120, 70, 52, 16, killLow), "L"));
  pn.elements.push_back(control(8, "knob", 8, 92, 52, 58, freqHigh));
  pn.elements.push_back(control(9, "knob", 64, 92, 52, 58, freqLow));
  PanelElement slopeTabs = control(10, "tabs", 120, 112, 52, 16, slope);
  slopeTabs.setField(styleText("items", "12|24"));
  pn.elements.push_back(std::move(slopeTabs));
  (void)k.mix(1.0);  // BR21.B: the strip's Mix
  return stamped(k.finish(stereoInput(groupDevice(group, o.inGroup, o.name.empty() ? std::string("EQ Three") : o.name, o.active, std::move(pn)))),
                 ModuleKind::EqThree);
}

// ---- TD.1: the Transient Detector (modules.h "the Transient Detector") -------------------------------------------------

BlockSet transientDetectorBlocks(IdSource& ids, const StockModuleOptions& o) {
  const DeviceId group = o.id.valid() ? o.id : ids.device();
  Kit k(ids, group);
  // The controls (the panel's labels are the blocks' names).
  const Sig threshold = k.val("Threshold", linear(0.0, 1.0), dsp::kTransientThreshold);
  const Sig retrigger = k.val("Retrigger", octave(dsp::kTransientRetriggerMin, dsp::kTransientRetriggerMax, dsp::CurveUnit::Seconds),
                              dsp::kTransientRetrigger);
  const Sig focus = k.val("Focus", octave(dsp::kTransientFocusMin, dsp::kTransientFocusMax, dsp::CurveUnit::Hz), dsp::kTransientFocusHz);
  constexpr std::array<double, 5> kLookaheads = {0.0, 0.001, 0.002, 0.005, 0.010};
  // BR17.G: 0 ms by default (no latency unless asked for: the bang may then come up to ~54 samples after the transient).
  const Sig lookahead = k.val("Lookahead", choiceCurve(kLookaheads, 0.001, dsp::CurveUnit::Seconds), 0.0);
  // The detector hears In or the sidechain; each channel through a `lead` of Lookahead (the atom's outputs follow them,
  // so both report it as latency: lower.h "Aligned cables").
  const SidechainSection sc = sidechainSection(k, ids, false);
  auto channel = [&](double index, const char* name) {
    const DeviceId c = k.block("channel", name, {{"x", sc.det}});
    k.setting(c, "index", index);
    const DeviceId lead = k.block("lead", std::string(name) + " lookahead", {{"x", Sig{c, "out"}}, {"time", lookahead}});
    k.setting(lead, "frames", 0.0);
    return Sig{lead, "out"};
  };
  const Sig left = channel(0.0, "L"), right = channel(1.0, "R");
  const DeviceId det = k.block("transient", "Detector",
                               {{"x", left}, {"xr", right}, {"threshold", threshold}, {"retrigger", retrigger}, {"focus", focus}});
  const Sig amount{det, "out"}, bang{det, "bang"};
  k.out(bang);
  // TD.2: the input level the face's scope shows beside Amount: max(|L|, |R|) of what the detector hears (after the
  // leads: in time with Amount and the bangs). Three element-wise atoms; computed for the scope's tap only.
  const Sig level = k.op("max", "level", {{"a", k.op("abs", "|L|", {{"x", left}})}, {"b", k.op("abs", "|R|", {{"x", right}})}});
  // The face (TD.2): the scrolling scope — the level (grey), Amount (accent) and the bangs as ticks, the Threshold as a
  // line dragged on it —, the knobs, Amount (modsource + jack) and Bang (Out's jack), the Lookahead chips, the sidechain
  // section folded under them (PU.3, fit).
  Panel p;
  p.width = 302.0f;
  p.height = 182.0f;
  p.elements.push_back(plate(p.width, p.height, 6.0));
  PanelElement scope = element(2, "scope", 8, 8, 286, 72, signalBinding(level.dev, level.port));
  scope.bindings.push_back(signalBinding(amount.dev, amount.port));
  scope.bindings.push_back(signalBinding(bang.dev, bang.port));
  scope.bindings.push_back(controlBinding(threshold.dev, std::string(kValueParam)));  // the level line (after the signals)
  p.elements.push_back(styled(std::move(scope), {styleText("trace", "all"), styleText("scale", "gate"), styleText("mode", "scroll"),
                                                 styleNumber("seconds", 2.0), styleText("colours", "grey|accent|ink"),
                                                 styleNumber("ticks", 2.0), styleText("name", "Amount")}));
  constexpr float kCol = 54.0f, kRow = 86.0f;
  p.elements.push_back(control(4, "knob", 8, kRow, 52, 58, threshold));
  p.elements.push_back(control(5, "knob", 8 + kCol, kRow, 52, 58, retrigger));
  p.elements.push_back(control(6, "knob", 8 + 2 * kCol, kRow, 52, 58, focus));
  p.elements.push_back(styled(element(3, "modsource", 176, kRow + 2, 34, 40, signalBinding(amount.dev, amount.port)),
                              {styleText("label", "Amount"), styleText("colour", "accent")}));
  // The jacks (panel.h "jack": the project patch puts the closed block's pin for that output on it): Amount (the atom's
  // output) and Bang (the group's Out).
  p.elements.push_back(element(9, "jack", 225, kRow + 10, 10, 10, signalBinding(amount.dev, amount.port)));
  p.elements.push_back(styled(caption(10, 213, kRow + 22, 34, 10, "Amount"), {styleText("align", "centre"), styleNumber("size", 7.5)}));
  p.elements.push_back(element(11, "jack", 267, kRow + 10, 10, 10, signalBinding(group, "y")));
  p.elements.push_back(styled(caption(12, 255, kRow + 22, 34, 10, "Bang"), {styleText("align", "centre"), styleNumber("size", 7.5)}));
  PanelElement cap = caption(7, 8, 148, 286, 10, "Lookahead");
  cap.setField(styleNumber("size", 7.5));
  p.elements.push_back(std::move(cap));
  PanelElement chips = control(8, "tabs", 8, 160, 286, 16, lookahead);
  chips.setField(styleText("items", "0 ms|1 ms|2 ms|5 ms|10 ms"));
  p.elements.push_back(std::move(chips));
  sidechainPanel(p, sc, 13);
  return stamped(k.finish(stereoInput(groupDevice(group, o.inGroup, o.name.empty() ? std::string("Transient Detector") : o.name, o.active, std::move(p)))), ModuleKind::TransientDetector);
}

// ---- MB.1: the Multiband Split (modules.h "the Multiband Split") -------------------------------------------------------

namespace {

constexpr std::string_view kMultibandNames[kMultibandMaxBands] = {"Low", "Low-Mid", "Mid", "High-Mid", "High"};
constexpr uint8_t kMultibandOrder[4][kMultibandMaxBands] = {{0, 4}, {0, 2, 4}, {0, 1, 3, 4}, {0, 1, 2, 3, 4}};

double roleOf(const Device& d) noexcept {
  const DeviceValue* v = d.setting(kMultibandRoleSetting);
  return v != nullptr ? v->value : 0.0;
}

}  // namespace

uint32_t multibandNameIndex(uint32_t bands, uint32_t b) noexcept {
  bands = std::clamp(bands, dsp::kCrossoverMinBands, dsp::kCrossoverMaxBands);
  return b < bands ? kMultibandOrder[bands - 2][b] : 0u;
}

std::string_view multibandName(uint32_t nameIndex) noexcept {
  return nameIndex < kMultibandMaxBands ? kMultibandNames[nameIndex] : std::string_view{};
}

std::string multibandCrossoverName(uint32_t c) { return "Crossover " + std::to_string(c + 1); }

std::optional<MultibandInfo> multibandInfo(const Project& p, DeviceId group) {
  const DeviceLoc loc = findDevice(p, group);
  if (loc.device == nullptr || !isGroupDevice(*loc.device)) return std::nullopt;
  const DeviceValue* n = loc.device->setting(kMultibandBandsSetting);
  if (n == nullptr) return std::nullopt;
  MultibandInfo r;
  r.group = group;
  r.bands = std::clamp(static_cast<uint32_t>(std::lround(n->value)), dsp::kCrossoverMinBands, dsp::kCrossoverMaxBands);
  const std::vector<DevicePtr>& list = loc.list();
  for (const DevicePtr& d : list) {
    if (d->group != group) continue;
    const auto role = static_cast<int32_t>(roleOf(*d));
    if (isValueDevice(*d)) switch (static_cast<MultibandRole>(role)) {
        case MultibandRole::Slope: r.slope = d->id; break;
        case MultibandRole::Amount: r.amount = d->id; break;
        case MultibandRole::Time: r.time = d->id; break;
        case MultibandRole::Knee: r.knee = d->id; break;
        case MultibandRole::Detector: r.detector = d->id; break;
        case MultibandRole::Output: r.output = d->id; break;
        default: break;
      }
    const int32_t c = role - static_cast<int32_t>(MultibandRole::Crossover);
    if (c >= 0 && c < static_cast<int32_t>(kMultibandMaxBands - 1) && isValueDevice(*d)) r.crossover[static_cast<size_t>(c)] = d->id;
    const int32_t b = role - static_cast<int32_t>(MultibandRole::Band);
    if (b >= 0 && b < static_cast<int32_t>(kMultibandMaxBands) && isGroupDevice(*d)) r.band[static_cast<size_t>(b)].group = d->id;
  }
  for (MultibandBand& b : r.band) {
    if (!b.valid()) continue;
    for (const DevicePtr& d : list) {
      if (d->group != b.group) continue;
      if (isGroupDevice(*d) && roleOf(*d) == static_cast<double>(MultibandRole::Dynamics)) b.dynamics = d->id;
      if (atomDeviceName(*d) == "gain") b.vca = d->id;
      if (!isValueDevice(*d)) continue;
      switch (static_cast<MultibandRole>(static_cast<int32_t>(roleOf(*d)))) {
        case MultibandRole::Gain: b.gain = d->id; break;
        case MultibandRole::Mute: b.mute = d->id; break;
        case MultibandRole::Solo: b.solo = d->id; break;
        default: break;
      }
    }
    if (!b.dynamics.valid()) continue;
    r.dynamics = true;
    for (const DevicePtr& d : list) {
      if (d->group != b.dynamics || !isValueDevice(*d)) continue;
      switch (static_cast<MultibandRole>(static_cast<int32_t>(roleOf(*d)))) {
        case MultibandRole::Active: b.active = d->id; break;
        case MultibandRole::Input: b.input = d->id; break;
        case MultibandRole::Above: b.above = d->id; break;
        case MultibandRole::AboveRatio: b.aboveRatio = d->id; break;
        case MultibandRole::Below: b.below = d->id; break;
        case MultibandRole::BelowRatio: b.belowRatio = d->id; break;
        case MultibandRole::Attack: b.attack = d->id; break;
        case MultibandRole::Release: b.release = d->id; break;
        default: break;
      }
    }
  }
  return r;
}

// The meter of a band: `level_gain`'s level → pack → Active? (the block its strip reads).
void multibandMeters(const Project& p, MultibandInfo& info) {
  const DeviceLoc loc = findDevice(p, info.group);
  if (loc.device == nullptr) return;
  for (MultibandBand& b : info.band) {
    b.meter = {};
    if (!b.dynamics.valid()) continue;
    DeviceId law;
    for (const DevicePtr& d : loc.list())
      if (d->group == b.dynamics && atomDeviceName(*d) == "level_gain") law = d->id;
    if (!law.valid()) continue;
    DeviceId pack;
    for (const Wire& w : wiresOf(p))
      if (w.from == law && w.port == "level") pack = w.to;
    for (const Wire& w : wiresOf(p))
      if (pack.valid() && w.from == pack) b.meter = w.to;
  }
}

namespace {

// MC.1: what a Multiband Compressor has once for every band (kept ones as they are).
void multibandGlobals(Kit& k, const MultibandInfo* keep, MultibandInfo& roles) {
  auto make = [&](DeviceId MultibandInfo::*at, MultibandRole role, const char* name, const dsp::Curve& c, double value) {
    if (keep != nullptr && (keep->*at).valid()) {
      roles.*at = keep->*at;
      return;
    }
    roles.*at = k.val(name, c, value).dev;
    k.setting(roles.*at, std::string(kMultibandRoleSetting), static_cast<double>(role));
  };
  make(&MultibandInfo::amount, MultibandRole::Amount, "Amount", linear(0.0, 1.0, dsp::CurveUnit::Percent), 1.0);
  make(&MultibandInfo::time, MultibandRole::Time, "Time", detent(octave(0.1, 10.0, dsp::CurveUnit::Percent), 1.0), 1.0);
  make(&MultibandInfo::knee, MultibandRole::Knee, "Knee", linear(0.0, 24.0, dsp::CurveUnit::Db), 6.0);
  make(&MultibandInfo::detector, MultibandRole::Detector, "Detector", stepped(2), 1.0);  // Peak | RMS
  make(&MultibandInfo::output, MultibandRole::Output, "Output", detent(gainDb(-24.0, 24.0), 0.0), 0.0);
  if (keep == nullptr) (void)k.mix(1.0);  // BR21.B: the strip's Mix
}

// MC.1: a band's Dynamics group in the Kit's current group (modules_eq.h "the Multiband Compressor").
void multibandDynamics(Kit& k, IdSource& ids, const MultibandInfo& all, MultibandBand& band, uint32_t nameIndex) {
  auto valueOf = [](DeviceId d) { return Sig{d, std::string(kValueOutput)}; };
  band.dynamics = childGroup(k, ids, "Dynamics", [&](DeviceId) {
    auto make = [&](DeviceId& at, MultibandRole role, const char* name, const dsp::Curve& c, double value) {
      at = k.val(name, c, value).dev;
      k.setting(at, std::string(kMultibandRoleSetting), static_cast<double>(role));
    };
    make(band.active, MultibandRole::Active, "Active", stepped(2), 1.0);
    make(band.input, MultibandRole::Input, "Input", detent(gainDb(-24.0, 24.0), 0.0), 0.0);
    make(band.above, MultibandRole::Above, "Above Threshold", linear(-80.0, 0.0, dsp::CurveUnit::Db), -20.0);
    make(band.aboveRatio, MultibandRole::AboveRatio, "Above Ratio", detent(linear(-2.0, 2.0), 0.0), 0.0);
    make(band.below, MultibandRole::Below, "Below Threshold", linear(-80.0, 0.0, dsp::CurveUnit::Db), -40.0);
    make(band.belowRatio, MultibandRole::BelowRatio, "Below Ratio", detent(linear(-2.0, 2.0), 0.0), 0.0);
    make(band.attack, MultibandRole::Attack, "Attack", attackCurve(), 0.010);
    make(band.release, MultibandRole::Release, "Release", releaseCurve(), 0.100);
    const Sig active = valueOf(band.active);
    const DeviceId l = k.block("channel", "L", {{"x", k.in()}}), r = k.block("channel", "R", {{"x", k.in()}});
    k.setting(l, "index", 0.0);
    k.setting(r, "index", 1.0);
    const DeviceId law = k.block("level_gain", "Above and Below",
        {{"x", Sig{l, "out"}}, {"xr", Sig{r, "out"}}, {"input", valueOf(band.input)},
         {"above", valueOf(band.above)}, {"aboveSlope", valueOf(band.aboveRatio)},
         {"below", valueOf(band.below)}, {"belowSlope", valueOf(band.belowRatio)},
         {"attack", k.op("mul", "Attack x Time", {{"a", valueOf(band.attack)}, {"b", valueOf(all.time)}})},
         {"release", k.op("mul", "Release x Time", {{"a", valueOf(band.release)}, {"b", valueOf(all.time)}})},
         {"amount", valueOf(all.amount)}, {"knee", valueOf(all.knee)}, {"detector", valueOf(all.detector)}});
    const Sig wet = k.op("pack", "(L, R)", {{"in0", Sig{law, "out"}}, {"in1", Sig{law, "right"}}});
    k.out(k.op("mux", "active?", {{"index", active}, {"in0", k.in()}, {"in1", wet}}));
    // What the strip shows; off, nothing (so nothing keeps the atom alive).
    const Sig heard = k.op("pack", "(level, change)", {{"in0", Sig{law, "level"}}, {"in1", Sig{law, "change"}}});
    band.meter = k.op("mux", "shown?", {{"index", active}, {"in0", k.k(0.0)}, {"in1", heard}}).dev;
  });
  k.setting(band.dynamics, std::string(kMultibandRoleSetting), static_cast<double>(MultibandRole::Dynamics));
  for (DevicePtr& d : k.b.set.devices)
    if (d->id == band.dynamics) {
      auto c = std::make_shared<Device>(*d);
      c->panel = std::make_shared<const Panel>(multibandDynamicsPanel(band, nameIndex));
      d = std::move(c);
    }
}

}  // namespace

BlockSet multibandInside(IdSource& ids, DeviceId group, uint32_t bands, const MultibandInfo* keep, MultibandInfo& roles,
                         std::span<const double> hz, bool dynamics) {
  bands = std::clamp(bands, dsp::kCrossoverMinBands, dsp::kCrossoverMaxBands);
  Kit k(ids, group);
  roles = MultibandInfo{};
  roles.group = group;
  roles.bands = bands;
  auto role = [&](DeviceId d, MultibandRole r, uint32_t plus = 0) {
    k.setting(d, std::string(kMultibandRoleSetting), static_cast<double>(static_cast<uint32_t>(r) + plus));
  };
  // Slope: 6 | 12 | 24 dB/oct into the atom's const `slope` (a structural value: a change recompiles).
  if (keep != nullptr && keep->slope.valid()) {
    roles.slope = keep->slope;
  } else {
    constexpr std::array<double, 3> kSlopes = {6.0, 12.0, 24.0};
    roles.slope = k.val("Slope", choiceCurve(kSlopes, 6.0, dsp::CurveUnit::None), 24.0).dev;
    role(roles.slope, MultibandRole::Slope);
  }
  const Sig slope{roles.slope, std::string(kValueOutput)};
  roles.dynamics = dynamics;
  if (dynamics) multibandGlobals(k, keep, roles);
  // The crossovers (kept ones as they are; new ones at `hz` or the count's defaults; the atom keeps them 1/6 octave
  // apart in 20 Hz … 20 kHz).
  for (uint32_t c = 0; c + 1 < bands; ++c) {
    if (keep != nullptr && keep->crossover[c].valid()) {
      roles.crossover[c] = keep->crossover[c];
      continue;
    }
    const double f = c < hz.size() ? hz[c] : dsp::crossoverDefaultHz(bands, c);
    roles.crossover[c] = k.val(multibandCrossoverName(c), octave(dsp::kCrossoverMinHz, dsp::kCrossoverMaxHz, dsp::CurveUnit::Hz), f).dev;
    role(roles.crossover[c], MultibandRole::Crossover, c);
  }
  // The split: In's channels into the tree.
  const DeviceId chL = k.block("channel", "L", {{"x", k.in()}}), chR = k.block("channel", "R", {{"x", k.in()}});
  k.setting(chL, "index", 0.0);
  k.setting(chR, "index", 1.0);
  const DeviceId tree = k.block("crossover", "Crossover", {{"x", Sig{chL, "out"}}, {"xr", Sig{chR, "out"}}, {"slope", slope}});
  k.setting(tree, "bands", static_cast<double>(bands));
  static constexpr const char* kFreqPorts[] = {"f1", "f2", "f3", "f4"};
  for (uint32_t c = 0; c + 1 < bands; ++c) k.b.wire(roles.crossover[c], kValueOutput, tree, kFreqPorts[c]);
  // The bands' child groups (kept ones as they are; new ones: In → Out, Gain, Mute, Solo).
  for (uint32_t b = 0; b < bands; ++b) {
    MultibandBand& band = roles.band[b];
    if (keep != nullptr && keep->band[b].valid()) {
      band = keep->band[b];
      continue;
    }
    band.group = childGroup(k, ids, kMultibandNames[multibandNameIndex(bands, b)].data(), [&](DeviceId g) {
      band.gain = k.val("Gain", detent(gainDb(-24.0, 24.0), 0.0), 0.0).dev;
      band.mute = k.val("Mute", stepped(2), 0.0).dev;
      band.solo = k.val("Solo", stepped(2), 0.0).dev;
      role(band.gain, MultibandRole::Gain);
      role(band.mute, MultibandRole::Mute);
      role(band.solo, MultibandRole::Solo);
      if (!dynamics) {
        k.b.wire(g, kGroupInPort, g, kGroupOutPort);
        return;
      }
      // MC.1: In → Dynamics → x g → Out (the gain after the dynamics, inside: the band's jack carries what Out sums).
      multibandDynamics(k, ids, roles, band, multibandNameIndex(bands, b));
      k.b.wire(g, kGroupInPort, band.dynamics, kMainPort);
      band.vca = k.block("gain", "x g", {{"x", Sig{band.dynamics, std::string(kMainPort)}}});
      k.setting(band.vca, "start", 1.0);
      k.out(Sig{band.vca, "out"});
    });
    role(band.group, MultibandRole::Band, b);
  }
  // Any Solo: the largest of the band switches (0 / 1).
  auto valueOf = [](DeviceId d) { return Sig{d, std::string(kValueOutput)}; };
  Sig anySolo = valueOf(roles.band[0].solo);
  for (uint32_t b = 1; b < bands; ++b)
    anySolo = k.op("max", "any Solo " + std::to_string(b), {{"a", anySolo}, {"b", valueOf(roles.band[b].solo)}});
  const Sig one = k.k(1.0);
  static constexpr const char* kPairPorts[][2] = {{"b1", "b1r"}, {"b2", "b2r"}, {"b3", "b3r"}, {"b4", "b4r"}, {"b5", "b5r"}};
  for (uint32_t b = 0; b < bands; ++b) {
    const MultibandBand& band = roles.band[b];
    const std::string n = "band " + std::to_string(b + 1);
    const Sig pair = k.op("pack", n + " (L, R)", {{"in0", Sig{tree, kPairPorts[b][0]}}, {"in1", Sig{tree, kPairPorts[b][1]}}});
    // g = Gain · (1 − Mute) · (1 − any Solo · (1 − Solo)): param rate (the gain smooths it).
    const Sig unmuted = k.op("sub", n + " 1 - Mute", {{"a", one}, {"b", valueOf(band.mute)}});
    const Sig notSoloed = k.op("sub", n + " 1 - Solo", {{"a", one}, {"b", valueOf(band.solo)}});
    const Sig heard = k.op("sub", n + " heard", {{"a", one}, {"b", k.op("mul", n + " soloed out", {{"a", anySolo}, {"b", notSoloed}})}});
    const Sig g = k.op("mul", n + " g", {{"a", valueOf(band.gain)}, {"b", k.op("mul", n + " on", {{"a", unmuted}, {"b", heard}})}});
    if (dynamics) {  // MC.1: the band's own gain atom, and Output with it (so it costs no audio of its own)
      const Sig out = k.op("mul", n + " g x Output", {{"a", g}, {"b", valueOf(roles.output)}});
      k.b.wire(pair.dev, pair.port, band.group, kMainPort);
      k.b.wire(out.dev, out.port, band.vca, "g");
      k.out(Sig{band.group, std::string(kMainPort)});
      continue;
    }
    const DeviceId gd = k.block("gain", n + " x g", {{"x", pair}, {"g", g}});
    k.setting(gd, "start", 1.0);
    k.b.wire(gd, "out", band.group, kMainPort);
    k.out(Sig{band.group, std::string(kMainPort)});
  }
  BlockSet out;
  for (DevicePtr& d : k.b.set.devices) out.devices.push_back(std::move(d));
  out.wires = std::move(k.b.set.wires);
  std::sort(out.wires.begin(), out.wires.end(), [](const Wire& x, const Wire& y) { return x.id < y.id; });
  return out;
}

// MB.2 (docs/plans/TD.md "MB.2"): the face — the header's Bands (2 | 3 | 4 | 5: ops::setMultibandBands) and Slope chips,
// the filter display across the width (views crossover_element.cpp "crossover": the bands' curves and regions over the
// input spectrum, a handle per crossover, a dot per band's gain), then a row per band: its name and gain on its colour
// ("crossoverband"), its Gain knob, S and M, its range, its jack (the band group's output) at the right edge.
Panel multibandPanel(const MultibandInfo& r) {
  if (r.dynamics) return multibandCompressorPanel(r);
  constexpr float kW = 380.0f, kDisplayY = 28.0f, kDisplayH = 150.0f, kRowsY = 184.0f, kRow = 24.0f;
  const uint32_t bands = std::clamp(r.bands, dsp::kCrossoverMinBands, dsp::kCrossoverMaxBands);
  const Binding in = signalBinding(r.group, std::string(kGroupInPort));
  Panel p;
  p.width = kW;
  p.height = kRowsY + static_cast<float>(bands) * kRow + 6.0f;
  p.elements.push_back(plate(p.width, p.height, 6.0));
  auto label = [](uint32_t id, float x, const char* s) {
    return styled(caption(id, x, 8, 34, 14, s), {styleNumber("size", 7.5)});
  };
  p.elements.push_back(label(4, 8, "Bands"));
  p.elements.push_back(element(2, "bandcount", 40, 8, 76, 14, settingBinding(r.group, std::string(kMultibandBandsSetting))));
  p.elements.push_back(label(5, 132, "Slope"));
  PanelElement slope = control(3, "tabs", 162, 8, 120, 14, Sig{r.slope, std::string(kValueOutput)});
  slope.setField(styleText("items", "6 dB|12 dB|24 dB"));
  p.elements.push_back(std::move(slope));
  p.elements.push_back(element(6, "crossover", 8, kDisplayY, kW - 16.0f, kDisplayH, in));
  for (uint32_t b = 0; b < bands; ++b) {
    const MultibandBand& band = r.band[b];
    const float y = kRowsY + static_cast<float>(b) * kRow;
    const uint32_t id = 20 + 8 * b;
    const std::string colour = "band" + std::to_string(multibandNameIndex(bands, b) + 1);
    p.elements.push_back(styled(element(id, "crossoverband", 8, y, 92, 22, in), {styleNumber("band", b), styleText("part", "name")}));
    p.elements.push_back(styled(control(id + 2, "knob", 106, y, 22, 22, Sig{band.gain, std::string(kValueOutput)}),
                                {styleText("readout", "none"), styleText("label", "-"), styleText("colour", colour),
                                 styleNumber("origin", 0.5), styleNumber("track", 2.5)}));
    p.elements.push_back(button(control(id + 3, "toggle", 136, y + 3, 22, 16, Sig{band.solo, std::string(kValueOutput)}), "S"));
    p.elements.push_back(button(control(id + 4, "toggle", 162, y + 3, 22, 16, Sig{band.mute, std::string(kValueOutput)}), "M"));
    p.elements.push_back(styled(element(id + 5, "crossoverband", 194, y, 150, 22, in), {styleNumber("band", b), styleText("part", "range")}));
    p.elements.push_back(element(id + 1, "jack", kW - 22.0f, y + 6, 10, 10, signalBinding(band.group, "y")));
  }
  return p;
}

BlockSet multibandSplitBlocks(IdSource& ids, const StockModuleOptions& o) {
  const DeviceId group = o.id.valid() ? o.id : ids.device();
  MultibandInfo roles;
  BlockSet inside = multibandInside(ids, group, 3, nullptr, roles);
  DevicePtr g = stereoInput(groupDevice(group, o.inGroup, o.name.empty() ? std::string("Multiband Split") : o.name, o.active,
                                        multibandPanel(roles)));
  auto c = std::make_shared<Device>(*g);
  c->settings.push_back(DeviceValue{std::string(kMultibandBandsSetting), 3.0});
  std::sort(c->settings.begin(), c->settings.end(), [](const DeviceValue& x, const DeviceValue& y) { return x.name < y.name; });
  BlockSet out;
  out.devices.push_back(std::move(c));
  for (DevicePtr& d : inside.devices) out.devices.push_back(std::move(d));
  out.wires = std::move(inside.wires);
  return stamped(std::move(out), ModuleKind::MultibandSplit);
}

// ---- MC.1: the Multiband Compressor (modules_eq.h "the Multiband Compressor") ------------------------------------------

namespace {

// The level strip of `band` (views level_strip_element.cpp): what it hears and what it does over its two thresholds.
PanelElement levelStrip(uint32_t id, float x, float y, float w, float h, const MultibandBand& band, const std::string& colour) {
  PanelElement e = element(id, "levelstrip", x, y, w, h, signalBinding(band.meter, "out"));
  for (const DeviceId d : {band.above, band.aboveRatio, band.below, band.belowRatio})
    e.bindings.push_back(controlBinding(d, std::string(kValueParam)));
  e.setField(styleText("colour", colour));
  return e;
}
PanelElement smallCaption(uint32_t id, float x, float y, float w, const char* s) {
  return styled(caption(id, x, y, w, 10, s), {styleNumber("size", 7.0), styleText("align", "centre")});
}
std::string bandToken(uint32_t nameIndex) { return "band" + std::to_string(nameIndex + 1); }
Sig valueSig(DeviceId d) { return {d, std::string(kValueOutput)}; }

}  // namespace

// The header (Bands, Slope, the filter display with the crossovers' handles and the bands' gains; Amount, Time, Knee, Output and
// Peak | RMS beside it), then a row per band: its name, the level strip, its thresholds and ratios as numbers (the upper stage
// over the lower one), Input, Attack, Release, Gain, S, M, On, the button that takes the band away, its jack.
Panel multibandCompressorPanel(const MultibandInfo& r) {
  constexpr float kW = 668.0f, kDisplayW = 440.0f, kDisplayY = 28.0f, kDisplayH = 130.0f, kRowsY = 176.0f, kRow = 42.0f;
  const uint32_t bands = std::clamp(r.bands, dsp::kCrossoverMinBands, dsp::kCrossoverMaxBands);
  const Binding in = signalBinding(r.group, std::string(kGroupInPort));
  Panel p;
  p.width = kW;
  p.height = kRowsY + static_cast<float>(bands) * kRow + 6.0f;
  p.elements.push_back(plate(p.width, p.height, 6.0));
  auto label = [](uint32_t id, float x, const char* s) { return styled(caption(id, x, 8, 34, 14, s), {styleNumber("size", 7.5)}); };
  p.elements.push_back(label(4, 8, "Bands"));
  p.elements.push_back(element(2, "bandcount", 40, 8, 76, 14, settingBinding(r.group, std::string(kMultibandBandsSetting))));
  p.elements.push_back(label(5, 132, "Slope"));
  PanelElement slope = control(3, "tabs", 162, 8, 120, 14, valueSig(r.slope));
  slope.setField(styleText("items", "6 dB|12 dB|24 dB"));
  p.elements.push_back(std::move(slope));
  p.elements.push_back(element(6, "crossover", 8, kDisplayY, kDisplayW, kDisplayH, in));
  constexpr float kGx = 460.0f, kGw = 50.0f;
  p.elements.push_back(control(7, "knob", kGx, 28, 48, 60, valueSig(r.amount)));
  p.elements.push_back(control(8, "knob", kGx + kGw, 28, 48, 60, valueSig(r.time)));
  p.elements.push_back(control(9, "knob", kGx + 2 * kGw, 28, 48, 60, valueSig(r.knee)));
  p.elements.push_back(styled(control(10, "knob", kGx + 3 * kGw, 28, 48, 60, valueSig(r.output)), {styleNumber("origin", 0.5)}));
  p.elements.push_back(styled(caption(12, kGx, 104, 100, 10, "Detector"), {styleNumber("size", 7.5)}));
  PanelElement detector = control(11, "tabs", kGx, 116, 98, 16, valueSig(r.detector));
  detector.setField(styleText("items", "Peak|RMS"));
  p.elements.push_back(std::move(detector));
  constexpr float kLevelX = 78.0f, kLevelW = 212.0f, kThreshX = 296.0f, kRatioX = 350.0f, kKnobX = 392.0f, kKnobW = 38.0f;
  const float ty = kRowsY - 13.0f;
  p.elements.push_back(smallCaption(20, kThreshX, ty, 52, "Threshold"));
  p.elements.push_back(smallCaption(21, kRatioX, ty, 40, "Ratio"));
  p.elements.push_back(smallCaption(22, kKnobX, ty, kKnobW, "Input"));
  p.elements.push_back(smallCaption(23, kKnobX + kKnobW, ty, kKnobW, "Attack"));
  p.elements.push_back(smallCaption(24, kKnobX + 2 * kKnobW, ty, kKnobW, "Release"));
  p.elements.push_back(smallCaption(25, kKnobX + 3 * kKnobW, ty, kKnobW, "Gain"));
  for (uint32_t b = 0; b < bands; ++b) {
    const MultibandBand& band = r.band[b];
    const float y = kRowsY + static_cast<float>(b) * kRow;
    const uint32_t id = 40 + 16 * b;
    const std::string colour = bandToken(multibandNameIndex(bands, b));
    p.elements.push_back(styled(element(id, "crossoverband", 8, y + 4, 66, 30, in), {styleNumber("band", b), styleText("part", "name")}));
    p.elements.push_back(levelStrip(id + 1, kLevelX, y + 4, kLevelW, 30, band, colour));
    auto number = [&](uint32_t n, float x, float dy, float w, DeviceId d, double decimals, const char* prefix) {
      p.elements.push_back(styled(control(id + n, "number", x, y + dy, w, 15, valueSig(d)),
                                  {styleText("label", "-"), styleText("colour", colour), styleNumber("size", 7.5),
                                   styleNumber("decimals", decimals), styleText("prefix", prefix)}));
    };
    number(2, kThreshX, 3, 52, band.above, 1.0, "> ");
    number(3, kRatioX, 3, 40, band.aboveRatio, 2.0, "");
    number(4, kThreshX, 20, 52, band.below, 1.0, "< ");
    number(5, kRatioX, 20, 40, band.belowRatio, 2.0, "");
    auto knob = [&](uint32_t n, float x, DeviceId d, double origin) {
      p.elements.push_back(styled(control(id + n, "knob", x, y, 36, 38, valueSig(d)),
                                  {styleText("label", "-"), styleText("colour", colour), styleNumber("origin", origin),
                                   styleNumber("track", 2.5)}));
    };
    knob(6, kKnobX, band.input, 0.5);
    knob(7, kKnobX + kKnobW, band.attack, 0.0);
    knob(8, kKnobX + 2 * kKnobW, band.release, 0.0);
    knob(9, kKnobX + 3 * kKnobW, band.gain, 0.5);
    p.elements.push_back(button(control(id + 10, "toggle", 550, y + 11, 20, 16, valueSig(band.solo)), "S"));
    p.elements.push_back(button(control(id + 11, "toggle", 573, y + 11, 20, 16, valueSig(band.mute)), "M"));
    p.elements.push_back(button(control(id + 12, "toggle", 596, y + 11, 24, 16, valueSig(band.active)), "On"));
    p.elements.push_back(styled(element(id + 13, "bandremove", 625, y + 12, 14, 14, in), {styleNumber("band", b)}));
    p.elements.push_back(element(id + 14, "jack", kW - 20.0f, y + 14, 10, 10, signalBinding(band.group, "y")));
  }
  return p;
}

// The submodule's own panel: the strip over the same controls, each with its name.
Panel multibandDynamicsPanel(const MultibandBand& band, uint32_t nameIndex) {
  constexpr float kW = 388.0f, kCol = 54.0f;
  const std::string colour = bandToken(nameIndex);
  Panel p;
  p.width = kW;
  p.height = 112.0f;
  p.elements.push_back(plate(p.width, p.height, 6.0));
  p.elements.push_back(levelStrip(2, 8, 8, kW - 48.0f, 32, band, colour));
  p.elements.push_back(button(control(3, "toggle", kW - 34.0f, 16, 26, 16, valueSig(band.active)), "On"));
  const DeviceId row[] = {band.input, band.above, band.aboveRatio, band.below, band.belowRatio, band.attack, band.release};
  const char* const names[] = {"Input", "Above", "Ratio", "Below", "Ratio", "Attack", "Release"};
  for (uint32_t i = 0; i < std::size(row); ++i) {
    const bool bipolar = i == 0 || i == 2 || i == 4;
    p.elements.push_back(styled(control(4 + i, "knob", 6.0f + kCol * static_cast<float>(i), 46, 52, 60, valueSig(row[i])),
                                {styleText("label", names[i]), styleText("colour", colour), styleNumber("origin", bipolar ? 0.5 : 0.0)}));
  }
  return p;
}

BlockSet multibandCompressorBlocks(IdSource& ids, const StockModuleOptions& o) {
  const DeviceId group = o.id.valid() ? o.id : ids.device();
  MultibandInfo roles;
  BlockSet inside = multibandInside(ids, group, 3, nullptr, roles, {}, true);
  DevicePtr g = stereoInput(groupDevice(group, o.inGroup, o.name.empty() ? std::string("Multiband Compressor") : o.name, o.active,
                                        multibandCompressorPanel(roles)));
  auto c = std::make_shared<Device>(*g);
  c->settings.push_back(DeviceValue{std::string(kMultibandBandsSetting), 3.0});
  std::sort(c->settings.begin(), c->settings.end(), [](const DeviceValue& x, const DeviceValue& y) { return x.name < y.name; });
  BlockSet out;
  out.devices.push_back(std::move(c));
  for (DevicePtr& d : inside.devices) out.devices.push_back(std::move(d));
  out.wires = std::move(inside.wires);
  return stamped(std::move(out), ModuleKind::MultibandCompressor);
}

namespace {

using PV = MultibandPresetValue;
// Ableton's OTT and Flatline: the devices' own numbers (a ratio control holds Ableton's ratio value: the slope).
constexpr PV kPresetOtt[] = {
    {"Crossover 1", 88.2818}, {"Crossover 2", 2500.0}, {"Slope", 24.0}, {"Amount", 1.0}, {"Time", 1.0}, {"Knee", 6.0},
    {"Detector", 1.0}, {"Output", 0.0},
    {"Low/Input", 5.2}, {"Low/Above Threshold", -33.75}, {"Low/Above Ratio", -0.985}, {"Low/Below Threshold", -40.75},
    {"Low/Below Ratio", 0.76}, {"Low/Attack", 0.04785}, {"Low/Release", 0.28236}, {"Low/Gain", 10.3},
    {"Mid/Input", 5.2}, {"Mid/Above Threshold", -30.25}, {"Mid/Above Ratio", -0.985}, {"Mid/Below Threshold", -41.75},
    {"Mid/Below Ratio", 0.76}, {"Mid/Attack", 0.02236}, {"Mid/Release", 0.28236}, {"Mid/Gain", 5.7},
    {"High/Input", 5.2}, {"High/Above Threshold", -35.5}, {"High/Above Ratio", -1.0}, {"High/Below Threshold", -40.75},
    {"High/Below Ratio", 0.76}, {"High/Attack", 0.013465}, {"High/Release", 0.13195}, {"High/Gain", 10.3}};
constexpr PV kPresetFlatline[] = {
    {"Crossover 1", 66.202}, {"Slope", 24.0}, {"Amount", 1.0}, {"Time", 1.0}, {"Knee", 6.0}, {"Detector", 1.0}, {"Output", 0.0},
    {"Low/Input", 0.0}, {"Low/Above Threshold", -23.75}, {"Low/Above Ratio", -0.825}, {"Low/Below Threshold", -33.0},
    {"Low/Below Ratio", 1.0}, {"Low/Attack", 0.23844}, {"Low/Release", 1.1882}, {"Low/Gain", 8.0},
    {"High/Input", 0.0}, {"High/Above Threshold", -24.25}, {"High/Above Ratio", -0.845}, {"High/Below Threshold", -29.25},
    {"High/Below Ratio", 1.0}, {"High/Attack", 0.013465}, {"High/Release", 0.43088}, {"High/Gain", 10.0}};
// Ours. Gentle Glue: 1.5 : 1 with a wide knee, slow, a little back. De-Esser: only the top band, only what is loud and fast.
// Multiband Gate: under the lower threshold every dB down is three.
constexpr PV kPresetGlue[] = {
    {"Crossover 1", 150.0}, {"Crossover 2", 3000.0}, {"Knee", 12.0}, {"Detector", 1.0},
    {"Low/Above Threshold", -24.0}, {"Low/Above Ratio", -0.3333}, {"Low/Attack", 0.06}, {"Low/Release", 0.3}, {"Low/Gain", 1.5},
    {"Mid/Above Threshold", -26.0}, {"Mid/Above Ratio", -0.3333}, {"Mid/Attack", 0.03}, {"Mid/Release", 0.2}, {"Mid/Gain", 1.5},
    {"High/Above Threshold", -30.0}, {"High/Above Ratio", -0.3333}, {"High/Attack", 0.015}, {"High/Release", 0.15}, {"High/Gain", 1.5}};
constexpr PV kPresetDeEsser[] = {
    {"Crossover 1", 200.0}, {"Crossover 2", 5500.0}, {"Knee", 6.0}, {"Detector", 0.0},
    {"Low/Active", 0.0}, {"Mid/Active", 0.0},
    {"High/Above Threshold", -30.0}, {"High/Above Ratio", -0.8}, {"High/Attack", 0.001}, {"High/Release", 0.06}};
constexpr PV kPresetGate[] = {
    {"Crossover 1", 150.0}, {"Crossover 2", 3000.0}, {"Knee", 6.0}, {"Detector", 0.0},
    {"Low/Below Threshold", -45.0}, {"Low/Below Ratio", -2.0}, {"Low/Attack", 0.005}, {"Low/Release", 0.2},
    {"Mid/Below Threshold", -48.0}, {"Mid/Below Ratio", -2.0}, {"Mid/Attack", 0.002}, {"Mid/Release", 0.12},
    {"High/Below Threshold", -52.0}, {"High/Below Ratio", -2.0}, {"High/Attack", 0.001}, {"High/Release", 0.08}};
constexpr MultibandPreset kMultibandPresets[] = {
    {"OTT", "Everything loud, all the time: heavy downward and upward compression in three bands.", 3, kPresetOtt},
    {"Flatline", "Two bands held at one level: whatever is quiet comes all the way up.", 2, kPresetFlatline},
    {"Gentle Glue", "A slow 1.5 : 1 in three bands, for a bus or a mix.", 3, kPresetGlue},
    {"De-Esser", "Only the band over 5.5 kHz, turned down fast when it gets sharp.", 3, kPresetDeEsser},
    {"Multiband Gate", "Each band closes when it gets quiet: hiss, hum and room between the notes.", 3, kPresetGate}};

}  // namespace

std::span<const MultibandPreset> multibandCompressorPresets() noexcept { return kMultibandPresets; }

}  // namespace pq::doc

// ---- MX.2 / MX.6: the Math module (modules.h "the Math module"; pq/document/math_expr.h; docs/plans/MX.md) ------------

namespace pq::doc {

namespace {

// FD.4 (modules.h "soft clip"): c + d / (1 + |d|), c = clip(x, −1, 1), d = x − c. Six atoms, element-wise (per lane on
// a lane cable), no branch; |x| ≤ 1 gives d = 0 and x itself.
Sig softClip(Kit& k, const Sig& x) {
  const Sig c = k.op("clip", "clip to ±1", {{"x", x}, {"lo", k.k(-1.0)}, {"hi", k.k(1.0)}});
  const Sig d = k.op("sub", "over", {{"a", x}, {"b", c}});
  const Sig den = k.op("add", "1 + |over|", {{"a", k.op("abs", "|over|", {{"x", d}})}, {"b", k.k(1.0)}});
  return k.op("add", "soft clip", {{"a", c}, {"b", k.op("div", "over / (1 + |over|)", {{"a", d}, {"b", den}})}});
}

// The Kit's blocks and wires as a set (no group device: they go into an existing group).
BlockSet taken(Kit& k) {
  BlockSet set;
  for (DevicePtr& d : k.b.set.devices) set.devices.push_back(std::move(d));
  set.wires = std::move(k.b.set.wires);
  return set;
}

}  // namespace

uint32_t mathRole(const Device& d) noexcept {
  const DeviceValue* v = d.setting(kMathRoleSetting);
  if (v == nullptr || !(v->value >= 1.0) || v->value > static_cast<double>(kMathToleranceRole)) return 0;
  return static_cast<uint32_t>(v->value);
}

BlockSet mathSideBlocks(IdSource& ids, DeviceId group, uint32_t letter, double value, MathSide& side, double order) {
  Kit k(ids, group);
  // (MX.5) A child group that passes its In to its Out; the typed value (a value block of the Math group on the VCA's
  // curve) is the NORMAL of the child group's main input (model.h Wire::normal): what the side reads while no cable
  // reaches that input. A cable replaces it (A = the cable, not the cable + the value).
  const char name[2] = {static_cast<char>('A' + letter), 0};
  const double role = static_cast<double>(1 + letter);
  side.in = childGroup(k, ids, name, [&](DeviceId) { k.out(k.in()); });
  k.setting(side.in, std::string(kMathRoleSetting), role);
  k.setting(side.in, std::string(kMathOrderSetting), order);  // BR17.F
  const Sig v = k.val(name, vcaCurve(), value);
  side.value = v.dev;
  k.setting(v.dev, std::string(kMathRoleSetting), role);
  k.b.wire(v.dev, v.port, side.in, kMainPort);
  k.b.set.wires.back().normal = true;
  return taken(k);
}

std::vector<uint32_t> mathLetterOrder(const MathRoles& r) {
  std::vector<uint32_t> out;
  for (uint32_t l = 0; l < kMathLetters; ++l)
    if (r.sides[l].valid()) out.push_back(l);
  std::stable_sort(out.begin(), out.end(), [&](uint32_t a, uint32_t b) { return r.order[a] < r.order[b]; });
  return out;
}

std::optional<uint32_t> mathChainLetter(const MathRoles& r) noexcept {
  std::optional<uint32_t> best;
  for (uint32_t l = 0; l < kMathLetters; ++l)
    if (r.sides[l].valid() && (!best || r.order[l] < r.order[*best])) best = l;
  return best;
}

Wire mathChainWire(IdSource& ids, DeviceId group, const MathSide& side) {
  Wire w;
  w.id = ids.wire();
  w.from = group;
  w.port = std::string(kGroupInPort);
  w.to = side.in;
  w.param = std::string(kMainPort);
  w.law = WireLaw::Raw;
  return w;
}

BlockSet mathToleranceBlocks(IdSource& ids, DeviceId group, DeviceId tolerance, DeviceId& jack) {
  Kit k(ids, group);
  jack = childGroup(k, ids, "Tolerance", [&](DeviceId) { k.out(k.in()); });
  k.setting(jack, std::string(kMathRoleSetting), static_cast<double>(kMathToleranceRole));
  k.b.wire(tolerance, kValueOutput, jack, kMainPort);
  k.b.set.wires.back().normal = true;
  return taken(k);
}

namespace {

// A leaf (at most one operation): mathExprCompile's program as atom and constant blocks of the group.
BlockSet mathLeafBlocks(IdSource& ids, const MathExpr& e, const MathRoles& roles) {
  Kit k(ids, roles.group);
  const MathProgram program = mathExprCompile(e);
  std::vector<Sig> sig(program.nodes.size());
  std::vector<std::pair<DeviceId, std::string_view>> fedBack;  // MX.10: inputs that read y (the result: wired last)
  for (size_t i = 0; i < program.nodes.size(); ++i) {
    const MathAtom& a = program.nodes[i];
    switch (a.kind) {
      case MathAtom::Kind::Constant: sig[i] = k.k(a.value); break;
      case MathAtom::Kind::Variable: sig[i] = Sig{roles.sides[a.letter].in, std::string(kMainPort)}; break;
      case MathAtom::Kind::Tolerance: sig[i] = Sig{roles.toleranceIn, std::string(kMainPort)}; break;
      case MathAtom::Kind::SoftClip: sig[i] = softClip(k, sig[static_cast<size_t>(a.in[0])]); break;
      case MathAtom::Kind::Output: break;
      case MathAtom::Kind::Atom: {
        const DeviceId id = k.b.atom(a.atom, std::string(a.atom));
        for (size_t p = 0; p < a.in.size(); ++p) {
          if (a.in[p] < 0) continue;
          if (program.nodes[static_cast<size_t>(a.in[p])].kind == MathAtom::Kind::Output) {
            fedBack.emplace_back(id, a.ports[p]);
            continue;
          }
          const Sig& s = sig[static_cast<size_t>(a.in[p])];
          k.b.wire(s.dev, s.port, id, a.ports[p]);
        }
        sig[i] = Sig{id, "out"};
        break;
      }
    }
  }
  for (const auto& [id, port] : fedBack) k.b.wire(sig.back().dev, sig.back().port, id, port);
  if (!sig.empty()) k.out(sig.back());
  return taken(k);
}

}  // namespace

BlockSet mathEquationBlocks(IdSource& ids, const MathExpr& e, const MathRoles& roles, bool wrap) {
  const MathModules modules = mathExprModules(e);
  // (MX.10: an equation with y is always a circuit — y is a cable from the last module back in. MX.24: an opened single
  // operation is one child module.)
  if (modules.leaf() && !e.feedback && !(wrap && modules.nodes.size() == 1)) return mathLeafBlocks(ids, e, roles);
  // MX.9: one child Math module per operation (each a leaf), cabled sides → children → Out.
  Kit k(ids, roles.group);
  std::vector<DeviceId> child(modules.nodes.size());
  std::vector<MathRoles> childRoles(modules.nodes.size());
  for (size_t i = 0; i < modules.nodes.size(); ++i) {
    const MathModule& m = modules.nodes[i];
    MathOptions o;
    o.inGroup = roles.group;
    o.values.clear();
    o.compact = true;
    o.letters = m.letters;  // its jacks in operand order
    BlockSet set = mathBlocks(ids, o, m.equation, &childRoles[i]);
    child[i] = childRoles[i].group;
    for (DevicePtr& d : set.devices) k.b.set.devices.push_back(std::move(d));
    for (Wire& w : set.wires) k.b.set.wires.push_back(std::move(w));
  }
  // The cables (after every child is placed: MX.10's y reads the last one).
  for (size_t i = 0; i < modules.nodes.size(); ++i) {
    const MathModule& m = modules.nodes[i];
    const MathRoles& cr = childRoles[i];
    for (size_t n = 0; n < m.inputs.size(); ++n) {
      const MathOperand& in = m.inputs[n];
      const uint32_t letter = m.letters[n];
      const DeviceId from = in.output ? child.back() : in.module ? child[in.index] : roles.sides[in.index].in;
      // (The child's chain input: through its main input, as its face's jack for it is.)
      k.b.wire(from, kMainPort, mathChainLetter(cr) == letter ? cr.group : cr.sides[letter].in, kMainPort);
    }
    if (m.equation.tolerance) k.b.wire(roles.toleranceIn, kMainPort, cr.toleranceIn, kMainPort);
  }
  k.out(Sig{child.back(), std::string(kMainPort)});
  return taken(k);
}

BlockSet mathEquationBlocks(IdSource& ids, const MathScript& s, const MathRoles& roles, bool wrap) {
  if (s.single()) return mathEquationBlocks(ids, s.lines[0].expr, roles, wrap);
  // MX.16: one child Math module per line, named by its variable; cables as the lines read each other.
  Kit k(ids, roles.group);
  std::vector<DeviceId> child(s.lines.size());
  std::vector<MathRoles> childRoles(s.lines.size());
  for (size_t i = 0; i < s.lines.size(); ++i) {
    MathOptions o;
    o.inGroup = roles.group;
    o.values.clear();
    o.compact = true;
    o.name = s.lines[i].name.empty() || s.lines[i].name == "y" ? std::string("out") : s.lines[i].name;
    BlockSet set = mathBlocks(ids, o, s.lines[i].expr, &childRoles[i]);
    child[i] = childRoles[i].group;
    for (DevicePtr& d : set.devices) k.b.set.devices.push_back(std::move(d));
    for (Wire& w : set.wires) k.b.set.wires.push_back(std::move(w));
  }
  for (size_t i = 0; i < s.lines.size(); ++i) {
    const MathScriptLine& line = s.lines[i];
    const MathRoles& cr = childRoles[i];
    for (uint32_t l = 0; l < kMathLetters; ++l) {
      if (!line.expr.uses(l)) continue;
      const DeviceId from = line.reads[l] < 0 ? roles.sides[l].in : child[static_cast<size_t>(line.reads[l])];
      k.b.wire(from, kMainPort, mathChainLetter(cr) == l ? cr.group : cr.sides[l].in, kMainPort);
    }
    if (line.expr.tolerance) k.b.wire(roles.toleranceIn, kMainPort, cr.toleranceIn, kMainPort);
  }
  k.out(Sig{child[s.out], std::string(kMainPort)});  // MX.23: the output line (y =, else the last)
  return taken(k);
}

int32_t mathDelayLetter(const MathExpr& e) noexcept {
  if (e.root < 0) return -1;
  const MathNode& n = e.nodes[static_cast<size_t>(e.root)];
  if (n.op != MathOp::Delay || n.args.size() != 1) return -1;
  const MathNode& x = e.nodes[static_cast<size_t>(n.args[0])];
  return x.op == MathOp::Variable ? static_cast<int32_t>(x.letter) : -1;
}

bool mathPanelCompact(const Panel& panel) noexcept {
  for (const PanelElement& e : panel.elements)
    if (e.kind == "scope") return false;
  return true;
}

bool mathPanelOp(const Panel& panel) noexcept {
  for (const PanelElement& e : panel.elements)
    if (e.kind == kMathEquationKind && !e.text(kMathOpField, "").empty()) return true;
  return false;
}

namespace {
Panel mathPanelOf(const MathExpr& e, const MathRoles& r, bool compact, std::string_view reason, std::string_view last,
                  const std::string& text, bool program, bool plotOk, const std::string& plotText, const MathFace& face);
}

MathFace mathFaceOf(const Device& group) noexcept {
  MathFace f;
  if (const DeviceValue* v = group.setting(kMathOpenSetting)) f.open = v->value != 0.0;
  if (const DeviceValue* v = group.setting(kMathPlotZoomSetting))
    f.zoom = std::clamp(static_cast<int32_t>(std::lround(v->value)), kMathPlotZoomMin, kMathPlotZoomMax);
  return f;
}

Panel mathPanel(const MathExpr& e, const MathRoles& r, bool compact, std::string_view reason, std::string_view last, const MathFace& face) {
  const std::string text = mathExprText(e);
  return mathPanelOf(e, r, compact, reason, last, text, false, e.root >= 0 && mathPlotSetup(e).mode != MathPlotMode::None, text, face);
}

Panel mathPanel(const MathScript& s, const MathRoles& r, bool compact, const MathFace& face) {
  if (s.single()) return mathPanel(s.lines[0].expr, r, compact, {}, {}, face);
  // MX.16: a program. What the face asks of "the equation" — a gate? the Tolerance read? what the plot draws — from the
  // program as one expression where it is one (mathScriptFlatten), else from a stand-in that says "a circuit, no plot".
  std::optional<MathExpr> flat = mathScriptFlatten(s);
  // MX.17: the plot shows for every program with a setup — one expression plots as that expression, any other
  // (a line feeding back, a loop across lines) by its lines' linear system (math_plot.h "MX.17"). The plot element's
  // `equation` is the program's own text either way (the element flattens it): written out as one expression, a program
  // whose lines read earlier ones more than once grows with every line, k reads over n lines to k^n.
  const bool plotOk = mathPlotSetup(s).mode != MathPlotMode::None;
  MathExpr e;
  if (flat) {
    e = std::move(*flat);
  } else {
    mathExprSetRoot(e, mathExprAddNumber(e, 0.0));
    e.feedback = true;
  }
  e.tolerance = s.tolerance;
  e.gate = s.gate;
  const std::string text = mathScriptText(s);
  return mathPanelOf(e, r, compact, {}, {}, text, true, plotOk, text, face);
}

namespace {
Panel mathPanelOf(const MathExpr& e, const MathRoles& r, bool compact, std::string_view reason, std::string_view last,
                  const std::string& text, bool program, bool plotOk, const std::string& plotText, const MathFace& face) {
  // MX.10: no equation (e empty): the text "", why and the last equation beside it.
  const auto noEquation = [&](PanelElement& eq) {
    if (e.root >= 0) return;
    eq.setField(styleText(std::string(kMathReasonField), std::string(reason)));
    if (!last.empty()) eq.setField(styleText(std::string(kMathLastField), std::string(last)));
  };
  // MX.7 (modules.h "the Math module", "Its face"): the equation across the top; a row per letter on the left — jack,
  // letter, typed value, a strip scope of that letter's signal —; the Out scope on the right; Tolerance / Oversample /
  // the Out jack below. Width fixed; the height follows the number of letters.
  constexpr float kRow = kMathRowPitch, kTop = kMathRowTop;
  const std::vector<uint32_t> letters = mathLetterOrder(r);
  auto mathLetter = [&](uint32_t id, float x, float y, const char* name, size_t row) {
    return styled(element(id, kMathLetterKind.data(), x, y, 12, 12, dataBinding(r.group)),
                  {styleText("text", name), styleNumber("row", static_cast<double>(row)),
                   styleNumber("rows", static_cast<double>(letters.size())), styleNumber("pitch", kRow)});
  };  // (BR17.F: the rows, ports and trace slots in their order)
  // MX.11 (panel.h kCircuitKind): the circuit area of a module of more than one operation — the group's interior, every
  // member but the letters' sides and typed values and the Tolerance (they are on the face already).
  // MX.10 (Q?-MX.11-c): the area follows the circuit — child modules inside (an edit may leave one whose text reads as a
  // single operation; y[-1] alone is one delay module), and shows whatever is inside while there is no equation (so it
  // can be mended there).
  bool circuit = program || r.children || e.root < 0 || e.feedback || !mathExprModules(e).leaf();
  auto circuitArea = [&](float x, float y, float w, float h) {
    PanelElement c = element(kMathCircuitId, kCircuitKind.data(), x, y, w, h, dataBinding(r.group));
    for (const uint32_t l : letters) {
      c.bindings.push_back(dataBinding(r.sides[l].in));
      c.bindings.push_back(dataBinding(r.sides[l].value));
    }
    if (r.tolerance.valid()) c.bindings.push_back(dataBinding(r.tolerance));
    if (r.toleranceIn.valid()) c.bindings.push_back(dataBinding(r.toleranceIn));
    return c;
  };
  // MX.18 / MX.18b: a single operation with nothing inside is its round face wherever it is — inside a Math module and
  // on a track alike (Q?-MX.18-a: the user, round everywhere). Retyped into more than one operation it gets its full /
  // compact face back (finishMath, the same undo step).
  // MX.24: OPENED (the group's `mathOpen`, setMathOpen): a single operation's full face wherever it is, its circuit
  // area showing the operation inside (one child module), and the box's collapse control (kMathCollapseField).
  const bool opened = face.open && !program && e.root >= 0 && !e.feedback && mathSingleOp(e).has_value();
  const std::optional<MathSingleOp> op = !opened && !program && !circuit && e.root >= 0 ? mathSingleOp(e) : std::nullopt;
  if (opened) compact = false, circuit = true;
  if (op) {
    // MX.24: the equation's text in a strip above the circle (kMathOpLabelH): the circle, its jacks and the element
    // under it.
    const float n = static_cast<float>(std::max<size_t>(1, letters.size()));
    const float d = kMathOpDiameter + kMathOpPitch * std::max(0.0f, n - 2.0f), m = kMathOpMargin;  // a jack pitch past two
    const float top = kMathOpLabelH;
    const float cx = m + d * 0.5f, cy = top + d * 0.5f, rad = d * 0.5f - 0.6f;
    Panel p;
    p.width = d + 2.0f * m;
    p.height = top + d;
    PanelElement body = element(1, "shape", m, top, d, d, {});
    body.bindings.clear();
    body.setField(styleText("shape", "circle"));
    body.setField(styleText("fill", "body"));
    body.setField(styleText("stroke", "frame"));
    body.setField(styleNumber("thickness", 1.25));
    p.elements.push_back(std::move(body));
    PanelElement eq = element(2, "equation", 0, 0, p.width, top + d, dataBinding(r.group));
    eq.setField(styleText(std::string(kMathEquationField), text));
    eq.setField(styleText(std::string(kMathOpField), op->glyph));
    if (!op->before.empty()) eq.setField(styleText(std::string(kMathOpBeforeField), op->before));
    if (!op->after.empty()) eq.setField(styleText(std::string(kMathOpAfterField), op->after));
    for (const uint32_t l : letters) eq.bindings.push_back(controlBinding(r.sides[l].value, std::string(kValueParam)));
    p.elements.push_back(std::move(eq));
    p.elements.push_back(element(7, "jack", cx + rad - 5.0f, cy - 5.0f, 10, 10, signalBinding(r.group, "y")));
    for (size_t i = 0; i < letters.size(); ++i) {
      const uint32_t l = letters[i], id = 10 + 3 * l;
      const float y = cy + (static_cast<float>(i) - (n - 1.0f) * 0.5f) * kMathOpPitch;
      const float x = cx - std::sqrt(std::max(0.0f, rad * rad - (y - cy) * (y - cy)));
      p.elements.push_back(element(id, "jack", x - 5.0f, y - 5.0f, 10, 10, inputBinding(mathChainLetter(r) == l ? r.group : r.sides[l].in)));
    }
    return p;
  }
  if (compact) {
    // MX.9 (a module inside a Math module): the equation, a row per letter (jack, letter, typed value), the Out jack.
    // No scope: no trace tap, so the module costs its atoms. The same element ids as the full face's.
    Panel p;
    p.width = 180.0f;
    p.height = kTop + std::max(1.0f, static_cast<float>(letters.size())) * kRow + 6.0f;
    // MX.11: a module of several operations (one typed inside, by hand) holds its own circuit under its rows.
    if (circuit) p.height += kMathCompactCircuitH + 2.0f;
    p.elements.push_back(plate(p.width, p.height, 10.0));
    if (circuit) p.elements.push_back(circuitArea(8, p.height - 6.0f - kMathCompactCircuitH, 164, kMathCompactCircuitH));
    PanelElement eq = element(2, "equation", 8, 8, 164, 35, dataBinding(r.group));
    eq.setField(styleText(std::string(kMathEquationField), text));
    noEquation(eq);
    p.elements.push_back(std::move(eq));
    p.elements.push_back(styled(caption(6, 128, kTop + 5, 30, 12, "Out"), {styleText("align", "right")}));
    p.elements.push_back(element(7, "jack", 162, kTop + 6, 10, 10, signalBinding(r.group, "y")));
    for (size_t i = 0; i < letters.size(); ++i) {
      const uint32_t l = letters[i], id = 10 + 3 * l;
      const float y = kTop + static_cast<float>(i) * kRow;
      const char name[2] = {static_cast<char>('A' + l), 0};
      p.elements.push_back(element(id, "jack", 8, y + 6, 10, 10, inputBinding(mathChainLetter(r) == l ? r.group : r.sides[l].in)));
      p.elements.push_back(mathLetter(id + 1, 22, y + 5, name, i));  // (BR17.F: dragged, reorders the rows)
      p.elements.push_back(control(id + 2, "number", 36, y + 2, 60, 18, Sig{r.sides[l].value, std::string(kValueOutput)}));
    }
    // (MX.18: a delay module `X[-n]` is a single operation — the round face above, z with −n raised; its n is typed
    // with its equation. MX.15's row for n under the rows is gone.)
    return p;
  }
  const float rows = static_cast<float>(letters.size()) * kRow;
  const float scopeH = std::max(70.0f, rows - 2.0f);  // (up to three rows: the least height)
  // MX.11: a module of several operations holds its circuit across the face under the rows and the Out scope, over the
  // foot (the rows, the scope and the foot as without it).
  // MX.12: the function plot across the face under them while the equation reads a letter (not in the no-equation
  // state: the reason is what the face shows); the circuit area under it.
  const bool plot = plotOk && e.root >= 0 && !letters.empty();
  const float plotY = kTop + 1.0f + scopeH + 8.0f;
  const float area = plotY + (plot ? kMathPlotH + 8.0f : 0.0f);
  const float foot = area + (circuit ? kMathCircuitH + 8.0f : 0.0f);
  Panel p;
  p.width = 300.0f;
  p.height = foot + 36.0f;
  p.elements.push_back(plate(p.width, p.height, 10.0));
  if (circuit) p.elements.push_back(circuitArea(8, area, 284, kMathCircuitH));
  // (The element is taller than its box: the line under the box is where a refused equation's message shows.)
  PanelElement eq = element(2, "equation", 8, 8, 284, 35, dataBinding(r.group));
  eq.setField(styleText(std::string(kMathEquationField), text));
  if (opened) eq.setField(styleText(std::string(kMathCollapseField), "on"));  // MX.24
  noEquation(eq);
  p.elements.push_back(std::move(eq));
  // ONE trace tap (panel.h "Trace taps"): every letter's side in letter order, then the group's output. Every scope of
  // the face binds the same signals in the same order and draws its own slot, so all of them show the same samples on
  // Out's time base. Colours: every input strip the waveform green, Out the accent — the letter beside a strip names
  // it; the tap's by-slot colours repeat every three slots, which on a face of rows would pair A with D.
  std::vector<Binding> signals;
  for (const uint32_t l : letters) signals.push_back(signalBinding(r.sides[l].in, "y"));
  if (signals.empty()) signals.push_back(signalBinding(r.group, "y"));  // (a trace element has two signals or more)
  signals.push_back(signalBinding(r.group, "y"));
  auto scope = [&](uint32_t id, float x, float y, float w, float h, size_t slot, const char* name, const char* colour, bool gate) {
    PanelElement s = element(id, "scope", x, y, w, h, signals.front());
    s.bindings = signals;
    return styled(std::move(s), {styleNumber("slot", static_cast<double>(slot)), styleText("name", name), styleText("colour", colour),
                                 styleText("scale", gate ? "gate" : "auto")});
  };
  p.elements.push_back(scope(3, 156, kTop + 1.0f, 136, scopeH, signals.size() - 1, "Out", "third", e.gate));
  if (plot) {
    PanelElement f = element(kMathPlotId, kMathPlotKind.data(), 8, plotY, 284, kMathPlotH, dataBinding(r.group));
    f.bindings.push_back(dataBinding(r.tolerance));
    std::string names;
    for (const uint32_t l : letters) {
      names.push_back(static_cast<char>('A' + l));
      f.bindings.push_back(dataBinding(r.sides[l].value));
    }
    for (const Binding& b : signals) f.bindings.push_back(b);
    f.setField(styleText("equation", plotText));
    f.setField(styleText("letters", names));
    if (face.zoom != 0) f.setField(styleNumber(std::string(kMathPlotZoomField), static_cast<double>(face.zoom)));  // MX.24
    p.elements.push_back(std::move(f));
  }
  if (e.root >= 0 ? e.tolerance : r.toleranceIn.valid())  // (no equation: while the module has a Tolerance jack)
    p.elements.push_back(styled(control(5, "number", 88, foot, 72, 28, Sig{r.tolerance, std::string(kValueOutput)}),
                                {styleText("label", "Tolerance"), styleNumber("decimals", 4)}));
  // (BR21.B: Oversample is the strip's OS, panel.h "The strip")
  // MX.19: Reset (the running state: a feedback loop that blew up plays again from rest; no undo step).
  p.elements.push_back(styled(element(kMathResetId, kResetKind.data(), 168, foot, 56, 28, dataBinding(r.group)), {styleText("label", "State")}));
  p.elements.push_back(styled(caption(6, 244, foot + 8, 32, 12, "Out"), {styleText("align", "right")}));
  // MX.4: the inputs and Out are JACKS (panel.h "jack"): the project patch puts the closed block's pins on them — A the
  // group's main input (the chain input), another letter its child group's main input, Out the group's output.
  auto jack = [&](uint32_t id, float x, float y, Binding b) { return element(id, "jack", x, y, 10, 10, std::move(b)); };
  p.elements.push_back(jack(7, 282, foot + 9, signalBinding(r.group, "y")));
  for (size_t i = 0; i < letters.size(); ++i) {
    const uint32_t l = letters[i], id = 10 + 3 * l;
    const float y = kTop + static_cast<float>(i) * kRow;
    const char name[2] = {static_cast<char>('A' + l), 0};
    p.elements.push_back(jack(id, 8, y + 6, inputBinding(mathChainLetter(r) == l ? r.group : r.sides[l].in)));
    p.elements.push_back(mathLetter(id + 1, 22, y + 5, name, i));  // (BR17.F: dragged, reorders the rows)
    // MX.21: the value box also names the face's trace tap (bindings 2 …, slot 1 unbound) and its letter's slot in it:
    // while a cable replaces the typed value it shows the cable's live value (elements.cpp Number), read from the
    // window the scopes share — no tap of its own.
    PanelElement box = control(id + 2, "number", 36, y + 2, 60, 18, Sig{r.sides[l].value, std::string(kValueOutput)});
    box.bindings.emplace_back();
    box.bindings.insert(box.bindings.end(), signals.begin(), signals.end());
    p.elements.push_back(styled(std::move(box), {styleNumber("trace", static_cast<double>(i))}));
    p.elements.push_back(scope(kMathStripId + l, 100, y + 1, 50, 20, i, name, "first", false));
  }
  return p;
}

}  // namespace

BlockSet mathBlocks(IdSource& ids, const MathOptions& o, MathRoles* roles) {
  std::optional<MathScript> s = parseMathScript(o.equation);
  if (!s) s = parseMathScript(kMathDefaultEquation);
  return mathBlocks(ids, o, *s, roles);
}

BlockSet mathBlocks(IdSource& ids, const MathOptions& o, const MathExpr& e, MathRoles* roles) {
  MathScript s;
  s.lines.emplace_back();
  s.lines[0].expr = e;
  s.variables = e.variables;
  s.tolerance = e.tolerance, s.gate = e.gate, s.delays = e.delays, s.feedback = e.feedback;
  return mathBlocks(ids, o, s, roles);
}

BlockSet mathBlocks(IdSource& ids, const MathOptions& o, const MathScript& e, MathRoles* roles) {
  MathRoles r;
  r.group = o.id.valid() ? o.id : ids.device();
  Kit k(ids, r.group);
  auto append = [&](BlockSet set, std::vector<DeviceId>* made = nullptr) {
    for (DevicePtr& d : set.devices) {
      if (made != nullptr && d->group == r.group) {
        made->push_back(d->id);
        r.children = r.children || isGroupDevice(*d);
      }
      k.b.set.devices.push_back(std::move(d));
    }
    for (Wire& w : set.wires) k.b.set.wires.push_back(std::move(w));
  };
  double place = 0.0;  // (BR17.F: a fresh module's letters in letter order)
  std::vector<uint32_t> order = o.letters;
  for (uint32_t l = 0; l < kMathLetters; ++l)
    if (std::find(order.begin(), order.end(), l) == order.end()) order.push_back(l);
  for (const uint32_t l : order) {
    if (!e.uses(l)) continue;
    double value = 0.0;
    for (const auto& [letter, v] : o.values)
      if (letter == static_cast<char>('A' + l) || letter == static_cast<char>('a' + l)) value = v;
    r.order[l] = place;
    append(mathSideBlocks(ids, r.group, l, value, r.sides[l], place));
    place += 1.0;
  }
  if (const std::optional<uint32_t> chain = mathChainLetter(r)) k.b.set.wires.push_back(mathChainWire(ids, r.group, r.sides[*chain]));
  const Sig tol = k.val("Tolerance", dsp::curvePreset(dsp::CurvePreset::Exp0, 0.0, 1.0, 10.0), o.tolerance);
  r.tolerance = tol.dev;
  k.setting(r.tolerance, std::string(kMathRoleSetting), static_cast<double>(kMathToleranceRole));
  if (e.tolerance) append(mathToleranceBlocks(ids, r.group, r.tolerance, r.toleranceIn));
  append(mathEquationBlocks(ids, e, r), &r.op);
  DevicePtr g = groupDevice(r.group, o.inGroup, o.name.empty() ? std::string("Math") : o.name, o.active, mathPanel(e, r, o.compact));
  if (o.oversample > 0) {
    auto gd = std::make_shared<Device>(*g);
    gd->settings.push_back(DeviceValue{std::string(kGroupOversample), static_cast<double>(std::min(o.oversample, kMaxGroupOversample))});
    std::sort(gd->settings.begin(), gd->settings.end(), [](const DeviceValue& x, const DeviceValue& y) { return x.name < y.name; });
    g = std::move(gd);
  }
  if (roles != nullptr) *roles = r;
  (void)k.mix(1.0);  // BR21.B: the strip's Mix
  return stamped(k.finish(std::move(g)), ModuleKind::Math);
}

namespace {

// mathInfo for group device `g` of `list`.
std::optional<MathInfo> mathInfoOf(const std::vector<DevicePtr>& list, const Device& g) {
  if (!isGroupDevice(g)) return std::nullopt;
  MathInfo info;
  info.roles.group = g.id;
  for (const DevicePtr& dp : list) {
    const Device* d = dp.get();
    if (d->group != g.id) continue;
    const uint32_t role = mathRole(*d);
    if (role >= 1 && role <= kMathLetters) {
      if (isGroupDevice(*d)) {
        info.roles.sides[role - 1].in = d->id;
        const DeviceValue* o = d->setting(kMathOrderSetting);  // BR17.F (none: after the ordered ones, by letter)
        info.roles.order[role - 1] = o != nullptr ? o->value : 1.0e6 + static_cast<double>(role);
      }
      else if (isValueDevice(*d)) info.roles.sides[role - 1].value = d->id;  // MX.5: the side's normal
    } else if (role == kMathToleranceRole) {
      if (isValueDevice(*d)) info.roles.tolerance = d->id;
      else if (isGroupDevice(*d)) info.roles.toleranceIn = d->id;  // MX.9: its jack
    } else if (role == 0 && (isAtomDevice(*d) || isValueDevice(*d) || isGroupDevice(*d))) {
      info.roles.op.push_back(d->id);
      info.roles.children = info.roles.children || isGroupDevice(*d);
    }
  }
  if (!info.roles.tolerance.valid()) return std::nullopt;
  for (MathSide& s : info.roles.sides)
    if (!s.valid()) s = {};  // (half a side — a hand-deleted block — is no side)
  if (g.hasPanel())
    for (const PanelElement& e : g.panel->elements)
      if (e.kind == kMathEquationKind) {
        info.equation = std::string(e.text(kMathEquationField, ""));
        if (info.equation.empty()) {
          info.reason = std::string(e.text(kMathReasonField, ""));
          info.last = std::string(e.text(kMathLastField, ""));
        }
        break;
      }
  return info;
}

bool mainOutName(std::string_view port) noexcept { return port == kMainPort || port == "y"; }
bool mainInName(std::string_view param) noexcept { return param == kMainPort || param == "x"; }

}  // namespace

namespace {
bool latencyAtom(const Device& d) noexcept { return d.patch == "atom:latency" || d.patch == "atom:lead"; }
// What block `x` reports; `input(x, port)`: a latency atom's input (its cabled value block's units, else its own param).
template <class Input>
double ownLatency(const Device& x, Input&& input) {
  if (!x.active) return 0.0;
  if (latencyAtom(x)) return std::max(0.0, input(x, "frames") / 48000.0 + input(x, "time"));
  if (isMetaDevice(x) && metaDeviceType(x) == meta::kImagerType) {
    const DeviceValue* mode = x.setting(meta::kImagerModeSetting);
    if (mode != nullptr && mode->value < 0.5) return dsp::kImagerLatencySeconds;
  }
  return 0.0;
}
double ownParam(const Device& x, std::string_view port) {
  const DeviceValue* v = x.param(port);
  return v != nullptr ? v->value : 0.0;
}
}  // namespace

double reportedLatencySeconds(const Project& p, DeviceId d) {
  const DeviceLoc loc = findDevice(p, d);
  if (loc.device == nullptr) return 0.0;
  std::vector<const Device*> all = isGroupDevice(*loc.device) ? groupMembersDeep(loc.track->devices, d) : std::vector<const Device*>{};
  all.push_back(loc.device);
  double worst = 0.0;
  auto input = [&](const Device& atom, std::string_view port) {
    for (const Wire& w : wiresOf(p))
      if (w.to == atom.id && w.param == port && !w.normal)
        if (const Device* src = findDevice(p, w.from).device; src != nullptr && isValueDevice(*src)) return valueBlockUnits(*src);
    return ownParam(atom, port);
  };
  for (const Device* x : all) worst = std::max(worst, ownLatency(*x, input));
  return worst;
}

std::vector<ReportedLatency> reportedLatencies(const Project& p) {
  detail::countScan(Scan::Latencies);
  std::vector<ReportedLatency> out;
  std::unordered_set<uint32_t> atoms;
  forEachDevice(p, [&](const Device& d, const Track& t) {
    if (!d.active || !(latencyAtom(d) || (isMetaDevice(d) && metaDeviceType(d) == meta::kImagerType))) return;
    out.push_back({&t, &d, 0.0});
    if (latencyAtom(d)) atoms.insert(d.id.value);
  });
  // The cables into the atoms' two inputs, in cable order, and the value blocks they start at.
  struct In {
    uint32_t to = 0;
    bool time = false;
    uint32_t from = 0;
  };
  std::vector<In> ins;
  std::unordered_map<uint32_t, const Device*> sources;
  if (!atoms.empty())
    for (const Wire& w : wiresOf(p))
      if (!w.normal && (w.param == "frames" || w.param == "time") && atoms.count(w.to.value) != 0 && w.from.valid()) {
        ins.push_back({w.to.value, w.param == "time", w.from.value});
        sources.emplace(w.from.value, nullptr);
      }
  if (!sources.empty())
    forEachDevice(p, [&](const Device& d, const Track&) {
      if (const auto it = sources.find(d.id.value); it != sources.end() && it->second == nullptr) it->second = &d;
    });
  std::unordered_map<uint32_t, const Device*> value[2];  // atom → the first value block into its frames / time
  for (const In& i : ins)
    if (const Device* src = sources.at(i.from); src != nullptr && isValueDevice(*src)) value[i.time ? 1 : 0].emplace(i.to, src);
  auto input = [&](const Device& atom, std::string_view port) {
    const auto& of = value[port == "time" ? 1 : 0];
    const auto it = of.find(atom.id.value);
    return it != of.end() ? valueBlockUnits(*it->second) : ownParam(atom, port);
  };
  for (ReportedLatency& r : out) r.seconds = ownLatency(*r.device, input);
  std::erase_if(out, [](const ReportedLatency& r) { return !(r.seconds > 0.0); });
  return out;
}

std::optional<MathInfo> mathInfo(const Project& p, DeviceId group) {
  const DeviceLoc loc = findDevice(p, group);
  if (loc.device == nullptr) return std::nullopt;
  return mathInfoOf(loc.track->devices, *loc.device);
}

// ---- MX.9: the equation of a circuit (modules.h mathCircuitEquation) ---------------------------------------------------

struct MathCircuits::Impl {
  const Project& p;
  std::unordered_map<uint32_t, std::vector<const Wire*>> into;       // the wires by target device (in id order)
  // A group's result: its text (MX.16: a program's lines), and that text as ONE expression where it is one (what a
  // module around it puts into its own text: mathScriptFlatten).
  struct Done {
    std::optional<MathExpr> e;
    std::string why;  // no text: why (modules.h kMathReasonField)
    std::string text; // the canonical text ("" none)
    bool ok = false;  // it has a text (e may still be null: a program that is no single expression)
  };
  std::unordered_map<uint32_t, std::vector<const Wire*>> outOf;      // MX.16: the wires by source device
  std::unordered_map<uint32_t, Done> done;                           // by group
  std::unordered_map<const Track*, DeviceIndex> indices;             // by track
  const std::vector<const Wire*> none{};

  explicit Impl(const Project& project) : p(project) {
    for (const Wire& w : wiresOf(p)) {
      if (w.to.valid()) into[w.to.value].push_back(&w);
      if (w.from.valid()) outOf[w.from.value].push_back(&w);
    }
  }
  const std::vector<const Wire*>& wiresFrom(DeviceId d) const {
    const auto it = outOf.find(d.value);
    return it == outOf.end() ? none : it->second;
  }
  const std::vector<const Wire*>& wiresInto(DeviceId d) const {
    const auto it = into.find(d.value);
    return it == into.end() ? none : it->second;
  }
  const DeviceIndex& indexOf(const Track& t) {
    auto it = indices.find(&t);
    if (it == indices.end()) it = indices.emplace(&t, DeviceIndex(t.devices)).first;
    return it->second;
  }

  // One group's walk from its Out.
  struct Walk {
    const MathInfo& info;
    const Track& track;
    const DeviceIndex& index;
    // MX.16: what is being written — the output's expression (builders[0]) or a line's: its tree, the children put
    // into it, and the letters it reads other lines by.
    struct Builder {
      MathExpr e;
      std::unordered_map<uint32_t, int32_t> made;  // a child's node of `e`
      std::array<int32_t, kMathLetters> reads;     // per letter: −1 an input, else the line's slot (kOutSlot: the output)
      int32_t y = -1;                              // its Output node
      uint32_t child = 0;                          // a line: its module
      bool done = false;
      Builder() { reads.fill(-1); }
    };
    static constexpr int32_t kOutSlot = 1 << 20;
    std::deque<Builder> builders;                // [0] the output; then the lines, in the order met
    Builder* cur = nullptr;
    std::unordered_map<uint32_t, uint32_t> lineOf;  // a line's module → its builder
    std::vector<uint32_t> finished;              // the lines in the order they were finished (operands first)
    std::vector<uint32_t> open;                  // the children being printed (meeting one again: a loop)
    DeviceId root;                               // MX.10: the one child Out reads (met again inside: y), or none
    std::string why;                             // the first reason it is not printable
    // BR17.F (ticket 2026-12-17_23-30-27; loops()): the cables lowering delays by one sample (read as [-1]), and the
    // modules on a loop that does not run through what Out reads (each a line of the program).
    std::unordered_set<uint32_t> late, cyclic;
    uint32_t lower = 0;  // BR21.C: the inputs the group's text typed lower case (printed so)
  };
  // (The reasons the face shows for a module with no equation: modules.h kMathReasonField.)
  static int32_t no(Walk& w, std::string_view why) {
    if (w.why.empty()) w.why = why;
    return -1;
  }

  static double sixDigits(double v) {
    char s[40];
    std::snprintf(s, sizeof s, "%.6g", v);
    return std::strtod(s, nullptr);
  }
  // A value block's value as a number of the text, or nullopt when something drives it.
  std::optional<double> typed(const Device& v) const {
    if (!wiresInto(v.id).empty()) return std::nullopt;
    const dsp::Curve* c = v.curve(kValueParam);
    const double units = valueBlockUnits(v);
    return c != nullptr && c->min == c->max ? c->min : sixDigits(units);  // (a constant block exactly; a knob to 6 digits)
  }

  // The sum of what `wires` carry, or −1.
  int32_t sum(Walk& w, const std::vector<const Wire*>& wires) {
    int32_t at = -1;
    for (const Wire* x : wires) {
      const int32_t v = source(w, *x);
      if (v < 0) return -1;
      at = at < 0 ? v : mathExprAddSum(w.cur->e, at, v);
    }
    return at;
  }

  // What reaches letter `l`'s input of child `c`: its cables' sum, else its typed value.
  int32_t childInput(Walk& w, const MathInfo& c, uint32_t l) {
    const MathSide& side = c.roles.sides[l];
    if (!side.valid()) return no(w, "a module inside lost an input");
    std::vector<const Wire*> cables;
    const Wire* normal = nullptr;
    bool chained = false;  // the child's In terminal feeds this input (A): cables into the child's main input reach it
    for (const Wire* x : wiresInto(side.in)) {
      if (!mainInName(x->param)) continue;
      if (x->normal) normal = x;
      else if (x->from == c.roles.group && x->port == kGroupInPort) chained = true;
      else cables.push_back(x);
    }
    if (chained)
      for (const Wire* x : wiresInto(c.roles.group))
        if (mainInName(x->param) && !x->normal) cables.push_back(x);
    if (!cables.empty()) return sum(w, cables);
    if (normal == nullptr || normal->from != side.value) return mathExprAddNumber(w.cur->e, 0.0);
    const Device* v = w.index.find(side.value);
    const std::optional<double> value = v != nullptr ? typed(*v) : std::nullopt;
    return value ? mathExprAddNumber(w.cur->e, *value) : no(w, "a typed value inside is modulated");
  }

  // MX.16: line `slot` as a node of the expression being written: one of its letters that no input of the module and
  // no other line it reads has (its own line: its y).
  int32_t lineRef(Walk& w, int32_t slot) {
    Walk::Builder& b = *w.cur;
    if (slot != Walk::kOutSlot && &w.builders[static_cast<size_t>(slot)] == &b) {
      if (b.y < 0) b.y = mathExprAddOutput(b.e);
      return b.y;
    }
    for (uint32_t l = 0; l < kMathLetters; ++l)
      if (b.reads[l] == slot) return mathExprAddVariable(b.e, l);
    for (uint32_t l = 0; l < kMathLetters; ++l) {
      if (l == 4 || w.info.roles.sides[l].valid() || b.reads[l] >= 0) continue;
      b.reads[l] = slot;
      return mathExprAddVariable(b.e, l);
    }
    return no(w, "more names on one line than there are letters");
  }
  static uint32_t occurrences(const MathExpr& e, uint32_t letter) {
    if (e.root < 0) return 0;
    uint32_t n = 0;
    std::vector<char> used(e.nodes.size(), 0);
    used[static_cast<size_t>(e.root)] = 1;
    for (size_t i = static_cast<size_t>(e.root) + 1; i-- > 0;) {
      if (used[i] == 0) continue;
      const MathNode& m = e.nodes[i];
      if (m.op == MathOp::Variable && m.letter == letter) ++n;
      for (const int32_t a : m.args) used[static_cast<size_t>(a)] = 1;
    }
    return n;
  }
  // Where cable `x` (out of a module inside) is read: the Math module and letter it feeds, or nullopt (Out, anything else).
  std::optional<std::pair<DeviceId, uint32_t>> reader(Walk& w, const Wire& x) {
    if (!x.to.valid() || x.toMixer() || !mainInName(x.param)) return std::nullopt;
    const Device* to = w.index.find(x.to);
    if (to == nullptr || !isGroupDevice(*to)) return std::nullopt;
    const uint32_t role = mathRole(*to);
    if (role >= 1 && role <= kMathLetters) return std::pair{to->group, role - 1};
    if (role == 0 && to->group == w.info.roles.group)
      if (const std::optional<MathInfo> c = mathInfoOf(w.track.devices, *to))
        if (const std::optional<uint32_t> first = mathChainLetter(c->roles)) return std::pair{to->id, *first};  // its In: its first letter
    return std::nullopt;
  }
  // MX.16 (modules.h mathBlocks "Printed back"): whether inner module `d` (equation `e`) is a line of the program —
  // named, feeding back on itself, or a circuit of several operations read at more than one place.
  bool lineChild(Walk& w, const Device& d, const MathInfo& c, const MathExpr& e) {
    if (d.name != "Math") return true;
    if (e.feedback) return true;
    if (w.cyclic.contains(d.id.value)) return true;  // BR17.F: on a loop that does not run through Out
    if (!c.roles.children) return false;
    uint32_t reads = 0;
    for (const Wire* x : wiresFrom(d.id)) {
      if (!mainOutName(x->port)) continue;
      const std::optional<std::pair<DeviceId, uint32_t>> at = reader(w, *x);
      if (!at || at->first == w.info.roles.group) {
        ++reads;
        continue;
      }
      if (at->first == d.id) continue;
      const Done& by = result(at->first);
      reads += by.e ? std::max(1u, occurrences(*by.e, at->second)) : 1u;
    }
    return reads > 1;
  }

  // BR17.F (ticket 2026-12-17_23-30-27: a loop patched by hand between modules inside showed no equation, though it
  // played): the IMPLICIT DELAYS of group `g`'s circuit. Lowering takes the wires in id order and gives the one that
  // closes a delay-free loop an automatic z⁻¹ (lower.h "Delayed"); the same rule over the group's members — a member's
  // inputs reach its output once its own wires are in (at its newest wire), a Math module's only through the letters its
  // equation reads undelayed, a z1 atom's never — names the cables lowering delays (w.late: printed as [-1]). Members on
  // a loop that does not run through `w.root` go in w.cyclic (each a line, read by name). The approximation: a module's
  // inside counts as one step at its newest wire; when a loop's delay falls inside a module (a module on the loop retyped
  // after the cable that closes it) there is no faithful text and the reason says so.
  bool loops(Walk& w, DeviceId g) {
    std::unordered_map<uint32_t, uint32_t> at;  // member → its index
    std::vector<const Device*> members;
    for (const DevicePtr& d : w.track.devices)
      if (d->group == g) {
        at.emplace(d->id.value, static_cast<uint32_t>(members.size()));
        members.push_back(d.get());
      }
    auto memberOf = [&](DeviceId id) -> int32_t {  // the member holding device `id` (−1: g itself, or outside)
      for (int depth = 0; id.valid() && depth < 64; ++depth) {
        if (const auto it = at.find(id.value); it != at.end()) return static_cast<int32_t>(it->second);
        const Device* d = w.index.find(id);
        if (d == nullptr) return -1;
        id = d->group;
      }
      return -1;
    };
    constexpr uint32_t kAny = kMathLetters, kOut = kMathLetters + 1, kPer = kMathLetters + 2;  // nodes per member
    const size_t n = members.size();
    std::vector<uint32_t> newest(n, 0);
    struct Cable {
      uint32_t id, from, to;
    };
    std::vector<Cable> cables;
    std::vector<std::vector<uint32_t>> next(n);  // the member graph (every cable; for w.cyclic)
    for (const Wire& x : wiresOf(p)) {
      if (x.fromNoteSource() || x.toMixer() || x.fromMixerOut()) continue;
      const int32_t a = memberOf(x.from), b = memberOf(x.to);
      if (a < 0 || b < 0) continue;
      if (a == b) {
        newest[static_cast<size_t>(a)] = std::max(newest[static_cast<size_t>(a)], x.id.value);
        continue;
      }
      // Into which input: a Math module's letter (its main input: its first letter), anything else's one input.
      uint32_t input = kAny;
      const Device& to = *members[static_cast<size_t>(b)];
      if (const std::optional<MathInfo> c = isGroupDevice(to) ? mathInfoOf(w.track.devices, to) : std::nullopt) {
        if (x.to == to.id) {
          if (const std::optional<uint32_t> first = mathChainLetter(c->roles)) input = *first;
        } else if (const Device* side = w.index.find(x.to); side != nullptr && side->group == to.id) {
          const uint32_t role = mathRole(*side);
          if (role >= 1 && role <= kMathLetters) input = role - 1;
        }
      }
      cables.push_back({x.id.value, static_cast<uint32_t>(a) * kPer + kOut, static_cast<uint32_t>(b) * kPer + input});
      next[static_cast<size_t>(a)].push_back(static_cast<uint32_t>(b));
    }
    // A member's inputs to its output: (input node, member) pairs, made live at the member's newest wire.
    struct Step {
      uint32_t id;
      bool cable;
      uint32_t index;  // into cables, or the member
    };
    std::vector<Step> steps;
    for (uint32_t i = 0; i < cables.size(); ++i) steps.push_back({cables[i].id, true, i});
    for (uint32_t m = 0; m < n; ++m) steps.push_back({newest[m], false, m});
    std::sort(steps.begin(), steps.end(), [](const Step& a, const Step& b) { return a.id != b.id ? a.id < b.id : a.cable < b.cable; });
    std::vector<std::vector<uint32_t>> live(n * kPer);
    std::vector<uint32_t> seen(n * kPer, 0);
    uint32_t mark = 0;
    auto reaches = [&](uint32_t from, uint32_t to) {
      ++mark;
      std::vector<uint32_t> stack{from};
      seen[from] = mark;
      while (!stack.empty()) {
        const uint32_t v = stack.back();
        stack.pop_back();
        if (v == to) return true;
        for (const uint32_t u : live[v])
          if (seen[u] != mark) {
            seen[u] = mark;
            stack.push_back(u);
          }
      }
      return false;
    };
    bool inside = false;  // a loop closes inside a member
    for (const Step& s : steps) {
      if (s.cable) {
        const Cable& c = cables[s.index];
        if (reaches(c.to, c.from)) w.late.insert(c.id);
        else live[c.from].push_back(c.to);
        continue;
      }
      const Device& d = *members[s.index];
      const uint32_t base = s.index * kPer;
      std::array<bool, kMathLetters + 1> through{};  // which inputs reach the output undelayed
      if (const std::optional<MathInfo> c = isGroupDevice(d) ? mathInfoOf(w.track.devices, d) : std::nullopt) {
        const Done& r = result(d.id);
        if (r.e && r.e->root >= 0) {  // the letters read outside a delay
          std::vector<char> on(r.e->nodes.size(), 0);
          on[static_cast<size_t>(r.e->root)] = 1;
          for (size_t i = static_cast<size_t>(r.e->root) + 1; i-- > 0;) {
            if (on[i] == 0) continue;
            const MathNode& node = r.e->nodes[i];
            if (node.op == MathOp::Delay) continue;
            if (node.op == MathOp::Variable) through[node.letter] = true;
            for (const int32_t a : node.args) on[static_cast<size_t>(a)] = 1;
          }
        } else {
          through.fill(true);  // (no single expression: as if every input passes)
        }
        through[kAny] = true;  // (a cable deeper inside it)
      } else if (d.patch != "atom:z1") {
        through[kAny] = true;
      }
      for (uint32_t l = 0; l <= kMathLetters; ++l) {
        if (!through[l]) continue;
        if (reaches(base + kOut, base + l)) inside = true;
        else live[base + l].push_back(base + kOut);
      }
    }
    // The members on a loop that does not run through what Out reads.
    const int32_t root = memberOf(w.root);
    for (uint32_t m = 0; m < n; ++m) {
      if (static_cast<int32_t>(m) == root) continue;
      std::vector<char> been(n, 0);
      std::vector<uint32_t> stack(next[m].begin(), next[m].end());
      bool loop = false;
      while (!stack.empty() && !loop) {
        const uint32_t v = stack.back();
        stack.pop_back();
        if (v == m) loop = true;
        if (been[v] != 0 || static_cast<int32_t>(v) == root) continue;
        been[v] = 1;
        stack.insert(stack.end(), next[v].begin(), next[v].end());
      }
      if (loop) w.cyclic.insert(members[m]->id.value);
    }
    return !inside;
  }

  // The value cable `x` carries as a node of w.cur->e, or −1 — BR17.F: a cable lowering delays (loops()) is read a
  // sample late.
  int32_t source(Walk& w, const Wire& x) {
    const int32_t v = sourceNow(w, x);
    return v >= 0 && w.late.contains(x.id.value) ? mathExprAddDelay(w.cur->e, v, 1) : v;
  }
  int32_t sourceNow(Walk& w, const Wire& x) {
    static constexpr std::string_view kForeign = "a block that is no Math module is on the way to Out";
    if (x.fromNoteSource() || x.fromMixerOut() || !x.from.valid() || !x.raw()) return no(w, "a cable from outside the module");
    const Device* d = w.index.find(x.from);
    if (d == nullptr || d->group != w.info.roles.group) return no(w, "a cable from outside the module");
    if (!d->active) return no(w, "a switched-off block is on the way to Out");
    const uint32_t role = mathRole(*d);
    if (isValueDevice(*d)) {
      if (role != 0 || !mainOutName(x.port)) return no(w, kForeign);
      const std::optional<double> value = typed(*d);
      return value ? mathExprAddNumber(w.cur->e, *value) : no(w, "a typed value inside is modulated");
    }
    if (!isGroupDevice(*d) || !mainOutName(x.port)) return no(w, kForeign);
    if (role >= 1 && role <= kMathLetters)
      return w.info.roles.sides[role - 1].in == d->id ? mathExprAddVariable(w.cur->e, role - 1) : no(w, kForeign);
    if (role != 0) return no(w, kForeign);
    if (const auto it = w.cur->made.find(d->id.value); it != w.cur->made.end()) return it->second;
    // MX.16: a module that is a LINE of the program (lineChild) is read by its name: a letter of the expression being
    // written that stands for it. Met again while it is being written: its own name (its y) or a read from above its
    // line — whether a delay is on the way the program's parser says at the end.
    if (const auto line = w.lineOf.find(d->id.value); line != w.lineOf.end()) return lineRef(w, static_cast<int32_t>(line->second));
    if (std::find(w.open.begin(), w.open.end(), d->id.value) != w.open.end()) {
      // MX.10: a loop back to what Out reads is y (whether a delay is on the way: print() checks); any other loop is not
      // an equation.
      if (d->id != w.root) return no(w, "a loop that does not run through Out");
      if (w.cur != &w.builders[0]) return lineRef(w, Walk::kOutSlot);
      if (w.cur->y < 0) w.cur->y = mathExprAddOutput(w.cur->e);
      return w.cur->y;
    }
    const std::optional<MathInfo> c = mathInfoOf(w.track.devices, *d);
    if (!c) return no(w, kForeign);
    const Done& inner = result(d->id);
    if (!inner.ok) return no(w, "a module inside has no equation");
    const MathExpr* e = inner.e ? &*inner.e : nullptr;
    if (e == nullptr) return no(w, "a module inside is a program whose lines feed back: it has no single expression");
    if (lineChild(w, *d, *c, *e)) {
      const uint32_t slot = static_cast<uint32_t>(w.builders.size());
      w.builders.emplace_back();
      w.builders.back().child = d->id.value;
      w.lineOf.emplace(d->id.value, slot);
      Walk::Builder* const outer = w.cur;
      w.cur = &w.builders[slot];
      std::array<int32_t, kMathLetters> letters;
      letters.fill(-1);
      bool ok = true;
      for (uint32_t l = 0; l < kMathLetters && ok; ++l)
        if (e->uses(l)) ok = (letters[l] = childInput(w, *c, l)) >= 0;
      if (ok) {
        const int32_t at = mathExprAddCopy(w.cur->e, *e, letters);
        mathExprSetRoot(w.cur->e, at);
        w.cur->done = true;
        w.finished.push_back(slot);
      }
      w.cur = outer;
      return ok ? lineRef(w, static_cast<int32_t>(slot)) : -1;
    }
    w.open.push_back(d->id.value);
    std::array<int32_t, kMathLetters> letters;
    letters.fill(-1);
    bool ok = true;
    for (uint32_t l = 0; l < kMathLetters && ok; ++l)
      if (e->uses(l)) ok = (letters[l] = childInput(w, *c, l)) >= 0;
    w.open.pop_back();
    if (!ok) return -1;
    const int32_t at = mathExprAddCopy(w.cur->e, *e, letters);
    w.cur->made.emplace(d->id.value, at);
    return at;
  }

  // Whether what the group's Out reads is exactly leaf equation `e`'s blocks (mathLeafBlocks).
  bool leafMatches(const MathInfo& info, const MathExpr& e, const DeviceIndex& index) {
    const MathProgram program = mathExprCompile(e);
    if (program.nodes.empty()) return false;
    struct At {
      DeviceId dev;
      bool set = false;
    };
    std::vector<At> bound(program.nodes.size());
    // The one cable into (to, param), the block having `count` cables in all.
    auto only = [&](DeviceId to, std::string_view param, size_t count) -> const Wire* {
      const std::vector<const Wire*>& ws = wiresInto(to);
      if (ws.size() != count) return nullptr;
      const Wire* found = nullptr;
      for (const Wire* x : ws)
        if (x->param == param) {
          if (found != nullptr) return nullptr;
          found = x;
        }
      return found != nullptr && found->raw() && !found->normal && !found->fromNoteSource() && !found->fromMixerOut() ? found : nullptr;
    };
    auto member = [&](DeviceId id) -> const Device* {
      const Device* d = index.find(id);
      return d != nullptr && d->group == info.roles.group && d->active ? d : nullptr;
    };
    auto atom = [&](const Wire* x, std::string_view name) -> const Device* {
      if (x == nullptr || x->port != "out") return nullptr;
      const Device* d = member(x->from);
      return d != nullptr && isAtomDevice(*d) && atomDeviceName(*d) == name && mathRole(*d) == 0 ? d : nullptr;
    };
    auto constant = [&](const Wire* x, double v) {
      if (x == nullptr || !mainOutName(x->port)) return false;
      const Device* d = member(x->from);
      if (d == nullptr || !isValueDevice(*d) || mathRole(*d) != 0 || !wiresInto(d->id).empty()) return false;
      const dsp::Curve* c = d->curve(kValueParam);
      return c != nullptr && c->min == c->max && std::fabs(c->min - v) <= 1e-12 * std::max(1.0, std::fabs(v));
    };
    // Whether cable `x` carries program node i.
    auto match = [&](auto&& self, int32_t i, const Wire* x) -> bool {
      if (x == nullptr) return false;
      const MathAtom& a = program.nodes[static_cast<size_t>(i)];
      At& b = bound[static_cast<size_t>(i)];
      switch (a.kind) {
        case MathAtom::Kind::Constant: return constant(x, a.value);
        case MathAtom::Kind::Variable: return x->from == info.roles.sides[a.letter].in && x->from.valid() && mainOutName(x->port);
        case MathAtom::Kind::Tolerance: return x->from == info.roles.toleranceIn && x->from.valid() && mainOutName(x->port);
        case MathAtom::Kind::Atom: {
          const Device* d = atom(x, a.atom);
          if (d == nullptr) return false;
          if (b.set) return b.dev == d->id;  // a shared operand: the same block
          size_t n = 0;
          for (const int32_t in : a.in) n += in >= 0 ? 1 : 0;
          for (size_t k = 0; k < a.in.size(); ++k)
            if (a.in[k] >= 0 && !self(self, a.in[k], only(d->id, a.ports[k], n))) return false;
          b = {d->id, true};
          return true;
        }
        case MathAtom::Kind::SoftClip: {
          // softClip(): add(c, div(d, add(abs(d), 1))), c = clip(x, −1, 1), d = sub(x, c).
          const Device* top = atom(x, "add");
          if (top == nullptr) return false;
          if (b.set) return b.dev == top->id;
          const Device* c = atom(only(top->id, "a", 2), "clip");
          const Device* q = atom(only(top->id, "b", 2), "div");
          if (c == nullptr || q == nullptr) return false;
          const Device* d = atom(only(q->id, "a", 2), "sub");
          const Device* den = atom(only(q->id, "b", 2), "add");
          if (d == nullptr || den == nullptr) return false;
          const Device* mag = atom(only(den->id, "a", 2), "abs");
          if (mag == nullptr || !constant(only(den->id, "b", 2), 1.0)) return false;
          if (atom(only(mag->id, "x", 1), "sub") != d || atom(only(d->id, "b", 2), "clip") != c) return false;
          if (!constant(only(c->id, "lo", 3), -1.0) || !constant(only(c->id, "hi", 3), 1.0)) return false;
          if (!self(self, a.in[0], only(c->id, "x", 3)) || !self(self, a.in[0], only(d->id, "a", 2))) return false;
          b = {top->id, true};
          return true;
        }
      }
      return false;
    };
    const std::vector<const Wire*>& outs = wiresInto(info.roles.group);
    const Wire* out = nullptr;
    for (const Wire* x : outs)
      if (x->param == kGroupOutPort) {
        if (out != nullptr) return false;
        out = x;
      }
    if (out == nullptr || !out->raw() || out->fromNoteSource() || out->fromMixerOut()) return false;
    return match(match, static_cast<int32_t>(program.nodes.size() - 1), out);
  }

  Done print(DeviceId g) {
    const DeviceLoc loc = findDevice(p, g);
    if (loc.device == nullptr) return {std::nullopt, "no such module"};
    const std::optional<MathInfo> info = mathInfoOf(loc.track->devices, *loc.device);
    if (!info) return {std::nullopt, "not a Math module"};
    const DeviceIndex& index = indexOf(*loc.track);
    // BR21.C: the inputs its text typed lower case print so again (nothing is capitalised).
    uint32_t lower = 0;
    if (const std::optional<MathScript> typed = parseMathScript(info->equation.empty() ? info->last : info->equation))
      lower = mathScriptLowerInputs(*typed);
    // (A leaf's atoms print as the text they are the blocks of: the stored one, or in the no-equation state the last.)
    if (std::optional<MathExpr> stored = parseMathExpr(info->equation.empty() ? info->last : info->equation);
        stored && !stored->feedback && mathExprModules(*stored).leaf() && leafMatches(*info, *stored, index)) {
      std::string text = mathExprText(*stored);
      return {std::move(stored), {}, std::move(text), true};
    }
    Walk w{*info, *loc.track, index, {}, nullptr, {}, {}, {}, {}, {}};
    w.lower = lower;
    w.builders.emplace_back();
    w.cur = &w.builders[0];
    std::vector<const Wire*> outs;
    for (const Wire* x : wiresInto(g))
      if (x->param == kGroupOutPort) outs.push_back(x);
    if (outs.empty()) return {std::nullopt, "nothing reaches Out", {}, false};
    if (outs.size() == 1) w.root = outs[0]->from;
    if (!loops(w, g)) return {std::nullopt, "a loop the engine delays inside a module (retype it to place the delay)", {}, false};
    const int32_t root = sum(w, outs);
    if (root < 0) return {std::nullopt, w.why.empty() ? std::string("not an equation") : w.why, {}, false};
    Walk::Builder& top = w.builders[0];
    mathExprSetRoot(top.e, root);
    // MX.15: delay modules in a row print as one delay of the sum (copyTree), which may pass the cap.
    for (const Walk::Builder& b : w.builders)
      for (const MathNode& n : b.e.nodes)
        if (n.op == MathOp::Delay && n.number > static_cast<double>(kMathMaxDelay))
          return {std::nullopt, "delays in a row longer than 65536 samples", {}, false};
    // (An expression holds what several inputs read once, its text writes it out at each of them: bounded.)
    for (const Walk::Builder& b : w.builders)
      if (mathExprPrintedNodes(b.e) > kMathMaxPrinted) return {std::nullopt, "too long to write out as an equation", {}, false};
    if (w.builders.size() == 1) {  // one expression, as before MX.16
      if (!mathExprFeedbackDelayed(top.e)) return {std::nullopt, "a loop without a delay (y needs y[-1])", {}, false};
      mathExprSetLowerLetters(top.e, lower);
      std::string text = mathExprText(top.e);
      return {std::move(top.e), {}, std::move(text), true};
    }
    return program(w);
  }

  // MX.16: the lines met, as a program's text (modules.h mathBlocks "Printed back"), parsed again: what the parser
  // refuses (a loop without a delay) is no program.
  Done program(Walk& w) {
    // The output line: the output's own expression, or — when that is one line's name alone — that line.
    int32_t last = Walk::kOutSlot;
    {
      const Walk::Builder& top = w.builders[0];
      const MathNode& n = top.e.nodes[static_cast<size_t>(top.e.root)];
      if (n.op == MathOp::Variable && top.reads[n.letter] >= 0 && top.reads[n.letter] != Walk::kOutSlot) last = top.reads[n.letter];
    }
    // The lines' names: the module's own when usable, else the one letter every reader has it under, else m<k>.
    std::vector<uint32_t> slots;  // the lines above the output
    for (uint32_t i = 1; i < w.builders.size(); ++i)
      if (static_cast<int32_t>(i) != last) slots.push_back(i);
    // (In the order of the modules' ids — the order a typed program's lines were made in: m<k> is the k-th line so.)
    std::vector<uint32_t> byId = slots;
    std::sort(byId.begin(), byId.end(), [&](uint32_t x, uint32_t y) { return w.builders[x].child < w.builders[y].child; });
    std::vector<std::string> name(w.builders.size());
    auto taken = [&](const std::string& n) {
      if (n.size() == 1 && std::isalpha(static_cast<unsigned char>(n[0])) &&
          w.info.roles.sides[static_cast<size_t>(std::toupper(static_cast<unsigned char>(n[0])) - 'A')].valid())
        return true;  // (an input's letter, either case: a name there would hide it)
      return std::find(name.begin(), name.end(), n) != name.end();
    };
    auto usable = [&](std::string n) -> std::string {
      if (n.empty() || !(std::isalpha(static_cast<unsigned char>(n[0])) || n[0] == '_')) return {};
      for (const char c : n)
        if (!(std::isalnum(static_cast<unsigned char>(c)) || c == '_')) return {};
      // (what the parser would refuse as a name: a program with this line alone says)
      MathExprError err;
      if (!parseMathScript(n + " = 1\n" + n, &err)) return {};
      return taken(n) ? std::string() : n;
    };
    for (const uint32_t i : byId) {
      const Device* d = w.index.find(DeviceId{w.builders[i].child});
      if (d != nullptr && d->name != "Math") name[i] = usable(d->name);
    }
    for (const uint32_t i : byId) {
      if (!name[i].empty()) continue;
      int32_t letter = -1;
      bool one = true;
      for (const Wire* x : wiresFrom(DeviceId{w.builders[i].child})) {
        if (!mainOutName(x->port)) continue;  // (not its In terminal's cables inside it)
        const std::optional<std::pair<DeviceId, uint32_t>> at = reader(w, *x);
        if (!at || at->first == w.info.roles.group || at->first.value == w.builders[i].child) continue;
        if (letter >= 0 && letter != static_cast<int32_t>(at->second)) one = false;
        letter = static_cast<int32_t>(at->second);
      }
      if (one && letter >= 0) name[i] = usable(std::string(1, static_cast<char>((w.lower != 0 ? 'a' : 'A') + letter)));
    }
    std::vector<char> madeUp(w.builders.size(), 0);
    auto number = [&](const std::vector<uint32_t>& order) {  // m<k>: the k-th line of `order`
      for (const uint32_t i : order)
        if (madeUp[i] != 0) name[i].clear();
      for (size_t k = 0; k < order.size(); ++k) {
        const uint32_t i = order[k];
        if (!name[i].empty()) continue;
        madeUp[i] = 1;
        for (size_t n = k + 1; name[i].empty(); ++n) name[i] = usable("m" + std::to_string(n));
      }
    };
    number(byId);
    auto lineText = [&](const Walk::Builder& b, const std::string& own) {
      std::array<std::string, kMathLetters> names;
      for (uint32_t l = 0; l < kMathLetters; ++l)
        if (b.reads[l] >= 0) names[l] = b.reads[l] == Walk::kOutSlot || b.reads[l] == last ? std::string("y") : name[static_cast<size_t>(b.reads[l])];
      std::string t = own.empty() ? std::string() : own + " = ";
      return t + mathExprTextNamed(b.e, names, own);
    };
    auto textIn = [&](const std::vector<uint32_t>& order) {
      std::string t;
      for (const uint32_t i : order) t += lineText(w.builders[i], name[i]) + "\n";
      return t + lineText(last == Walk::kOutSlot ? w.builders[0] : w.builders[static_cast<size_t>(last)], {});
    };
    // MX.23: the output line in its own place among the others (a typed program's `y =` above lines that read it).
    auto textWithY = [&](const std::vector<uint32_t>& order) {
      std::vector<uint32_t> all = order;
      all.push_back(static_cast<uint32_t>(last));
      std::sort(all.begin(), all.end(), [&](uint32_t x, uint32_t y) { return w.builders[x].child < w.builders[y].child; });
      std::string t;
      for (size_t k = 0; k < all.size(); ++k) {
        if (k > 0) t += "\n";
        const bool out = static_cast<int32_t>(all[k]) == last;
        t += lineText(w.builders[all[k]], out ? (k + 1 == all.size() ? std::string() : std::string("y")) : name[all[k]]);
      }
      return t;
    };
    // In the order of the modules' ids (the order a typed program's lines were made in) when that parses; else in the
    // order the walk finished them (operands first).
    MathExprError err;
    std::optional<MathScript> s = parseMathScript(textIn(byId), &err);
    if (!s && last != Walk::kOutSlot) {
      MathExprError again;
      s = parseMathScript(textWithY(byId), &again);
    }
    if (!s) {
      std::vector<uint32_t> finished;
      for (const uint32_t i : w.finished)
        if (static_cast<int32_t>(i) != last) finished.push_back(i);
      number(finished);
      s = parseMathScript(textIn(finished), &err);
    }
    if (!s) return {std::nullopt, err.message, {}, false};
    mathScriptSetLowerInputs(*s, w.lower);  // BR21.C
    std::string text = mathScriptText(*s);
    return {mathScriptFlatten(*s), {}, std::move(text), true};
  }
  // The group's result (kept).
  const Done& result(DeviceId g) {
    auto it = done.find(g.value);
    if (it == done.end()) {
      Done d = print(g);  // (children only: the recursion is as deep as the groups nest)
      it = done.emplace(g.value, std::move(d)).first;
    }
    return it->second;
  }
  const MathExpr* equation(DeviceId g) {
    const Done& d = result(g);
    return d.e ? &*d.e : nullptr;
  }
};

MathCircuits::MathCircuits(const Project& p) : impl_(std::make_unique<Impl>(p)) {}
MathCircuits::~MathCircuits() = default;
std::optional<std::string> MathCircuits::equation(DeviceId group, std::string* why) {
  const Impl::Done& d = impl_->result(group);
  if (why != nullptr) *why = d.ok ? std::string() : d.why;
  return d.ok ? std::optional<std::string>(d.text) : std::nullopt;
}

std::optional<std::string> mathCircuitEquation(const Project& p, DeviceId group, std::string* why) {
  return MathCircuits(p).equation(group, why);
}

// ---- SM.3: the Sampler ----------------------------------------------------------------------------------------------

BlockSet samplerBlocks(IdSource& ids, const SamplerOptions& o, SamplerRoles* roles) {
  SamplerRoles r;
  r.group = o.id.valid() ? o.id : ids.device();
  BlockSet out;
  {
    auto g = std::make_shared<Device>(*makeInstrumentGroup(r.group));
    g->name = o.name.empty() ? std::string("Sampler") : o.name;
    g->group = o.inGroup;
    g->active = o.active;
    out.devices.push_back(std::move(g));
  }
  Builder b{ids, {}, r.group};
  // The engine: the sample, its root, its mode.
  r.engine = b.add(std::string(kMetaDevicePrefix) + "sampler", "Sampler");
  {
    auto e = std::make_shared<Device>(*b.set.devices.back());
    e->params = {DeviceValue{"root", enginePosition("sampler", "root", o.rootHz)}};
    if (o.mode != 0) e->settings = {DeviceValue{"mode", static_cast<double>(o.mode)}};
    if (o.sample != 0 || !o.slices.empty())
      if (const meta::Type* t = meta::findType("sampler")) {
        MetaInstance in = defaultMetaInstance(*t);
        in.data = meta::samplerData(o.sample, o.slices);
        e->meta = std::make_shared<const MetaMap>(MetaMap{MetaEntry{"", std::move(in)}});
      }
    b.set.devices.back() = std::move(e);
  }
  r.key = b.atom("voice.key", "Key");
  r.amp = b.atom("mul", "Amp");
  for (DevicePtr& d : b.set.devices) out.devices.push_back(std::move(d));
  for (Wire& w : b.set.wires) out.wires.push_back(std::move(w));
  auto take = [&](BlockSet set) {
    for (DevicePtr& d : set.devices) out.devices.push_back(std::move(d));
    for (Wire& w : set.wires) out.wires.push_back(std::move(w));
  };
  auto wire = [&](DeviceId from, std::string_view port, DeviceId to, std::string_view param, WireLaw law = WireLaw::Raw,
                  double amount = 1.0, bool bipolar = false) {
    Wire w;
    w.id = ids.wire();
    w.from = from;
    w.port = std::string(port);
    w.to = to;
    w.param = std::string(param);
    w.law = law;
    w.amount = amount;
    w.bipolar = bipolar;
    out.wires.push_back(std::move(w));
  };
  // The filter: an EQ band, Low Pass at 20 kHz, switched off (passes the sample by, costs nothing) until wanted.
  {
    EqBandOptions f;
    f.inGroup = r.group;
    f.name = "Filter";
    f.type = 0;
    f.freqHz = kBandMaxHz;
    f.active = false;
    BlockSet set = eqBandBlocks(ids, f);
    r.filter = set.devices.front()->id;
    for (const DevicePtr& d : set.devices)
      if (bandRole(*d) == BandRole::Frequency) r.filterFrequency = d->id;
    take(std::move(set));
  }
  // The envelope (its In unplugged: the envelope itself, amount 0.5), multiplied into the signal after the filter.
  {
    BlockSet env = engineModuleBlocks(ids, ModuleKind::Envelope, {DeviceId{}, r.group, {}, true}, &r.envelope);
    for (DevicePtr& d : env.devices)
      if (d->id == r.envelope.engine) {
        auto e = std::make_shared<Device>(*d);
        e->params = {DeviceValue{"amount", enginePosition("envelope", "amount", 0.5)}};
        if (o.padKey >= 0)  // DR.1: a drum pad's envelope is flat (the sample's own shape)
          e->params = {DeviceValue{"amount", enginePosition("envelope", "amount", 1.0)},
                       DeviceValue{"attack", enginePosition("envelope", "attack", 0.0)},
                       DeviceValue{"release", enginePosition("envelope", "release", 0.02)},
                       DeviceValue{"sustain", enginePosition("envelope", "sustain", 1.0)}};
        d = std::move(e);
      }
    std::erase_if(env.wires, [&](const Wire& w) { return w.to == r.envelope.engine && w.from == r.envelope.group; });
    take(std::move(env));
  }
  // The LFO on the filter's Frequency (a bipolar Depth wire, a quarter of the knob's travel), switched off until wanted.
  std::string lfoPort;
  {
    StockModuleOptions l;
    l.inGroup = r.group;
    l.active = false;
    BlockSet set = lfoBlocks(ids, l);
    r.lfo = set.devices.front()->id;
    for (const Wire& w : set.wires)  // its jack's signal (what feeds its Out): the Depth wire leaves from there
      if (w.to == r.lfo && w.param == kGroupOutPort) {
        r.lfoOut = w.from;
        lfoPort = w.port;
      }
    take(std::move(set));
  }
  if (o.padKey < 0) wire(r.group, kGroupInPort, r.engine, "hz");
  wire(r.key, "out", r.engine, "key");
  wire(r.engine, "out", r.filter, kMainPort);
  wire(r.filter, kMainPort, r.amp, "a");
  wire(r.envelope.group, kMainPort, r.amp, "b");
  DeviceId padTrig;  // DQ.1a: the pad's trigger (also the Pitch Envelope's gate)
  if (o.padKey < 0) {
    wire(r.amp, "out", r.group, kGroupOutPort);
  } else {
    // DR.1 (modules.h SamplerOptions::padKey): the pad's trigger and its velocity → level.
    Builder p{ids, {}, r.group};
    const double key = static_cast<double>(std::clamp(o.padKey, 0, 127));
    const auto constant = [&](const char* name, double v) {
      return p.value(name, dsp::curvePreset(dsp::CurvePreset::Linear, v, v), 1.0);
    };
    r.padKey = constant("Pad Key", key);
    {
      auto k = std::make_shared<Device>(*p.set.devices.back());
      k->settings = {DeviceValue{std::string(kRoleSetting), static_cast<double>(RackRole::PadKey)}};
      p.set.devices.back() = std::move(k);
    }
    // (The trigger is a REAL 0 / 1 — gate · match, the bools read as reals — because a gate input sums what is wired
    // into it as reals and compares the sum with 0: lower.h "Meta modules".)
    const DeviceId gate = p.atom("voice.gate", "Gate"), mine = p.atom("eq", "key = pad key"),
                   trig = p.atom("mul", "this pad's note"), vel = p.atom("voice.velocity", "Velocity"),
                   curve = constant("Velocity Curve", kPadVelocityCurve), law = p.atom("pow", "velocity ^ curve"),
                   level = p.atom("mul", "Velocity Level");
    for (DevicePtr& d : p.set.devices) out.devices.push_back(std::move(d));
    wire(r.key, "out", mine, "a");
    wire(r.padKey, kValueOutput, mine, "b");
    wire(gate, "out", trig, "a");
    wire(mine, "out", trig, "b");
    wire(trig, "out", r.engine, "gate");
    padTrig = trig;
    wire(vel, "out", law, "a");
    wire(curve, kValueOutput, law, "b");
    wire(r.amp, "out", level, "a");
    wire(law, "out", level, "b");
    wire(level, "out", r.group, kGroupOutPort);
  }
  wire(r.engine, "gateOut", r.envelope.engine, "gate");  // (a gate input reads its wires' sum > 0: the compare)
  wire(r.lfoOut, lfoPort, r.filterFrequency, kValueParam, WireLaw::Depth, 0.25, true);
  // DS.1: the Pitch Envelope (made last: the ids before it stay what they were) — an Envelope module (its In unplugged
  // inside: the Amount drives it), switched off until wanted: attack 0, a 0.3 s decay to sustain 0 (a drum's pitch
  // drop), release 0.1 s; its Amount a value block in cents (± kPitchEnvMaxCents, 0 at first).
  // DQ.1a: its gate is the note's (what the engine's gate reads: a pad's trigger, else the voice's gate by default), not
  // the engine's gateOut — gateOut follows the playhead, which the pitch moves, so the envelope, the rate and the sample
  // read were one per-sample feedback loop (the read called frame by frame: ~3× a plain Sampler's cost). While the
  // sample plays the two gates agree in Classic and Gate trigger modes; a pad (One-Shot) gets the Envelope's Trigger
  // mode, so its attack and decay run whatever the note's length, as under gateOut (with sustain 0, its default, the
  // same shape while the sample sounds; after the sample's end the pitch moves nothing).
  {
    BlockSet env = engineModuleBlocks(ids, ModuleKind::Envelope, {DeviceId{}, r.group, "Pitch Envelope", false}, &r.pitchEnv);
    for (DevicePtr& d : env.devices)
      if (d->id == r.pitchEnv.engine) {
        auto e = std::make_shared<Device>(*d);
        e->params = {DeviceValue{"amount", enginePosition("envelope", "amount", 1.0)},
                     DeviceValue{"attack", enginePosition("envelope", "attack", 0.0)},
                     DeviceValue{"decay", enginePosition("envelope", "decay", 0.3)},
                     DeviceValue{"release", enginePosition("envelope", "release", 0.1)},
                     DeviceValue{"sustain", enginePosition("envelope", "sustain", 0.0)}};
        if (padTrig.valid()) e->settings = {DeviceValue{"mode", 1.0}};  // Trigger (DQ.1a, above)
        d = std::move(e);
      }
    std::erase_if(env.wires, [&](const Wire& w) { return w.to == r.pitchEnv.engine && w.from == r.pitchEnv.group; });
    take(std::move(env));
    Builder p{ids, {}, r.group};
    dsp::Curve c = dsp::curvePreset(dsp::CurvePreset::Linear, -kPitchEnvMaxCents, kPitchEnvMaxCents);
    c.unit = dsp::CurveUnit::Cents;
    r.pitchAmount = p.value("Pitch Amount", c, 0.5);
    for (DevicePtr& d : p.set.devices) out.devices.push_back(std::move(d));
  }
  if (padTrig.valid()) wire(padTrig, "out", r.pitchEnv.engine, "gate");  // DQ.1a (above); else its default gate
  wire(r.pitchAmount, kValueOutput, r.pitchEnv.engine, "in");
  wire(r.pitchEnv.group, kMainPort, r.engine, "pitch");
  // DS.4: a pad's Pitch from notes (made last: the ids before it stay), switched off: cents = hz_to_cents(voice.hz,
  // ref = the Hz of MIDI key 0) − 100 · Pad Key — 0 for a note at its pad key's 12-TET pitch (drumKeyHz), +1200 an
  // octave up. Per voice it is block-constant unless a glide moves the note (the sample read keeps its fixed-ratio path).
  if (padTrig.valid()) {
    r.notePitch = ids.device();
    out.devices.push_back(groupDevice(r.notePitch, r.group, "Pitch from Notes", false, Panel{}));
    {
      auto g = std::make_shared<Device>(*out.devices.back());
      g->settings = {DeviceValue{std::string(kRoleSetting), static_cast<double>(RackRole::NotePitch)}};
      g->panel = nullptr;  // (a plain group: no face of its own)
      out.devices.back() = std::move(g);
    }
    Builder p{ids, {}, r.notePitch};
    const auto constant = [&](const char* name, double v) {
      return p.value(name, dsp::curvePreset(dsp::CurvePreset::Linear, v, v), 1.0);
    };
    const DeviceId hz = p.atom("voice.hz", "Note Hz"), key0 = constant("Key 0 Hz", 440.0 * std::exp2(-69.0 / 12.0)),
                   cents = p.atom("hz_to_cents", "note in cents"), perKey = constant("-100 per key", -100.0),
                   rel = p.atom("muladd", "cents above the pad key");
    for (DevicePtr& d : p.set.devices) out.devices.push_back(std::move(d));
    wire(hz, "out", cents, "hz");
    wire(key0, kValueOutput, cents, "ref");
    wire(r.padKey, kValueOutput, rel, "a");
    wire(perKey, kValueOutput, rel, "b");
    wire(cents, "out", rel, "c");
    wire(rel, "out", r.notePitch, kGroupOutPort);
    wire(r.notePitch, kMainPort, r.engine, "pitch");
  }
  std::sort(out.wires.begin(), out.wires.end(), [](const Wire& x, const Wire& y) { return x.id < y.id; });
  // The panel (SM.10 / SM.11 / SM.17, docs/plans/SM.md "Face"): the CLOSED FACE — an oval plate (152 × 84) holding the
  // sample's waveform and the voices' playheads (the engine face's `samplewave` section), three mini knobs with their
  // names under them (Transpose · Filter · Volume; Gran: Position · Size · Density) and the Expand chevron (a fold,
  // folded by default: view state; a double-click on the waveform toggles it too: its "toggle") — and the EXPANDED PANEL
  // under the chevron's fold (Panel::fit: the closed face is the oval alone, 152 wide; open, the panel is kSamplerPanelW
  // wide). Beside the oval (owned by the chevron: "section"): the mode row, the root field and the Warp row — the warp
  // mode (a radial menu; in Slice mode the cells Off | Re-Pitch: the stretch modes do nothing there) and the sample's
  // tempo while it warps; no Warp row in Gran mode. Under it the waveform editor (`sampleedit`) and the fold sections
  // Sample, Warp (only while a stretch mode with controls is chosen: that mode's controls), Slices (Slice mode only),
  // Granular (Gran mode only), Envelope, Filter, LFO (their panels embedded, GU.6; the Filter and LFO on / off switches
  // beside their headers: kActiveSetting), each a child of the chevron ("parent"); the mode's own sections open, the
  // embedded three folded.
  // SM.17's rule for a choice: 2 – 3 values are cells (a `tabs` element: all visible, one click), 5 or more a radial menu
  // (a `menu` of look "radial"); no drop-down list.
  Panel panel;
  panel.width = kSamplerPanelW;
  panel.fit = true;
  {
    PanelElement oval = element(1, "shape", 0, 0, kSamplerFaceW, kSamplerFaceH, {});
    oval.bindings.clear();
    oval.setField(styleText("shape", "ellipse"));
    oval.setField(styleText("fill", "body"));
    oval.setField(styleNumber("thickness", 1.2));
    panel.elements.push_back(std::move(oval));
  }
  uint32_t id = 2;
  const uint32_t wave = id;
  panel.elements.push_back(element(id++, "samplewave", 24, 8, 104, 34, dataBinding(r.engine)));
  // The mode row's id, taken now: the mini knobs' conditions name it (it is placed beside the oval below).
  const uint32_t kKnobsAt = id;
  id += 6;
  r.expand = id++;
  r.tabs = id++;
  const auto text = [&](const char* what, float x, float y, float w, float h, double size = 7.5, const char* align = "left") {
    PanelElement label = element(id++, "label", x, y, w, h, {});
    label.bindings.clear();
    label.setField(styleText("text", what));
    label.setField(styleText("align", align));
    label.setField(styleNumber("size", size));
    return label;
  };
  {
    struct K {
      Binding b;
      const char* name;
      float x;
      bool gran;
    };
    // Transpose, Filter (the Filter's Frequency), Volume (the engine's Gain); SM.13: in Gran mode Position · Size ·
    // Density in their places. SM.17: each with its name under it (the set changes with the mode, so they are named).
    // Each set is shown by the mode row (a condition reads it while the settings are folded away: folding is view
    // state).
    uint32_t kid = kKnobsAt;
    for (const K& k : {K{controlBinding(r.engine, "transpose"), "Transpose", 34, false},
                       K{controlBinding(r.filterFrequency, std::string(kValueParam)), "Filter", 65, false},
                       K{controlBinding(r.engine, "gain"), "Volume", 96, false},
                       K{controlBinding(r.engine, "grainPosition"), "Position", 34, true},
                       K{controlBinding(r.engine, "grainSize"), "Size", 65, true},
                       K{controlBinding(r.engine, "density"), "Density", 96, true}}) {
      const Visibility shown = k.gran ? Visibility{r.tabs, {3.0}, {}, false} : Visibility{r.tabs, {0.0, 1.0, 2.0}, {}, false};
      PanelElement e = element(kid++, "knob", k.x, 43, 22, 22, k.b);
      e.setField(styleText("label", "-"));
      e.setField(styleText("readout", "none"));
      e.setField(styleNumber("track", 2.0));
      e.when = shown;
      panel.elements.push_back(std::move(e));
      PanelElement name = text(k.name, k.x - 8.0f, 65, 38, 7, 6.0, "centre");
      name.when = shown;
      panel.elements.push_back(std::move(name));
    }
  }
  {
    PanelElement chevron = element(r.expand, std::string(kFoldKind).c_str(), 68, kSamplerFaceH - 11.0f, 16, 11, {});
    chevron.bindings.clear();
    chevron.setField(styleText("look", "chevron"));
    chevron.setField(styleNumber("open", 0.0));
    chevron.setField(styleText("title", "Settings"));
    chevron.setField(styleNumber("toggle", static_cast<double>(wave)));
    panel.elements.push_back(std::move(chevron));
  }
  const auto owned = [&](PanelElement e) {  // beside the oval, shown with the expanded panel
    e.setField(styleNumber(std::string(kFoldSectionField), static_cast<double>(r.expand)));
    panel.elements.push_back(std::move(e));
  };
  constexpr float kRight = kSamplerFaceW + 8.0f, kRightW = kSamplerPanelW - kSamplerFaceW - 14.0f;
  // The plate of the expanded panel (under the oval: what fit shrinks as sections fold).
  {
    PanelElement back = element(id++, "shape", 0, kSamplerFaceH + 2.0f, kSamplerPanelW, 1, {});  // (its height below)
    back.bindings.clear();
    back.setField(styleText("fill", "track"));
    back.setField(styleText("stroke", "none"));
    back.setField(styleNumber("opacity", 0.3));
    panel.elements.push_back(std::move(back));
  }
  const size_t backAt = panel.elements.size() - 1;
  const auto when = [](PanelElement e, uint32_t source, std::vector<double> values) {
    e.when = Visibility{source, std::move(values), {}, false};
    return e;
  };
  // Shown while BOTH hold (a source hidden by its own condition fails its term).
  const auto whenBoth = [](PanelElement e, uint32_t a, std::vector<double> av, uint32_t b, std::vector<double> bv) {
    e.when = Visibility{a, std::move(av), {VisibilityTerm{b, std::move(bv)}}, true};
    return e;
  };
  const auto cells = [&](uint32_t eid, const char* setting, const char* items, float x, float top, float w) {
    PanelElement e = element(eid, "tabs", x, top, w, 16, settingBinding(r.engine, setting));
    e.setField(styleText("items", items));
    return e;
  };
  // The mode row, the root and the warp row, beside the oval.
  const uint32_t warp = id++, sliceWarp = id++;
  {
    owned(cells(r.tabs, "mode", kSamplerModes, kRight, 8, kRightW));
    owned(text("Root", kRight, 31, 30, 16));
    owned(element(id++, "sampleroot", kRight + 30, 31, 120, 16, dataBinding(r.engine)));
    // Warp: Classic / One-Shot the seven modes; Slice only Off | Re-Pitch (its slices play unwarped in the stretch
    // modes: a stored stretch mode shows as Off there, which is what plays, and is kept until a cell is clicked);
    // Granular warps nothing: no row.
    owned(when(text("Warp", kRight, 54, 30, 16), r.tabs, {0.0, 1.0, 2.0}));
    PanelElement w = element(warp, "menu", kRight + 30, 54, 80, 16, settingBinding(r.engine, "warp"));
    w.setField(styleText("items", "Off|Re-Pitch|Beats|Tones|Texture|Complex|Complex Pro"));
    w.setField(styleText("label", "-"));
    w.setField(styleText("look", "radial"));
    owned(when(std::move(w), r.tabs, {0.0, 1.0}));
    PanelElement sw = cells(sliceWarp, "warp", "Off|Re-Pitch", kRight + 30, 54, 80);
    sw.setField(styleText("beyond", "first"));
    owned(when(std::move(sw), r.tabs, {2.0}));
    // The sample's tempo, while it warps.
    const auto bpm = [&] {
      PanelElement e = element(id++, "number", kRight + 114, 54, 60, 16, controlBinding(r.engine, "sampleBpm"));
      e.setField(styleText("label", "-"));
      e.setField(styleNumber("decimals", 2.0));
      e.setField(styleText("suffix", " BPM"));
      e.setField(styleNumber("size", 7.5));
      return e;
    };
    owned(whenBoth(bpm(), r.tabs, {0.0, 1.0}, warp, {1.0, 2.0, 3.0, 4.0, 5.0, 6.0}));
    owned(whenBoth(bpm(), r.tabs, {2.0}, sliceWarp, {1.0}));
  }
  // The waveform editor.
  constexpr float kEdTop = kSamplerFaceH + 6.0f;
  panel.elements.push_back(element(id++, "sampleedit", 6, kEdTop, 328, 120, dataBinding(r.engine)));
  // The sections, each under its header (14 high), children of the chevron.
  float y = kEdTop + 124.0f;
  const auto header = [&](const char* title, bool open) {
    PanelElement f = element(id++, std::string(kFoldKind).c_str(), 6, y, kSamplerPanelW - 12, 14, {});
    f.bindings.clear();
    f.setField(styleText("title", title));
    f.setField(styleNumber("open", open ? 1.0 : 0.0));
    f.setField(styleNumber(std::string(kFoldParentField), static_cast<double>(r.expand)));
    panel.elements.push_back(std::move(f));
    y += 16.0f;
  };
  const auto knob = [&](const char* param, const char* label, float x, float top) {
    PanelElement e = element(id++, "knob", x, top, 46, 56, controlBinding(r.engine, param));
    e.setField(styleText("label", label));
    return e;
  };
  // Sample: gain, transpose, detune; Classic: the loop cells and (looping, not stretching) its fade; One-Shot / Slice: the fades and
  // how a note plays it (Trigger: to the end; Gate: while held).
  header("Sample", true);
  panel.elements.back().when = Visibility{r.tabs, {0.0, 1.0, 2.0}, {}, false};  // (GV.1: Gran has its own pitch and level)
  {
    const float t = y;
    panel.elements.push_back(knob("gain", "Gain", 6, t));
    panel.elements.push_back(knob("transpose", "Transpose", 54, t));
    panel.elements.push_back(knob("detune", "Detune", 102, t));
    const uint32_t loop = id++;
    // (WF.2: 46 units a cell — at 122 across the three "Ping-Pong" filled its cell edge to edge.)
    panel.elements.push_back(when(text("Loop", 150, t + 8, 60, 10), r.tabs, {0.0}));
    panel.elements.push_back(when(cells(loop, "loop", "Off|Forward|Ping-Pong", 150, t + 20, 138), r.tabs, {0.0}));
    // (The loop's crossfade is Off / Re-Pitch's: a stretch mode loops the content in beats, Q?-SM.4-a 3.)
    panel.elements.push_back(whenBoth(knob("loopFade", "Loop Fade", 288, t), loop, {1.0, 2.0}, warp, {0.0, 1.0}));
    panel.elements.push_back(when(knob("fadeIn", "Fade In", 156, t), r.tabs, {1.0, 2.0}));
    panel.elements.push_back(when(knob("fadeOut", "Fade Out", 204, t), r.tabs, {1.0, 2.0}));
    panel.elements.push_back(when(text("Plays", 258, t + 8, 60, 10), r.tabs, {1.0, 2.0}));
    panel.elements.push_back(when(cells(id++, "trigger", "Trigger|Gate", 258, t + 20, 76), r.tabs, {1.0, 2.0}));
    y = t + 60.0f;
  }
  // Warp: only while a stretch mode that has controls is chosen (Classic / One-Shot), open, with that mode's controls —
  // Beats: the transient envelope and what a held transient does; Tones: the grain size; Texture: grain size and flux;
  // Complex Pro: formants and the spectral envelope's order. (Off, Re-Pitch and Complex have none: no section.)
  header("Warp", true);
  panel.elements.back().when = Visibility{r.tabs, {0.0, 1.0}, {VisibilityTerm{warp, {2.0, 3.0, 4.0, 6.0}}}, true};
  {
    const float t = y;
    panel.elements.push_back(when(knob("envelope", "Envelope", 6, t), warp, {2.0}));
    panel.elements.push_back(when(text("Transient Loop", 64, t + 8, 90, 10), warp, {2.0}));
    panel.elements.push_back(when(cells(id++, "beatsLoop", "→|→→|↔", 64, t + 20, 150), warp, {2.0}));
    panel.elements.push_back(when(knob("grain", "Grain Size", 6, t), warp, {3.0, 4.0}));
    panel.elements.push_back(when(knob("flux", "Flux", 54, t), warp, {4.0}));
    panel.elements.push_back(when(knob("formants", "Formants", 6, t), warp, {6.0}));
    panel.elements.push_back(when(knob("formantOrder", "Envelope", 54, t), warp, {6.0}));
    y = t + 60.0f;
  }
  // Slices (Slice mode only): the slicing row (SM.12: Transient | Beat | Region | Manual, the amount, Slice to Notes).
  header("Slices", true);
  panel.elements.back().when = Visibility{r.tabs, {2.0}, {}, false};
  panel.elements.push_back(element(id++, "sampleslice", 6, y + 2, 328, 30, dataBinding(r.engine)));
  y += 36.0f;
  // SM.13, Granular (Gran mode only). GV.1: grouped by what each control shapes, the controls under the picture of it —
  //   Source (where grains read: the grain region on the waveform above): Position, Scan, Spray (time), Freeze; Gain;
  //   the grain mode cells (Classic | Loop | Cloud), the grains per voice, Harmonic grains;
  //   the GRAIN LENS (`grainlens`: one grain, its window over the sample it reads at the pitch, the shape cells) with
  //   Size, Transpose, Detune under it; the GRAIN STREAM (`grainstream`: the grains over time, their overlap) with
  //   Density (Loop / Cloud: Classic spawns one grain per period), pitch and pan spray under it;
  //   the harmonic list (`sampleharm`: n/d chips, the data's `harmonics`).
  header("Granular", true);
  panel.elements.back().when = Visibility{r.tabs, {3.0}, {}, false};
  {
    const float t = y;
    const auto knobAt = [&](const char* param, const char* label, float x, float top, float w) {
      PanelElement e = knob(param, label, x, top);
      e.w = w;
      return e;
    };
    // Source.
    PanelElement src = text("Source \xC2\xB7 where the grains read (the region above)", 6, t, 200, 10, 6.0);
    panel.elements.push_back(std::move(src));
    panel.elements.push_back(knob("grainPosition", "Position", 6, t + 10));
    panel.elements.push_back(knob("scan", "Scan", 52, t + 10));
    panel.elements.push_back(knob("sprayTime", "\xC2\xB1 Time", 98, t + 10));
    const auto button = [&](Binding bind, const char* what, float x, float top, float w) {
      PanelElement on = element(id++, "toggle", x, top, w, 16, std::move(bind));
      on.setField(styleText("look", "button"));
      on.setField(styleText("text", what));
      return on;
    };
    panel.elements.push_back(button(controlBinding(r.engine, "freeze"), "Freeze", 150, t + 26, 44));
    panel.elements.push_back(knob("gain", "Gain", 288, t + 10));
    // The grain mode, the grains per voice, Harmonic grains.
    const float m = t + 70;
    const uint32_t gm = id++;
    PanelElement gr = element(id++, "number", 6, m, 62, 16, settingBinding(r.engine, "grains"));
    gr.setField(styleText("label", "-"));
    gr.setField(styleText("suffix", " grains"));
    gr.setField(styleNumber("size", 7.5));
    panel.elements.push_back(std::move(gr));
    panel.elements.push_back(button(settingBinding(r.engine, "harmonic"), "Harmonic", 72, m, 74));
    panel.elements.push_back(cells(gm, "granMode", "Classic|Loop|Cloud", 152, m, 182));
    // The lens and the stream, the knobs that shape each under it (each knob centred in a third of its picture).
    const float d = m + 20;
    panel.elements.push_back(element(id++, "grainlens", 6, d, 140, 96, dataBinding(r.engine)));
    panel.elements.push_back(element(id++, "grainstream", 152, d, 182, 96, dataBinding(r.engine)));
    const float k = d + 100;
    panel.elements.push_back(knobAt("grainSize", "Size", 6, k, 46));
    panel.elements.push_back(knobAt("transpose", "Transpose", 53, k, 46));
    panel.elements.push_back(knobAt("detune", "Detune", 100, k, 46));
    panel.elements.push_back(when(knobAt("density", "Density", 159, k, 46), gm, {1.0, 2.0}));
    panel.elements.push_back(knobAt("sprayPitch", "\xC2\xB1 Pitch", 220, k, 46));
    panel.elements.push_back(knobAt("sprayPan", "\xC2\xB1 Pan", 281, k, 46));
    panel.elements.push_back(element(id++, "sampleharm", 6, k + 60, 328, 24, dataBinding(r.engine)));
    y = k + 88.0f;
  }
  // The Envelope, the Filter and the LFO: their own panels; the Filter and LFO switches beside their headers.
  const auto embedded = [&](const char* title, DeviceId group, DeviceId onOff, float h = 140.0f) {
    const float head = y;
    header(title, false);
    if (onOff.valid()) {
      PanelElement on = element(id++, "toggle", kSamplerPanelW - 40, head + 1, 28, 12, activeBinding(onOff));
      on.setField(styleText("look", "button"));
      on.setField(styleText("text", "On"));
      panel.elements.push_back(std::move(on));
    }
    panel.elements.push_back(element(id++, "panel", 6, y, kSamplerPanelW - 12, h, panelBinding(group)));
    y += h + 4.0f;
  };
  embedded("Envelope", r.envelope.group, DeviceId{});
  // DS.1: the Pitch Envelope — its switch beside the header, its Amount (cents) left of its own panel.
  {
    const float head = y;
    header("Pitch Envelope", false);
    PanelElement on = element(id++, "toggle", kSamplerPanelW - 40, head + 1, 28, 12, activeBinding(r.pitchEnv.group));
    on.setField(styleText("look", "button"));
    on.setField(styleText("text", "On"));
    panel.elements.push_back(std::move(on));
    PanelElement amount = element(id++, "knob", 6, y + 40, 46, 56, controlBinding(r.pitchAmount, std::string(kValueParam)));
    amount.setField(styleText("label", "Amount"));
    panel.elements.push_back(std::move(amount));
    panel.elements.push_back(element(id++, "panel", 58, y, kSamplerPanelW - 64, 140, panelBinding(r.pitchEnv.group)));
    y += 144.0f;
  }
  embedded("Filter", r.filter, r.filter);
  embedded("LFO", r.lfo, r.lfo, std::round((kSamplerPanelW - 12.0f) * kLfoPanelH / kLfoPanelW));  // (LF.1: its aspect)
  panel.height = y;
  panel.elements[backAt].h = y - panel.elements[backAt].y;
  {
    auto g = std::make_shared<Device>(*out.devices.front());
    g->panel = std::make_shared<const Panel>(std::move(panel));
    out.devices.front() = std::move(g);
  }
  if (roles != nullptr) *roles = r;
  return stamped(std::move(out), ModuleKind::Sampler);
}

// ---- DR.1: the Drum Sampler (modules.h, drum_kit.h) -------------------------------------------------------------------

BlockSet drumSamplerBlocks(IdSource& ids, const DrumSamplerOptions& o, DrumSamplerRoles* roles) {
  DrumSamplerRoles r;
  r.group = o.id.valid() ? o.id : ids.device();
  BlockSet out;
  {
    auto g = std::make_shared<Device>(*makeInstrumentGroup(r.group));
    g->name = o.name.empty() ? std::string("Drum Sampler") : o.name;
    g->group = o.inGroup;
    out.devices.push_back(std::move(g));
  }
  auto link = [&](DeviceId from, std::string_view port, DeviceId to, std::string_view param, bool single = false) {
    Wire w;
    w.id = ids.wire();
    w.from = from;
    w.port = std::string(port);
    w.to = to;
    w.param = std::string(param);
    w.law = WireLaw::Raw;
    w.chain = true;
    w.single = single;
    out.wires.push_back(std::move(w));
  };
  std::array<DeviceId, 16> volume{}, pan{};
  for (uint32_t k = 0; k < 16; ++k) {
    BlockSet chain = chainBlocks(ids, r.group, "Pad " + std::to_string(k + 1), true);
    r.chains[k] = chain.devices.front()->id;
    if (o.machine) {  // DR.4: the Drum Machine's roles (drum_kit.h DrumRole: Kick 1, Snare 2, Hat 3, Open Hat 4, Ride 5,
                      // Bell 6, Tom 7, Perc 8, Shaker 9, Crash 10) and the hats' choke group
      constexpr uint8_t kRoles[16] = {1, 2, 3, 4, 7, 7, 7, 10, 5, 6, 8, 8, 9, 0, 0, 0};
      if (kRoles[k] != 0) {
        auto g = std::make_shared<Device>(*chain.devices.front());
        auto put = [&](std::string_view name, double v) {
          const auto at = std::lower_bound(g->settings.begin(), g->settings.end(), name,
                                           [](const DeviceValue& x, std::string_view n) { return x.name < n; });
          g->settings.insert(at, DeviceValue{std::string(name), v});
        };
        put(kDrumRoleSetting, static_cast<double>(kRoles[k]));
        if (kRoles[k] == 3 || kRoles[k] == 4) put(kChokeSetting, 1.0);  // (kHatChokeGroup)
        chain.devices.front() = std::move(g);
      }
    }
    DeviceId mixer;
    for (const DevicePtr& d : chain.devices) {
      const RackRole role = rackRole(*d);
      if (role == RackRole::Mixer) mixer = d->id;
      if (role == RackRole::Volume) volume[k] = d->id;
      if (role == RackRole::Pan) pan[k] = d->id;
    }
    SamplerOptions so;
    so.inGroup = r.chains[k];
    so.mode = static_cast<uint32_t>(meta::SamplerMode::OneShot);
    so.padKey = 36 + static_cast<int32_t>(k);  // drum_kit.h kDrumFirstKey
    SamplerRoles sr;
    BlockSet sampler = samplerBlocks(ids, so, &sr);
    r.samplers[k] = sr.group;
    r.engines[k] = sr.engine;
    for (DevicePtr& d : chain.devices) out.devices.push_back(std::move(d));
    for (Wire& w : chain.wires) out.wires.push_back(std::move(w));
    for (DevicePtr& d : sampler.devices) out.devices.push_back(std::move(d));
    for (Wire& w : sampler.wires) out.wires.push_back(std::move(w));
    // The pad's series: In → Sampler → (the voices summed here) → Mixer (→ Out: chainBlocks); and the rack: the group's
    // In feeds every chain, every chain sums into its Out.
    link(r.chains[k], kGroupInPort, sr.group, kMainPort);
    link(sr.group, kMainPort, mixer, kMainPort, true);
    link(r.group, kGroupInPort, r.chains[k], kMainPort);
    link(r.chains[k], kMainPort, r.group, kGroupOutPort);
  }
  std::sort(out.wires.begin(), out.wires.end(), [](const Wire& x, const Wire& y) { return x.id < y.id; });
  // The panel.
  Panel panel;
  panel.width = kDrumFaceW;
  panel.height = kDrumFaceH;
  uint32_t id = 1;
  r.pads = id++;
  r.role = id++;
  r.embed = id++;
  const float gridW = 4.0f * kDrumPadW + 3.0f * kDrumPadGap, gridH = 4.0f * kDrumPadH + 3.0f * kDrumPadGap;
  panel.elements.push_back(element(r.pads, std::string(kDrumPadsKind).c_str(), kDrumGridX, kDrumGridY, gridW, gridH, dataBinding(r.group)));
  const float rowA = kDrumGridY + gridH + 6.0f;  // the selected pad: its role and choke group
  {
    PanelElement role = element(r.role, std::string(kDrumRoleKind).c_str(), kDrumGridX, rowA, 92, 16, dataBinding(r.group));
    role.setField(styleNumber(std::string(kEmbedPickField), static_cast<double>(r.pads)));
    panel.elements.push_back(std::move(role));
  }
  const float rowB = rowA + 22.0f;  // its Sampler's face (the oval)
  {
    PanelElement face = element(r.embed, std::string(kEmbedKind).c_str(), (kDrumFaceW - kSamplerFaceW) * 0.5f, rowB, kSamplerFaceW,
                                kSamplerFaceH, panelBinding(r.samplers[0]));
    for (uint32_t k = 1; k < 16; ++k) face.bindings.push_back(panelBinding(r.samplers[k]));
    face.setField(styleText(std::string(kEmbedGrowField), "on"));  // DS.1: its chevron opens the full Sampler here
    face.setField(styleNumber(std::string(kEmbedPickField), static_cast<double>(r.pads)));
    panel.elements.push_back(std::move(face));
  }
  const float rowC = rowB + kSamplerFaceH + 6.0f;  // the chain's Volume and Pan
  for (uint32_t k = 0; k < 16; ++k) {
    const Visibility shown{r.pads, {static_cast<double>(k)}, {}, false};
    r.choke[k] = id++;
    PanelElement choke = element(r.choke[k], "number", kDrumGridX + 98, rowA, 86, 16, settingBinding(r.chains[k], std::string(kChokeSetting)));
    choke.setField(styleText("label", "-"));
    choke.setField(styleText("prefix", "Choke "));
    choke.setField(styleNumber("size", 7.5));
    choke.when = shown;
    panel.elements.push_back(std::move(choke));
    r.volume[k] = id++;
    PanelElement vol = element(r.volume[k], "knob", 44, rowC, 46, 56, controlBinding(volume[k], std::string(kValueParam)));
    vol.setField(styleText("label", "Volume"));
    vol.when = shown;
    panel.elements.push_back(std::move(vol));
    r.pan[k] = id++;
    PanelElement pn = element(r.pan[k], "knob", 106, rowC, 46, 56, controlBinding(pan[k], std::string(kValueParam)));
    pn.setField(styleText("label", "Pan"));
    pn.when = shown;
    panel.elements.push_back(std::move(pn));
  }
  r.pitch = id++;  // DS.4: the kit's Pitch from notes, under the Volume and Pan
  panel.elements.push_back(element(r.pitch, std::string(kDrumPitchKind).c_str(), kDrumGridX, rowC + 60.0f, gridW, 14, dataBinding(r.group)));
  {
    auto g = std::make_shared<Device>(*out.devices.front());
    g->panel = std::make_shared<const Panel>(std::move(panel));
    out.devices.front() = std::move(g);
  }
  if (roles != nullptr) *roles = r;
  return stamped(std::move(out), o.machine ? ModuleKind::DrumMachine : ModuleKind::DrumSampler);
}

// ---- FD.2: lane cables — Lanes, Merge, Unpack, Pack (modules.h "lane cables") -----------------------------------------

std::string_view laneModuleName(LaneModule m) noexcept {
  switch (m) {
    case LaneModule::Lanes: return "Lanes";
    case LaneModule::Merge: return "Merge";
    case LaneModule::Unpack: return "Unpack";
    case LaneModule::Pack: return "Pack";
    case LaneModule::None: break;
  }
  return {};
}

double laneMergeGain(uint32_t lanes, bool stereo) noexcept {
  return 1.0 / std::sqrt(std::max(1.0, static_cast<double>(lanes) * (stereo ? 1.0 : 0.5)));
}

namespace {

// SL.1: the (N, kind) a lane module is built for: an N the kind does not have is the default, 16 stereo lanes are 8.
LaneShape builtShape(uint32_t lanes, bool stereo) noexcept {
  if (!laneCountValid(lanes)) lanes = kDefaultLaneCount;
  if (stereo && lanes > kMaxStereoLaneCount) lanes = kMaxStereoLaneCount;
  return {static_cast<uint16_t>(lanes), stereo};
}

// `level` packed pairwise into one cable, in order (any number of them: an odd one out joins the next round).
Sig packed(Kit& k, std::vector<Sig> level) {
  std::vector<uint32_t> width(level.size(), 1);
  while (level.size() > 1) {
    std::vector<Sig> next;
    std::vector<uint32_t> wide;
    for (size_t i = 0; i < level.size(); i += 2) {
      const bool pair = i + 1 < level.size();
      wide.push_back(width[i] + (pair ? width[i + 1] : 0u));
      next.push_back(pair ? k.op("pack", std::to_string(wide.back()) + " lanes", {{"in0", level[i]}, {"in1", level[i + 1]}}) : level[i]);
    }
    level = std::move(next);
    width = std::move(wide);
  }
  return level.front();
}

// SL.1: a stereo Pack's lane block: the child group `id` of `module` named `name` — In's two channels packed (a mono
// input: both; a stereo one: its pair), so its output is exactly a stereo lane. Its face: a name plate.
void laneJackGroup(IdSource& ids, BlockSet& into, DeviceId id, DeviceId module, const std::string& name) {
  auto g = std::make_shared<Device>(*makeGroup(id));
  g->name = name;
  g->group = module;
  Panel p;
  p.width = 40.0f;
  p.height = 24.0f;
  p.elements.push_back(plate(p.width, p.height, 6.0));
  p.elements.push_back(styled(caption(2, 4, 6, 32, 12, name.c_str()), {styleText("align", "centre")}));
  g->panel = std::make_shared<const Panel>(std::move(p));
  into.devices.push_back(std::move(g));
  Kit k(ids, id);
  const DeviceId l = k.block("channel", "L", {{"x", k.in()}});
  const DeviceId r = k.block("channel", "R", {{"x", k.in()}});
  k.setting(r, "index", 1.0);
  k.out(k.op("pack", "stereo", {{"in0", Sig{l, "out"}}, {"in1", Sig{r, "out"}}}));
  for (DevicePtr& d : k.b.set.devices) into.devices.push_back(std::move(d));
  for (Wire& w : k.b.set.wires) into.wires.push_back(std::move(w));
}

}  // namespace

BlockSet laneModuleInside(IdSource& ids, LaneModule kind, DeviceId group, uint32_t lanes, std::span<const DeviceId> keep,
                          LaneModuleRoles* roles, bool stereo) {
  const LaneShape shape = builtShape(lanes, stereo);
  lanes = shape.lanes;
  const uint32_t width = shape.channels();  // (Lanes and Merge are the same circuit for both kinds, `width` channels wide)
  Kit k(ids, group);
  LaneModuleRoles r;
  r.group = group;
  auto channel = [&](std::string name, const Sig& x, uint32_t index) {
    const DeviceId c = k.block("channel", std::move(name), {{"x", x}});
    if (index != 0) k.setting(c, "index", static_cast<double>(index));
    return c;
  };
  auto out = [](DeviceId d) { return Sig{d, "out"}; };
  switch (kind) {
    case LaneModule::Lanes: {
      // L and R (a mono input: both), side by side, then doubled: L R L R … — L on the even lanes, R on the odd ones.
      // (SL.1: stereo lanes: the same layout — every lane is the pair.)
      const Sig l = out(channel("L", k.in(), 0)), rt = out(channel("R", k.in(), 1));
      if (!std::has_single_bit(width) || width < 2) {  // BR22.E: any N, lane by lane (lanes.h laneEar: an odd N has a middle lane)
        std::vector<Sig> lane;
        for (uint32_t i = 0; i < width; ++i) {
          const LaneEar ear = stereo ? static_cast<LaneEar>(i & 1u) : laneEar(lanes, i);
          lane.push_back(ear == LaneEar::Left ? l : ear == LaneEar::Right ? rt : k.op("lerp", "middle", {{"a", l}, {"b", rt}, {"t", k.k(0.5)}}));
        }
        k.out(packed(k, std::move(lane)));
        break;
      }
      Sig s = k.op("pack", stereo ? "1 lane" : "2 lanes", {{"in0", l}, {"in1", rt}});
      for (uint32_t n = 4; n <= width; n *= 2)
        s = k.op("pack", std::to_string(stereo ? n / 2 : n) + " lanes", {{"in0", s}, {"in1", s}});
      k.out(s);
      break;
    }
    case LaneModule::Merge: {
      // The even channels to L, the odd ones to R (mono lanes: the even and the odd lanes; SL.1 stereo lanes: every
      // lane's left and right).
      // BR22.E: the middle lane of an odd N goes to both, × 1 / √2 (its power as any other lane's); one lane alone × 1.
      Sig ear[2];
      bool any[2] = {false, false};
      auto sum = [&](uint32_t e, const Sig& c) {
        ear[e] = any[e] ? k.op("add", e != 0 ? "R +" : "L +", {{"a", ear[e]}, {"b", c}}) : c;
        any[e] = true;
      };
      for (uint32_t i = 0; i < width; ++i) {
        const Sig c = out(channel(stereo ? "lane " + std::to_string(i / 2 + 1) + (i & 1u ? " R" : " L") : "lane " + std::to_string(i + 1), k.in(), i));
        const LaneEar to = stereo ? static_cast<LaneEar>(i & 1u) : laneEar(lanes, i);
        if (to != LaneEar::Both) {
          sum(static_cast<uint32_t>(to), c);
          continue;
        }
        const Sig half = width > 1 ? k.op("mul", "middle", {{"a", c}, {"b", k.k(std::numbers::sqrt2 / 2.0)}}) : c;
        sum(0, half);
        sum(1, half);
      }
      if (width > 2) {  // (2 channels: × 1)
        const Sig g = k.k(laneMergeGain(lanes, stereo));
        ear[0] = k.op("mul", "L", {{"a", ear[0]}, {"b", g}});
        ear[1] = k.op("mul", "R", {{"a", ear[1]}, {"b", g}});
      }
      k.out(k.op("pack", "stereo", {{"in0", ear[0]}, {"in1", ear[1]}}));
      break;
    }
    case LaneModule::Unpack:
      for (uint32_t i = 0; i < lanes; ++i) {
        if (!stereo) {
          r.lane.push_back(i < keep.size() ? keep[i] : channel(std::to_string(i + 1), k.in(), i));
          continue;
        }
        // SL.1: a stereo lane's jack: the pack of its two channels (the picks are made again for a kept pack too).
        const LaneChannels ch = shape.of(i);
        const DeviceId pair = i < keep.size() ? keep[i] : k.b.atom("pack", std::to_string(i + 1));
        k.b.wire(channel(std::to_string(i + 1) + " L", k.in(), ch.first), "out", pair, "in0");
        k.b.wire(channel(std::to_string(i + 1) + " R", k.in(), ch.first + 1u), "out", pair, "in1");
        r.lane.push_back(pair);
      }
      break;
    case LaneModule::Pack: {
      // Each input's first channel (a stereo cable plugged in gives its left: the cable out is exactly N wide), packed
      // pairwise up to the one lane cable. SL.1 stereo lanes: each input's pair (laneJackGroup), 2N wide.
      std::vector<Sig> level;
      for (uint32_t i = 0; i < lanes; ++i) {
        if (stereo) {
          if (i < keep.size()) {
            r.lane.push_back(keep[i]);
          } else {
            r.lane.push_back(ids.device());
            laneJackGroup(ids, k.b.set, r.lane.back(), group, std::to_string(i + 1));
          }
          level.push_back(Sig{r.lane.back(), std::string(kMainPort)});
          continue;
        }
        r.lane.push_back(i < keep.size() ? keep[i] : k.b.atom("channel", std::to_string(i + 1)));
        level.push_back(out(r.lane.back()));
      }
      k.out(packed(k, std::move(level)));
      break;
    }
    case LaneModule::None: break;
  }
  BlockSet set;
  for (DevicePtr& d : k.b.set.devices) {
    // (inner: the module's own blocks — not what is inside a stereo Pack's lane groups)
    if (d->group == group && std::find(r.lane.begin(), r.lane.end(), d->id) == r.lane.end()) r.inner.push_back(d->id);
    set.devices.push_back(std::move(d));
  }
  set.wires = std::move(k.b.set.wires);
  std::sort(set.wires.begin(), set.wires.end(), [](const Wire& x, const Wire& y) { return x.id < y.id; });
  if (roles != nullptr) *roles = std::move(r);
  return set;
}

Panel laneModulePanel(LaneModule kind, DeviceId group, uint32_t lanes, std::span<const DeviceId> laneBlocks, bool stereo) {
  const bool jacks = kind == LaneModule::Unpack || kind == LaneModule::Pack;
  Panel p;
  auto chip = [&](float x, float y, float w) {
    return element(kLaneChipElement, "lanecount", x, y, w, 14, settingBinding(group, std::string(kLaneCountSetting)));
  };
  const std::string name(laneModuleName(kind));
  if (!jacks) {
    p.width = 120.0f;
    p.height = 46.0f;
    p.elements.push_back(plate(p.width, p.height, 8.0));
    // SL.2: the Stereo | Mono cells beside the name (the Matrix's, matrixPanel), the N chip under both.
    p.elements.push_back(caption(2, 10, 7, 40, 12, name.c_str()));
    p.elements.push_back(element(kLaneStereoElement, "lanestereo", 52, 5, 58, 14, settingBinding(group, std::string(kLaneStereoSetting))));
    p.elements.push_back(chip(10, 25, 100));
    return p;
  }
  constexpr float kPitch = 17.0f, kRow = 24.0f;
  constexpr uint32_t kPerRow = 8;
  const uint32_t rows = (std::max(lanes, 1u) + kPerRow - 1) / kPerRow;
  p.width = 16.0f + kPitch * kPerRow;
  p.height = 30.0f + kRow * static_cast<float>(rows);
  p.elements.push_back(plate(p.width, p.height, 8.0));
  // The main jack (Unpack: the lane cable in, top left; Pack: the lane cable out, top right), the name, the chip.
  const bool unpack = kind == LaneModule::Unpack;
  const float jackX = unpack ? 8.0f : p.width - 18.0f;
  p.elements.push_back(element(4, "jack", jackX, 7, 10, 10, unpack ? inputBinding(group) : signalBinding(group, "y")));
  p.elements.push_back(caption(2, unpack ? 22.0f : 8.0f, 6, 44, 12, name.c_str()));
  p.elements.push_back(chip(unpack ? p.width - 8.0f - 76.0f : 54.0f, 5, 76));
  for (uint32_t i = 0; i < lanes && i < laneBlocks.size(); ++i) {
    const float cx = 8.0f + kPitch * (static_cast<float>(i % kPerRow) + 0.5f);
    const float cy = 36.0f + kRow * static_cast<float>(i / kPerRow);
    p.elements.push_back(element(kLaneJackBase + i, "jack", cx - 5, cy - 5, 10, 10,
                                 unpack   ? signalBinding(laneBlocks[i], "out")
                                 : stereo ? inputBinding(laneBlocks[i])  // SL.1: the lane group's main input
                                          : inputBinding(laneBlocks[i], "x")));
    p.elements.push_back(
        styled(caption(kLaneJackBase + kMaxLaneCount + i, cx - 8, cy + 6, 16, 9, std::to_string(i + 1).c_str()), {styleText("align", "centre")}));
  }
  return p;
}

BlockSet laneModuleBlocks(IdSource& ids, LaneModule kind, const LaneModuleOptions& o, LaneModuleRoles* roles) {
  const uint32_t lanes = builtShape(o.lanes, o.stereo).lanes;
  const DeviceId group = o.id.valid() ? o.id : ids.device();
  LaneModuleRoles r;
  BlockSet inside = laneModuleInside(ids, kind, group, lanes, {}, &r, o.stereo);
  DevicePtr g = groupDevice(group, o.inGroup, o.name.empty() ? std::string(laneModuleName(kind)) : o.name, o.active,
                            laneModulePanel(kind, group, lanes, r.lane, o.stereo));
  auto gd = std::make_shared<Device>(*g);
  gd->settings.push_back(DeviceValue{std::string(kLaneModuleSetting), static_cast<double>(kind)});
  gd->settings.push_back(DeviceValue{std::string(kLaneCountSetting), static_cast<double>(lanes)});
  if (o.stereo) gd->settings.push_back(DeviceValue{std::string(kLaneStereoSetting), 1.0});  // SL.1 (none: mono lanes)
  std::sort(gd->settings.begin(), gd->settings.end(), [](const DeviceValue& x, const DeviceValue& y) { return x.name < y.name; });
  BlockSet out;
  out.devices.push_back(std::move(gd));
  for (DevicePtr& d : inside.devices) out.devices.push_back(std::move(d));
  out.wires = std::move(inside.wires);
  if (roles != nullptr) *roles = std::move(r);
  return stamped(std::move(out), laneModuleKind(kind));
}

std::optional<LaneModuleInfo> laneModuleInfo(const Project& p, DeviceId group) {
  const DeviceLoc loc = findDevice(p, group);
  if (loc.device == nullptr || !isGroupDevice(*loc.device)) return std::nullopt;
  const DeviceValue* kind = loc.device->setting(kLaneModuleSetting);
  const DeviceValue* count = loc.device->setting(kLaneCountSetting);
  if (kind == nullptr || count == nullptr || !(kind->value >= 1.0 && kind->value <= 4.0) || kind->value != std::floor(kind->value))
    return std::nullopt;
  LaneModuleInfo info;
  info.kind = static_cast<LaneModule>(static_cast<uint8_t>(kind->value));
  info.lanes = count->value >= 1.0 && count->value <= kMaxLaneCount ? static_cast<uint32_t>(count->value) : 0u;
  info.stereo = laneStereoOf(*loc.device);
  info.roles.group = group;
  const std::vector<const Device*> members = groupMembers(loc.track->devices, group);
  auto member = [&](DeviceId d) {
    return std::any_of(members.begin(), members.end(), [&](const Device* m) { return m->id == d; });
  };
  // The lane blocks: what the panel's lane jacks name, lane 0 first, up to the first lane without one.
  if (loc.device->hasPanel() && (info.kind == LaneModule::Unpack || info.kind == LaneModule::Pack))
    for (uint32_t i = 0; i < kMaxLaneCount; ++i) {
      const PanelElement* jack = nullptr;
      for (const PanelElement& e : loc.device->panel->elements)
        if (e.id == kLaneJackBase + i && e.kind == "jack") jack = &e;
      const Binding* b = jack != nullptr ? jack->binding(0) : nullptr;
      if (b == nullptr || !member(b->device) ||
          std::find(info.roles.lane.begin(), info.roles.lane.end(), b->device) != info.roles.lane.end())
        break;
      info.roles.lane.push_back(b->device);
    }
  for (const Device* m : members)
    if (std::find(info.roles.lane.begin(), info.roles.lane.end(), m->id) == info.roles.lane.end()) info.roles.inner.push_back(m->id);
  return info;
}

// ---- FD.3: Spread (modules.h "Spread") ----------------------------------------------------------------------------------

namespace {

// tools/fixtures/spread_scatter.mjs (the rule: modules.h "Scatter"; tests/document/test_spread.cpp checks it).
// The counts N = 1 … 16 one after another: N's lanes start at N (N − 1) / 2.
constexpr float kScatter[] = {
    // 1
    0.500000000f,
    // 2
    0.250000000f, 0.597213566f,
    // 3
    0.166666672f, 0.398142397f, 0.731475711f,
    // 4
    0.125000000f, 0.298606783f, 0.548606813f, 0.922213614f,
    // 5
    0.100000001f, 0.238885432f, 0.438885450f, 0.638885438f, 0.838885427f,
    // 6
    0.0833333358f, 0.199071199f, 0.365737855f, 0.532404542f, 0.699071169f, 0.865737855f,
    // 7
    0.0714285746f, 0.170632452f, 0.313489586f, 0.456346750f, 0.599203885f, 0.742061019f, 0.884918153f,
    // 8
    0.0625000000f, 0.211106792f, 0.274303406f, 0.399303406f, 0.586106777f, 0.649303377f, 0.774303377f, 0.899303377f,
    // 9
    0.0555555560f, 0.132714137f, 0.298761606f, 0.354936361f, 0.541967630f, 0.653078735f, 0.743206024f, 0.854317129f, 0.973443389f,
    // 10
    0.0500000007f, 0.119442716f, 0.219442725f, 0.319442719f, 0.419442713f, 0.519442737f, 0.619442701f, 0.719442725f, 0.819442689f, 0.919442713f,
    // 11
    0.0454545468f, 0.153532222f, 0.199493378f, 0.290402472f, 0.381311566f, 0.472220659f, 0.563129723f, 0.654038846f, 0.744947910f, 0.835857034f, 0.926766098f,
    // 12
    0.0416666679f, 0.0995355994f, 0.182868928f, 0.307404518f, 0.349535584f, 0.474071205f, 0.522213578f, 0.640737891f, 0.682868958f, 0.772213578f, 0.849535584f, 0.989809036f,
    // 13
    0.0384615399f, 0.0918790177f, 0.168802097f, 0.283758044f, 0.322648257f, 0.399571329f, 0.500000000f, 0.553417504f, 0.630340576f, 0.707263649f, 0.807692289f, 0.861109793f, 0.961538434f,
    // 14
    0.0357142873f, 0.0853162259f, 0.192061022f, 0.263489604f, 0.299601942f, 0.406346738f, 0.477775306f, 0.513887644f, 0.585316241f, 0.661897361f, 0.728173375f, 0.821428597f, 0.898009717f, 0.944427192f,
    // 15
    0.0333333351f, 0.0796284825f, 0.146295145f, 0.258513927f, 0.279628485f, 0.346295148f, 0.417770863f, 0.479628474f, 0.546295166f, 0.650732696f, 0.679628491f, 0.768503547f, 0.825552106f, 0.879628479f, 0.991847277f,
    // 16
    0.0312500000f, 0.0746516958f, 0.137151703f, 0.199651703f, 0.281250000f, 0.324651688f, 0.410758495f, 0.449651688f, 0.512151718f, 0.574651718f, 0.641660213f, 0.699651718f, 0.797561884f, 0.860061884f, 0.887151718f, 0.973258495f};
static_assert(std::size(kScatter) == kMaxLaneCount * (kMaxLaneCount + 1) / 2);

// splitmix64's finaliser: a well-mixed 64-bit hash of x.
constexpr uint64_t mix64(uint64_t x) noexcept {
  x += 0x9E3779B97F4A7C15ull;
  x = (x ^ (x >> 30)) * 0xBF58476D1CE4E5B9ull;
  x = (x ^ (x >> 27)) * 0x94D2BB111EB27EB5ull;
  return x ^ (x >> 31);
}

double spreadSetting(const Device& d, std::string_view name, double def) noexcept {
  const DeviceValue* v = d.setting(name);
  return v != nullptr ? v->value : def;
}

}  // namespace

std::string_view spreadShapeName(SpreadShape s) noexcept {
  switch (s) {
    case SpreadShape::Even: return "Even";
    case SpreadShape::Random: return "Random";
    case SpreadShape::Scatter: return "Scatter";
  }
  return {};
}

float spreadFraction(SpreadShape shape, uint32_t lanes, uint32_t seed, uint32_t i) noexcept {
  if (!laneCountValid(lanes) || i >= lanes) return 0.0f;
  switch (shape) {
    case SpreadShape::Even: return lanes == 1 ? 0.5f : static_cast<float>(static_cast<double>(i) / static_cast<double>(lanes - 1));
    case SpreadShape::Random:
      // 24 bits of a hash of (seed, lane): k / 2^24, exact in a float, in [0, 1).
      return static_cast<float>(mix64((static_cast<uint64_t>(seed) << 32) | i) >> 40) * (1.0f / 16777216.0f);
    case SpreadShape::Scatter:
      return kScatter[lanes * (lanes - 1) / 2 + i];
  }
  return 0.0f;
}

std::vector<float> spreadFractions(SpreadShape shape, uint32_t lanes, uint32_t seed) {
  std::vector<float> t;
  if (!laneCountValid(lanes)) return t;
  t.reserve(lanes);
  for (uint32_t i = 0; i < lanes; ++i) t.push_back(spreadFraction(shape, lanes, seed, i));
  return t;
}

SpreadRole spreadRole(const Device& d) noexcept {
  const double v = settingOf(d, kSpreadRoleSetting);
  return v == 1.0 ? SpreadRole::Min : v == 2.0 ? SpreadRole::Max : SpreadRole::None;
}

BlockSet spreadInside(IdSource& ids, DeviceId group, DeviceId min, DeviceId max, SpreadShape shape, uint32_t lanes, uint32_t seed,
                      SpreadRoles* roles, bool stereo) {
  const LaneShape built = builtShape(lanes, stereo);
  lanes = built.lanes;
  Kit k(ids, group);
  // The t_i (literals: an undriven constant lowers as its value), packed pairwise into the one lane cable. SL.1: a
  // stereo lane's value on each of its channels.
  std::vector<Sig> level;
  for (const float t : spreadFractions(shape, lanes, seed))
    for (uint32_t c = 0; c < built.perLane(); ++c) level.push_back(k.k(static_cast<double>(t)));
  // value_i = Min + (Max − Min) · t_i: one lerp (graph/value_range.h: over a constant t in [0, 1] the hull of its ends).
  const std::string y(kValueOutput);
  const Sig out = k.op("lerp", "min .. max", {{"a", Sig{min, y}}, {"b", Sig{max, y}}, {"t", packed(k, std::move(level))}});
  k.out(out);
  SpreadRoles r;
  r.group = group, r.min = min, r.max = max, r.lerp = out.dev;
  BlockSet set;
  for (DevicePtr& d : k.b.set.devices) {
    r.inner.push_back(d->id);
    set.devices.push_back(std::move(d));
  }
  set.wires = std::move(k.b.set.wires);
  std::sort(set.wires.begin(), set.wires.end(), [](const Wire& a, const Wire& b) { return a.id < b.id; });
  if (roles != nullptr) *roles = std::move(r);
  return set;
}

Panel spreadPanel(DeviceId group, DeviceId min, DeviceId max) {
  Panel p;
  p.width = 168.0f;
  p.height = 66.0f;
  p.elements.push_back(plate(p.width, p.height, 8.0));
  p.elements.push_back(caption(2, 10, 6, 60, 12, "Spread"));
  p.elements.push_back(element(kLaneChipElement, "lanecount", p.width - 8.0f - 76.0f, 5, 76, 14,
                               settingBinding(group, std::string(kLaneCountSetting))));
  // The line: Min and Max (its handles), and the group's shape setting (what it reads the ticks by).
  PanelElement line = element(kSpreadLineElement, "spread", 8, 22, p.width - 16.0f, 24, controlBinding(min, std::string(kValueParam)));
  line.bindings.push_back(controlBinding(max, std::string(kValueParam)));
  line.bindings.push_back(settingBinding(group, std::string(kSpreadShapeSetting)));
  p.elements.push_back(std::move(line));
  p.elements.push_back(element(kSpreadShapeElement, "spreadshape", 8, 48, p.width - 16.0f, 13,
                               settingBinding(group, std::string(kSpreadShapeSetting))));
  return p;
}

BlockSet spreadBlocks(IdSource& ids, const SpreadOptions& o, SpreadRoles* roles) {
  const uint32_t lanes = builtShape(o.lanes, o.stereo).lanes;
  const uint32_t seed = std::min(o.seed, kSpreadMaxSeed);
  const DeviceId group = o.id.valid() ? o.id : ids.device();
  Kit k(ids, group);
  const dsp::Curve unit = linear(0.0, 1.0);
  const Sig min = k.val("Min", o.minCurve ? *o.minCurve : unit, o.min);
  const Sig max = k.val("Max", o.maxCurve ? *o.maxCurve : unit, o.max);
  addRole(k, min, kSpreadRoleSetting, static_cast<double>(SpreadRole::Min));
  addRole(k, max, kSpreadRoleSetting, static_cast<double>(SpreadRole::Max));
  addRole(k, min, kValueRangedSetting, 1.0);
  addRole(k, max, kValueRangedSetting, 1.0);
  SpreadRoles r;
  BlockSet inside = spreadInside(ids, group, min.dev, max.dev, o.shape, lanes, seed, &r, o.stereo);
  DevicePtr g = groupDevice(group, o.inGroup, o.name.empty() ? std::string("Spread") : o.name, o.active, spreadPanel(group, min.dev, max.dev));
  auto gd = std::make_shared<Device>(*g);
  gd->settings.push_back(DeviceValue{std::string(kLaneCountSetting), static_cast<double>(lanes)});
  if (o.stereo) gd->settings.push_back(DeviceValue{std::string(kLaneStereoSetting), 1.0});  // SL.1
  gd->settings.push_back(DeviceValue{std::string(kSpreadShapeSetting), static_cast<double>(o.shape)});
  gd->settings.push_back(DeviceValue{std::string(kSpreadSeedSetting), static_cast<double>(seed)});
  std::sort(gd->settings.begin(), gd->settings.end(), [](const DeviceValue& x, const DeviceValue& y) { return x.name < y.name; });
  BlockSet out;
  out.devices.push_back(std::move(gd));
  for (DevicePtr& d : k.b.set.devices) out.devices.push_back(std::move(d));  // Min, Max
  for (DevicePtr& d : inside.devices) out.devices.push_back(std::move(d));
  out.wires = std::move(inside.wires);
  if (roles != nullptr) *roles = std::move(r);
  return stamped(std::move(out), ModuleKind::Spread);
}

std::optional<SpreadInfo> spreadInfo(const Project& p, DeviceId group) {
  const DeviceLoc loc = findDevice(p, group);
  if (loc.device == nullptr || !isGroupDevice(*loc.device)) return std::nullopt;
  const DeviceValue* shape = loc.device->setting(kSpreadShapeSetting);
  if (shape == nullptr || !(shape->value >= 0.0 && shape->value <= 2.0) || shape->value != std::floor(shape->value)) return std::nullopt;
  SpreadInfo info;
  info.shape = static_cast<SpreadShape>(static_cast<uint8_t>(shape->value));
  const double lanes = spreadSetting(*loc.device, kLaneCountSetting, 0.0), seed = spreadSetting(*loc.device, kSpreadSeedSetting, 0.0);
  info.lanes = lanes >= 1.0 && lanes <= kMaxLaneCount ? static_cast<uint32_t>(lanes) : 0u;
  info.seed = seed >= 0.0 && seed <= kSpreadMaxSeed ? static_cast<uint32_t>(seed) : 0u;
  info.stereo = laneStereoOf(*loc.device);
  info.roles.group = group;
  for (const Device* m : groupMembers(loc.track->devices, group)) {
    if (m->group != group) continue;  // (direct members only)
    const SpreadRole role = isValueDevice(*m) ? spreadRole(*m) : SpreadRole::None;
    if (role == SpreadRole::Min && !info.roles.min.valid()) {
      info.roles.min = m->id;
    } else if (role == SpreadRole::Max && !info.roles.max.valid()) {
      info.roles.max = m->id;
    } else {
      info.roles.inner.push_back(m->id);
      if (isAtomDevice(*m) && atomDeviceName(*m) == "lerp") info.roles.lerp = m->id;
    }
  }
  if (!info.roles.min.valid() || !info.roles.max.valid()) return std::nullopt;
  return info;
}

// ---- FD.4: the Matrix (modules.h "the Matrix"; docs/plans/FD.md "FD.4") ------------------------------------------------

namespace {

constexpr double kQuarterTurn = std::numbers::pi / 4.0;  // Mix 1: 45°

uint64_t matrixHash(uint64_t x) noexcept {  // splitmatrixHash's finaliser
  x += 0x9E3779B97F4A7C15ull;
  x = (x ^ (x >> 30)) * 0xBF58476D1CE4E5B9ull;
  x = (x ^ (x >> 27)) * 0x94D049BB133111EBull;
  return x ^ (x >> 31);
}

// A block set's devices and wires moved out of a Kit (no group device), wires in id order.
BlockSet insideOf(Kit& k) {
  BlockSet set;
  for (DevicePtr& d : k.b.set.devices) set.devices.push_back(std::move(d));
  set.wires = std::move(k.b.set.wires);
  std::sort(set.wires.begin(), set.wires.end(), [](const Wire& x, const Wire& y) { return x.id < y.id; });
  return set;
}

const char* matrixStageName(MatrixRole role) noexcept {
  return role == MatrixRole::MixStage ? "Mix" : role == MatrixRole::DelayStage ? "Delays" : "Guard";
}

}  // namespace

MatrixRole matrixRole(const Device& d) noexcept {
  const DeviceValue* v = d.setting(kMatrixRoleSetting);
  if (v == nullptr || v->value < 1.0 || v->value > 6.0 || v->value != std::floor(v->value)) return MatrixRole::None;
  return static_cast<MatrixRole>(static_cast<uint8_t>(v->value));
}

double matrixStageTime(uint32_t lanes, uint32_t stage, uint32_t lane) noexcept {
  if (!laneCountValid(lanes) || lane >= lanes) return 1.0;
  // BR.AC: the span over one of the first N divisors (1, 2, 3, 5, 7 …): cell N − 1 → / 1 (the span itself), cell 0 →
  // / the N-th (the shortest), so the times rise with the cell as the (cell + 1)-sample term does.
  return 1.0 / static_cast<double>(kMatrixDivisors[lanes - 1 - matrixStageCell(lanes, stage, lane)]);
}

uint32_t matrixStageCell(uint32_t lanes, uint32_t stage, uint32_t lane) noexcept {
  if (!laneCountValid(lanes) || lane >= lanes) return 0;
  // The stage's permutation of the cells (Fisher–Yates on the hash stream of (N, stage)): the same in every project.
  uint32_t cell[kMaxLaneCount];
  for (uint32_t i = 0; i < lanes; ++i) cell[i] = i;
  uint64_t s = matrixHash((static_cast<uint64_t>(lanes) << 32) | stage);
  for (uint32_t i = lanes - 1; i > 0; --i) {
    s = matrixHash(s);
    std::swap(cell[i], cell[s % (i + 1)]);
  }
  return cell[lane];
}

namespace {
// The turns and partners of a power of two of lanes (modules_lanes.h matrixButterflies says what they give).
bool coreTurnsBack(uint32_t lanes, uint32_t span, uint32_t i) noexcept {
  if (lanes < 4) return false;
  if (lanes == 4) return span == 2 && (i & 1u) == 0;  // (its last level pairs (0, 3) and (1, 2): corePartner)
  // 8 and 16 lanes: the first level turns back where bit 1 of the lane is set, the middle ones where its top bit
  // (N / 2) is set, the last one (span N / 2) where bit 1 is clear.
  if (span == 1) return (i & 2u) != 0;
  if (span * 2 < lanes) return (i & (lanes >> 1)) != 0;
  return (i & 2u) == 0;
}
uint32_t corePartner(uint32_t lanes, uint32_t span, uint32_t i) noexcept {
  return lanes == 4 && span == 2 ? 3 - i : i + span;  // 4 lanes, the last level: (0, 3) and (1, 2)
}
}  // namespace

MatrixButterflies matrixButterflies(uint32_t lanes) noexcept {
  MatrixButterflies out;
  if (!laneCountValid(lanes)) return out;
  // The lanes in the order the pattern counts them: an odd N's middle lane last, so the others alternate L R L R.
  const uint32_t core = std::bit_floor(lanes), extra = lanes - core, mid = lanes % 2 != 0 ? lanes / 2 : lanes;
  auto lane = [&](uint32_t k) { return static_cast<uint8_t>(k == lanes - 1 && mid < lanes ? mid : k < mid ? k : k + 1); };
  auto turn = [&](uint32_t a, uint32_t b, bool back) { out.list[out.count++] = {lane(a), lane(b), back}; };
  for (uint32_t i = 0; i < extra; ++i) turn(i, core + i, false);
  for (uint32_t span = 1; span < core; span *= 2)
    for (uint32_t i = 0; i < core; ++i)
      if ((i & span) == 0) turn(i, corePartner(core, span, i), coreTurnsBack(core, span, i));
  for (uint32_t i = 0; i < extra; ++i) turn(i, core + i, true);
  return out;
}

std::vector<double> matrixMixReference(uint32_t lanes, double mix) {
  if (!laneCountValid(lanes)) lanes = kDefaultLaneCount;
  std::vector<double> m(static_cast<size_t>(lanes) * lanes, 0.0);
  matrixMixWeights(lanes, mix, m);
  return m;
}

void matrixMixWeights(uint32_t lanes, double mix, std::span<double> out) noexcept {  // RT-safe
  if (!laneCountValid(lanes) || out.size() < static_cast<size_t>(lanes) * lanes) return;
  const double s = std::sin(mix * kQuarterTurn), c = std::sqrt(std::max(1.0 - s * s, 0.0));
  double* m = out.data();
  std::fill(m, m + static_cast<size_t>(lanes) * lanes, 0.0);
  for (uint32_t i = 0; i < lanes; ++i) m[static_cast<size_t>(i) * lanes + i] = 1.0;
  for (const MatrixButterfly& f : matrixButterflies(lanes)) {
    const double t = f.back ? -s : s;
    double* a = &m[static_cast<size_t>(f.a) * lanes];
    double* b = &m[static_cast<size_t>(f.b) * lanes];
    for (uint32_t j = 0; j < lanes; ++j) {
      const double x = a[j], y = b[j];
      a[j] = c * x - t * y;
      b[j] = t * x + c * y;
    }
  }
}

DevicePtr matrixStageGroup(DeviceId id, DeviceId matrix, MatrixRole role, uint32_t stage) {
  auto g = std::make_shared<Device>(*makeGroup(id));
  g->name = role == MatrixRole::GuardStage ? std::string("Guard") : std::string(matrixStageName(role)) + " " + std::to_string(stage);
  g->group = matrix;
  // A name plate, so that the opened Matrix shows its stages as closed blocks (a group without a panel is drawn opened:
  // 2·N·log2 N atoms per Mix).
  Panel p;
  p.width = 84.0f;
  p.height = 28.0f;
  p.elements.push_back(plate(p.width, p.height, 6.0));
  p.elements.push_back(styled(caption(2, 6, 8, 72, 12, g->name.c_str()), {styleText("align", "centre")}));
  g->panel = std::make_shared<const Panel>(std::move(p));
  g->settings.push_back(DeviceValue{std::string(kMatrixRoleSetting), static_cast<double>(role)});
  if (role != MatrixRole::GuardStage) g->settings.push_back(DeviceValue{std::string(kMatrixStageSetting), static_cast<double>(stage)});
  std::sort(g->settings.begin(), g->settings.end(), [](const DeviceValue& x, const DeviceValue& y) { return x.name < y.name; });
  return g;
}

BlockSet matrixMixInside(IdSource& ids, DeviceId stageGroup, uint32_t lanes, DeviceId mix, bool stereo) {
  const LaneShape shape = builtShape(lanes, stereo);
  lanes = shape.lanes;
  Kit k(ids, stageGroup);
  // The rotation, once for every butterfly of the stage: s = sin(Mix · 45°), c = √(max(1 − s², 0)) (c² + s² = 1 whatever
  // the sine's last bits; the max keeps a sine one ulp above 1 from a NaN), −s for the fused subtraction.
  const Sig theta = k.op("mul", "angle = Mix · 45°", {{"a", Sig{mix, std::string(kValueOutput)}}, {"b", k.k(kQuarterTurn)}});
  const Sig s = k.op("sin", "s", {{"x", theta}});
  const Sig ns = k.op("neg", "-s", {{"x", s}});
  const Sig c = k.op("sqrt", "c", {{"x", k.op("max", ">= 0", {{"a", k.op("muladd", "1 - s²", {{"a", ns}, {"b", s}, {"c", k.k(1.0)}})},
                                                             {"b", k.k(0.0)}})}});
  // x: the cable's channels (SL.1 stereo lanes: lane i's L and R side by side — LaneShape::of).
  std::vector<Sig> x;
  for (uint32_t i = 0; i < shape.channels(); ++i) {
    const DeviceId ch = k.block("channel", stereo ? "lane " + std::to_string(i / 2 + 1) + (i & 1u ? " R" : " L") : "lane " + std::to_string(i + 1),
                                {{"x", k.in()}});
    if (i != 0) k.setting(ch, "index", static_cast<double>(i));
    x.push_back(Sig{ch, "out"});
  }
  // The butterflies (matrixButterflies): a' = c·a − s·b, b' = s·a + c·b — or turned back (BR.N / BR.T: so that equal
  // lanes are not gathered into one and a stereo pair stays the right way round), a' = c·a + s·b, b' = c·b − s·a.
  for (const MatrixButterfly& f : matrixButterflies(lanes)) {
    // SL.1: the lanes' butterfly on each of their channels (mono lanes: the one; stereo: L with L, R with R).
    for (uint32_t ch = 0; ch < shape.perLane(); ++ch) {
      const uint32_t ia = shape.of(f.a).first + ch, ib = shape.of(f.b).first + ch;
      const Sig a = x[ia], b = x[ib];
      const std::string pair = std::to_string(f.a + 1) + "·" + std::to_string(f.b + 1) + (stereo ? (ch == 0 ? " L" : " R") : "");
      x[ia] = k.op("muladd", pair + " a", {{"a", f.back ? s : ns}, {"b", b}, {"c", k.op("mul", "c·a", {{"a", c}, {"b", a}})}});
      x[ib] = k.op("muladd", pair + " b", {{"a", f.back ? ns : s}, {"b", a}, {"c", k.op("mul", "c·b", {{"a", c}, {"b", b}})}});
    }
  }
  k.out(packed(k, std::move(x)));
  return insideOf(k);
}

BlockSet matrixDelayInside(IdSource& ids, DeviceId stageGroup, uint32_t lanes, uint32_t stage, DeviceId smear, bool stereo) {
  const LaneShape shape = builtShape(lanes, stereo);
  lanes = shape.lanes;
  stage = std::clamp<uint32_t>(stage, 1, kMaxMatrixStages - 1);
  Kit k(ids, stageGroup);
  // The lanes' fractions of the span (constants: literals), packed; × the span Smear · 2^(stage − 1).
  // FD.6: plus (cell + 1) SAMPLES per lane (the lane's cell of the span, matrixStageCell: constants over `sr`, folded),
  // read at whole samples (`delay_whole`): the lanes' rounded times rise by at least one sample from cell to cell, so
  // they are ≥ 1 sample and distinct at every Smear and sample rate, down to Smear 0 (1, 2, … N samples).
  std::vector<Sig> level, cells;
  auto constant = [&](const char* format, double v) {
    char label[32];
    std::snprintf(label, sizeof label, format, v);
    return Sig{k.b.value(label, dsp::curvePreset(dsp::CurvePreset::Linear, v, v), 1.0), std::string(kValueOutput)};
  };
  // (SL.1: a stereo lane's time and cell on both of its channels: its L and R are delayed alike.)
  for (uint32_t i = 0; i < lanes; ++i)
    for (uint32_t ch = 0; ch < shape.perLane(); ++ch) {
      level.push_back(constant("%.4f", matrixStageTime(lanes, stage, i)));  // (BR.AC: 1 / a divisor)
      cells.push_back(constant("%.0f", static_cast<double>(matrixStageCell(lanes, stage, i) + 1)));
    }
  const double scale = static_cast<double>(1u << (stage - 1));
  Sig span{smear, std::string(kValueOutput)};
  if (stage > 1) span = k.op("mul", "span = Smear · " + std::to_string(1u << (stage - 1)), {{"a", span}, {"b", k.k(scale)}});
  const Sig offset = k.op("div", "samples", {{"a", packed(k, std::move(cells))}, {"b", Sig{k.b.atom("sr", "sample rate"), "out"}}});
  const Sig time = k.op("muladd", "times", {{"a", packed(k, std::move(level))}, {"b", span}, {"c", offset}});
  const DeviceId d = k.block("delay_whole", "delays", {{"x", k.in()}, {"time", time}});
  k.setting(d, "max", kMatrixSmearMaxSeconds * scale + kMatrixStageSlackSeconds);
  k.out(Sig{d, "out"});
  return insideOf(k);
}

BlockSet matrixGuardInside(IdSource& ids, DeviceId stageGroup, bool on, DeviceId* guardSwitch) {
  Kit k(ids, stageGroup);
  const Sig sw{k.b.value("Guard", stepped(2.0), on ? 1.0 : 0.0), std::string(kValueOutput)};
  k.setting(sw.dev, std::string(kMatrixRoleSetting), static_cast<double>(MatrixRole::Guard));
  // A mux on the literal switch (lower.h "Structural value blocks"): off, the cable passes and nothing is scheduled.
  k.out(k.op("mux", "Guard on", {{"index", sw}, {"in0", k.in()}, {"in1", softClip(k, k.in())}}));
  if (guardSwitch != nullptr) *guardSwitch = sw.dev;
  return insideOf(k);
}

Panel matrixPanel(const MatrixRoles& r) {
  Panel p;
  p.width = 176.0f;
  p.height = 90.0f;
  p.elements.push_back(plate(p.width, p.height, 8.0));
  p.elements.push_back(caption(2, 10, 7, 60, 12, "Matrix"));
  // SL.1: the N chip (lanes) and the Stereo | Mono cells share the top row.
  p.elements.push_back(element(kLaneChipElement, "lanecount", 46, 5, 58, 14, settingBinding(r.group, std::string(kLaneCountSetting))));
  p.elements.push_back(element(kLaneStereoElement, "lanestereo", 108, 5, 60, 14, settingBinding(r.group, std::string(kLaneStereoSetting))));
  const std::string y(kValueOutput);
  p.elements.push_back(control(4, "knob", 8, 26, 52, 58, Sig{r.mix, y}));
  p.elements.push_back(shownWhen(control(5, "knob", 62, 26, 52, 58, Sig{r.smear, y}), kMatrixStagesElement, {2.0, 3.0, 4.0}));
  PanelElement cap = caption(6, 120, 26, 48, 10, "Stages");
  cap.setField(styleNumber("size", 7.5));
  p.elements.push_back(std::move(cap));
  p.elements.push_back(element(kMatrixStagesElement, "stagecount", 120, 38, 48, 14, settingBinding(r.group, std::string(kMatrixStagesSetting))));
  p.elements.push_back(button(control(8, "toggle", 120, 62, 48, 16, Sig{r.guard, y}), "Guard"));
  // LV.2: the routing chevron under Guard; its section (everything below the closed face) is the routing view. Fit: the
  // closed face is 176 × kMatrixFaceH as before, open it grows by kMatrixRouteH (the plate spans both).
  p.height = kMatrixFaceH + kMatrixRouteH;
  p.fit = true;
  p.elements.front().h = p.height;
  PanelElement chevron = element(kMatrixRouteFoldElement, std::string(kFoldKind).c_str(), 136, kMatrixFaceH - 10.0f, 16, 10, {});
  chevron.bindings.clear();
  chevron.setField(styleText("look", "chevron"));
  chevron.setField(styleNumber("open", 0.0));
  chevron.setField(styleText("title", "Routing"));
  p.elements.push_back(std::move(chevron));
  PanelElement route = element(kMatrixRouteElement, "matrixroute", 6, kMatrixFaceH + 2.0f, p.width - 12.0f, kMatrixRouteH - 8.0f,
                               controlBinding(r.mix, std::string(kValueParam)));
  route.bindings.push_back(settingBinding(r.group, std::string(kLaneCountSetting)));
  p.elements.push_back(std::move(route));
  return p;
}

BlockSet matrixBlocks(IdSource& ids, const MatrixOptions& o, MatrixRoles* roles) {
  const uint32_t lanes = builtShape(o.lanes, o.stereo).lanes;
  const uint32_t stages = std::clamp<uint32_t>(o.stages, 1, kMaxMatrixStages);
  MatrixRoles r;
  r.group = o.id.valid() ? o.id : ids.device();
  Kit k(ids, r.group);
  const Sig mix = k.val("Mix", linear(0.0, 1.0), std::clamp(o.mix, 0.0, 1.0));
  const dsp::Curve smearCurve =
      withUnit(dsp::curvePreset(dsp::CurvePreset::Exp0, 0.0, kMatrixSmearMaxSeconds, std::log2(81.0)), dsp::CurveUnit::Seconds);
  const Sig smear = k.val("Smear", smearCurve, std::clamp(o.smearSeconds, 0.0, kMatrixSmearMaxSeconds));
  k.setting(mix.dev, std::string(kMatrixRoleSetting), static_cast<double>(MatrixRole::Mix));
  k.setting(smear.dev, std::string(kMatrixRoleSetting), static_cast<double>(MatrixRole::Smear));
  r.mix = mix.dev, r.smear = smear.dev;
  auto take = [&](BlockSet set) {
    for (DevicePtr& d : set.devices) k.b.set.devices.push_back(std::move(d));
    for (Wire& w : set.wires) k.b.set.wires.push_back(std::move(w));
  };
  auto stageGroup = [&](MatrixRole role, uint32_t stage) {
    const DeviceId g = ids.device();
    k.b.set.devices.push_back(matrixStageGroup(g, r.group, role, stage));
    return g;
  };
  const std::string main(kMainPort);
  Sig at = k.in();
  for (uint32_t s = 1; s <= stages; ++s) {
    if (s > 1) {
      const DeviceId d = stageGroup(MatrixRole::DelayStage, s - 1);
      take(matrixDelayInside(ids, d, lanes, s - 1, r.smear, o.stereo));
      k.b.wire(at.dev, at.port, d, kMainPort);
      at = Sig{d, main};
      r.delayStage.push_back(d);
    }
    const DeviceId m = stageGroup(MatrixRole::MixStage, s);
    take(matrixMixInside(ids, m, lanes, r.mix, o.stereo));
    k.b.wire(at.dev, at.port, m, kMainPort);
    at = Sig{m, main};
    r.mixStage.push_back(m);
  }
  r.guardGroup = stageGroup(MatrixRole::GuardStage, 0);
  take(matrixGuardInside(ids, r.guardGroup, o.guard, &r.guard));
  k.b.wire(at.dev, at.port, r.guardGroup, kMainPort);
  k.out(Sig{r.guardGroup, main});
  DevicePtr g = groupDevice(r.group, o.inGroup, o.name.empty() ? std::string("Matrix") : o.name, o.active, matrixPanel(r));
  auto gd = std::make_shared<Device>(*g);
  gd->settings.push_back(DeviceValue{std::string(kLaneCountSetting), static_cast<double>(lanes)});
  if (o.stereo) gd->settings.push_back(DeviceValue{std::string(kLaneStereoSetting), 1.0});  // SL.1 (none: mono lanes)
  gd->settings.push_back(DeviceValue{std::string(kMatrixStagesSetting), static_cast<double>(stages)});
  std::sort(gd->settings.begin(), gd->settings.end(), [](const DeviceValue& x, const DeviceValue& y) { return x.name < y.name; });
  if (roles != nullptr) *roles = r;
  return stamped(k.finish(std::move(gd)), ModuleKind::Matrix);
}

std::optional<MatrixInfo> matrixInfo(const Project& p, DeviceId group) {
  const DeviceLoc loc = findDevice(p, group);
  if (loc.device == nullptr || !isGroupDevice(*loc.device)) return std::nullopt;
  const DeviceValue* stages = loc.device->setting(kMatrixStagesSetting);
  const DeviceValue* count = loc.device->setting(kLaneCountSetting);
  if (stages == nullptr || count == nullptr || !(stages->value >= 1.0 && stages->value <= kMaxMatrixStages) ||
      stages->value != std::floor(stages->value))
    return std::nullopt;
  MatrixInfo info;
  info.stages = static_cast<uint32_t>(stages->value);
  info.lanes = count->value >= 1.0 && count->value <= kMaxLaneCount ? static_cast<uint32_t>(count->value) : 0u;
  info.stereo = laneStereoOf(*loc.device);
  MatrixRoles& r = info.roles;
  r.group = group;
  r.mixStage.assign(info.stages, DeviceId{});
  r.delayStage.assign(info.stages - 1, DeviceId{});
  const std::vector<DevicePtr>& list = loc.track->devices;
  for (const Device* d : groupMembers(list, group)) {
    const MatrixRole role = matrixRole(*d);
    const DeviceValue* at = d->setting(kMatrixStageSetting);
    const uint32_t n = at != nullptr && at->value >= 1.0 && at->value <= kMaxMatrixStages ? static_cast<uint32_t>(at->value) : 0u;
    if (isValueDevice(*d)) {
      if (role == MatrixRole::Mix && !r.mix.valid()) r.mix = d->id;
      if (role == MatrixRole::Smear && !r.smear.valid()) r.smear = d->id;
    } else if (isGroupDevice(*d)) {
      if (role == MatrixRole::MixStage && n >= 1 && n <= r.mixStage.size() && !r.mixStage[n - 1].valid()) r.mixStage[n - 1] = d->id;
      if (role == MatrixRole::DelayStage && n >= 1 && n <= r.delayStage.size() && !r.delayStage[n - 1].valid()) r.delayStage[n - 1] = d->id;
      if (role == MatrixRole::GuardStage && !r.guardGroup.valid()) {
        r.guardGroup = d->id;
        for (const Device* x : groupMembers(list, d->id))
          if (isValueDevice(*x) && matrixRole(*x) == MatrixRole::Guard && !r.guard.valid()) r.guard = x->id;
      }
    }
  }
  auto all = [](const std::vector<DeviceId>& v) { return std::all_of(v.begin(), v.end(), [](DeviceId d) { return d.valid(); }); };
  info.complete = laneShapeValid(info.lanes, info.stereo) && r.mix.valid() && r.smear.valid() && r.guardGroup.valid() && r.guard.valid() &&
                  all(r.mixStage) && all(r.delayStage);
  return info;
}

// ---- FD.6: the Reverb (modules.h "the Reverb"; docs/plans/FD.md "FD.6") ------------------------------------------------

namespace {

// Starting values, from the literature and to be set by ear (docs/REVIEW.md FD.6): delay lengths of tens of ms spread
// over a ratio of 2.5 … 3.5 with no simple ratios between them (Schroeder 1962: 30 … 45 ms mutually prime combs; Jot &
// Chaigne 1991: an FDN's total delay ≥ 0.15 · T60 for a dense modal tail — 8 lanes: Room 0.22 s, Hall 0.56 s, Plate
// 0.26 s), frequency-dependent decay by an absorption filter per line (Jot), a diffuser before the tank (Dattorro 1997;
// Luff, "Let's Write a Reverb", ADC 2021), slow modulation of well under a millisecond (Dattorro: ± 16 samples at about
// 1 Hz; the Hall's Mod is ± 0.5 ms), a plate bright, dense and without predelay, a hall with 20 … 30 ms of it.
constexpr ReverbPresetValues kReverbPresets[] = {
    //        size   ratio decay damp  dampHz  mod     modHz predelay stages diffSmear loopSmear seed mix
    {"Room",  0.014, 3.0,  0.6,  0.25, 5000.0, 0.0002, 0.7,  0.005,   2,     0.004,    0.0025,   11,  0.3},  // BR.AA: loop 3 → 2.5 ms
    {"Hall",  0.034, 3.2,  2.4,  0.30, 4000.0, 0.0005, 0.4,  0.025,   4,     0.004,    0.006,    23,  0.3},
    {"Plate", 0.020, 2.4,  1.6,  0.10, 8000.0, 0.0003, 1.0,  0.0,     3,     0.005,    0.004,    37,  0.3},
};

}  // namespace

const ReverbPresetValues& reverbPreset(ReverbPreset p) noexcept {
  const auto i = static_cast<uint32_t>(p);
  return kReverbPresets[i >= 1 && i <= std::size(kReverbPresets) ? i - 1 : 1];
}

double reverbMatrixSmear(double presetSeconds, uint32_t lanes) noexcept {
  if (!laneCountValid(lanes)) return presetSeconds;
  double mean = 0.0;
  for (uint32_t i = 0; i < lanes; ++i) mean += matrixStageTime(lanes, 1, i) / static_cast<double>(lanes);
  return std::min(presetSeconds * 0.5 / mean, kMatrixSmearMaxSeconds);
}

ReverbRole reverbRole(const Device& d) noexcept {
  const DeviceValue* v = d.setting(kReverbRoleSetting);
  if (v == nullptr || v->value < 1.0 || v->value > static_cast<double>(kReverbRoleCount) || v->value != std::floor(v->value)) return ReverbRole::None;
  return static_cast<ReverbRole>(static_cast<uint8_t>(v->value));
}

DeviceId& ReverbRoles::knob(ReverbRole role) noexcept {
  switch (role) {
    case ReverbRole::Decay: return decay;
    case ReverbRole::Damp: return damp;
    case ReverbRole::Mod: return mod;
    case ReverbRole::Predelay: return predelay;
    case ReverbRole::Mix: return mix;
    case ReverbRole::ModRate: return modRate;
    case ReverbRole::ModSpread: return modSpread;
    case ReverbRole::DampFreq: return dampFreq;
    case ReverbRole::LowCut: return lowCut;
    case ReverbRole::HighCut: return highCut;
    case ReverbRole::None:
    case ReverbRole::Size: break;
  }
  return size;
}

dsp::Curve reverbCurve(ReverbRole role) {
  switch (role) {
    case ReverbRole::Size: return delayFromZero(kReverbSizeMax, 3.0);
    case ReverbRole::Mod: return delayFromZero(kReverbModMax, 5.0);
    case ReverbRole::ModRate: return rateFromZero(8.0, 7.0);  // BR21.A: from 0 Hz
    case ReverbRole::DampFreq: return octave(500.0, 16000.0, dsp::CurveUnit::Hz);
    case ReverbRole::LowCut: return octave(kReverbLowCutMin, kReverbLowCutMax, dsp::CurveUnit::Hz);
    case ReverbRole::HighCut: return octave(kReverbHighCutMin, kReverbHighCutMax, dsp::CurveUnit::Hz);
    case ReverbRole::Decay: return octave(kReverbDecayMin, kReverbDecayMax, dsp::CurveUnit::Seconds);
    case ReverbRole::Predelay:
      return withUnit(dsp::curvePreset(dsp::CurvePreset::Exp0, 0.0, kReverbPredelayMax, std::log2(81.0)), dsp::CurveUnit::Seconds);
    case ReverbRole::Damp:
    case ReverbRole::ModSpread:
    case ReverbRole::Mix:
    case ReverbRole::None: break;
  }
  return linear(0.0, 1.0, dsp::CurveUnit::Percent);
}

Panel reverbPanel(const ReverbRoles& r) {
  Panel p;
  p.width = 332.0f;
  p.height = 152.0f;
  p.elements.push_back(plate(p.width, p.height, 8.0));
  p.elements.push_back(caption(2, 10, 7, 56, 12, "Reverb"));
  p.elements.push_back(element(kReverbPresetElement, "reverbpreset", 70, 5, 138, 14, settingBinding(r.group, std::string(kReverbPresetSetting))));
  p.elements.push_back(element(kLaneChipElement, "lanecount", 224, 5, 98, 14, settingBinding(r.group, std::string(kLaneCountSetting))));
  const std::string y(kValueOutput);
  const DeviceId knobs[] = {r.size, r.decay, r.damp, r.mod, r.predelay};  // (BR21.B: Mix is the strip's)
  for (uint32_t i = 0; i < std::size(knobs); ++i)
    p.elements.push_back(control(4 + i, "knob", 10.0f + 52.0f * static_cast<float>(i), 26, 52, 58, Sig{knobs[i], y}));
  // The second row: the input's cuts, then what belongs to the knob above it (Damp, Mod) and Mod's spread.
  const DeviceId more[] = {r.lowCut, r.highCut, r.dampFreq, r.modRate, r.modSpread};
  for (uint32_t i = 0; i < std::size(more); ++i)
    p.elements.push_back(control(11 + i, "knob", 10.0f + 52.0f * static_cast<float>(i), 86, 52, 58, Sig{more[i], y}));
  return p;
}

BlockSet reverbBlocks(IdSource& ids, const ReverbOptions& o, ReverbRoles* roles) {
  const uint32_t lanes = laneCountValid(o.lanes) ? o.lanes : kDefaultLaneCount;
  const auto presetIndex = static_cast<uint32_t>(o.preset);
  const ReverbPreset preset = presetIndex >= 1 && presetIndex <= std::size(kReverbPresets) ? o.preset : ReverbPreset::Hall;
  const ReverbPresetValues& pv = reverbPreset(preset);
  ReverbRoles r;
  r.group = o.id.valid() ? o.id : ids.device();
  Kit k(ids, r.group);
  auto knob = [&](const char* name, ReverbRole role, double value) {
    const Sig s = k.val(name, reverbCurve(role), value);
    addRole(k, s, kReverbRoleSetting, static_cast<double>(role));
    return s;
  };
  const Sig size = knob("Size", ReverbRole::Size, pv.size), decay = knob("Decay", ReverbRole::Decay, pv.decay);
  const Sig damp = knob("Damp", ReverbRole::Damp, pv.damp), mod = knob("Mod", ReverbRole::Mod, pv.mod);
  const Sig predelay = knob("Predelay", ReverbRole::Predelay, pv.predelay);
  const Sig modRate = knob("Mod Rate", ReverbRole::ModRate, pv.modHz), modSpread = knob("Mod Spread", ReverbRole::ModSpread, 1.0);
  const Sig dampHz = knob("Damp Freq", ReverbRole::DampFreq, pv.dampHz);
  const Sig lowCut = knob("Low Cut", ReverbRole::LowCut, kReverbLowCutMin), highCut = knob("High Cut", ReverbRole::HighCut, kReverbHighCutMax);
  const Sig mix = k.mix(pv.mix);  // BR21.B: the strip's Mix (its default the preset's), kept as the Mix role
  addRole(k, mix, kReverbRoleSetting, static_cast<double>(ReverbRole::Mix));
  r.size = size.dev, r.decay = decay.dev, r.damp = damp.dev, r.mod = mod.dev, r.predelay = predelay.dev, r.mix = mix.dev;
  r.modRate = modRate.dev, r.modSpread = modSpread.dev, r.dampFreq = dampHz.dev, r.lowCut = lowCut.dev, r.highCut = highCut.dev;
  auto take = [&](BlockSet set) {
    for (DevicePtr& d : set.devices) k.b.set.devices.push_back(std::move(d));
    for (Wire& w : set.wires) k.b.set.wires.push_back(std::move(w));
  };
  const std::string main(kMainPort);
  auto cable = [&](const Sig& from, DeviceId to, std::string_view param) { k.b.wire(from.dev, from.port, to, param); };

  // In → Predelay (a jump of the time crossfades, as the Delay Tap's) → Low Cut → High Cut → headroom → Lanes → Diffusion.
  const DeviceId pre = k.block("delay_fade", "Predelay", {{"x", k.in()}, {"time", predelay}, {"crossfade", k.k(1.0)}});
  k.setting(pre, "max", kReverbPredelayMax);
  k.setting(pre, "fade", kDelayTapFadeSeconds);
  const DeviceId lc = k.block("svf", "Low Cut Filter", {{"x", Sig{pre, "out"}}, {"cutoff", lowCut}, {"q", k.k(0.7071)}, {"gain", k.k(1.0)}});
  k.setting(lc, "mode", static_cast<double>(dsp::SvfMode::Highpass));
  const DeviceId hc = k.block("svf", "High Cut Filter", {{"x", Sig{lc, "out"}}, {"cutoff", highCut}, {"q", k.k(0.7071)}, {"gain", k.k(1.0)}});
  k.setting(hc, "mode", static_cast<double>(dsp::SvfMode::Lowpass));
  const Sig quiet = k.op("mul", "headroom", {{"a", Sig{hc, "out"}}, {"b", k.k(kReverbInputGain)}});
  LaneModuleOptions lo;
  lo.inGroup = r.group;
  lo.lanes = lanes;
  LaneModuleRoles fan;
  take(laneModuleBlocks(ids, LaneModule::Lanes, lo, &fan));
  r.lanes = fan.group;
  cable(quiet, r.lanes, kMainPort);
  MatrixOptions dm;
  dm.inGroup = r.group;
  dm.name = "Diffusion";
  dm.lanes = lanes;
  dm.stages = pv.diffusionStages;
  double meanFraction = 0.0;
  for (uint32_t i = 0; i < lanes; ++i) meanFraction += matrixStageTime(lanes, 1, i) / static_cast<double>(lanes);
  dm.smearSeconds = reverbMatrixSmear(pv.diffusionSmear, lanes);
  dm.guard = false;
  MatrixRoles diffusion;
  take(matrixBlocks(ids, dm, &diffusion));
  r.diffusion = diffusion.group;
  cable(Sig{r.lanes, main}, r.diffusion, kMainPort);
  const DeviceId sum = k.b.atom("add", "+ feedback");
  cable(Sig{r.diffusion, main}, sum, "a");

  // The lanes' times: Size (not below kReverbTimeFloor) · the Scatter's ratios, on whole samples.
  SpreadOptions so;
  so.inGroup = r.group;
  so.name = "Scatter";
  so.lanes = lanes;
  so.shape = SpreadShape::Scatter;
  so.min = 1.0;
  so.max = pv.ratio;
  so.minCurve = linear(1.0, 2.0);
  so.maxCurve = linear(1.5, kReverbRatioMax);
  SpreadRoles scatter;
  take(spreadBlocks(ids, so, &scatter));
  r.scatter = scatter.group;
  const Sig rate{k.b.atom("sr", "sample rate"), "out"};
  const Sig least = k.op("max", ">= 0.2 ms", {{"a", size}, {"b", k.k(kReverbTimeFloor)}});
  const Sig base = k.op("mul", "Size · ratio", {{"a", least}, {"b", Sig{r.scatter, main}}});
  const Sig samples = k.op("floor", "whole samples", {{"x", k.op("muladd", "· sr + 0.5", {{"a", base}, {"b", rate}, {"c", k.k(0.5)}})}});
  const Sig whole = k.op("div", "/ sr", {{"a", samples}, {"b", rate}});

  // Mod: one slow phasor, a phase per lane (the Phases Spread), a sine each, no deeper than the lane is long.
  SpreadOptions po;
  po.inGroup = r.group;
  po.name = "Phases";
  po.lanes = lanes;
  po.shape = SpreadShape::Random;
  po.seed = pv.phaseSeed;
  SpreadRoles phases;
  take(spreadBlocks(ids, po, &phases));
  r.phases = phases.group;
  const Sig phase = k.op("add", "+ phase", {{"a", k.op("phasor", "lfo phase", {{"hz", modRate}})}, {"b", k.op("mul", "Mod Spread · phase", {{"a", Sig{r.phases, main}}, {"b", modSpread}})}});
  const Sig lfo = k.op("sine", "lfo", {{"phase", phase}});
  const Sig depth = k.op("min", "<= the lane", {{"a", mod}, {"b", k.op("sub", "- 0.2 ms", {{"a", whole}, {"b", k.k(kReverbTimeFloor)}})}});
  const Sig time = k.op("max", ">= 0.2 ms, swung", {{"a", k.op("muladd", "+ depth · lfo", {{"a", depth}, {"b", lfo}, {"c", whole}})}, {"b", k.k(kReverbTimeFloor)}});

  // Decay and Damp per lane, from the lane's round trip (its time + the loop Matrix's stage delay, on average).
  const double loopSmear = reverbMatrixSmear(pv.loopSmear, lanes);
  const double stage = loopSmear * meanFraction + (static_cast<double>(lanes) + 1.0) * 0.5 / 48000.0;
  const Sig trip = k.op("add", "+ the Mix stage", {{"a", whole}, {"b", k.k(stage)}});
  const Sig a = k.op("div", "/ Decay", {{"a", k.op("mul", "· -3 ln 10", {{"a", trip}, {"b", k.k(-3.0 * std::numbers::ln10)}})}, {"b", decay}});
  const Sig gain = k.op("exp", "decay gain", {{"x", a}});
  const Sig faster = k.op("mul", "Damp · 7", {{"a", damp}, {"b", k.k(kReverbDampMax)}});
  const Sig shelf = k.op("exp", "shelf gain", {{"x", k.op("mul", "· Damp", {{"a", a}, {"b", faster}})}});

  // The loop: (+) → Tank → Damping → Matrix → × decay → (+).
  r.tank = k.block("delay_cubic", "Tank", {{"x", Sig{sum, "out"}}, {"time", time}});
  k.setting(r.tank, "max", kReverbSizeMax * kReverbRatioMax + kReverbModMax + 0.01);
  r.damping = k.block("svf", "Damping", {{"x", Sig{r.tank, "out"}}, {"cutoff", dampHz}, {"q", k.k(0.5)}, {"gain", shelf}});
  k.setting(r.damping, "mode", 6.0);  // high shelf
  MatrixOptions lm;
  lm.inGroup = r.group;
  lm.name = "Matrix";
  lm.lanes = lanes;
  lm.stages = 2;
  lm.smearSeconds = loopSmear;
  MatrixRoles loop;
  take(matrixBlocks(ids, lm, &loop));
  r.matrix = loop.group;
  cable(Sig{r.damping, "out"}, r.matrix, kMainPort);
  cable(k.op("mul", "x decay", {{"a", Sig{r.matrix, main}}, {"b", gain}}), sum, "b");

  // Out: the loop's sum (the diffused input and the tail), merged, against the dry input.
  LaneModuleRoles merge;
  take(laneModuleBlocks(ids, LaneModule::Merge, lo, &merge));
  r.merge = merge.group;
  cable(Sig{sum, "out"}, r.merge, kMainPort);
  // (BR21.B: against the dry input by the strip's Mix: lower.h "Group Mix")
  k.out(k.op("mul", "wet level", {{"a", Sig{r.merge, main}}, {"b", k.k(kReverbWetGain)}}));

  // BR25.A: its Lanes module reads one left / right pair: a lane cable is merged at the door, not after the predelay and
  // the cuts have run on every lane (the same sound: they are linear).
  DevicePtr g = stereoInput(groupDevice(r.group, o.inGroup, o.name.empty() ? std::string("Reverb") : o.name, o.active, reverbPanel(r)));
  auto gd = std::make_shared<Device>(*g);
  gd->settings.push_back(DeviceValue{std::string(kLaneCountSetting), static_cast<double>(lanes)});
  gd->settings.push_back(DeviceValue{std::string(kReverbPresetSetting), static_cast<double>(preset)});
  std::sort(gd->settings.begin(), gd->settings.end(), [](const DeviceValue& x, const DeviceValue& y) { return x.name < y.name; });
  if (roles != nullptr) *roles = r;
  return stamped(k.finish(std::move(gd)), ModuleKind::Reverb);
}

std::optional<ReverbInfo> reverbInfo(const Project& p, DeviceId group) {
  const DeviceLoc loc = findDevice(p, group);
  if (loc.device == nullptr || !isGroupDevice(*loc.device)) return std::nullopt;
  const DeviceValue* preset = loc.device->setting(kReverbPresetSetting);
  if (preset == nullptr || !(preset->value >= 1.0 && preset->value <= 3.0) || preset->value != std::floor(preset->value)) return std::nullopt;
  ReverbInfo info;
  info.preset = static_cast<ReverbPreset>(static_cast<uint8_t>(preset->value));
  const DeviceValue* count = loc.device->setting(kLaneCountSetting);
  info.lanes = count != nullptr && count->value >= 1.0 && count->value <= kMaxLaneCount ? static_cast<uint32_t>(count->value) : 0u;
  ReverbRoles& r = info.roles;
  r.group = group;
  for (const Device* d : groupMembers(loc.track->devices, group)) {
    if (d->group != group || !isValueDevice(*d)) continue;  // (direct members only)
    const ReverbRole role = reverbRole(*d);
    if (role == ReverbRole::None) continue;
    if (DeviceId& slot = r.knob(role); !slot.valid()) slot = d->id;
  }
  info.complete = true;
  for (uint32_t i = 1; i <= kReverbRoleCount; ++i) info.complete = info.complete && r.knob(static_cast<ReverbRole>(i)).valid();
  return info;
}

// ---- CV.1: the Convolution Reverb (modules.h "the Convolution Reverb"; docs/plans/CV.md) -------------------------------------

ConvRole convRole(const Device& d) noexcept {
  const DeviceValue* v = d.setting(kConvRoleSetting);
  if (v == nullptr || v->value < 1.0 || v->value > 6.0 || v->value != std::floor(v->value)) return ConvRole::None;
  return static_cast<ConvRole>(static_cast<uint8_t>(v->value));
}

dsp::Curve convCurve(ConvRole role) {
  switch (role) {
    case ConvRole::Predelay:
      return withUnit(dsp::curvePreset(dsp::CurvePreset::Exp0, 0.0, kConvPredelayMax, std::log2(81.0)), dsp::CurveUnit::Seconds);
    case ConvRole::LowCut: return octave(kConvLowCutMin, kConvLowCutMax, dsp::CurveUnit::Hz);
    case ConvRole::HighCut: return octave(kConvHighCutMin, kConvHighCutMax, dsp::CurveUnit::Hz);
    case ConvRole::Width: return detent(linear(0.0, 2.0, dsp::CurveUnit::Percent), 1.0);
    case ConvRole::Gain: return detent(gainDb(kConvGainMin, kConvGainMax), 0.0);
    case ConvRole::Mix:
    case ConvRole::None: break;
  }
  return linear(0.0, 1.0, dsp::CurveUnit::Percent);
}

namespace {
// CV.2: the presets, one per built-in (convPreset).
constexpr ConvPresetValues kConvPresets[dsp::kConvBuiltinCount] = {
    {dsp::ConvBuiltin::Room, 0.0, 120.0, 12000.0, 0.9, 0.0},
    {dsp::ConvBuiltin::Hall, 0.02, 80.0, 9000.0, 1.2, 0.0},
    {dsp::ConvBuiltin::Plate, 0.01, 150.0, 14000.0, 1.0, 0.0},
    {dsp::ConvBuiltin::Chamber, 0.012, 100.0, 10000.0, 1.0, 0.0},
    {dsp::ConvBuiltin::Spring, 0.0, 150.0, 6000.0, 0.6, 0.0},
};
}  // namespace

const ConvPresetValues& convPreset(dsp::ConvBuiltin k) noexcept {
  return kConvPresets[static_cast<size_t>(dsp::convBuiltinOf(static_cast<double>(k))) - 1];
}

Panel convolutionPanel(const ConvolutionRoles& r) {
  Panel p;
  p.width = kConvPanelW;
  p.height = kConvPanelH;
  p.elements.push_back(plate(p.width, p.height, 8.0));
  p.elements.push_back(caption(2, 10, 7, 130, 12, "Convolution Reverb"));
  // The IR: its menu (name ▾) and its display, both on the engine's data.
  p.elements.push_back(element(kConvIrElement, "convirmenu", 150, 5, 172, 14, dataBinding(r.convolver)));
  p.elements.push_back(element(kConvDisplayElement, "convir", 10, 24, 312, 70, dataBinding(r.convolver)));
  // The prep row: the Convolver's data knobs (a change re-prepares the IR once per gesture), Reverse a switch.
  const char* prep[] = {"start", "length", "stretch", "decay"};
  for (uint32_t i = 0; i < std::size(prep); ++i)
    p.elements.push_back(element(5 + i, "knob", 10.0f + 52.0f * static_cast<float>(i), 98, 52, 58, settingBinding(r.convolver, prep[i])));
  p.elements.push_back(button(element(9, "toggle", 228, 118, 84, 18, settingBinding(r.convolver, "reverse")), "Reverse"));
  // The live row.
  const std::string y(kValueOutput);
  const DeviceId knobs[] = {r.predelay, r.lowCut, r.highCut, r.width, r.gain};  // (BR21.B: Mix is the strip's)
  const char* icons[] = {nullptr, "highpass", "lowpass", "width", nullptr};  // PU.2: the filters and the width
  for (uint32_t i = 0; i < std::size(knobs); ++i) {
    p.elements.push_back(control(10 + i, "knob", 10.0f + 52.0f * static_cast<float>(i), 158, 52, 58, Sig{knobs[i], y}));
    if (icons[i] != nullptr) p.elements.back().setField(styleText("icon", icons[i]));
  }
  return p;
}

std::string convolutionIrName(const Project& p, const meta::DataValue* data) {
  const uint32_t s = meta::convolverSample(data);
  if (s == 0) return std::string(dsp::convBuiltinInfo(meta::convolverBuiltin(data)).name);
  const SampleRef* ref = findSample(p, SampleId{s});
  if (ref == nullptr) return "Sample " + std::to_string(s);
  if (!ref->displayName.empty()) return ref->displayName;
  const std::u8string stem = std::filesystem::path(std::u8string(ref->path.begin(), ref->path.end())).stem().u8string();
  return std::string(stem.begin(), stem.end());
}

BlockSet convolutionBlocks(IdSource& ids, const ConvolutionOptions& o, ConvolutionRoles* roles) {
  ConvolutionRoles r;
  r.group = o.id.valid() ? o.id : ids.device();
  Kit k(ids, r.group);
  auto knob = [&](const char* name, ConvRole role, double value) {
    const Sig s = k.val(name, convCurve(role), value);
    addRole(k, s, kConvRoleSetting, static_cast<double>(role));
    return s;
  };
  const ConvPresetValues& pv = convPreset(o.preset);
  const Sig mix = k.mix(kConvDefaultMix), predelay = knob("Predelay", ConvRole::Predelay, pv.predelay);  // BR21.B: the strip's Mix
  addRole(k, mix, kConvRoleSetting, static_cast<double>(ConvRole::Mix));
  const Sig lowCut = knob("Low Cut", ConvRole::LowCut, pv.lowCut);
  const Sig highCut = knob("High Cut", ConvRole::HighCut, pv.highCut);
  const Sig width = knob("Width", ConvRole::Width, pv.width), gain = knob("Gain", ConvRole::Gain, pv.gain);
  r.mix = mix.dev, r.predelay = predelay.dev, r.lowCut = lowCut.dev, r.highCut = highCut.dev, r.width = width.dev;
  r.gain = gain.dev;

  // In → Predelay (a jump of the time crossfades, as the Delay Tap's) → the Convolver.
  const DeviceId pre = k.block("delay_fade", "Predelay", {{"x", k.in()}, {"time", predelay}, {"crossfade", k.k(1.0)}});
  k.setting(pre, "max", kConvPredelayMax);
  k.setting(pre, "fade", kDelayTapFadeSeconds);
  r.convolver = k.b.add(std::string(kMetaDevicePrefix) + "convolver", "Convolver");
  if (o.sample != 0 || o.preset != dsp::kConvDefaultBuiltin)
    if (const meta::Type* t = meta::findType("convolver")) {
      auto e = std::make_shared<Device>(*k.b.set.devices.back());
      MetaInstance in = defaultMetaInstance(*t);
      in.data = meta::convolverData(o.sample, meta::convolverDefaultPrep(), convPreset(o.preset).builtin);
      e->meta = std::make_shared<const MetaMap>(MetaMap{MetaEntry{"", std::move(in)}});
      k.b.set.devices.back() = std::move(e);
    }
  // Predelay 0 (the knob's bottom): the input itself, so the module adds no latency (delay_fade's least is a sample).
  const Sig on = k.op("gt", "Predelay > 0", {{"a", predelay}, {"b", k.k(0.0)}});
  const Sig into = k.op("select", "predelayed", {{"cond", on}, {"a", Sig{pre, "out"}}, {"b", k.in()}});
  k.b.wire(into.dev, into.port, r.convolver, "in");
  const Sig wet{r.convolver, "out"};

  // Low Cut, High Cut (Butterworth: Q 0.707), then Width (a · x + b · swap(x)) and Gain.
  const DeviceId lc = k.block("svf", "Low Cut", {{"x", wet}, {"cutoff", lowCut}, {"q", k.k(0.7071)}, {"gain", k.k(1.0)}});
  k.setting(lc, "mode", static_cast<double>(dsp::SvfMode::Highpass));
  const DeviceId hc =
      k.block("svf", "High Cut", {{"x", Sig{lc, "out"}}, {"cutoff", highCut}, {"q", k.k(0.7071)}, {"gain", k.k(1.0)}});
  k.setting(hc, "mode", static_cast<double>(dsp::SvfMode::Lowpass));
  const Sig cut{hc, "out"};
  const DeviceId left = k.block("channel", "L", {{"x", cut}});
  k.setting(left, "index", 0.0);
  const DeviceId right = k.block("channel", "R", {{"x", cut}});
  k.setting(right, "index", 1.0);
  const Sig swapped = k.op("pack", "R | L", {{"in0", Sig{right, "out"}}, {"in1", Sig{left, "out"}}});
  const Sig a = k.op("muladd", "(1 + w) / 2", {{"a", width}, {"b", k.k(0.5)}, {"c", k.k(0.5)}});
  const Sig b = k.op("muladd", "(1 - w) / 2", {{"a", width}, {"b", k.k(-0.5)}, {"c", k.k(0.5)}});
  const Sig wide = k.op("muladd", "width", {{"a", cut}, {"b", a}, {"c", k.op("mul", "swap · b", {{"a", swapped}, {"b", b}})}});
  const Sig level = k.op("mul", "gain", {{"a", wide}, {"b", gain}});

  // (BR21.B: the dry / wet is the strip's Mix, linear, its dry aligned by the lowering: lower.h "Group Mix")
  k.out(level);

  // SL.3: a left / right effect (the Convolver's two channels, Width): on stereo lanes once per lane, mono lanes merged before it.
  DevicePtr g = stereoInput(groupDevice(r.group, o.inGroup, o.name.empty() ? std::string("Convolution Reverb") : o.name, o.active,
                                        convolutionPanel(r)));
  if (roles != nullptr) *roles = r;
  return stamped(k.finish(std::move(g)), ModuleKind::Convolution);
}

std::optional<ConvolutionInfo> convolutionInfo(const Project& p, DeviceId group) {
  const DeviceLoc loc = findDevice(p, group);
  if (loc.device == nullptr || !isGroupDevice(*loc.device)) return std::nullopt;
  ConvolutionInfo info;
  ConvolutionRoles& r = info.roles;
  r.group = group;
  for (const Device* d : groupMembers(loc.track->devices, group)) {
    if (d->group != group) continue;  // (direct members only)
    if (isMetaDevice(*d) && metaDeviceType(*d) == "convolver" && !r.convolver.valid()) r.convolver = d->id;
    if (!isValueDevice(*d)) continue;
    DeviceId* slot = nullptr;
    switch (convRole(*d)) {
      case ConvRole::Mix: slot = &r.mix; break;
      case ConvRole::Predelay: slot = &r.predelay; break;
      case ConvRole::LowCut: slot = &r.lowCut; break;
      case ConvRole::HighCut: slot = &r.highCut; break;
      case ConvRole::Width: slot = &r.width; break;
      case ConvRole::Gain: slot = &r.gain; break;
      case ConvRole::None: break;
    }
    if (slot != nullptr && !slot->valid()) *slot = d->id;
  }
  if (!r.convolver.valid()) return std::nullopt;
  if (const Device* e = findDevice(p, r.convolver).device)
    if (const MetaInstance* m = e->metaAt("")) {
      info.sample = meta::convolverSample(m->data.get());
      info.builtin = meta::convolverBuiltin(m->data.get());
    }
  info.complete = r.mix.valid() && r.predelay.valid() && r.lowCut.valid() && r.highCut.valid() && r.width.valid() &&
                  r.gain.valid();
  return info;
}

// ---- SI.1: the Stereo Imager (modules.h) -----------------------------------------------------------------------------------

ImagerRole imagerRole(const Device& d) noexcept {
  const DeviceValue* v = d.setting(kImagerRoleSetting);
  if (v == nullptr || v->value < 1.0 || v->value > static_cast<double>(ImagerRole::MonoHigh) || v->value != std::floor(v->value)) return ImagerRole::None;
  return static_cast<ImagerRole>(static_cast<uint8_t>(v->value));
}

dsp::Curve imagerCurve(ImagerRole role) {
  switch (role) {
    case ImagerRole::Wide: return detent(linear(-2.0, 2.0, dsp::CurveUnit::Percent), 0.0);
    case ImagerRole::Pan: return detent(linear(-1.0, 1.0, dsp::CurveUnit::Percent), 0.0);
    case ImagerRole::Scale: return detent(linear(dsp::kImagerMinScale, dsp::kImagerMaxScale, dsp::CurveUnit::Percent), 1.0);
    case ImagerRole::MonoLow:
    case ImagerRole::MonoHigh: return octave(kImagerMonoLowOffHz, kImagerMonoHighOffHz, dsp::CurveUnit::Hz);  // SI.7
    case ImagerRole::Swap:
    case ImagerRole::None: break;
  }
  return stepped(2.0);
}

std::string_view imagerPresetName(ImagerPreset k) noexcept {
  switch (k) {
    case ImagerPreset::BassCentre: return "Bass Centre";
    case ImagerPreset::Alternating: return "Alternating";
    case ImagerPreset::Tilt: return "Tilt";
    case ImagerPreset::PseudoStereo: return "Pseudo Stereo";
    case ImagerPreset::Init: break;
  }
  return "Init";
}

dsp::ImagerCurve imagerPresetCurve(ImagerPreset k) {
  dsp::ImagerCurve c;
  switch (k) {
    case ImagerPreset::BassCentre:  // the lows in the middle; from the low mids up, bands lean left and right in turn
      c.nodes = {{150.0, 0.0}, {350.0, -0.35}, {900.0, 0.4}, {2400.0, -0.45}, {6000.0, 0.5}, {14000.0, -0.3}};
      break;
    case ImagerPreset::Alternating:  // octave-wide bands, alternately left and right
      c.nodes = {{60.0, -0.6}, {125.0, 0.6}, {250.0, -0.6}, {500.0, 0.6}, {1000.0, -0.6}, {2000.0, 0.6},
                 {4000.0, -0.6}, {8000.0, 0.6}, {16000.0, -0.6}};
      break;
    case ImagerPreset::Tilt:  // lows left, highs right
      c.nodes = {{80.0, -0.7}, {12000.0, 0.7}};
      break;
    case ImagerPreset::PseudoStereo: {  // SI.2: third-octave bands alternately half left / half right; the lows centred
      c.nodes.push_back({160.0, 0.0});
      double f = 250.0;
      for (int i = 0; f < 17000.0; ++i, f *= 1.2599210498948732) c.nodes.push_back({f, (i % 2 == 0) ? -0.5 : 0.5});
      break;
    }
    case ImagerPreset::Init: break;
  }
  return c;
}

Panel stereoImagerPanel(const StereoImagerRoles& r) {
  Panel p;
  p.width = kImagerPanelW;
  p.height = kImagerPanelH;
  const std::string y(kValueOutput);
  p.elements.push_back(plate(p.width, p.height, 8.0));
  p.elements.push_back(caption(2, 10, 8, 86, 12, "Stereo Imager"));
  // The top row: Swap, the phase mode, Boost.
  p.elements.push_back(button(control(kImagerSwapElement, "toggle", 100, 5, 46, 18, Sig{r.swap, y}), "Swap"));
  {
    PanelElement mode = element(kImagerModeElement, "tabs", 152, 6, 76, 16, settingBinding(r.eq, std::string(meta::kImagerModeSetting)));
    mode.setField(styleText("items", "Lin|Min"));
    p.elements.push_back(std::move(mode));
  }
  p.elements.push_back(button(element(kImagerBoostElement, "toggle", 234, 5, 56, 18, settingBinding(r.eq, "boost")), "Boost"));
  // Scale | the Stereo Image (on the module's output) | Wide, Pan below.
  // SI.3: the three are bipolar (Scale, Wide: ±200 %, Pan: ±100, all linear): their fill starts at 0, the centre.
  // SI.4: dots beside the grooves at −100 %, 0 and +100 % of Scale and Wide, at 0 of Pan (the slider's `marks`).
  auto bipolar = [](PanelElement e, const char* marks) {
    e.setField(styleNumber("origin", 0.5));
    e.setField(styleText("marks", marks));
    return e;
  };
  constexpr const char* kPercentMarks = "0.25 0.5 0.75";
  p.elements.push_back(bipolar(control(kImagerScaleElement, "slider", 8, 28, 26, 170, Sig{r.scale, y}), kPercentMarks));
  p.elements.push_back(element(kImagerImageElement, "stereoimage", 40, 28, 220, 170, dataBinding(r.image)));
  {  // SI.2: the pan curve, drawn and edited on the image (the views' `pancurve`: the engine's data, the display under it)
    PanelElement curve = element(kImagerCurveElement, "pancurve", 40, 28, 220, 170, dataBinding(r.eq));
    curve.bindings.push_back(dataBinding(r.image));
    curve.bindings.push_back(controlBinding(r.scale, std::string(kValueParam)));  // BR.AA: the Scale it draws p_eff at
    curve.bindings.push_back(controlBinding(r.monoLow, std::string(kValueParam)));  // SI.7: ... and where it runs into the middle
    curve.bindings.push_back(controlBinding(r.monoHigh, std::string(kValueParam)));
    p.elements.push_back(std::move(curve));
  }
  {  // SI.7: the handles of Mono Low and Mono High, over the curve (the views' `monoedge`: its slots in mono_edge.h)
    const Binding low = controlBinding(r.monoLow, std::string(kValueParam)), high = controlBinding(r.monoHigh, std::string(kValueParam));
    auto edge = [&](uint32_t id, const Binding& own, const Binding& other, const char* side) {
      PanelElement h = element(id, "monoedge", 40, 28, 220, 170, own);
      h.bindings.push_back(Binding{});
      h.bindings.push_back(dataBinding(r.image));
      h.bindings.push_back(other);
      h.setField(styleText("edge", side));
      p.elements.push_back(std::move(h));
    };
    edge(kImagerMonoLowElement, low, high, "low");
    edge(kImagerMonoHighElement, high, low, "high");
  }
  p.elements.push_back(bipolar(control(kImagerWideElement, "slider", 266, 28, 26, 170, Sig{r.wide, y}), kPercentMarks));
  p.elements.push_back(bipolar(control(kImagerPanElement, "slider", 40, 202, 220, 22, Sig{r.pan, y}), "0.5"));
  p.elements.push_back(caption(12, 31, 211, 8, 12, "L"));  // SI.2 (the sketch): the Pan slider's ends
  p.elements.push_back(caption(13, 263, 211, 8, 12, "R"));
  // The Phase Scope (what the mono sum does), on the output too. SI.4: its compact strip (Settings, Freeze and, SI.6, the
  // view in its right-click menu). SI.6: the mono spectrum with what the sum takes marked over it, 70 high.
  {
    PanelElement scope = element(kImagerScopeElement, "phasescope", 10, 232, 280, 70, dataBinding(r.scope));
    scope.setField(styleText("compact", "on"));
    p.elements.push_back(std::move(scope));
  }
  return p;
}

BlockSet stereoImagerBlocks(IdSource& ids, const StereoImagerOptions& o, StereoImagerRoles* roles) {
  StereoImagerRoles r;
  r.group = o.id.valid() ? o.id : ids.device();
  Kit k(ids, r.group);
  auto knob = [&](const char* name, ImagerRole role, double value) {
    const Sig s = k.val(name, imagerCurve(role), value);
    addRole(k, s, kImagerRoleSetting, static_cast<double>(role));
    return s;
  };
  const Sig swap = knob("Swap", ImagerRole::Swap, o.swap ? 1.0 : 0.0);
  const Sig wide = knob("Wide", ImagerRole::Wide, std::clamp(o.wide, -2.0, 2.0));
  const Sig pan = knob("Pan", ImagerRole::Pan, std::clamp(o.pan, -1.0, 1.0));
  const Sig scale = knob("Scale", ImagerRole::Scale, std::clamp(o.scale, dsp::kImagerMinScale, dsp::kImagerMaxScale));
  r.swap = swap.dev, r.wide = wide.dev, r.pan = pan.dev, r.scale = scale.dev;
  auto hz = [](double v) { return std::clamp(v, kImagerMonoLowOffHz, kImagerMonoHighOffHz); };
  const Sig monoLow = knob("Mono Low", ImagerRole::MonoLow, hz(o.monoLow));  // SI.7
  const Sig monoHigh = knob("Mono High", ImagerRole::MonoHigh, hz(o.monoHigh));
  r.monoLow = monoLow.dev, r.monoHigh = monoHigh.dev;
  auto channels = [&](const Sig& x, const char* what) {
    const DeviceId l = k.block("channel", std::string(what) + " L", {{"x", x}});
    k.setting(l, "index", 0.0);
    const DeviceId rr = k.block("channel", std::string(what) + " R", {{"x", x}});
    k.setting(rr, "index", 1.0);
    return std::pair<Sig, Sig>{Sig{l, "out"}, Sig{rr, "out"}};
  };

  // Swap: x·(1 − s) + (R, L)·s through smoothed gains (a runtime switch: arithmetic, not a mux — a click crossfades).
  const auto [inL, inR] = channels(k.in(), "in");
  const Sig exchanged = k.op("pack", "R | L", {{"in0", inR}, {"in1", inL}});
  const DeviceId direct = k.block("gain", "x (1 - swap)", {{"x", k.in()}, {"g", k.op("sub", "1 - swap", {{"a", k.k(1.0)}, {"b", swap}})}});
  k.setting(direct, "start", 1.0);
  const DeviceId swapped = k.block("gain_add", "+ (R, L) swap", {{"acc", Sig{direct, "out"}}, {"x", exchanged}, {"g", swap}});
  k.setting(swapped, "start", 1.0);

  // The L / R EQ: the Imager EQ engine (its data the curve, its setting the phase mode).
  r.eq = k.b.add(std::string(kMetaDevicePrefix) + std::string(meta::kImagerType), "L/R EQ");
  if (o.preset != ImagerPreset::Init || o.mode != dsp::ImagerMode::Minimum)
    if (const meta::Type* t = meta::findType(meta::kImagerType)) {
      auto e = std::make_shared<Device>(*k.b.set.devices.back());
      MetaInstance in = defaultMetaInstance(*t);
      in.data = meta::imagerData(imagerPresetCurve(o.preset));
      // (a chain meta device keeps its settings as the device's own: model.h)
      if (o.mode == dsp::ImagerMode::Linear) e->settings = {DeviceValue{std::string(meta::kImagerModeSetting), 0.0}};  // (BR17.G: Minimum the default)
      e->meta = std::make_shared<const MetaMap>(MetaMap{MetaEntry{"", std::move(in)}});
      k.b.set.devices.back() = std::move(e);
    }
  k.b.wire(swapped, "out", r.eq, "in");
  k.b.wire(scale.dev, scale.port, r.eq, "scale");  // BR.AA: a runtime value (the engine's family position)

  // Wide: the widen atom on the EQ's channels.
  const auto [eqL, eqR] = channels(Sig{r.eq, "out"}, "eq");
  const DeviceId widen = k.block("widen", "Widen", {{"x", eqL}, {"xr", eqR}, {"g", wide}});

  // Pan: the Balance law, a smoothed gain per channel (the Utility's way: a mono gain on each channel).
  const Sig one = k.k(1.0);
  const Sig gl = k.op("min", "min(1, 1 - pan)", {{"a", one}, {"b", k.op("sub", "1 - pan", {{"a", one}, {"b", pan}})}});
  const Sig gr = k.op("min", "min(1, 1 + pan)", {{"a", one}, {"b", k.op("add", "1 + pan", {{"a", one}, {"b", pan}})}});
  const DeviceId panL = k.block("gain", "L x pan", {{"x", Sig{widen, "out"}}, {"g", gl}});
  k.setting(panL, "start", 1.0);
  const DeviceId panR = k.block("gain", "R x pan", {{"x", Sig{widen, "right"}}, {"g", gr}});
  k.setting(panR, "start", 1.0);

  // SI.7: Mono Low / Mono High, last: the side only between them.
  const DeviceId mono = k.block("side_band", "Mono Low / High",
                                {{"x", Sig{panL, "out"}}, {"xr", Sig{panR, "out"}}, {"lo", monoLow}, {"hi", monoHigh}});
  const DeviceId placed = k.block("pack", "(L, R)", {{"in0", Sig{mono, "out"}}, {"in1", Sig{mono, "right"}}});

  // The analysers on the output (pass-through engines: their taps are what the face's displays read).
  r.image = k.b.add(std::string(kMetaDevicePrefix) + "stereo_image", "Stereo Image");
  r.scope = k.b.add(std::string(kMetaDevicePrefix) + "phase_scope", "Phase Scope");
  k.b.wire(placed, "out", r.image, "in");
  k.b.wire(r.image, "out", r.scope, "in");
  k.out(Sig{r.scope, "out"});

  // SL.3: a left / right effect by nature: on stereo lanes once per lane, mono lanes merged before it (lanes.h kStereoInputSetting).
  DevicePtr g = stereoInput(groupDevice(r.group, o.inGroup, o.name.empty() ? std::string("Stereo Imager") : o.name, o.active,
                                        stereoImagerPanel(r)));
  if (roles != nullptr) *roles = r;
  (void)k.mix(1.0);  // BR21.B: the strip's Mix
  return stamped(k.finish(std::move(g)), ModuleKind::StereoImager);
}

std::optional<StereoImagerInfo> stereoImagerInfo(const Project& p, DeviceId group) {
  const DeviceLoc loc = findDevice(p, group);
  if (loc.device == nullptr || !isGroupDevice(*loc.device)) return std::nullopt;
  StereoImagerInfo info;
  StereoImagerRoles& r = info.roles;
  r.group = group;
  for (const Device* d : groupMembers(loc.track->devices, group)) {
    if (d->group != group) continue;  // (direct members only)
    if (isMetaDevice(*d)) {
      const std::string_view type = metaDeviceType(*d);
      if (type == meta::kImagerType && !r.eq.valid()) r.eq = d->id;
      if (type == "stereo_image" && !r.image.valid()) r.image = d->id;
      if (type == "phase_scope" && !r.scope.valid()) r.scope = d->id;
    }
    if (!isValueDevice(*d)) continue;
    DeviceId* slot = nullptr;
    switch (imagerRole(*d)) {
      case ImagerRole::Swap: slot = &r.swap; break;
      case ImagerRole::Wide: slot = &r.wide; break;
      case ImagerRole::Pan: slot = &r.pan; break;
      case ImagerRole::Scale: slot = &r.scale; break;
      case ImagerRole::MonoLow: slot = &r.monoLow; break;
      case ImagerRole::MonoHigh: slot = &r.monoHigh; break;
      case ImagerRole::None: break;
    }
    if (slot != nullptr && !slot->valid()) *slot = d->id;
  }
  if (!r.eq.valid()) return std::nullopt;
  if (const Device* e = findDevice(p, r.eq).device) {
    if (const MetaInstance* m = e->metaAt("")) info.curve = meta::imagerCurve(m->data.get());
    if (const DeviceValue* mode = e->setting(meta::kImagerModeSetting); mode != nullptr && mode->value < 0.5)
      info.mode = dsp::ImagerMode::Linear;  // (BR17.G: absent = Minimum, the type's default)
  }
  info.complete = r.swap.valid() && r.wide.valid() && r.pan.valid() && r.scale.valid() && r.monoLow.valid() && r.monoHigh.valid() &&
                  r.image.valid() && r.scope.valid();
  return info;
}

}  // namespace pq::doc
