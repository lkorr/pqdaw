#pragma once

// GU.4 (SPEC §15 2026-11-06 "built GUIs"; docs/plans/GU.md "Phases" 4): the BUILT-IN MODULES made with the kit — group
// presets of atom blocks and value blocks with a panel of generic elements, built here (not files: the node menu and the
// browser paste them; a user saving one gets an ordinary .pqpreset group preset). They replace the meta modules of the
// same names (GU.f7: a file that still holds one is refused on load, as any non-block device):
//
//   Phase Accumulator   a group: In → [hz + Frequency] → × 2^(Pitch/1200) (cents_to_hz(Pitch, 1)) → phasor → + Phase
//                       → frac → × Amplitude → Out. The value blocks carry the old params' curves: Frequency 0 … 20 kHz
//                       exp0 (k 14), SIGNED (a wire may take it below 0: the phase runs backwards); Phase 0 … 1, WRAP;
//                       Amplitude 0 … 4; Pitch ±9600 cents (GU.5b: ±1200 over the middle half of the travel, as the
//                       old face's arc); and a constant 1 (the ratio's reference). Its panel (GU.5b): the old face — a
//                       body circle, four `arc` elements round it and the `orbit` in the middle. Phase modulation is
//                       a wire into Phase (its curve wraps).
//   VCA                 a group: In → mul ← Value → Out; the value block's curve is the VCA's law (dsp::CurvePreset::Vca,
//                       ±20000, the fine ±1 zone over 40 % of the travel), its knob at 0.7 (× 1). Its panel (GU.5b): the
//                       old face, one `dial` (the curve's ±1 / ±10 / ±100 points as its markers, range and curve in its
//                       popup).
//
// Both play exactly the atoms the meta modules' expansions scheduled (the Phase Accumulator bit for bit; the VCA's law
// is a curve now: the same function, evaluated by dsp::evalCurve / the curve atom instead of its own atom chain, and
// `mul` instead of the 2 ms smoothed gain: tests/app/test_module_presets.cpp).
//
// BS.4: here the catalogue, those two and the native-engine modules; the other modules are in modules_effects.h,
// modules_eq.h, modules_dynamics.h, modules_instruments.h, modules_math.h, modules_lanes.h, modules_reverb.h and
// modules_imager.h (include the ones used).
//
// Not RT code.

#include <array>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "pq/core/result.h"
#include "pq/document/ids.h"
#include "pq/document/model.h"
#include "pq/document/module_enums.h"
#include "pq/document/panel.h"
#include "pq/dsp/curve.h"

namespace pq::doc {

enum class ModuleKind : uint8_t {
  PhaseAccumulator, Vca, Wavetable, Envelope, Oscilloscope, Spectrum, Spectrogram, WavetableSynth,
  Utility, Saturator, Lfo, Operator,  // GU.10: the stock devices
  EqBand, Eq,                         // EQ.3
  DelayTap,                           // DT.1
  Noise,                              // NZ.1
  Compressor,                         // DY.4
  Limiter,                            // DY.6
  LevelMeter, LufsMeter, LoudnessHistory,  // VZ.4: the loudness analysers
  StereoField, StereoImage, PhaseScope,     // VZ.5: the stereo analysers
  BandLevels, Waveform,                    // VZ.6
  Waterfall, StereoSpectrogram,             // VZ.7: the 3D analysers
  Math,                                     // MX.2
  Sampler,                                  // SM.3
  Lanes, Merge, Unpack, Pack,               // FD.2: lane cables
  Spread,                                   // FD.3
  Matrix,                                   // FD.4
  Reverb,                                   // FD.6
  EnvelopeFollower,                         // EF.1
  Convolution,                              // CV.1
  StereoImager,                             // SI.1
  TransientDetector,                        // TD.1
  MultibandSplit,                           // MB.1
  DrumSampler,                              // DR.1
  DrumMachine,                              // DR.4: a Drum Sampler with roles on its pads + a Drum Sequencer before it
  AutoPan, AutoFilter,                      // FX.1
  Tuner,                                    // FX.3
  ChorusEnsemble, PhaserFlanger, EqThree,   // FX.2
  MultibandCompressor                       // MC.1
};
struct ModuleInfo {
  ModuleKind kind;
  std::string_view key;   // "phase_acc", "vca" (a menu / browser item: kModuleItemPrefix + key)
  std::string_view name;  // "Phase Accumulator", "VCA"
  std::string_view description;
  bool instrument = false;  // GU.8: an instrument group (spawned at a MIDI track's notes when its path is empty)
  // DR.4: a note device type (note_devices.h NoteDeviceType::id) the preset comes with: ops::addDevice puts one on the
  // track's notes link before the instrument (unless one of that type is already there). "": none. Pasting the
  // module's blocks alone (a rack chain, off the path) gives only the group.
  std::string_view noteDevice = {};
};
inline constexpr std::string_view kModuleItemPrefix = "module:";
// The modules that are offered, and those that are not (the Drum Machine is shelved, pq/views/shelved.h: a song that has one
// plays it). findModule, by key or name, knows both.
std::span<const ModuleInfo> moduleInfos() noexcept;
std::span<const ModuleInfo> shelvedModuleInfos() noexcept;
const ModuleInfo* findModule(std::string_view key) noexcept;
// SW.U2: what control `control` of module `module` (a ModuleInfo::key, Device::module) does, in a line without a full
// stop, for the info view (the views add the value, its units and range); "": none. `control` is a value block's name
// (an activator's: the block's name), else the engine's param / setting name (module_help.cpp).
std::string_view controlHelp(std::string_view module, std::string_view control) noexcept;
// SW.U3: what port `port` of module `module` carries, in a line without a full stop, for the info view (the project
// patch's pins); "": none. `port` is "In" / "Out" for the module's main input and output, else the key jackHelp makes.
std::string_view portHelp(std::string_view module, std::string_view port) noexcept;
// SW.U3: the key of jack `b` (an Input or Signal binding) on group `g`'s panel: "In" / "Out" for the group's own main
// ports, the port's name for another of its own, else the bound block's name ("Low", "B"; unnamed: the port's name).
std::string jackKey(const Project& p, const Device& g, const Binding& b);
// SW.U3: portHelp of g's module (else of the bound block's group's module) for jackKey; "": none.
std::string_view jackHelp(const Project& p, const Device& g, const Binding& b);

// The value blocks' names (also their panel labels) and the atoms' (Device::name).
inline constexpr std::string_view kPaFrequency = "Frequency", kPaPhase = "Phase", kPaAmplitude = "Amplitude",
                                  kPaPitch = "Pitch", kPaReference = "1";
inline constexpr std::string_view kVcaValueName = "Value";

// The roles of a built Phase Accumulator (its blocks' ids).
struct PhaseAccumulatorRoles {
  DeviceId group, freq, phase, amp, pitch, ref;  // the group, the value blocks
  DeviceId sum, ratio, pitched, phasor, addPhase, frac, out;  // the atoms
};
struct PhaseAccumulatorOptions {
  DeviceId id;                  // the group's id (invalid: a fresh one)
  DeviceId inGroup;             // the group it sits in (nested), or none
  std::string name;             // the group's name ("" = "Phase Accumulator")
  double freq = 0.0, phase = 0.0, amp = 0.5, pitch = 0.5;  // knob positions (the defaults: 0 Hz, 0, × 1, 0 cents)
  std::optional<dsp::Curve> freqCurve, phaseCurve, ampCurve, pitchCurve;  // (none: the module's own)
  enum class Feed : uint8_t { Hz, None } feed = Feed::Hz;  // what the In terminal feeds (the old chain input)
  bool active = true;
};
BlockSet phaseAccumulatorBlocks(IdSource& ids, const PhaseAccumulatorOptions& o = {}, PhaseAccumulatorRoles* roles = nullptr);
// The module's own control curves.
dsp::Curve phaseAccumulatorCurve(std::string_view control);  // kPaFrequency …

// VC.1 (user 2026-12-08: "a simple way to turn a vca into just an addition … a 1.0 dc signal already entered into a vca
// by default"): DC IN. The VCA holds a constant 1 (`dc`: a value block on a flat curve, a literal) wired into the
// multiplier's signal input as that input's NORMAL (model.h Wire::normal): it delivers only while no cable reaches the
// VCA's input, and only while the block is switched ON — the face's "DC" toggle is the block's activator
// (panel.h kActiveSetting: one undo step, structural). On and uncabled the VCA gives 1 × its gain: its knob plus
// whatever is cabled into the gain (an offset, an adder, a DC source) — and since the 1 is a literal the compiler folds
// the multiply away (the output IS the gain signal: no op per sample). Off (the default), or with a cable in the
// input, nothing changes. Nothing VCA-specific in the lowering or the engine.
inline constexpr std::string_view kVcaDcName = "DC";
inline constexpr uint32_t kVcaDcElement = 2;  // the toggle's panel element id
struct VcaRoles {
  DeviceId group, value, mul;
  DeviceId dc;  // VC.1
};
struct VcaOptions {
  DeviceId id;
  DeviceId inGroup;
  std::string name;  // "" = "VCA"
  double value = 0.7;  // the knob position
  std::optional<dsp::Curve> curve;  // none: the VCA's law (vcaCurve())
  bool plugged = true;              // the In terminal feeds the multiplier
  bool active = true;
  bool dcIn = false;                // VC.1: DC in on
};
BlockSet vcaBlocks(IdSource& ids, const VcaOptions& o = {}, VcaRoles* roles = nullptr);
// The VCA's curve: its law over [min, max] with fine zone `zone` (0: the default 0.4).
dsp::Curve vcaCurve(double min = -20000.0, double max = 20000.0, double zone = 0.0);

// ---- GU.7: modules around a NATIVE ENGINE (docs/plans/GU.md "Phases" 7, "One hierarchy") ----
// The Wavetable, the Envelope and the analysers (Oscilloscope, Spectrum, Spectrogram; VZ.4 Level Meter, LUFS Meter,
// Loudness History; VZ.5 Stereo Field, Stereo Image, Phase Scope; VZ.7 Waterfall, Stereo Spectrogram) are groups holding one native
// engine — a meta device (`meta:<type>`, a leaf: its expansion is its DSP; the analysers' is their tap) — wired
// In → the engine's chain input, its `out` → Out, with a panel that reproduces the engine's old face from elements:
//   Wavetable    the rich elements "drawtools" (mode switch, draw tools, the table selector), "harmonics" (the harmonic
//                editor), "wavetable" (the table display with the position slider and its keyframe markers) and
//                "warpmode" (the warp-mode glyphs) and WT.4 "wtbuttons" (Print, the oversampling cell), bound to
//                the engine's DATA; the phase slider and the fold / warp / sync knobs (WT.6: and a second row, pd /
//                drive / bias, with captions) generic elements bound to its controls
//   Envelope     "envelope" (the shape with its breakpoints and bends) bound to the engine's data; the amount slider a
//                generic slider; TD.2: `tabs` Gate | Trigger under the shape, bound to the engine's setting Mode
//   analysers    "scope" / "spectrum" / "spectrogram" / "levelmeter" / "lufsmeter" / "loudnesshistory" / "stereofield" / "stereoimage" /
//                "phasescope" / VZ.6 "bandlevels" / "waveform" / VZ.7 "waterfall" / "stereospectrogram" filling the panel,
//                bound to the engine's data (the display
//                state: saved, undoable); the engine's own tap feeds them
//   Noise        NZ.1 (docs/plans/NZ.md): "noise" (the trace of the output, the voices' dots, the colour's slope line)
//                bound to the engine's data; generic knobs Rate (shown in Rate clock) or a Sync menu (Sync clock: the
//                note values, kNoiseSyncItems), Smooth, Colour, Density, Steps, Min, Max, Seed; tabs (chips) bound to
//                the settings Clock (Rate | Sync | Note), Distribution (Uniform | Gauss), Restart (Play | Free | Note),
//                Voices (Voice | Shared). Its In is the engine's clock input (wired: a clock that overrides the setting)
// The engine is the one block inside; the elements' rects are the old face's (the views' rich kinds show the same
// sections of it). A Wavetable module at an instrument group's In hears the note's frequency, not its phase (a nested
// group's main input reads the note's Hz: GU.4): put a Phase Accumulator before it (QUESTIONS Q?-GU.7-a).
struct EngineRoles {
  DeviceId group, engine;
};
struct EngineModuleOptions {
  DeviceId id;       // the group's (invalid: a fresh one)
  DeviceId inGroup;  // the group it sits in, or none
  std::string name;  // "" = the module's name
  bool active = true;
};
// The engine type of an engine module ("wavetable" …), "" for the Phase Accumulator and the VCA.
std::string_view moduleEngineType(ModuleKind k) noexcept;
// The module built around engine type `typeId` (null: none): an engine module, or the Sampler for "sampler". The
// catalogues offer it instead of the bare engine (which stays a circuit block inside groups).
const ModuleInfo* moduleOfEngine(std::string_view typeId) noexcept;
BlockSet engineModuleBlocks(IdSource& ids, ModuleKind k, const EngineModuleOptions& o = {}, EngineRoles* roles = nullptr);
// The module's panel bound to engine block `engine` (the Phase Accumulator and the VCA: an empty panel).
Panel enginePanel(ModuleKind k, DeviceId engine);

// ---- GU.10: the stock devices as group presets (docs/plans/GU.md "One hierarchy") ----
// Utility, Saturator, the LFO and Operator are groups of atom blocks, value blocks and modules, each with a panel laid
// out like its old face (retired/stdlib/devices/<name>.panel.json); the default instrument of a new MIDI track too.
// What each keeps of the old patch (QUESTIONS Q?-GU.10-a lists what it leaves out):
//   Utility      the old patch's param-rate matrix term for term (channel mode, phase L / R, width, Mid/Side mode and
//                balance, mono, balance, gain with −70 dB = silence, mute) and its per-sample smoothed gains (gain /
//                gain_add, 2 ms, from their first value): the same arithmetic as the old device without bass mono and
//                the DC filter (both need a filter: no Filter module yet).
//   Saturator    drive (a smoothed gain) → seven of the old nine curves (each a nested group of the old sat_shape's
//                atoms) chosen by Type (a menu: a chain of muxes) → output (a smoothed gain) → soft clip → dry/wet (a
//                smoothed gain_add). No Waveshaper, Shaper (a drawn table), colour EQ (a filter) or HQ oversampling.
//   LFO          LF.1 (Live 12's LFO; "LFO" below): a free phasor or a song-synced phase, Hold, Retrigger, a nested
//                Wave group (7 shapes, Phase, Depth, Offset), Jitter, Smooth, on the group's Out (a modulation source:
//                no audio passes through); its panel has the display (a `plot` of Wave), the shape icons, the jack.
//   Operator     an instrument group of four operator rows A … D: In (the note's Hz) → × Coarse → Phase Accumulator
//                (Pitch = fine tune) → Wavetable (a sine) → Envelope (A's Amount = its level); FM by wires, D → C → B → A,
//                each Envelope × its row's Level into the next row's Phase Accumulator Phase (a per-voice cable into the
//                control: algorithm 1), only A's to Out; Level B … D start at 0, off at zero (model.h
//                kValueOffAtZeroSetting): an operator nobody hears is not compiled.
//                Its panel: Coarse / Fine / Level per row and the four Envelope panels embedded under A … D tabs.
//   default      an instrument group "Basic Synth": In → Phase Accumulator → Wavetable → Envelope (Amount 0.25) → Out.
// Every one is built here (the node menu, the browser and the Create menu paste moduleBlocks; createTrack the default).
struct StockModuleOptions {
  DeviceId id;       // the group's (invalid: a fresh one)
  DeviceId inGroup;  // the group it sits in, or none
  std::string name;  // "" = the module's name
  bool active = true;
};

// RD.1 (model.h Device::module): every builder above stamps its group with its definition's key (a module built inside
// another one too: the Wavetable Synth's Envelope is an "envelope"). The definition of `key` — a ModuleInfo::key (its
// moduleBlocks) or kDefaultInstrumentKey (defaultInstrumentBlocks) — with ids from 1, the group first; nullopt: no such
// definition. What ops::resetModule rebuilds a group's values from.
std::optional<BlockSet> moduleDefinition(std::string_view key);
bool hasModuleDefinition(std::string_view key) noexcept;  // moduleDefinition(key) would give one (nothing built)

}  // namespace pq::doc
