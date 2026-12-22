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
#include "pq/document/math_expr.h"
#include "pq/document/model.h"
#include "pq/document/module_enums.h"
#include "pq/document/panel.h"
#include "pq/dsp/conv_irs.h"
#include "pq/dsp/curve.h"
#include "pq/dsp/imager.h"
#include "pq/meta/sampler.h"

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
  ChorusEnsemble, PhaserFlanger, EqThree    // FX.2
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
std::span<const ModuleInfo> moduleInfos() noexcept;
const ModuleInfo* findModule(std::string_view key) noexcept;  // by key or name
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

// ---- GU.8: the example instrument (docs/plans/GU.md "Phases" 8) ----------------------------------------------------
// The Wavetable Synth: an instrument group (makeInstrumentGroup: 16 voices) built only from the modules above —
//   In (the notes) → Phase Accumulator (Osc: its Pitch on the panel) → Wavetable → Envelope → Out
//   LFO n (n = 1, 2): a free Phase Accumulator (its In unplugged: a ramp at its Frequency, restarting per note) →
//                     Wavetable (oversampling ×2: an LFO) → mul ← Depth (a value block) → a Units wire into
//                     LFO 1: the oscillator Wavetable's `position` (Depth 0 … 1)
//                     LFO 2: the oscillator's Pitch value block (Depth 0 … 1200 cents: vibrato)
// Its panel: a `tabs` element "Osc|Env|LFO 1|LFO 2" (unbound: view state), the Pitch knob always shown, and per tab the
// child modules' panels embedded (GU.6): Osc the Wavetable, Env the Envelope, LFO n its Phase Accumulator (the rate on
// its Frequency arc), its Wavetable (the shape) and its Depth knob. Everything is per voice (inside the instrument).
struct WavetableSynthRoles {
  DeviceId group;
  PhaseAccumulatorRoles osc;
  EngineRoles wavetable, envelope;
  PhaseAccumulatorRoles lfo[2];
  EngineRoles lfoShape[2];
  DeviceId depth[2], mul[2];
  uint32_t tabs = 0;      // the tabs element's id
  uint32_t pitchKnob = 0;
};
inline constexpr const char* kSynthTabs = "Osc|Env|LFO 1|LFO 2";
BlockSet wavetableSynthBlocks(IdSource& ids, DeviceId inGroup = {}, WavetableSynthRoles* roles = nullptr);

// ---- SM.3: the Sampler (docs/plans/SM.md "Decisions", "Where it sits") ---------------------------------------------
// An instrument group (makeInstrumentGroup: 16 voices) around the native engine `meta:sampler` (pq/meta/sampler.h):
//   In (the note's Hz) → Sampler engine `hz`;  voice.key (an atom block) → its `key` (Slice: slice key − 36)
//   engine out (stereo) → Filter (an EQ band: Low Pass 20 kHz, SWITCHED OFF: it passes the sample by and costs
//                         nothing until switched on) → Amp (mul) → Out
//   Envelope (its In unplugged: the envelope itself, amount 0.5) → Amp's other input (a mono envelope × the stereo
//                         sample: the Envelope's own `in` is mono)
//   engine gateOut (1 / 0) → the Envelope's gate (a Bool input: it reads the wire > 0, lower.h's compare): Classic
//                         follows the note; One-Shot / Slice (Trigger) stay high until the sample ends, so the
//                         envelope releases there
//   LFO (the stock LFO, SWITCHED OFF): from its jack a Travel wire (a quarter of the travel) into the Filter's Frequency
// The voices end when the enders behind Out are done (lower.h "end", BR.C): the Envelope, whose gate is the engine's
// gateOut, so a One-Shot voice lasts to the sample's end plus the release. Everything is rewirable once the group is
// opened.
// Its panel (SM.10): the closed face — an oval 152 × 84 (a `shape` ellipse: the block is that oval, its ports orbit it)
// with the engine face's `samplewave` section (the waveform, the voices' playheads), mini knobs Transpose · Filter
// (the Filter's Frequency) · Volume (the engine's Gain) with their names under them and the Expand chevron (a `fold`,
// look chevron, folded by default; Panel::fit; a double-click on the waveform toggles it) — and, open, the EXPANDED
// PANEL (SM.11 / SM.17, kSamplerPanelW wide). Beside the oval: the mode row (kSamplerModes, the engine's mode), the root
// field and the Warp row (the warp mode as a radial menu — in Slice mode the cells Off | Re-Pitch, a stored stretch
// mode showing as Off — and the sample's BPM while it warps; none in Gran mode). Under it the waveform editor
// (`sampleedit`), then the fold sections Sample (not in Gran mode: gain, transpose, detune; Classic: loop cells, loop
// fade; One-Shot / Slice: fades, Trigger | Gate), Warp (only while Beats / Tones / Texture / Complex Pro is chosen
// outside Slice and Gran: that mode's controls), Slices (Slice mode only), SM.13 Granular (Gran mode only; GV.1 grouped
// by what each control shapes: Source — Position, Scan, Spray, Freeze, and Gain; the grain mode cells, the grains,
// Harmonic; the grain lens `grainlens` (the shape cells in it) over Size, Transpose, Detune; the grain stream
// `grainstream` over Density, pitch and pan spray; the harmonic n/d chips `sampleharm`), Envelope, Filter, LFO
// (their panels embedded, GU.6; the Filter and LFO on / off switches beside their headers, bound to their activators:
// kActiveSetting). Sample and the mode's own section are open by default, the embedded three folded. SM.13: in Gran
// mode the closed face's mini knobs are Position · Size · Density. SM.17: a choice of 2 – 3 values is cells (`tabs`),
// of 5 or more a radial menu (`menu`, look "radial"; GV.1: the grain shape is its five window glyphs in the lens).
struct SamplerRoles {
  DeviceId group, engine, key, amp;  // the group, meta:sampler, the voice.key block, the amp (mul)
  DeviceId padKey;                         // DR.1: a drum pad's Pad Key constant (invalid: the stock Sampler)
  DeviceId filter, filterFrequency;        // the EQ band group and its Frequency value block
  EngineRoles envelope;
  DeviceId lfo, lfoOut;                    // the LFO group, the block its jack is (the Travel wire leaves it)
  // DS.1: the Pitch Envelope (an Envelope module, switched off until wanted) and its Amount (a value block, cents):
  // Amount → the envelope's In, its Out → the engine's `pitch` (cents added to the transpose). Off, its wire is
  // inactive: the engine's pitch input is unwired and the path costs what it did.
  EngineRoles pitchEnv;
  DeviceId pitchAmount;
  // DS.4: a drum pad's PITCH FROM NOTES (invalid: the stock Sampler): a group (RackRole::NotePitch, switched off until
  // wanted) whose Out → the engine's `pitch`: the note's pitch in cents above its Pad Key's —
  // hz_to_cents(voice.hz, ref = MIDI key 0's Hz) − 100 · Pad Key. Off, its wire is inactive (no cost, the recorded pitch).
  DeviceId notePitch;
  uint32_t tabs = 0;                       // the mode row's (a tabs element bound to the engine's mode) id
  uint32_t expand = 0;                     // SM.10: the Expand chevron's (a fold element) id
};
inline constexpr float kSamplerFaceW = 152.0f, kSamplerFaceH = 84.0f;  // SM.10: the closed face (the oval)
inline constexpr float kSamplerPanelW = 340.0f;  // SM.11: the expanded panel's width
inline constexpr double kPitchEnvMaxCents = 4800.0;  // DS.1: the Pitch Envelope's Amount, ± four octaves
struct SamplerOptions {
  DeviceId id;       // the group's (invalid: a fresh one)
  DeviceId inGroup;  // the group it sits in, or none
  std::string name;  // "" = "Sampler"
  uint32_t sample = 0;                         // a SampleId value (0: none)
  std::vector<float> slices;                   // slice start frames
  double rootHz = meta::kSamplerDefaultRoot;   // the engine's root
  uint32_t mode = 0;                           // meta::SamplerMode
  bool active = true;
  // DR.1 (drum_kit.h): ≥ 0: a DRUM PAD's Sampler on that key (0 … 127). It differs from the stock one in four places:
  //   pitch     In is not wired to the engine's `hz`: the sample plays at its recorded pitch whatever the note
  //             (Transpose / Detune still move it)
  //   trigger   the engine's `gate` is voice.gate · (voice.key == Pad Key) — Pad Key a constant value block of role
  //             RackRole::PadKey — so only its own key's notes start it; on any other note it stays silent and done
  //   level     × voice.velocity ^ kPadVelocityCurve after the Amp (lattice's drum law)
  //   envelope  flat: attack 0, sustain 1, amount 1, release 20 ms (the sample's own shape; One-Shot's fades shorten it)
  // DS.4: and a "Pitch from notes" group (SamplerRoles::notePitch), off: switched on, the pad follows the note's pitch
  // relative to its key (the Drum Sequencer's pitch values; drum_kit.h ops::setDrumPitchFromNotes).
  int32_t padKey = -1;
};
inline constexpr double kPadVelocityCurve = 1.4;
inline constexpr const char* kSamplerModes = "Classic|One-Shot|Slice|Granular";  // SM.11: the mode row (the engine's mode; SM.6: + Granular)
BlockSet samplerBlocks(IdSource& ids, const SamplerOptions& o = {}, SamplerRoles* roles = nullptr);

// ---- DR.1: the Drum Sampler (docs/plans/DR.md "DR.1"; pq/document/drum_kit.h) -----------------------------------------
// An instrument group (16 voices) holding a rack of kDrumPads (16) pads: In → every chain "Pad k" → Out, each chain
//   In → Sampler (samplerBlocks, SamplerOptions::padKey = kDrumFirstKey + k, One-Shot) → [single-signal] → Mixer → Out
// (drum_kit.h says what a pad, its key, its role and its choke group are). Every pad starts empty, untagged, unchoked.
// Its panel (kDrumFaceW × kDrumFaceH): the PAD GRID (`drumpads`, 4 × 4, pad 1 bottom left: a click selects the pad and
// auditions it, a sample dropped on a pad becomes its sample), and under it the SELECTED PAD — its role (`drumrole`: a
// radial menu), its choke group (a number), its Sampler's face (an embedded panel that follows the selection: the
// embed's "pick"), the chain's Volume and Pan. The selection is view state of the panel (PanelTarget::viewValue of the
// grid's element, key "pick"): not saved, no undo step. DS.1: the Sampler face's chevron opens the pad's FULL Sampler
// panel in place (the embed "grow"s: panel.h kEmbedGrowField); the Volume and Pan move down under it, the frame grows.
struct DrumSamplerRoles {
  DeviceId group;
  std::array<DeviceId, 16> chains{}, samplers{}, engines{};
  uint32_t pads = 0, role = 0, embed = 0;      // element ids: the grid, the role menu, the embedded Sampler face
  uint32_t pitch = 0;                          // DS.4: the Pitch from notes switch (under the Volume and Pan)
  std::array<uint32_t, 16> choke{}, volume{}, pan{};  // per pad (shown while it is selected)
};
struct DrumSamplerOptions {
  DeviceId id;       // the group's (invalid: a fresh one)
  DeviceId inGroup;
  std::string name;  // "" = "Drum Sampler"
  // DR.4: the Drum Machine's kit — pads 1 … 13 tagged Kick, Snare, Hat, Open Hat (the hats in choke group 1), Tom ×3,
  // Crash, Ride, Bell, Perc ×2, Shaker (a role counts once its pad has a sample); the group stamped "drum_machine".
  bool machine = false;
};
inline constexpr float kDrumFaceW = 196.0f, kDrumFaceH = 334.0f;  // DS.4: + the Pitch from notes row
inline constexpr float kDrumPadW = 43.0f, kDrumPadH = 30.0f, kDrumPadGap = 4.0f, kDrumGridX = 6.0f, kDrumGridY = 6.0f;
inline constexpr std::string_view kDrumPadsKind = "drumpads", kDrumRoleKind = "drumrole";
inline constexpr std::string_view kDrumPitchKind = "drumpitch";  // DS.4: the kit's Pitch from notes switch (drum_kit.h)
inline constexpr std::string_view kEmbedPickField = "pick";    // an embed with several Panel bindings: the element id
                                                                // whose view value "pick" chooses the one shown
BlockSet drumSamplerBlocks(IdSource& ids, const DrumSamplerOptions& o = {}, DrumSamplerRoles* roles = nullptr);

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
//                (Pitch = fine tune) → Wavetable (a sine) → Envelope (Amount = level); FM by wires, D → C → B → A, each
//                Envelope into the next row's Phase Accumulator Phase (a per-voice cable into the control: algorithm 1),
//                only A's to Out; B … D at level 0.
//                Its panel: Coarse / Fine / Level per row and the four Envelope panels embedded under A … D tabs.
//   default      an instrument group "Basic Synth": In → Phase Accumulator → Wavetable → Envelope (Amount 0.25) → Out.
// Every one is built here (the node menu, the browser and the Create menu paste moduleBlocks; createTrack the default).
struct StockModuleOptions {
  DeviceId id;       // the group's (invalid: a fresh one)
  DeviceId inGroup;  // the group it sits in, or none
  std::string name;  // "" = the module's name
  bool active = true;
};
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
  // same shape, Depth, Offset, Jitter and Smooth (its own random draws) in a second group "Wave R". Out stays the left
  // channel; outR is read by the module that embeds it (Auto Pan, Auto Filter).
  DeviceId stereoPhase, spin, waveR, outR;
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

// ---- EQ.3: the band and the EQ (docs/plans/EQ.md "Structure") ------------------------------------------------------
// BAND (module:eq_band): a group In → svf atom → Out whose value blocks carry a `bandRole` setting (found by role, never
// by name, as racks.h's rackRole):
//   Frequency  0 … 20 kHz on one Exp segment of bend ln 2001: the knob travel t is the response display's axis
//              x = log(1 + f / 10 Hz) / log(2001) exactly (f = 10 Hz · (2001^t − 1)) → the svf's cutoff
//   Q          0.1 … 40, octave law → q
//   Gain       ±24 dB (a dB curve with the DbToGain output: the block gives the linear gain the svf's `gain` takes)
//   Stages     1 … 64, stepped → the svf's const input `stages` (a structural value: lower.h "Structural value blocks")
//   Type       0 … 7, stepped, the svf modes in their order (kBandTypeItems) → the const input `mode`
// Bell and Notch run one stage whatever Stages says (the atom's rule). Bypass = the band group switched off.
// EQ (module:eq): value blocks Mode (Stereo | L/R | M/S, stepped: structural), Output (±24 dB) and Edit Chain (the strip's
// A / B tabs; feeds nothing), each with an `eqRole`; two chain groups with a `bandChain` setting (1 = A, 2 = B) holding
// bands in series (In → band → … → Out; an empty chain wires In to Out); the matrix as literal muxes on Mode:
//   Stereo  In → A → Out (B and the matrix folded away: no op of theirs is scheduled)
//   L/R     channel 0 → A, channel 1 → B, pack(A, B)
//   M/S     M = (L + R)/2 → A, S = (L − R)/2 → B, pack(M + S, M − S)
// then a smoothed gain by Output. Its panel: the `response` display (EQ.4; its analyser on the EQ's Out, its input dimmed)
// with the `phase` strip under it, the Mode menu, the Output knob, the chain tabs (L|R or M|S, shown when Mode ≠ Stereo)
// and the BAND STRIP: per band of each chain a column — a plate bound to the band (lit while it is selected on the
// display), its Type as a `bandtype` glyph menu, Hz, Q, a gain slider for the gain types, Stages for the others —, chain
// A's shown in Stereo or when the tabs pick A, chain B's when they pick B. The ops (edit_ops.h "EQ") lay the strip out
// again.
enum class BandRole : uint8_t { None = 0, Frequency, Q, Gain, Stages, Type };
enum class EqRole : uint8_t { None = 0, Mode, Output, EditChain };
inline constexpr std::string_view kBandRoleSetting = "bandRole", kEqRoleSetting = "eqRole";
inline constexpr std::string_view kBandChainSetting = "bandChain";  // a chain group: 1 = A, 2 = B
// Band solo (ops::setBandSolo): the soloed band carries kBandSoloSetting = 1, each other band of its chain the active
// state it had (kSoloRestoreSetting 0 / 1) while it is held off.
inline constexpr std::string_view kBandSoloSetting = "bandSolo", kSoloRestoreSetting = "soloRestore";
inline constexpr const char* kBandTypeItems = "Low Pass|High Pass|Band Pass|Notch|Bell|Low Shelf|High Shelf|All Pass";
inline constexpr const char* kEqModeItems = "Stereo|L/R|M/S";
inline constexpr const char* kOversampleItems = "1×|2×|4×|8×";  // TX.group-oversample: a group's `oversample` (model.h)
inline constexpr uint32_t kMaxBandsPerChain = 32;
inline constexpr double kBandMaxHz = 20000.0, kBandAxisHz = 10.0;  // the Frequency curve: f = 10 · (2001^t − 1)
// EqMode: module_enums.h.
BandRole bandRole(const Device& d) noexcept;
EqRole eqRole(const Device& d) noexcept;
uint32_t bandChainOf(const Device& d) noexcept;  // 1 / 2, 0: not a chain group
// Whether a svf mode has a gain (Bell, Low Shelf, High Shelf) / honours Stages (not Bell, Notch).
bool bandTypeHasGain(uint32_t type) noexcept;
bool bandTypeHasStages(uint32_t type) noexcept;
dsp::Curve bandFrequencyCurve();

struct BandInfo {
  DeviceId group;
  DeviceId frequency, q, gain, stages, type;  // the role blocks (invalid: missing)
};
struct EqInfo {
  DeviceId group;
  DeviceId mode, output, editChain;
  DeviceId chain[2];               // A, B
  std::vector<BandInfo> bands[2];  // per chain in series order (In → … → Out; bands off the series after them)
};
// The band group `band` (a group holding a Frequency role block), nullopt: not one.
std::optional<BandInfo> bandInfo(const Project& p, DeviceId band);
// The EQ group `eq` (a group holding chain groups A and B), nullopt: not one.
std::optional<EqInfo> eqInfo(const Project& p, DeviceId eq);
// The EQ (and chain index 0 / 1) a band sits in, nullopt: none.
std::optional<std::pair<EqInfo, uint32_t>> eqOfBand(const Project& p, DeviceId band);
// A value block's value in its curve's units (dB for a gain).
double valueBlockUnits(const Device& valueBlock) noexcept;
// BR17.G: the latency device `d` (a block, a module, any group) REPORTS, in seconds — the largest of its `latency` /
// `lead` atoms (frames at 48 kHz + time: a cabled value block's units, else the atom's param) and its Imager EQ
// engines in Linear mode (dsp::kImagerLatencySeconds), at any depth. The largest, not a sum: a module's lookaheads sit
// on parallel paths (the Limiter's audio and detector). 0: none. What the circuit's cable tag shows (display only; the
// compiler's graph::pathLatency is the truth for plugin-delay compensation).
double reportedLatencySeconds(const Project& p, DeviceId d);

struct EqBandOptions {
  DeviceId id;       // the group's (invalid: a fresh one)
  DeviceId inGroup;  // the chain group it sits in, or none
  std::string name;  // "" = "Band"
  uint32_t type = 4; // dsp::SvfMode (Bell)
  double freqHz = 1000.0, q = 0.70710678118654752, gainDb = 0.0;
  uint32_t stages = 1;
  bool active = true;
};
BlockSet eqBandBlocks(IdSource& ids, const EqBandOptions& o = {});
BlockSet eqBlocks(IdSource& ids, const StockModuleOptions& o = {});
// `panel` with its band strip laid out again for `bands` (A, B): the elements tagged as strip columns replaced, the
// panel's width (and its plate) following the longest chain. Element ids: fresh ones past the panel's.
Panel layEqStrip(const Panel& panel, const std::vector<BandInfo> (&bands)[2]);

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

// ---- DY.4: the Compressor (docs/plans/DY.md "DY.4"; SPEC §8 Compressor, sidechain) -------------------------------------
// A group of atom and value blocks (no native engine), stereo, everything block-wise (the only recursion is inside the
// `follow` kernel):
//   detector  det = mux(Sidechain, In, lerp(In, SC, SC Mix)) — SC is the child group "Sidechain" (its In is where a cable
//             from another track lands: a compensated sidechain, lower.h "Sidechains"; inside: an EQ Band child group
//             (High Pass 100 Hz) chosen by "EQ On" (off), then a smoothed Gain); Sidechain is set to 1 by the cablesource
//             picker when a source is picked (0 at None)
//   level     Detector 0 Peak: max(|L|, |R|) (linked); 1 RMS: sqrt(window(max(L², R²), 5 ms, mean)) (Q261: the
//             detector and the law are two switches, so RMS expansion works)
//   envelope  Env Log (default): dB = fast_gain_to_db(max(level, 1e-6)) → Gain Computer → follow(GR, Attack, Release);
//             Env Lin: follow(level, Attack, Release) → dB → Gain Computer. Auto release (Auto 1): the follower is
//             max(follow(·, a, rel / 4), follow(·, a, rel · 4) − 3 dB) — on GR (Log: minus 3 dB of reduction) or on the
//             level (Lin: × 10^(−3/20)): a short transient recovers at rel / 4, a long stretch of compression lets go of
//             its last 3 dB at rel · 4
//   computer  the child group "Gain Computer" (memoryless: In = level dB, Out = reduction dB ≥ 0; its own value blocks
//             Threshold, Ratio, Knee): s = over = x − T (Law 0 Compress) or under = T − x (Law 1 Expand), k = clip(s + W/2, 0, W),
//             body = k² / (2·max(W, 1e-3)) + max(0, s − W/2); Compress GR = (1 − 1/R)·body; Expand (downward, slope R
//             below T) GR = min((R − 1)·body, 70 dB). The `transfer` element draws it (units db, output reduction)
//   output    GR = max(env, 0) (the block "GR": the meter's and the jack's signal, a cable source like any output);
//             g = fast_db_to_gain(Makeup − GR); out = latency(In, 0, Lookahead) · gain_add(1, g − 1, Dry/Wet) (the dry /
//             wet a smoothed mono gain on the delayed input: dry + w·(wet − dry) with wet = dry·g, one stereo multiply);
//             Listen 1: Out = det (what the detector hears)
// Stepped switches (Detector, Law, Envelope, Auto, Sidechain, EQ On, Listen) lower as literals (lower.h "Structural value
// blocks"): a change recompiles and only the chosen path is computed. Lookahead (0 / 1 / 10 ms: a stepped curve in
// seconds, its positions 0, ½, 1) feeds latency's const `time` (constFeeds): the delay and the reported latency are
// round(la · sr) samples (PDC follows; a change recompiles). Value blocks are found by name (Device::name).
// Panel: the transfer display, the GR (reduction) and Out (level, on the module's output) meters with their labels
// and dB scales (AU.dsp, RB-DY L13), the GR jack; knobs Threshold, Ratio, Attack, Release, Knee, Makeup, Dry/Wet; Auto
// under Release; chips Envelope (under Knee), Lookahead, Detector, Law; the Sidechain section (cablesource, Gain, Mix,
// EQ On + Frequency, Listen).
// Sleep (AU.dsp, RB-DY H4; pq/graph/schedule.h "Sleep plan"): on a silent input the Gain Computer's input is the
// −120 dB floor, its reduction a constant (whatever the controls), so the followers converge on it (or decay, Lin) and
// the region sleeps once they rest; the reduction releases to 2^-30 dB first (≈ 24
// release time constants, Auto: of rel · 4: QUESTIONS Q?-AU.dsp-a).
inline constexpr double kCompressorRmsSeconds = 0.005;
inline constexpr double kCompressorExpandCapDb = 70.0;
inline constexpr double kCompressorAutoOffsetDb = 3.0;
BlockSet compressorBlocks(IdSource& ids, const StockModuleOptions& o = {});

// ---- DY.6: the Limiter (docs/plans/DY.md "DY.6"; SPEC §8 Limiter) -------------------------------------------------------
// A group of atom and value blocks (no native engine), stereo, block-wise like the Compressor. With la the Lookahead
// (1.5 / 3 / 6 ms: a stepped curve in seconds, positions 0 / ½ / 1, feeding the const `time` of the windows and the
// delay: constFeeds) and L = round(la · sr):
//   src     In · Gain (a smoothed gain; Gain −12 … +24 dB). Link: Stereo (one gain for both) or L-R (a gain per
//           channel); M-S was removed (Q266, user 2026-11-13: it hard-clipped up to 6 dB)
//   det     True Peak off: latency(|src|, 7) — Stereo linked as max(|L|, |R|), else per channel; True Peak on:
//           latency(truepeak(src), 1) (linked the same way). Both are 7 frames behind src (truepeak's fixed group delay
//           6, plus 1), so toggling True Peak never changes the audio's delay or the reported latency
//   r       max(0, fast_gain_to_db(det) − Ceiling) (dB over the ceiling; fast_ errors ≤ ~1e-6 relative)
//   h       window(r, la, max); g = follow(h, 0, Release) (instant attack; Auto: the Compressor's law, max(follow(h, 0,
//           rel / 4), follow(h, 0, rel · 4) − 3 dB)); b = window(g, la, mean) — the reduction (dB ≥ 0: the meter's)
//   out     latency(src, 6, la) · fast_db_to_gain(−b), then clip(·, −c, c), c = 10^(Ceiling / 20)
// Why the gain alone keeps a sample under the ceiling (Link Stereo / L-R): the output at frame n is src[n − 6 − L], whose
// det is r[m], m = n − L + 1 (det is 7 frames behind src). h[k] (k = n − L + 1 … n) is a max over r[k − L + 1 … k],
// which holds r[m] for every such k, and the follower's instant attack keeps g[k] ≥ h[k] ≥ r[m]: b[n], the mean of
// those L values, is ≥ r[m], so |out| ≤ |src|·10^(−r[m]/20) ≤ c. The final clip only trims float rounding (≈ 1e-6).
// An inf sample is ignored by the detector (window / follow read it as 0: AU.dsp, RB-DY M4) and clipped at c in the
// audio; a huge finite one (1e30: ~600 dB) is a signal like any other and releases by the release law.
// True Peak: r[m] also covers the interpolants between src[n − 6 − L] and the next sample, so the reconstructed output
// stays within the estimator's error (≤ 0.2 dB) of the ceiling.
// Reported latency = L + 6 in both True Peak modes. Every switch (Auto, Link, True Peak) is a stepped value block reaching
// muxes: literals, only the chosen path is scheduled (the default: one window pair, two followers (Auto), no truepeak,
// one linking max). Panel: knobs Gain, Ceiling, Release; Auto; chips Lookahead, Link (Stereo | L-R), True Peak; the
// reduction meter (on b) and the output level meter (on the clip), labelled, with dB scales (AU.dsp, RB-DY L13).
// Sleep (AU.dsp, RB-DY H4): fast_gain_to_db of a silent detector is −inf, so r is exactly 0 for any finite Ceiling
// and its windows and followers decay; the region sleeps once the reduction has released to 2^-30 dB.
inline constexpr double kLimiterDetectorDelay = 7.0;  // frames det runs behind src (truepeak's 6 + 1)
BlockSet limiterBlocks(IdSource& ids, const StockModuleOptions& o = {});

// ---- EF.1: the Envelope Follower (sidechain ducking by cable; user 2026-12-06) -----------------------------------------
// A group of atom and value blocks (no native engine), stereo, block-wise like the Compressor, whose pieces it shares
// (modules.cpp sidechainSection, linkedLevel): the level of a signal as a MODULATION SOURCE. MX.5 (user 2026-12-06: "it
// literally should just be creating a value from 0 to 1 ... the signal im trying to duck should just be multiplied by
// the envelope"): what reaches it is ONLY the detector's signal, and its OUTPUT IS Env — no audio passes through.
//   detector  det = mux(Sidechain, In, lerp(In, SC, SC Mix)): the Compressor's Sidechain section without Listen (the
//             child group "Sidechain" with its EQ Band and Gain, the cablesource picker, Mix)
//   level     Detector 0 Peak: max(|L|, |R|) (linked); 1 RMS: sqrt(window(max(L², R²), 5 ms, mean)); times Gain
//             (−24 … +24 dB, the block's linear gain: one mono multiply)
//   envelope  follow(level, Attack, Release) (the Compressor's ranges; defaults 5 ms / 150 ms)
//   Env       the block "Env" = clip(e, 0, 1) with e the envelope (Scale 0 Lin) or 1 + dB(max(envelope, 1e-3)) / 60
//             (Scale 1 dB: −60 … 0 dB over 0 … 1), declared 0 … 1 by its clip (wire_depth.h: a unipolar Depth source)
//   output    Out = lead(Env, Lookahead) (0 / 1 / 5 / 10 / 20 ms: a stepped curve in seconds at the positions 0, ¼, ½, ¾,
//             1 feeding lead's const `time`; a change recompiles): Env as it is, REPORTING the Lookahead as latency
//             (pq/graph atoms "lead"). Every cable that meets it at a top-level block — the audio into Math In A beside
//             Env into In B, the audio into a VCA whose gain Env modulates — is delayed by that much (lower.h "Aligned
//             cables"), and the track's output reports it (PDC delays the other tracks), so Env LEADS what it ducks by
//             the Lookahead (tests/app/test_envelope_follower_module.cpp).
// Its Env element (a modsource: drag onto a knob for a Depth cable) and its Out jack (a plain cable into any input: Math
// In B, an Oscilloscope) both give the output. Stepped switches (Detector, Scale, Sidechain, EQ On) lower as literals:
// only the chosen path is computed, and with nothing reading the output (no cable, no display) nothing is scheduled.
// Panel: the scope (the level and Env as two traces of one tap, 0 at the bottom rule, 1 at the top), Env and Out; knobs
// Gain, Attack, Release; chips Detector, Scale, Lookahead; the Sidechain section.
// Sleep: on a silent input the level is 0, the follower decays to 0 and the region sleeps like the Compressor's.
inline constexpr double kEnvelopeFollowerDbRange = 60.0;
BlockSet envelopeFollowerBlocks(IdSource& ids, const StockModuleOptions& o = {});

// ---- TD.1: the Transient Detector (docs/plans/TD.md "TD.1"; pq/dsp/transient.h) ---------------------------------------
// A group of atom and value blocks around the `transient` atom (LHI Audio ST4b's detector): stereo in, NO audio out (EF
// precedent). Its pieces:
//   detector  det = the Envelope Follower's sidechain section (sidechainSection without Listen: In, or lerp(In, SC, Mix)
//             with Sidechain on); its two channels (`channel` 0 / 1) each through a `lead` of Lookahead, into
//             transient(L, R, Threshold, Retrigger, Focus)
//   outputs   Out (the group's main output) = Bang, the atom's `bang`: a Bool, true for exactly one sample when the
//             transient Amount reaches Threshold (re-armed below max(Threshold − 0.1, Threshold / 2) once Retrigger has
//             passed). Amount = the atom's `out`, 0 … 1 (wire_depth: a unipolar source), on the panel's Amount
//             modsource (drag onto a knob: a Depth cable) and its Amount jack (a plain cable from the atom's output).
//   controls  Threshold 0 … 1 (default kTransientThreshold 0.5, tuned on the fixtures), Retrigger 5 … 500 ms (30 ms),
//             Focus 250 Hz … 4 kHz (1 kHz: the prefilter's centre; coefficients per block), Lookahead 0 / 1 / 2 / 5 /
//             10 ms (BR17.G: 0 ms by default — no latency unless chosen; a stepped curve feeding the leads' const `time`: a
//             change recompiles)
//   lookahead the `lead`s REPORT Lookahead as latency on both outputs (they follow the leads), so the cables that meet
//             them at a top-level block are aligned (lower.h "Aligned cables"; the track reports it, PDC): the bang fires
//             at, or up to Lookahead before, the transient's first sample in the aligned audio (its detection delay is
//             ≤ 54 samples on the drum fixture at the default Threshold).
// Bang into an Envelope's gate in Mode Trigger (pq/meta/envelope.h) starts a one-shot per transient.
// Panel (TD.2): a scrolling trace scope (2 s; views trace_element.cpp "scroll") of the input level max(|L|, |R|) after
// the leads (grey; three element-wise atoms for the scope), Amount (accent) and the bangs as ticks, with the Threshold as
// the scope's level line (its Control binding after the signals: dragged on the scope); knobs Threshold, Retrigger,
// Focus; Amount (modsource + jack) and Bang (Out's jack); Lookahead chips; the Sidechain section. Sleep: the atom's state decays under silence and is flushed
// (Amount exactly 0, no bang); with nothing reading the outputs nothing is scheduled.
BlockSet transientDetectorBlocks(IdSource& ids, const StockModuleOptions& o = {});

// ---- MB.1: the Multiband Split (docs/plans/TD.md "MB.1"; pq/dsp/crossover.h) -----------------------------------------
// module:multiband_split: a stereo input split into 2 … 5 bands (the group setting kMultibandBandsSetting; default 3),
// each band an OUTPUT of its own — a pass-through child group whose main output is the band's jack on the panel and
// whose members are the band's value blocks Gain (±24 dB), Mute and Solo (0 / 1 switches: params, automatable). A band
// IS its child group (a stable id); its name is a label from its position for the count (2 bands: Low, High; 3: Low,
// Mid, High; 4: Low, Low-Mid, High-Mid, High; 5: Low, Low-Mid, Mid, High-Mid, High), renamed when the count changes.
// Inside, atom and value blocks only: channel L / R → the native `crossover` atom (pq/dsp/atoms.h "Stereo": the
// phase-compensated LR tree, `bands` a const setting, `slope` the Slope value block (6 | 12 | 24 dB/oct, a structural
// value: lower.h "Structural value blocks"), f1 … the Crossover value blocks (20 Hz … 20 kHz, octave law; the atom keeps
// them ≥ 1/6 octave apart, clamped per sample) → per band pack(L, R) → `gain` (smoothed) by Gain · (1 − Mute) ·
// (1 − any Solo · (1 − Solo)) → the band's child group. Every band's output also goes into Out (the group's main output
// is their sum: the input through the crossovers' allpasses, shaped by the gains, mutes and solos). Stereo-bound
// (stereoInput): on a cable of stereo lanes it runs once per lane (lane_replicate), every band jack carrying the lanes.
// Roles (kMultibandRoleSetting, by POSITION; never by name): the Slope, the Crossover value blocks (Crossover + c, lowest
// first), the band child groups (Band + b, lowest first) and their Gain / Mute / Solo.
// ops::setMultibandBands changes the count without destroying work (one undo step; orchestrator, QUESTIONS Q?-MB.1-a):
// ADDING a band splits the widest band (in octaves; the outer bands bounded at 20 Hz / 20 kHz) with a new crossover at
// its log-centre — every band keeps its group (cables, Gain / Mute / Solo, automation) and every crossover its value;
// the split band stays the lower half, the new band (a fresh group) is its upper half. REMOVING a band drops the TOP
// band: its group with its cables and the highest crossover go, the band below extends to 20 kHz. The default
// frequency tables (2: 500 Hz; 3: 200 / 2 kHz; 4: 125 / 450 / 3.5 kHz; 5: 100 / 400 / 1.5 k / 5 kHz) are a fresh
// module's only.
inline constexpr std::string_view kMultibandBandsSetting = "multibandBands";
inline constexpr std::string_view kMultibandRoleSetting = "multibandRole";
inline constexpr uint32_t kMultibandMaxBands = 5;
enum class MultibandRole : uint8_t { None = 0, Slope = 1, Crossover = 10, Band = 20, Gain = 30, Mute = 31, Solo = 32 };
// The name index (0 Low, 1 Low-Mid, 2 Mid, 3 High-Mid, 4 High) of band b (0 = lowest) of `bands`, and that name.
uint32_t multibandNameIndex(uint32_t bands, uint32_t b) noexcept;
std::string_view multibandName(uint32_t nameIndex) noexcept;
std::string multibandCrossoverName(uint32_t c);  // "Crossover 1" …
struct MultibandBand {
  DeviceId group, gain, mute, solo;
  bool valid() const noexcept { return group.valid(); }
};
struct MultibandInfo {
  DeviceId group;
  uint32_t bands = 3;
  DeviceId slope;
  std::array<DeviceId, kMultibandMaxBands - 1> crossover{};  // by position (lowest first)
  std::array<MultibandBand, kMultibandMaxBands> band{};       // by position (lowest first)
};
std::optional<MultibandInfo> multibandInfo(const Project& p, DeviceId group);
// The inside for `bands` (without the group device): `keep` (may be null) names the Slope, crossovers and band groups
// that stay, by their NEW position (not rebuilt, only wired; their roles and names are the caller's to update); a
// crossover position without one is made at `hz[c]` (empty: the count's default); `roles` gets every role of the result.
BlockSet multibandInside(IdSource& ids, DeviceId group, uint32_t bands, const MultibandInfo* keep, MultibandInfo& roles,
                         std::span<const double> hz = {});
Panel multibandPanel(const MultibandInfo& roles);
BlockSet multibandSplitBlocks(IdSource& ids, const StockModuleOptions& o = {});

// ---- MX.2 / MX.6: the Math module (docs/plans/MX.md "Semantics", "MX.6 / MX.7"; pq/document/math_expr.h) ------------
// A group computing ONE TYPED EQUATION of up to 26 inputs (math_expr.h: the grammar and what every operator and function
// gives): `A * (1 - B)`, `fold(A, B)`, `if(A > B, C, 0)`. The equation is the only truth of what the module is; each
// letter A–Z it uses is an input jack with a typed value. Built only from atom and value blocks:
//   sides    per letter used: a child group named by the letter (role kMathRoleSetting = 1 + the letter's index) that
//            passes its In to its Out — its main input is the letter's JACK (a cable from anywhere; inputBinding) — and
//            a value block of the same name and role in the Math group (the VCA curve: fine ±1 over the middle of the
//            knob, out to ±20000; 0 unless MathOptions::values says) wired as the NORMAL of that input (model.h Wire::normal): the side reads
//            its typed value — and whatever modulates it — only while no cable reaches its jack; a cable REPLACES it.
//            Depth cables into the value add in units (lower.h depthInUnits).
//            ORDER (BR17.F, user 2026-12-18: "there is no main input"): the letters are a USER-ORDERED LIST — each side's
//            child group holds its place (kMathOrderSetting); mathLetterOrder lists them. The module's FIRST PORT is the
//            first letter in that list (mathChainLetter): the Math group's In terminal is wired into that side's jack,
//            and the face's jack for it is the group's main input; the others are jacks only (a module without letters
//            leaves In unread). A typed equation's new letters go after the ones there (in letter order); a fresh
//            module's in letter order; a renamed letter keeps its place; ops::setMathOrder reorders (the face's rows
//            and ports follow).
//   Tolerance a value block (role kMathToleranceRole; 0 … 1 on an Exp0 curve, default 1e-3) read by == and != only.
//            MX.9: while the equation has == or != the Tolerance has a JACK like a letter's — a pass-through child group
//            of the same role (MathRoles::toleranceIn) whose normal the value block is; the equation reads the jack. A
//            Math module inside a Math module gets the enclosing one's Tolerance through it (a cable from the outer
//            jack: one Tolerance control for the whole equation). The face shows no jack for it.
//   the equation  MX.9 (docs/plans/MX.md "MX.9–MX.12 · Math is a container of Math modules"): ONE MATH MODULE PER
//            OPERATION. An equation of at most one operation (`A * B`, `1 - A`, `clip(A, -1, 1)`, `A ^ 2`, `2 * pi * A`;
//            constant operands are part of the operation) is a LEAF: the group's direct atom blocks and its unroled
//            value blocks (constants) — mathExprCompile's program placed as blocks: constants folded, guards only
//            where a constant does not make them moot (A / 2 is one mul). An equation with more operations holds one
//            CHILD MATH MODULE per operator / function call (math_expr.h mathExprModules: equal subexpressions are one
//            child feeding several; each child a full Math group built by mathBlocks with its own single-operation
//            equation, letters in operand order, sides, normals and a compact face without scopes — no trace tap),
//            cabled sides → children → the group's Out (a child's A through its main input, its other letters through
//            their jacks). Groups flatten (lower.h "GROUPS"), so what the engine schedules is the atoms of every
//            operation; what reaches across two operations is the optimiser's (pq/graph/optimise.h: `x * y + z` one
//            muladd, −(−x), x + (−y) …), not this module's. A comparison or logic as the outermost operation leaves a
//            gate on Out.
//   the text the canonical equation (mathExprText) is the `text` style field of the panel's "equation" element (the
//            one string home: settings are numbers; the panel is rebuilt with every equation anyway, in the same undo
//            step). ops::setMathEquation parses a new text and rebuilds: the equation's blocks (atoms, constants, child
//            groups with all inside them) are swapped, a new letter gets its side, a letter no longer used loses its
//            side and the cables into it, surviving letters keep child group, value, cables (ids unchanged), the wires
//            from Out stay.
//   TWO-WAY (MX.9)  the circuit inside is the truth and the text follows it: after every command that changes blocks,
//            cables or typed values inside a Math group, the equation is printed again from the circuit
//            (mathCircuitEquation) and stored, in the same undo step, for that group and every Math group around it
//            (apply.cpp finishMath: the one place; no edit knows about it). MX.10: a circuit that is momentarily no
//            expression (a cable off Out, a half-wired module, a foreign block in the way; BR17.F: a loop without a
//            delay of its own prints with the automatic z⁻¹ lowering gives the cable that closes it, as [-1])
//            leaves the module a Math module in the NO-EQUATION STATE: the equation element's text is "" and its
//            kMathReasonField says why (a short sentence for the face, e.g. "nothing reaches Out"); MathInfo::equation
//            is "" and MathInfo::reason that sentence. Sides, Tolerance, face and everything inside stay. As soon as a
//            later command makes the inside an expression again its text comes back; typing an equation into the field
//            in that state rebuilds the inside as usual. (Only taking the Tolerance block itself out ends Math-ness: the
//            group is then a plain group and its face loses the equation element.)
//   delays   MX.10 / MX.15 (math_expr.h "DELAYS"): X[-n] / z^-n is ONE DELAY MODULE — a single-operation Math module
//            with the equation `A[-n]` (a MathExpr whose root is MathOp::Delay; MathExpr::delays says an equation has
//            any): a z1 atom for n = 1, else a `delay_whole` atom read n samples back — its time a constant n / sr (sr
//            the module's rate, oversampling counted: exactly n samples once the compiler folds it), its ring sized by
//            that constant (no `max`: pq/graph schedule.cpp), n floats per lane allocated at link —; n is fixed (a
//            constant, never a letter, never modulated). It is a single operation: its face is the round one (MX.18,
//            z⁻ⁿ; n is typed with its equation, every one around it follows). y is a cable from the module Out
//            reads back into the circuit (an equation with y is never a leaf). Lowering adds no automatic delay to such
//            a loop: the z1 / delay_whole is on it (lower.cpp splitsLoops), so the loop's latency is exactly n. The
//            printer turns a loop back to the module Out reads into y and refuses one without a delay on the way;
//            delay modules in a row print as one delay of the sum, refused past kMathMaxDelay.
// NO NaN / INF OUT for finite inputs: math_expr.h "SEMANTICS" (÷ by |b| < 1e-9 → 0, mod 0 → a, pow, log, sqrt, wrap /
// fold / clip by 0 → 0 …).
//   soft clip  softclip(x) and the Matrix's Guard: c + d / (1 + |d|), c = clip(x, −1, 1), d = x − c (six atoms, no
//            branch): for |x| ≤ 1 d is 0 and the result is x bit for bit; beyond, sign(x)·(1 + e / (1 + e)) with
//            e = |x| − 1 — continuous with slope 1 at ±1 (C1), monotonic, |out| < 2.
// The group's `oversample` setting (TX.group-oversample, 0 Off / 1 2× / 2 4× on the face) runs it in a region.
// A FRESH module (the default MathOptions) is `A` (MX.24: the identity, on the full face): it passes its input; a letter an
// equation adds later starts at 0.
// A module INSIDE a Math module has the COMPACT face (MX.9; mathPanel `compact`, 180 wide): the equation, a row per
// letter (jack, letter, typed value) and the Out jack with the same element ids, no scope — so no trace tap. The face
// FOLLOWS CONTEXT (MX.10): a Math module directly inside a Math module has the compact face, anywhere else the full
// one; finishMath re-faces a module whenever a command moves it in or out (Tab-add inside, paste, drag out), in the
// same undo step. A module of ONE operation (A * B, sin(A) …) has neither: its round face
// (mathPanelOp, MX.18 / MX.18b) in and out of Math modules alike — unless its `mathOpen` setting asks for the full face (MX.24).
// Its face (MX.7; mathPanel rebuilds it for the equation, 300 wide, taller with more letters): the "equation" element
// across the top (the text; click: type a new one, right-click: the radial menu of templates; the line under its box
// shows a refused equation's message); on the left a row per letter — its jack, its letter, its typed value (a number
// box; MX.21: it also names the trace tap — bindings 2 … and style `trace`, its slot — so while a cable replaces the
// typed value it shows the cable's live value), a strip scope of its signal —; the Out scope on the right, on a 0 / 1 scale while the equation gives a gate;
// below, Tolerance (only while the equation has == or !=), Oversample and the Out jack. ONE trace tap (panel.h "Trace
// taps") carries every letter's side in letter order and then the group's output: each scope binds all of them and
// draws its slot (style `slot`; the strips green, Out the accent: style `colour`), so every strip is sample-aligned with
// Out. Rows are kMathRowPitch apart from kMathRowTop; a row's strip is element kMathStripId + the letter's index.
inline constexpr float kMathRowTop = 45.0f, kMathRowPitch = 24.0f;
inline constexpr uint32_t kMathStripId = 100;
// MX.11 (docs/plans/MX.md "MX.11"; panel.h kCircuitKind): a module of more than one operation has a CIRCUIT AREA
// (element kMathCircuitId) — its interior, drawn by the project patch as real blocks: on the full face across it under
// the rows and the Out scope, kMathCircuitH tall (the foot under it); on the compact face under the rows,
// kMathCompactCircuitH tall. A single operation (a leaf) has none.
inline constexpr uint32_t kMathCircuitId = 9;
inline constexpr float kMathCircuitH = 132.0f, kMathCompactCircuitH = 96.0f;
// MX.12 (docs/plans/MX.md "MX.12"; pq/document/math_plot.h): the FUNCTION PLOT (element kMathPlotId, kind kMathPlotKind)
// on the full face only, across it under the rows and the Out scope (284 × kMathPlotH; the circuit area, then the foot,
// under it), while the equation reads a letter. Static equations: Out over the plotted letter at −1 … 1; with memory in
// it: the magnitude response. Its fields: `equation` (the canonical text) and `letters` (the face's letters in row
// order, "AB"); its slots: 0 the group, 1 the Tolerance's value block, 2 … 2 + n − 1 each letter's value block (Data
// bindings: they NAME what the plot reads — it is no control of them; the element reads their values, and the group's
// oversampling, through bindings of its own), then the face's trace signals (the scopes' bindings: the plot reads the
// newest samples of their one tap — the live dot, a cabled letter's value).
inline constexpr uint32_t kMathPlotId = 8;
inline constexpr float kMathPlotH = 88.0f;
inline constexpr std::string_view kMathPlotKind = "mathplot";
// MX.19 (panel.h kResetKind): the full face's Reset button, in its foot between Tolerance and Out (the compact face has
// none: a module inside a Math module is reset with the one around it, or from its block menu).
inline constexpr uint32_t kMathResetId = 98;
inline constexpr size_t kMathPlotValueSlot = 2;  // the first letter's value block
inline constexpr double kSoftClipBound = 2.0;  // FD.4: |soft clip| stays below it
inline constexpr std::string_view kMathRoleSetting = "mathRole";
inline constexpr std::string_view kMathOrderSetting = "mathOrder";  // BR17.F: a side's place in the letters' list
inline constexpr std::string_view kMathDefaultEquation = "X";  // MX.24 / BR17.F: a new Math module passes its input (full face)
inline constexpr std::string_view kMathEquationKind = "equation", kMathEquationField = "text";  // the panel element, its field
// MX.10: the equation element's field saying why a Math module has no equation (its text ""), absent otherwise; and
// the equation it last had (a leaf's atoms are only recognised against a text: when they are that text's blocks again
// it prints again).
inline constexpr std::string_view kMathReasonField = "reason", kMathLastField = "last";
inline constexpr uint32_t kMathToleranceRole = kMathLetters + 1;
// 0: none; 1 … 26: the side of letter 'A' + role − 1; kMathToleranceRole.
uint32_t mathRole(const Device& d) noexcept;
struct MathSide {
  DeviceId in;     // the child group (its main input: the jack; its main output: the letter's signal)
  DeviceId value;  // the value block, the jack's normal
  bool valid() const noexcept { return in.valid() && value.valid(); }
};
struct MathRoles {
  DeviceId group;
  std::array<MathSide, kMathLetters> sides;  // by letter; invalid: not used
  std::array<double, kMathLetters> order{};  // BR17.F: each side's place (kMathOrderSetting; lower first)
  DeviceId tolerance;    // the Tolerance value block
  DeviceId toleranceIn;  // MX.9: its jack (a child group; what == / != read), invalid while the equation has neither
  // The equation's blocks: a leaf's atoms and constants; else the child Math modules (MX.9: every direct member
  // without a role that is an atom, a value block or a group).
  std::vector<DeviceId> op;
  bool children = false;  // MX.10: `op` holds a group (a circuit of modules: the face's area shows it, whatever it prints)
};
// BR17.F (modules.h "ORDER"): the letters with a side in their order (by place, then letter), and the first of them
// (the module's first port; none: no letters).
std::vector<uint32_t> mathLetterOrder(const MathRoles& r);
std::optional<uint32_t> mathChainLetter(const MathRoles& r) noexcept;
struct MathOptions {
  DeviceId id;       // the group's (invalid: a fresh one)
  DeviceId inGroup;  // the group it sits in, or none
  std::string name;  // "" = "Math"
  std::string_view equation = kMathDefaultEquation;  // (one that does not parse: the default)
  // Typed values by letter ('A' …), in units; others 0. (MX.24: the fresh module is `A`: none.)
  std::vector<std::pair<char, double>> values;
  double tolerance = kMathDefaultTolerance;
  uint32_t oversample = 0;  // the group's `oversample` exponent (0: none)
  bool active = true;
  bool compact = false;  // MX.9: the compact face (mathPanel): a module inside a Math module
};
BlockSet mathBlocks(IdSource& ids, const MathOptions& o = {}, MathRoles* roles = nullptr);
// MX.9: the same for a parsed equation (`o.equation` unread).
BlockSet mathBlocks(IdSource& ids, const MathOptions& o, const MathExpr& e, MathRoles* roles = nullptr);
// MX.16 (math_expr.h "MX.16"; docs/plans/MX.md "MX.16"): a PROGRAM — a text of several lines. Its circuit is MX.9's
// container: every line is one CHILD Math module (compact face) NAMED BY ITS VARIABLE (the output line's — `y =`, else the last — is "out"),
// holding that line's expression (itself one module per operation inside, as any equation); a name read on a line is a
// cable from that line's child into the reading child's input of the letter the line gave it (MathScriptLine::reads),
// an input letter a cable from the module's side; the output line's child feeds Out. A line's own name delayed is its child's y;
// a line read above its definition a cable back up (the delay is in the reading child: every loop holds one). The
// module's sides are the program's inputs (MathScript::variables). A one-line script is exactly its equation's blocks.
// Printed back (mathCircuitEquation): one line per inner Math module that is NAMED (anything but "Math"), feeds back on
// itself, or is a circuit of several operations read at more than one place — every other inner module is put into the
// text of what reads it, as before; lines in the order of their modules' ids (the order typed) when that is a valid
// program, else operands first; a line's name is its module's when that is a usable one, else the one letter every
// reader knows it by (when no input or line has it), else m1, m2 ….
BlockSet mathBlocks(IdSource& ids, const MathOptions& o, const MathScript& s, MathRoles* roles = nullptr);
// One side of Math group `group`: letter's child group, its value block (typed `value`, in units), the normal between
// them and, for A, the wire from the group's In terminal.
// (BR17.F: the chain input's wire from the group's In is not part of it: mathChainWire, made by who places the sides.)
// `order`: the side's place (kMathOrderSetting).
BlockSet mathSideBlocks(IdSource& ids, DeviceId group, uint32_t letter, double value, MathSide& side, double order);
Wire mathChainWire(IdSource& ids, DeviceId group, const MathSide& side);
// MX.9: the Tolerance jack of Math group `group` (a pass-through child group, `tolerance` — the value block — its
// normal); its id in `jack`.
BlockSet mathToleranceBlocks(IdSource& ids, DeviceId group, DeviceId tolerance, DeviceId& jack);
// The blocks of equation `e` inside `roles.group`, reading its sides and its Tolerance jack, the result wired into the
// group's Out terminal: what mathBlocks and ops::setMathEquation place. A leaf's atoms, else the child Math modules and
// the cables between them (MX.9, above).
// MX.24 `wrap`: a single operation as one child Math module (an opened face: setMathOpen) instead of its atoms.
BlockSet mathEquationBlocks(IdSource& ids, const MathExpr& e, const MathRoles& roles, bool wrap = false);
BlockSet mathEquationBlocks(IdSource& ids, const MathScript& s, const MathRoles& roles, bool wrap = false);  // MX.16
// The face of a Math group with equation `e` (its canonical text stored on the equation element). `compact` (MX.9: a
// module inside a Math module): the equation, a row per letter (jack, letter, typed value) and the Out jack — no scope,
// so no trace tap: an equation's inside costs what its atoms cost. MX.10: `e` empty (root < 0) is the no-equation
// state: text "", `reason` in kMathReasonField, `last` in kMathLastField; the Tolerance control shows while the module
// has a Tolerance jack.
// MX.16: of a program (the equation element's text is all its lines; the circuit area always). MX.17: the plot shows
// for every program that has a setup (math_plot.h mathPlotSetup(MathScript)): its `equation` field is the program as
// one expression where it is one, else the program's text.
// MX.24: what the group's face settings (model.h "Math faces") ask of its face: `open` a single operation's full face
// (with its circuit area, the operation inside, and kMathCollapseField on the equation element: the box's collapse
// control) instead of the round one — the full face wherever the module is; `zoom` the plot's static view, ±2^zoom
// (kMathPlotZoomField on the plot element while not 0).
struct MathFace {
  bool open = false;
  int32_t zoom = 0;
};
MathFace mathFaceOf(const Device& group) noexcept;
inline constexpr std::string_view kMathCollapseField = "collapse", kMathPlotZoomField = "zoom";
Panel mathPanel(const MathScript& s, const MathRoles& roles, bool compact = false, const MathFace& face = {});
Panel mathPanel(const MathExpr& e, const MathRoles& roles, bool compact = false, std::string_view reason = {},
                std::string_view last = {}, const MathFace& face = {});
// Whether `panel` is a Math module's compact face (no scope on it; MX.18's round face has none either: mathPanelOp).
bool mathPanelCompact(const Panel& panel) noexcept;
// MX.18 (docs/plans/MX.md "MX.18"): the ROUND FACE of a single operation (math_expr.h mathSingleOp; no circuit inside)
// wherever it is (MX.18b: on a track too, instead of the full face; inside a Math module instead of the compact one): a circle kMathOpDiameter
// across (larger for more than two inputs: kMathOpPitch a jack), the operation's glyph in it, the input jacks on its
// left edge (the first letter on top), the Out jack on its right; no title, no rows, no scope, no plot. Its equation
// element (id 2, kMathEquationKind: the stored text as on every Math face) carries the glyph in kMathOpField (non-empty:
// this face) and the constant operands in kMathOpBeforeField / kMathOpAfterField; its bindings after the group's are
// the letters' typed values in letter order (shown beside their jacks while hovered). The face follows the equation
// both ways with every edit (apply.cpp finishMath: the same undo step as the text).
inline constexpr std::string_view kMathOpField = "op", kMathOpBeforeField = "opBefore", kMathOpAfterField = "opAfter";
// MX.24: the round face's EQUATION LABEL — the text, small, in a strip kMathOpLabelH tall above the circle (the panel is
// that much taller; the equation element covers strip and circle): a click on it types a new equation (the one-line
// bubble). Shift+click on the circle, or its chevron (the circle's bottom), sets `mathOpen` (the full face).
inline constexpr float kMathOpDiameter = 40.0f, kMathOpPitch = 16.0f, kMathOpMargin = 6.0f, kMathOpLabelH = 12.0f;
bool mathPanelOp(const Panel& panel) noexcept;
// MX.15: the letter a delay module's equation `X[-n]` delays (0 = A), or −1 when `e` is no such single delay.
int32_t mathDelayLetter(const MathExpr& e) noexcept;
// The Math group `group` (found by its Tolerance block), nullopt: not one. `roles.op`: above; `equation` the stored
// text ("" in the no-equation state, or when the panel lost its equation element).
struct MathInfo {
  MathRoles roles;
  std::string equation;
  std::string reason;  // MX.10: equation "": why (kMathReasonField)
  std::string last;    // MX.10: equation "": the equation it last had (kMathLastField)
};
std::optional<MathInfo> mathInfo(const Project& p, DeviceId group);
// MX.9 (above "TWO-WAY"): the equation Math group `group`'s inner circuit computes, canonical (mathExprText), or nullopt
// when the inside is not a pure expression. A LEAF prints its stored equation while what its Out reads is exactly that
// equation's blocks. Otherwise the circuit is walked back from the Out terminal: a letter's side prints the letter; a
// child Math module its own (printed) equation with each of its letters replaced by what is cabled into that input
// (several cables into one input: their sum, as the engine adds them; none: the input's typed value, to 6 digits; the
// brackets the precedence asks for); an unroled value block nothing drives its value. A shared child prints once per
// use. Not printable: a block of any other kind on the way (an atom, a non-Math group, a cable from outside the group),
// a switched-off child, nothing into Out, a typed value something modulates, a loop other than MX.10's y (a cable back
// from the ONE module Out reads: printed y, and every y must pass a delay module), a module inside with a y of its own.
// What Out does not read is not looked at (a block added inside and not cabled yet changes nothing). Whose Tolerance a
// child's == reads is no part of the text. O(what Out reads): every child is printed once per walk, a loop ends it.
// `why` (MX.10): when not printable, the first reason met (the face's kMathReasonField).
std::optional<std::string> mathCircuitEquation(const Project& p, DeviceId group, std::string* why = nullptr);
// MX.16: `s` with every Math module that is in the no-equation state but whose circuit prints now given its text and
// face (apply.cpp; the loader calls it: a project saved before programs printed shows them when opened). `s` itself
// when there is none.
Snapshot mathTextsRefreshed(const Snapshot& s);
// The same for several groups of one project (finishMath: a group and those around it), sharing the wire index and
// every group's result.
class MathCircuits {
public:
  explicit MathCircuits(const Project& p);
  ~MathCircuits();
  MathCircuits(const MathCircuits&) = delete;
  MathCircuits& operator=(const MathCircuits&) = delete;
  std::optional<std::string> equation(DeviceId group, std::string* why = nullptr);

private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

// ---- FD.2: lane cables — Lanes, Merge, Unpack, Pack (docs/plans/FD.md "Design", "FD.2"; lanes.h; lower.h "Lane cables") --
// A LANE CABLE is a cable N channels wide (N = 2, 4, 8, 16 in total, not per ear): every block on it runs once per lane
// (one Delay Tap = N delay lines, one EQ Band = N filters; the compiler schedules one op per channel, state per
// channel), and a lane cable into a control makes that control per lane. Four groups of `pack` / `channel` atom blocks
// (aliases: no op of their own is scheduled) make and end one:
//   Lanes    stereo → N lanes: L to the even lanes, R to the odd ones (a mono input to all): channel(In, 0),
//            channel(In, 1) packed, then doubled (pack(s, s)) up to N. Costs nothing.
//   Merge    N lanes → stereo: the even lanes summed to L, the odd ones to R, each × 1 / √(N / 2) (N incoherent lanes
//            keep their power; Lanes → Merge is × √(N / 2), N = 2: the identity). N − 2 adds and 2 multiplies a sample.
//   Unpack   a lane cable → N mono outputs (channel(In, i)): N output jacks on its face. Costs nothing.
//   Pack     N mono inputs → a lane cable: N input jacks on its face (each takes the first channel of what is plugged
//            in, so the cable is exactly N wide), packed pairwise. Costs nothing.
// N is the group's setting kLaneCountSetting (which module it is: kLaneModuleSetting); the face's N chip (the views'
// "lanecount" element on that setting) runs ops::setLaneCount, which rebuilds the inside (edit_ops.h "FD.2"). A Merge or
// an Unpack whose N differs from its cable's, like a lane cable into Lanes, is refused at the module's input (lanes.h
// LaneWidths::bound: they read In channel by channel): the cable is cut and says so.
// Faces: Lanes / Merge 120 × 46 (the name, SL.2 the Stereo | Mono cells beside it — kLaneStereoElement —, the N chip
// under both); Unpack / Pack (no room for the cells: the block menu's Stereo Lanes) 152 wide (the name, the chip, the main jack — In
// for Unpack, Out for Pack — and the lane jacks eight to a row, numbered). Lane i's jack is panel element
// kLaneJackBase + i, bound to lane i's block: ops::setLaneCount keeps the blocks (and so the cables) of the lanes that
// stay.
// SL.1 (docs/plans/SL.md; lanes.h "STEREO LANES"): with the group setting kLaneStereoSetting the module's lanes are
// STEREO — lane k is the channel pair (2k, 2k + 1), N = 2, 4, 8 lanes on 2N channels (ops::setLaneStereo sets it for
// the whole cable):
//   Lanes    stereo → N stereo lanes: every lane is the input pair (the same L R L R … layout, 2N channels wide).
//   Merge    N stereo lanes → stereo: the lanes' lefts summed to L, their rights to R, each × 1 / √N (laneMergeGain:
//            the same rule — 1 / √(channels per ear)).
//   Unpack   N STEREO output jacks: lane k's block is a `pack` of channel(In, 2k) and channel(In, 2k + 1).
//   Pack     N STEREO input jacks: lane k's block is a child group "k" (In → channel 0, channel 1 → pack → Out), so a
//            stereo cable gives both its channels and a mono one fills both; anything wider is refused at that jack
//            (lanes.h LaneWidths::bound).
enum class LaneModule : uint8_t { None = 0, Lanes, Merge, Unpack, Pack };
inline constexpr std::string_view kLaneModuleSetting = "laneModule", kLaneCountSetting = "lanes";
inline constexpr uint32_t kLaneCounts[] = {2, 4, 8, 16};
inline constexpr uint32_t kDefaultLaneCount = 8, kMaxLaneCount = 16;
inline constexpr uint32_t kLaneJackBase = 100;  // the panel element id of lane 0's jack (Unpack, Pack)
inline constexpr uint32_t kLaneChipElement = 3; // … of the N chip
constexpr bool laneCountValid(uint32_t n) noexcept { return n == 2 || n == 4 || n == 8 || n == 16; }
std::string_view laneModuleName(LaneModule m) noexcept;  // "Lanes", "Merge", "Unpack", "Pack"
// Merge's gain on each ear: 1 / √(channels per ear) — mono lanes 1 / √(N / 2), stereo lanes (SL.1) 1 / √N.
double laneMergeGain(uint32_t lanes, bool stereo = false) noexcept;
struct LaneModuleRoles {
  DeviceId group;
  // Unpack: lane i's channel block (its output "out" is lane i); Pack: lane i's input block (its input "x"). Else empty.
  std::vector<DeviceId> lane;
  std::vector<DeviceId> inner;  // every other block inside
};
struct LaneModuleOptions {
  DeviceId id;       // the group's (invalid: a fresh one)
  DeviceId inGroup;  // the group it sits in, or none
  std::string name;  // "" = the module's name
  uint32_t lanes = kDefaultLaneCount;  // 2, 4, 8 or 16 (anything else: 8)
  bool stereo = false;                 // SL.1: stereo lanes (N = 2, 4, 8; 16: 8)
  bool active = true;
};
BlockSet laneModuleBlocks(IdSource& ids, LaneModule kind, const LaneModuleOptions& o = {}, LaneModuleRoles* roles = nullptr);
// The inside of lane module `kind` in group `group` for `lanes` lanes: its blocks and wires (no group device). `keep`:
// lane blocks that exist already (Unpack / Pack: the first min(keep.size(), lanes) lanes use them, made and wired
// before; only the missing ones are made). What laneModuleBlocks and ops::setLaneCount place. SL.1: `stereo`: for
// stereo lanes (a kept lane block must be one of that kind — a stereo Unpack's kept `pack` gets its two channel picks
// again, they are not lane blocks; a stereo Pack's kept child group is whole).
BlockSet laneModuleInside(IdSource& ids, LaneModule kind, DeviceId group, uint32_t lanes, std::span<const DeviceId> keep = {},
                          LaneModuleRoles* roles = nullptr, bool stereo = false);
// Its face (`laneBlocks`: Unpack / Pack's lane blocks, `lanes` of them; `stereo`: their kind — a stereo Pack's jack is
// its lane group's main input).
Panel laneModulePanel(LaneModule kind, DeviceId group, uint32_t lanes, std::span<const DeviceId> laneBlocks, bool stereo = false);
// The lane module `group` is (by its settings), nullopt: not one. `lane`: the blocks its panel's lane jacks name, in
// lane order, as far as they are still its members; `inner`: its other (direct) members. `stereo`: kLaneStereoSetting.
struct LaneModuleInfo {
  LaneModule kind = LaneModule::None;
  uint32_t lanes = 0;
  bool stereo = false;
  LaneModuleRoles roles;
};
std::optional<LaneModuleInfo> laneModuleInfo(const Project& p, DeviceId group);

// ---- FD.3: Spread — a source with a different value per lane (docs/plans/FD.md "Design", "FD.3") ------------------------
// A group with ONE output, a lane cable of N lanes (2, 4, 8, 16; its setting kLaneCountSetting, the same N chip as the
// lane modules: ops::setLaneCount):
//     value_i = Min + (Max − Min) · t_i        one `lerp(Min, Max, t)` atom, t = the N constants t_i packed
//   Min, Max   value blocks (role kSpreadRoleSetting; automatable, wire targets like any control). Their curve is
//              linear 0 … 1 unless the builder gives another (SpreadOptions: seconds for delay lengths). Both are
//              RANGED (model.h kValueRangedSetting): while nothing drives them the compiler knows their curve's range,
//              so the output's range is known — every lane lies between Min's and Max's smallest and largest values —
//              and a delay loop whose times are a Spread with both floors above 0 runs in sub-blocks (graph/
//              value_range.h; `lerp` over a constant t in [0, 1] is the hull of its ends).
//   t_i        constants per SHAPE (the setting kSpreadShapeSetting; spreadFractions), all in [0, 1]:
//     Even     t_i = i / (N − 1): lane 0 is Min, the last lane Max.
//     Random   t_i uniform in [0, 1) from the SEED (kSpreadSeedSetting, 0 … kSpreadMaxSeed) and i alone (a hash:
//              the same seed gives the same values in every project, and a lane keeps its value when N changes).
//              Reshuffle is the next seed (spreadNextSeed).
//     Scatter  for delay lengths: fixed tables per N (tools/fixtures/spread_scatter.mjs) with this property —
//              STRATIFIED: lane i lies in the middle 80 % of the i-th of N equal parts of [0, 1] (ascending, no two
//              closer than 0.2 / N, none on Min or Max), and NO SMALL-INTEGER RATIO: at each typical ratio Max / Min
//              of kScatterRatios, and at Min = 0, no two lanes' values are within kScatterTolerance (relative) of a
//              ratio p : q of whole numbers up to kScatterMaxInt — two lanes' echoes do not land on the same sample
//              for their first 8 rounds. It cannot hold at EVERY Min / Max: values are affine in t, so a pair's
//              ratio moves continuously from 1 towards t_i / t_j as Max / Min grows and crosses the fractions
//              between; the tables are clear at the listed ratios (and so near them).
// The shape, the seed and N are STRUCTURAL: ops::setSpread (edit_ops.h "FD.3") rebuilds the constants, the packs and
// the lerp in one undo step and keeps Min, Max and every cable. Cost: the constants and packs schedule nothing; the
// lerp is N param-rate values, computed in the blocks in which Min or Max moves.
// N ON CONNECT: a cable from a Spread's output takes the lane count of the lane cable its signal meets, when the
// document can tell at the edit (ops::addWire: lanes.h laneWidthAhead), in the same undo step; else N stays as set
// and a mismatch is the usual width refusal.
// Its face (168 × 66): the name, the N chip, the "spread" element (the N values as ticks on a line over Min's travel,
// between the draggable Min and Max handles; their readouts), the "spreadshape" cells Even | Random | Scatter and,
// for Random, the seed cell (a click reshuffles).
// SL.1: with kLaneStereoSetting (ops::setLaneStereo / setSpread) the output is N STEREO lanes: the same N values t_i,
// lane i's on both of its channels (the pack holds each constant twice: 2N channels).
// SpreadShape: module_enums.h.
enum class SpreadRole : uint8_t { None = 0, Min, Max };
inline constexpr std::string_view kSpreadShapeSetting = "spreadShape", kSpreadSeedSetting = "spreadSeed",
                                  kSpreadRoleSetting = "spreadRole";
inline constexpr uint32_t kSpreadMaxSeed = 9999;
inline constexpr const char* kSpreadShapeItems = "Even|Random|Scatter";
inline constexpr uint32_t kSpreadLineElement = 4, kSpreadShapeElement = 5;  // the panel element ids
inline constexpr double kScatterRatios[] = {1.5, 2.0, 3.0, 4.0, 5.0, 6.0, 8.0, 10.0, 12.0, 16.0, 20.0};  // Max / Min (and Min = 0)
inline constexpr uint32_t kScatterMaxInt = 8;
inline constexpr double kScatterTolerance = 5e-4;
std::string_view spreadShapeName(SpreadShape s) noexcept;  // "Even" …
// The t_i of `shape` for `lanes` lanes (2, 4, 8, 16; anything else: empty) and `seed` (Random only), as the float32
// constants the module holds.
std::vector<float> spreadFractions(SpreadShape shape, uint32_t lanes, uint32_t seed);
// Its lane `i` alone (0 for an invalid N or lane): what spreadFractions packs, and what a control's live spread (FD.12,
// lanes.h "Lane spread") places its lanes by, without allocating.
float spreadFraction(SpreadShape shape, uint32_t lanes, uint32_t seed, uint32_t i) noexcept;
constexpr uint32_t spreadNextSeed(uint32_t seed) noexcept { return seed >= kSpreadMaxSeed ? 0u : seed + 1u; }
SpreadRole spreadRole(const Device& d) noexcept;
struct SpreadRoles {
  DeviceId group, min, max;  // the group, the value blocks
  DeviceId lerp;             // the lerp atom (its `out` is the group's output)
  std::vector<DeviceId> inner;  // everything setSpread rebuilds: the constants, the packs, the lerp
};
struct SpreadOptions {
  DeviceId id;       // the group's (invalid: a fresh one)
  DeviceId inGroup;  // the group it sits in, or none
  std::string name;  // "" = "Spread"
  uint32_t lanes = kDefaultLaneCount;  // 2, 4, 8 or 16 (anything else: 8)
  bool stereo = false;                 // SL.1: stereo lanes (N = 2, 4, 8; 16: 8)
  SpreadShape shape = SpreadShape::Even;
  uint32_t seed = 1;
  double min = 0.0, max = 1.0;                   // in the curves' units
  std::optional<dsp::Curve> minCurve, maxCurve;  // none: linear 0 … 1
  bool active = true;
};
BlockSet spreadBlocks(IdSource& ids, const SpreadOptions& o = {}, SpreadRoles* roles = nullptr);
// The rebuilt part inside Spread group `group` reading value blocks `min` and `max`: the constants, the packs, the lerp
// and its wire into the group's Out. What spreadBlocks and ops::setSpread place.
BlockSet spreadInside(IdSource& ids, DeviceId group, DeviceId min, DeviceId max, SpreadShape shape, uint32_t lanes, uint32_t seed,
                      SpreadRoles* roles = nullptr, bool stereo = false);
Panel spreadPanel(DeviceId group, DeviceId min, DeviceId max);
// The Spread group `group` (by its settings and role blocks), nullopt: not one.
struct SpreadInfo {
  SpreadRoles roles;
  SpreadShape shape = SpreadShape::Even;
  uint32_t lanes = 0, seed = 0;
  bool stereo = false;  // SL.1: kLaneStereoSetting
};
std::optional<SpreadInfo> spreadInfo(const Project& p, DeviceId group);

// ---- FD.4: the Matrix (docs/plans/FD.md "Design", "FD.4"; SPEC §15 "lanes and the matrix") ---------------------------
// Lanes in, lanes out, ORTHOGONAL at every setting: what leaves has the energy of what entered, so a feedback loop
// through it (a cable back through a gain ≤ 1, as for the Delay Tap) never gains energy. A group on a lane cable of N
// lanes (the group setting kLaneCountSetting; the face's N chip), built of atom and value blocks only:
//   In → Mix 1 [→ Delays 1 → Mix 2 → … → Delays S−1 → Mix S] → Guard → Out      (S = Stages, kMatrixStagesSetting, 1 … 4)
// Each of these is a CHILD GROUP, so the opened Matrix shows that chain and a module can be cabled in between two of
// them. The controls are value blocks of the Matrix group (kMatrixRoleSetting), wired into the stage groups:
//   Mix     0 … 1 (default 1). A "Mix k" group: θ = Mix · 45°, s = sin θ, c = √(max(1 − s², 0)) — c² + s² = 1 by
//           construction, whatever the sine kernel's last bits — then log2 N stages of butterflies on `channel` pairs
//           (i, i + span), span = 1, 2, … N / 2 (matrixButterflyPartner: at 4 lanes the last level pairs (1, 4) and
//           (2, 3)):  a' = c·a − s·b,  b' = s·a + c·b  (a rotation: two `mul`, two `muladd`), or the other way round
//           (a' = c·a + s·b, b' = c·b − s·a) where matrixButterflyTurnsBack says (BR.N, BR.T), repacked.
//           Mix 0 is the identity bit for bit (c = 1, s = 0), Mix 1 the Hadamard matrix of order N up to the signs (every
//           entry ±1 / √N). BR.N: the turns are chosen so that EQUAL lanes (a mono signal broadcast, or what Lanes makes of
//           one) are not gathered into one lane — with every butterfly turned the same way, Mix 1 put all of them on the
//           last lane, the Delays after it delayed that one lane only, and Mix 2 → Merge cancelled it exactly (Stages 2
//           silent, Stages 1 hard right, at 4 … 16 lanes). BR.T: and so that a STEREO pair spread by Lanes (L on the even
//           lanes, R on the odd ones) comes back the right way round from a Merge at every stage count, mid and side
//           alike (matrixButterflyTurnsBack: the numbers and the
//           trade-off). Same atoms, same cost. 2·N·log2 N element-wise atoms a sample, fused inline (no kernel call); c and s
//           cost one evaluation per block in which Mix moves (a Control region), or per sample when a cable drives Mix
//           at audio rate — then the matrix is orthogonal sample by sample. While the KNOB moves, the engine ramps c and
//           s linearly over the block (schedule.h "Param ramps"): the pair runs along a chord of the unit circle, so the
//           matrix is a rotation times a gain in [cos(Δθ / 2), 1] — it loses a little for that block and never gains.
//   Smear   0 … kMatrixSmearMaxSeconds (default 8 ms; shown while Stages > 1). A "Delays k" group (k = 1 … S − 1): one
//           `delay_whole` on the lane cable (FD.6; it was `delay_allpass`, 4× the cost) whose time is per lane:
//           matrixStageTime(N, k, lane) · Smear · 2^(k−1) + (matrixStageCell(N, k, lane) + 1) / sr — a `pack` of N
//           constants (literals) times the control, plus the lane's cell number in SAMPLES (constants over the `sr`
//           block: folded). The read takes the nearest whole sample: no interpolation, so it is lossless at every
//           frequency (a linear or cubic read at a fractional time is not), costs one tap, and the float32 rounding of
//           seconds · sr (QUESTIONS Q?-FD.4-b) cannot matter. The cell term makes the rounded times rise by at least
//           one sample from cell to cell: ≥ 1 sample and DISTINCT per lane at every Smear and sample rate (Smear 0:
//           1, 2, … N samples). While Smear moves the times step whole samples (it is not a performance control).
//           THE TIMES (BR.AC, bug 2026-12-10_17-27-49 and the user's answer to Q?-BR.AA-a: PRIME DIVISIONS of
//           Smear): the divisors are 1 and then the primes (kMatrixDivisors: 1, 2, 3, 5, 7, 11, 13 …); an N-lane stage
//           uses the first N of them, so its delays are Smear / 1, Smear / 2, Smear / 3, Smear / 5 … (at 50 ms: 50,
//           25, 16.7, 10, 7.14, 4.55 … ms): the longest is Smear at every lane count and the rest cluster short. Smear is
//           the only scale. In stage k each lane gets ONE of them (a permutation of the lanes, another one per stage: a
//           fixed hash of N and the stage, the same times in every project — the cell order: cell 0 the shortest, cell
//           N − 1 Smear itself, so the times rise with the (cell + 1)-sample term) times 2^(k−1): later stages are
//           longer. (BR.AA had p · Smear / 53; FD.4 the velvet rule: N equal cells of the span, a pseudo-random point
//           in each. Source of the structure: Schlecht & Habets, "Scattering in Feedback Delay Networks", arXiv
//           1912.08888 — orthogonal mixing matrices alternating with per-channel delays stay lossless for any delays.)
//   (every stage group has a name plate as its panel, 84 × 28: opened, the Matrix shows them as closed blocks)
//   Guard   a "Guard" group with its own stepped value block (default on): the Math module's soft clip on every lane,
//           a `mux` on the literal switch (off: nothing is scheduled). Exactly the identity while |x| ≤ 1; beyond, bounded
//           by ±kSoftClipBound. The matrix cannot gain; the guard bounds what a patch adds around it (a loop gain > 1).
// N and Stages are structural: ops::setLaneCount / ops::setMatrixStages (edit_ops.h "FD.4") rebuild what depends on
// them and keep the stage groups, so cables and modules between the stages stay.
// A cable that is not N lanes wide (a mono signal broadcasts) is refused at the Matrix's input (lanes.h bound).
// SL.1 (docs/plans/SL.md "Matrix in stereo mode"; lanes.h "STEREO LANES"): with kLaneStereoSetting the Matrix runs N
// STEREO lanes (N = 2, 4, 8 on 2N channels): the SAME N × N Mix — matrixMixWeights(N, mix), the butterflies, partners
// and turns of N mono lanes — once on the lanes' left channels and once on their right ones (the butterfly of lanes
// (i, j) is on channels (2i, 2j) and on (2i + 1, 2j + 1)), so left never mixes into right and each ear's matrix is
// orthogonal: what leaves an ear has the energy of what entered it. Delays: lane i's time on both of its channels (the
// constants packed twice). Mask, Guard, Stages, Smear mean what they did; the routing view draws N lanes. Twice the
// atoms of N mono lanes (the cost of 2N channels: 2 · 2·N·log2 N element-wise atoms per Mix).
// Why the mono-lane turns and not plain rotations all turned one way (QUESTIONS Q?-SL.1-a): Lanes gives every stereo
// lane the same pair, so an ear's N channels are EQUAL — the case BR.N is about: plain rotations gather equal lanes
// into the last one at Mix 1, and a second Mix stage then spreads it with signs that sum to zero (Stages 2 → Merge is
// silent). The mono pattern's behaviour for a mono signal — every lane equal — is exactly an ear here.
// The face's "Stereo | Mono" cells (the views' "lanestereo", kLaneStereoElement, on kLaneStereoSetting; Mono lit when
// the setting is absent) run ops::setLaneStereo for the whole lane cable.
// Face (176 × 90 closed): the name, the N chip, the Stereo | Mono cells, the Mix and Smear knobs, the Stages chip (the views' "stagecount"), Guard,
// and (LV.2) the ROUTING chevron under Guard (a fold of look "chevron", kMatrixRouteFoldElement, folded by default: view
// state; Panel::fit): open, the face grows by kMatrixRouteH and shows the views' "matrixroute" element
// (kMatrixRouteElement; slot 0 the Mix control, slot 1 the group's kLaneCountSetting): N inputs → N outputs per Mix stage
// as micro cables weighted by matrixMixWeights at the shown Mix, one bundle per stage with the per-lane delays between.
enum class MatrixRole : uint8_t { None = 0, Mix, Smear, Guard, MixStage, DelayStage, GuardStage };
inline constexpr std::string_view kMatrixRoleSetting = "matrixRole", kMatrixStagesSetting = "matrixStages",
                                  kMatrixStageSetting = "matrixStage";  // a stage group's number (1 …)
inline constexpr uint32_t kMaxMatrixStages = 4;
inline constexpr double kMatrixSmearMaxSeconds = 0.05, kMatrixDefaultSmearSeconds = 0.008;
inline constexpr uint32_t kMatrixStagesElement = 7;  // the Stages chip's panel element id (the N chip: kLaneChipElement)
inline constexpr uint32_t kMatrixRouteFoldElement = 9, kMatrixRouteElement = 10;  // LV.2: the chevron, the view
inline constexpr uint32_t kLaneStereoElement = 11;  // SL.1: the Stereo | Mono cells
inline constexpr const char* kLaneStereoItems = "Stereo|Mono";
inline constexpr float kMatrixFaceH = 90.0f, kMatrixRouteH = 104.0f;  // LV.2: the closed face, what the open view adds
MatrixRole matrixRole(const Device& d) noexcept;
// BR.AC: a Matrix lane's delay is Smear over one of these: 1, then the first 15 primes (an N-lane stage: the first N).
inline constexpr uint32_t kMatrixDivisors[16] = {1, 2, 3, 5, 7, 11, 13, 17, 19, 23, 29, 31, 37, 41, 43, 47};
// Lane `lane`'s delay in "Delays `stage`" (1 …) of an N-lane Matrix as a fraction of the stage's span Smear · 2^(k−1):
// 1 / kMatrixDivisors[N − 1 − cell], in (0, 1] (cell N − 1 at 1: the longest is the span; it rises with the cell).
double matrixStageTime(uint32_t lanes, uint32_t stage, uint32_t lane) noexcept;
// The lane's CELL: the index of its prime, 0 … N − 1 (a permutation of the lanes per stage); its (cell + 1) samples
// keep the rounded times ≥ 1 sample and distinct (above).
uint32_t matrixStageCell(uint32_t lanes, uint32_t stage, uint32_t lane) noexcept;
// Room in a stage's delay line for the (cell + 1)-sample terms (16 samples down to 8 kHz).
inline constexpr double kMatrixStageSlackSeconds = 0.002;
// The Mix matrix at `mix` (the butterflies above, in double): out[i] = Σ_j m[i · lanes + j] · in[j]. The tests' reference.
// SL.1: over LANES — with stereo lanes this N × N matrix is each ear's (out L i = Σ_j m[i · N + j] · in L j, R alike).
std::vector<double> matrixMixReference(uint32_t lanes, double mix);
// The same into `out` (row-major, at least lanes² entries; lanes must be laneCountValid): no allocation. LV.2: the
// routing view's weights. RT-safe.
void matrixMixWeights(uint32_t lanes, double mix, std::span<double> out) noexcept;
struct MatrixRoles {
  DeviceId group, mix, smear;            // the Matrix group, its value blocks
  DeviceId guardGroup, guard;            // the Guard group and its switch (a value block inside it)
  std::vector<DeviceId> mixStage;        // "Mix 1" … "Mix S" (groups)
  std::vector<DeviceId> delayStage;      // "Delays 1" … "Delays S−1" (groups)
};
struct MatrixOptions {
  DeviceId id;       // the group's (invalid: a fresh one)
  DeviceId inGroup;  // the group it sits in, or none
  std::string name;  // "" = "Matrix"
  uint32_t lanes = kDefaultLaneCount;  // 2, 4, 8 or 16 (anything else: 8)
  bool stereo = false;                 // SL.1: stereo lanes (N = 2, 4, 8; 16: 8)
  uint32_t stages = 1;                 // 1 … kMaxMatrixStages
  double mix = 1.0;                    // 0 … 1
  double smearSeconds = kMatrixDefaultSmearSeconds;
  bool guard = true;
  bool active = true;
};
BlockSet matrixBlocks(IdSource& ids, const MatrixOptions& o = {}, MatrixRoles* roles = nullptr);
// BR.N / BR.T: whether the butterfly of lane i (bit `span` of i clear) at level `span` of an N-lane Mix turns the other
// way (a' = c·a + s·b, b' = c·b − s·a). 8 and 16 lanes: the first level (span 1) where bit 1 of i is set, the middle
// levels where its top bit (N / 2) is set, the last one (span N / 2) where bit 1 is clear. 4 lanes: only the last
// level, where bit 0 is clear. Never at 2 lanes (one plain rotation: Mix 1 turns a mono pair to one side, as ever).
// And matrixButterflyPartner: the lane it is paired with — i + span, but at 4 lanes the last level pairs (0, 3) and
// (1, 2).
// What that gives, for a stereo pair through Lanes → Mix → Merge against Lanes → Merge (tests/document/test_matrix.cpp
// "a stereo pair"; from an exhaustive search over the sign patterns at 4 lanes — every pairing of the lanes per level —
// and at 8 lanes — 4096 — and over the per-level index-parity patterns at 16 — 65536):
//   Stages 1          the pair itself, L left and R right, mid and side alike, no crosstalk at any Mix: at Mix 1
//                     × 1 at 4 lanes, × 1 / √2 at 8 (−3 dB), × 1 / 2 at 16 (−6 dB), rising to 1 towards Mix 0.
//   Stages 2 and up   at 8 and 16 lanes an input's energy reaches both ears equally at Mix 1 (never more in the other
//                     ear than in its own at any Mix); at 4 lanes each ear keeps its own input (below).
//   empty lanes       what the next Delays stage gets at Mix 1: a mono signal and a side signal fill every lane
//                     equally at 4 and 16 lanes (a signal on one side only: half of them); at 8 lanes it is the other
//                     way round — mono and side fill 4 of the 8, one side all 8.
// The trade-offs taken. 4 LANES: with the pairs (i, i + 2) no sign pattern keeps a stereo pair (all 16 turn it by
// 45° — L' = (L − R) / √2 — or pass its mid or its side alone after one stage; BR.N's swapped L and R after two). With the last level on (0, 3)
// and (1, 2) a pair spread by Lanes passes a Mix stage UNCHANGED at every Mix (it lies in the matrix's fixed subspace:
// the first Mix of a Matrix does nothing to it, the Delays after it and the later Mix stages do), and a lane reaches
// one ear only: 4 lanes diffuse each ear on its own (Stages 2: L's two delays in the left ear, R's in the right), the
// ears cross from Stages 3. Nothing found with 4 butterflies does both. 8 LANES: kept as BR.N had it. A pattern that
// leaves no lane empty for a mono signal exists (72 of the 4096), but a Hadamard matrix of order 8 can only do that
// with one lane carrying 9 / 16 of the energy and seven 1 / 16 each (now: four lanes a quarter each), it passes
// Stages 1 at −9 dB, leaves 3 lanes empty for a signal on one side and leaks between the ears below Mix 1. So the stock
// 8-lane Reverb's first Delays stage smears a mono input over 4 delays, not 8 (its later stages over all of them).
// 16 LANES: BR.N's pattern passed a mono pair unchanged but dropped its side and swapped the ears after two stages;
// this one passes both at −6 dB. Several hundred of the 65536 parity patterns do the same for a stereo pair; among 27
// of them tried in the stock 16-lane Reverb this one rings least (tests/app/test_reverb.cpp "no ringing mode": the
// strongest bin of the late tail 4.1 / 4.2 / 3.3 dB above its neighbourhood for Room / Hall / Plate; the candidates
// ran from 4.2 to 6.7 dB at their worst preset, the bound is 6, BR.N's had 4.1; BR.AA's prime delays: 4.8 / 5.6 / 2.9 dB at 16
// lanes, 4.6 / 5.3 / 3.6 at 8, with the Room's loop Smear 3 → 2.5 ms — at 3 ms its 16 lanes rang 6.9 dB; BR.AC's prime
// divisions, same presets: 3.9 / 5.4 / 3.5 dB at 16 lanes, 4.9 / 5.1 / 3.2 at 8).
bool matrixButterflyTurnsBack(uint32_t lanes, uint32_t span, uint32_t i) noexcept;
uint32_t matrixButterflyPartner(uint32_t lanes, uint32_t span, uint32_t i) noexcept;
// The pieces matrixBlocks and the ops place. A stage group's device (in `matrix`, its role and number set) …
DevicePtr matrixStageGroup(DeviceId id, DeviceId matrix, MatrixRole role, uint32_t stage);
// … and what is inside it (no group device): "Mix k" reading the Matrix's Mix block `mix`, "Delays `stage`" reading
// its Smear block `smear`, "Guard" (`guardSwitch`: its switch, a value block made with the rest).
// SL.1: `stereo`: for N stereo lanes (the same mix / the same times on a lane's two channels).
BlockSet matrixMixInside(IdSource& ids, DeviceId stageGroup, uint32_t lanes, DeviceId mix, bool stereo = false);
BlockSet matrixDelayInside(IdSource& ids, DeviceId stageGroup, uint32_t lanes, uint32_t stage, DeviceId smear, bool stereo = false);
BlockSet matrixGuardInside(IdSource& ids, DeviceId stageGroup, bool on, DeviceId* guardSwitch = nullptr);
Panel matrixPanel(const MatrixRoles& r);
// The Matrix `group` is (by its settings and role blocks), nullopt: not one. `complete`: every piece of the chain for
// its stage count was found (Mix, Smear, Mix 1 … S, Delays 1 … S−1, Guard and its switch).
struct MatrixInfo {
  MatrixRoles roles;
  uint32_t lanes = 0, stages = 0;
  bool stereo = false;  // SL.1: kLaneStereoSetting
  bool complete = false;
};
std::optional<MatrixInfo> matrixInfo(const Project& p, DeviceId group);

// ---- FD.6: the Reverb (docs/plans/FD.md "FD.6"; SPEC §15 "lanes and the matrix") ---------------------------------------
// A stock device that is a GROUP of the lane modules — no engine of its own. Opened, it shows (all in the Reverb group):
//   In ─► Predelay (`delay_fade`, Crossfade) ─► × kReverbInputGain ─► Lanes(N) ─► "Diffusion" (a Matrix, Mix 1, Stages 2 – 3,
//         Guard off: the input smeared into N decorrelated lanes, not in the loop) ─► (+) ◄── the feedback
//   (+) ─► "Tank" (`delay_cubic` on the lane cable, time per lane) ─► "Damping" (`svf` high shelf per lane) ─►
//         "Matrix" (Mix 1, Stages 2, Guard on) ─► × the per-lane decay gain ─► back into (+)
//   (+) ─► Merge(N) ─► × kReverbWetGain ─► the dry / wet (`gain_add`: out = in + Mix · (wet − in)) ─► Out
// THE TIMES, at param rate (N values, recomputed only in the blocks in which a knob moves):
//   base_i  = max(Size, kReverbTimeFloor) · ratio_i, ratio_i the "Scatter" Spread (shape Scatter, Min 1 … Max = the preset's ratio);
//   t_i     = ⌊base_i · sr + 0.5⌋ / sr — WHOLE samples, so the cubic read sits on a sample and loses
//             nothing while Mod is 0 (a fractional static read would damp the highs by a different amount per lane);
//   time_i  = max(t_i + min(Mod, t_i − kReverbTimeFloor) · sine(phasor(Mod Rate) + Mod Spread · phase_i), kReverbTimeFloor),
//             Mod 0 … 10 ms (a short lane swings no further than its own length), phase_i the "Phases" Spread (Random);
//             Mod Spread 0: every lane swings together.
//   THE SUB-BLOCK: the floor is far below a block, so the loop runs on run-time bounds (graph/schedule.h "Run-time bounds"):
//   in sub-blocks as long as the shortest lane is now — the whole engine block at an ordinary Size, down to a few frames
//   at Size 0 — with the Matrix's stage delays, the shelf and the gains fused inside.
// DECAY (seconds, T60) and DAMP, at param rate: a lane's round trip is t_i plus the loop Matrix's stage delay, on
//   average s = the preset's loop Smear · the mean stage fraction + (N + 1) / 2 samples (a constant of the patch), so
//   a_i = −3 ln 10 · (t_i + s) / Decay,  gain_i = e^(a_i) = 10^(−3 (t_i + s) / Decay)   (−60 dB after Decay seconds),
//   shelf_i = e^(a_i · Damp · kReverbDampMax): the high shelf's gain (corner "Damp Freq", Q 0.5), so above the corner the
//   tail decays 1 + Damp · kReverbDampMax times as fast. Both ≤ 1 and the Matrix is orthogonal: the loop cannot gain.
// The panel knobs are value blocks of the Reverb group (kReverbRoleSetting): Size, Decay, Damp, Mod, Predelay and Mix;
// Mod Rate, Mod Spread, Damp Freq and the input's Low Cut and High Cut (12 dB/oct, before the tank).
// The other values are inside (open the group): the Scatter's Max (the ratio of the longest lane to the shortest), the Diffusion's and the loop Matrix's Smear and Stages.
// PRESETS (group setting kReverbPresetSetting 1 … 3 = Room, Hall, Plate; the face's chip) are different insides behind
// the same panel: ops::setReverb (edit_ops.h "FD.6") rebuilds the inside from reverbPreset() and keeps the knobs.
// N (kLaneCountSetting; the face's N chip, ops::setLaneCount) is 2, 4, 8 (default) or 16.
// ReverbPreset: module_enums.h.
enum class ReverbRole : uint8_t { None = 0, Size, Decay, Damp, Mod, Predelay, Mix, ModRate, ModSpread, DampFreq, LowCut, HighCut };
inline constexpr uint32_t kReverbRoleCount = 11;  // (None aside)
inline constexpr std::string_view kReverbPresetSetting = "reverbPreset", kReverbRoleSetting = "reverbRole";
inline constexpr uint32_t kReverbPresetElement = 10;  // the preset chip's panel element id (the N chip: kLaneChipElement)
inline constexpr double kReverbTimeFloor = 0.0002;                         // seconds: the Tank's shortest time (Size 0)
inline constexpr double kReverbModMax = 0.010;                             // seconds: Mod's deepest swing
inline constexpr double kReverbSizeMax = 0.100;                            // the shortest lane's delay (from 0)
inline constexpr double kReverbLowCutMin = 20.0, kReverbLowCutMax = 2000.0, kReverbHighCutMin = 500.0, kReverbHighCutMax = 20000.0;
inline constexpr double kReverbRatioMax = 4.0;                             // the Scatter's Max at most
inline constexpr double kReverbDecayMin = 0.2, kReverbDecayMax = 30.0;
inline constexpr double kReverbDampMax = 7.0;                              // Damp 1: the highs decay 8× as fast
inline constexpr double kReverbPredelayMax = 0.25;
inline constexpr double kReverbInputGain = 0.25, kReverbWetGain = 4.0;      // 12 dB of headroom below the Guard, given back
struct ReverbPresetValues {
  std::string_view name;
  double size, ratio, decay, damp, dampHz, mod, modHz, predelay;  // seconds, ×, seconds, 0 … 1, Hz, seconds, Hz, seconds
  uint32_t diffusionStages;                                        // the input Matrix's
  double diffusionSmear, loopSmear;                                // seconds
  uint32_t phaseSeed;
  double mix;                                                      // the dry / wet a fresh Reverb starts with
};
const ReverbPresetValues& reverbPreset(ReverbPreset p) noexcept;
// BR.AA / BR.AC: a preset's Diffusion / loop Matrix Smear on N lanes. The presets were tuned with the velvet rule's
// mean stage fraction 1/2; the prime-division rule's mean is Σ 1 / d / N (0.30 at 8 lanes, 0.18 at 16), so the Smear is
// scaled by 0.5 / that mean: each Matrix's AVERAGE delay is the one the preset was set by ear for, its ratios 1 / d.
double reverbMatrixSmear(double presetSeconds, uint32_t lanes) noexcept;
ReverbRole reverbRole(const Device& d) noexcept;
struct ReverbRoles {
  DeviceId group;
  DeviceId size, decay, damp, mod, predelay, mix, modRate, modSpread, dampFreq, lowCut, highCut;  // the panel's value blocks
  DeviceId& knob(ReverbRole role) noexcept;  // (role != None)
  DeviceId lanes, diffusion, scatter, phases, tank, damping, matrix, merge;  // Lanes, Matrices, Spreads (groups), the delay line, the shelf
};
struct ReverbOptions {
  DeviceId id;       // the group's (invalid: a fresh one)
  DeviceId inGroup;  // the group it sits in, or none
  std::string name;  // "" = "Reverb"
  ReverbPreset preset = ReverbPreset::Hall;
  uint32_t lanes = kDefaultLaneCount;  // 2, 4, 8 or 16 (anything else: 8)
  bool active = true;
};
BlockSet reverbBlocks(IdSource& ids, const ReverbOptions& o = {}, ReverbRoles* roles = nullptr);
Panel reverbPanel(const ReverbRoles& r);
// The curve of a panel knob (the builder's and ops::setReverb's, which sets a kept knob to a preset's value).
dsp::Curve reverbCurve(ReverbRole role);
// The Reverb `group` is (by its preset setting and role blocks), nullopt: not one. `complete`: all six knobs found.
struct ReverbInfo {
  ReverbRoles roles;  // group and the six knobs (the rest is not looked up)
  ReverbPreset preset = ReverbPreset::Hall;
  uint32_t lanes = 0;
  bool complete = false;
};
std::optional<ReverbInfo> reverbInfo(const Project& p, DeviceId group);

// ---- CV.1: the Convolution Reverb (docs/plans/CV.md; pq/meta/convolver.h, pq/dsp/convolve.h) ----------------------------
// A stock device that is a GROUP around the Convolver engine (`meta:convolver`: one `convolve` atom on the instance's
// impulse response, zero latency). Opened, it shows (all in the group):
//   In ─► Predelay (`delay_fade`, Crossfade; 0 … kConvPredelayMax; at 0 a `select` takes In itself: no latency) ─►
//   Convolver ─► Low Cut (`svf`
//   high-pass, Q 0.707) ─► High Cut (`svf` low-pass) ─► Width (out_L = a·L + b·R, out_R = b·L + a·R, a = (1 + w) / 2,
//   b = (1 − w) / 2: w 0 mono, 1 as is, 2 sides doubled) ─► × Gain ─► the dry / wet, equal power (out = in · sin((Mix +
//   1) · π/2) + wet · sin(Mix · π/2): `sine` of the phase Mix / 4) ─► Out
// The panel knobs are value blocks of the group (kConvRoleSetting): Mix, Predelay, Low Cut, High Cut, Width, Gain — live,
// no re-prep. The IR and its prep params (start, length, stretch, decay, reverse) are the Convolver's data
// (ops::setConvolutionIr / setConvolutionPrep / setConvolutionPreset): a change re-prepares the IR off the audio thread
// and crossfades. No sample: the data's BUILT-IN IR (CV.2, pq/dsp/conv_irs.h: Room, Hall, Plate, Chamber, Spring).
// PRESETS (CV.2, the way the Reverb has them): one per built-in (convPreset) — choosing one (the face's IR menu,
// ops::setConvolutionPreset) plays that built-in with its Predelay, Low Cut, High Cut, Width and Gain; Mix (the send
// level) and nothing else stays; the prep params go back to the whole IR. A new Convolution Reverb is the Hall preset.
// FACE (CV.2, 332 × 220; docs/plans/CV.md "Face"): the caption and the IR MENU (kConvIrElement, the views' `convirmenu`:
// the IR's name — the sample's, or the built-in's — a click opens the presets and "Sample…"), the IR DISPLAY
// (kConvDisplayElement, `convir`: the source IR's decay envelope, the trimmed parts dimmed, the kept part mirrored when
// reversed, the measured RT60; a sample dropped on the face is the IR), the prep row (data knobs of the Convolver,
// meta::DataFieldSpec: Start, Length, Stretch, Decay knobs and the Reverse switch) and the live row (the six knobs).
enum class ConvRole : uint8_t { None = 0, Mix, Predelay, LowCut, HighCut, Width, Gain };
inline constexpr std::string_view kConvRoleSetting = "convRole";
inline constexpr uint32_t kConvIrElement = 3;       // the IR menu's panel element id
inline constexpr uint32_t kConvDisplayElement = 4;  // the IR display's
inline constexpr float kConvPanelW = 332.0f, kConvPanelH = 220.0f;
inline constexpr double kConvPredelayMax = 0.25;
inline constexpr double kConvLowCutMin = 20.0, kConvLowCutMax = 2000.0, kConvHighCutMin = 1000.0, kConvHighCutMax = 20000.0;
inline constexpr double kConvGainMin = -24.0, kConvGainMax = 12.0;
inline constexpr double kConvDefaultMix = 0.35;
ConvRole convRole(const Device& d) noexcept;
dsp::Curve convCurve(ConvRole role);
struct ConvPresetValues {
  dsp::ConvBuiltin builtin;
  double predelay, lowCut, highCut, width, gain;  // seconds, Hz, Hz, 0 … 2, dB
};
const ConvPresetValues& convPreset(dsp::ConvBuiltin k) noexcept;
struct ConvolutionRoles {
  DeviceId group, convolver;                             // the group, the engine
  DeviceId mix, predelay, lowCut, highCut, width, gain;  // the panel's value blocks
};
struct ConvolutionOptions {
  DeviceId id;           // the group's (invalid: a fresh one)
  DeviceId inGroup;      // the group it sits in, or none
  std::string name;      // "" = "Convolution Reverb"
  uint32_t sample = 0;   // the IR (a SampleId value; 0: the preset's built-in IR)
  dsp::ConvBuiltin preset = dsp::kConvDefaultBuiltin;  // the knobs' values and the built-in
  bool active = true;
};
BlockSet convolutionBlocks(IdSource& ids, const ConvolutionOptions& o = {}, ConvolutionRoles* roles = nullptr);
Panel convolutionPanel(const ConvolutionRoles& r);
// The Convolution Reverb `group` is (by its Convolver and role blocks), nullopt: not one. `complete`: all six knobs found.
// `sample` / `builtin`: its IR (the Convolver's data).
struct ConvolutionInfo {
  ConvolutionRoles roles;
  bool complete = false;
  uint32_t sample = 0;
  dsp::ConvBuiltin builtin = dsp::kConvDefaultBuiltin;
};
// The name the face shows for the IR of Convolver data `data` (the sample's display name or file stem; a missing
// sample's id; the built-in's name).
std::string convolutionIrName(const Project& p, const meta::DataValue* data);
std::optional<ConvolutionInfo> convolutionInfo(const Project& p, DeviceId group);

// ---- SI.1: the Stereo Imager (docs/plans/SI.md; pq/meta/imager.h, pq/dsp/imager.h, pq/dsp/atoms.h "Stereo") -----------
// A stock device that is a GROUP around the Imager EQ engine (`meta:imager_eq`). Stereo in, stereo out; opened, it shows
// (all in the group), in signal order:
//   In ─► Swap     out = gain(x, 1 − s) + gain_add(·, (R, L), s), s the Swap switch 0 / 1: a runtime value (no recompile)
//                  through the smoothed gains (2 ms), so a click on it crossfades L and R; at rest one multiply by 1 and a
//                  pass-through
//      ─► L/R EQ   the Imager EQ engine: a drawn pan curve p(f) as an FIR pair on the `convolve` atom (pq/meta/imager.h:
//                  its DATA record {nodes: [{freq, pan}], boost} and its `mode` setting 0 Linear / 1 Minimum; the
//                  Linear mode's latency is reported: PDC follows, a mode change recompiles like the Limiter's Lookahead);
//                  BR.AA: its `scale` input wired from the Scale value block (a runtime value: modulated, automated, no
//                  re-design — the engine blends a family of designs: pq/dsp/imager.h "Scale")
//      ─► Wide     the `widen` atom: L + g·D(M), R − g·D(M), M the mid, D a decorrelator, g = Wide (−2 … +2: the knob's
//                  −200 … +200 %, default 0 = bit-transparent and free; the mono sum is the input's at every g)
//      ─► Pan      the mixer's Balance law (lower.h PanMode::Balance: 0 dB at the centre, never above it): a smoothed
//                  `gain` per channel, L by min(1, 1 − p), R by min(1, 1 + p)
//      ─► Stereo Image ─► Phase Scope (the analysers' pass-through engines `meta:stereo_image`, `meta:phase_scope`: the
//                  face's two displays tap the module's OUTPUT) ─► Out
// The value blocks carry kImagerRoleSetting (Swap, Wide, Pan, Scale). Sleep: a silent input lets the gains settle, the
// convolve atom's tail run out and the widen lines decay — the unit sleeps like the Convolution Reverb's.
// PANEL (SI.2; docs/plans/SI_sketch.png): Swap, the Lin | Min chips (the engine's `mode` setting) and Boost (the
// engine's `boost` data knob) on top; the Scale slider (BR.AA: the Scale value block) left of the Stereo Image
// display, the Wide slider right of it, the Pan slider under it (L … R), the Phase Scope display at the bottom. The PAN
// CURVE is drawn and edited ON the Stereo Image: a `pancurve` element (kImagerCurveElement; the views'
// pq/views/panel/pan_curve.h) over the display, bound to the engine's data and to the display it lies on. Element ids:
// kImager*Element.
// PRESETS (imagerPresetCurve; ops::setImagerPreset; the pan curve's right-click menu lists them): Init (flat), Bass
// Centre (lows held in the middle, highs spread left / right by band), Alternating (bands alternate sides), Tilt (lows
// left, highs right), Pseudo Stereo (SI.2: third-octave bands from 250 Hz up alternately half left / half right, the
// lows centred: a mono source spread across the image).
enum class ImagerRole : uint8_t { None = 0, Swap, Wide, Pan, Scale };
inline constexpr std::string_view kImagerRoleSetting = "imagerRole";
inline constexpr float kImagerPanelW = 300.0f, kImagerPanelH = 292.0f;
inline constexpr uint32_t kImagerSwapElement = 3, kImagerModeElement = 4, kImagerBoostElement = 5, kImagerScaleElement = 6,
                          kImagerImageElement = 7, kImagerWideElement = 8, kImagerPanElement = 9, kImagerScopeElement = 10,
                          kImagerCurveElement = 11;  // SI.2: the pan curve over the image
// ImagerPreset: module_enums.h.
inline constexpr uint32_t kImagerPresetCount = 5;
std::string_view imagerPresetName(ImagerPreset k) noexcept;
dsp::ImagerCurve imagerPresetCurve(ImagerPreset k);
ImagerRole imagerRole(const Device& d) noexcept;
dsp::Curve imagerCurve(ImagerRole role);
struct StereoImagerRoles {
  DeviceId group, eq;         // the group, the Imager EQ engine (its data: the curve; its setting `mode`)
  DeviceId swap, wide, pan, scale;  // the panel's value blocks (BR.AA: scale)
  DeviceId image, scope;      // the Stereo Image and Phase Scope engines (on the module's output)
};
struct StereoImagerOptions {
  DeviceId id;           // the group's (invalid: a fresh one)
  DeviceId inGroup;      // the group it sits in, or none
  std::string name;      // "" = "Stereo Imager"
  ImagerPreset preset = ImagerPreset::Init;
  dsp::ImagerMode mode = dsp::ImagerMode::Minimum;  // BR17.G: zero latency by default
  double wide = 0.0, pan = 0.0;  // −2 … 2, −1 … 1
  double scale = 1.0;            // BR.AA: −2 … 2
  bool swap = false;
  bool active = true;
};
BlockSet stereoImagerBlocks(IdSource& ids, const StereoImagerOptions& o = {}, StereoImagerRoles* roles = nullptr);
Panel stereoImagerPanel(const StereoImagerRoles& r);
// The Stereo Imager `group` is (by its Imager EQ engine and role blocks), nullopt: not one. `complete`: every role found.
struct StereoImagerInfo {
  StereoImagerRoles roles;
  bool complete = false;
  dsp::ImagerCurve curve;                          // the engine's data
  dsp::ImagerMode mode = dsp::ImagerMode::Minimum;  // its setting (BR17.G: absent = Minimum)
};
std::optional<StereoImagerInfo> stereoImagerInfo(const Project& p, DeviceId group);

// A module's default group preset with ids from 1 (the group first): what spawning it pastes (ops::pasteBlocks gives
// fresh ids).
BlockSet moduleBlocks(ModuleKind k);

// RD.1 (model.h Device::module): every builder above stamps its group with its definition's key (a module built inside
// another one too: the Wavetable Synth's Envelope is an "envelope"). The definition of `key` — a ModuleInfo::key (its
// moduleBlocks) or kDefaultInstrumentKey (defaultInstrumentBlocks) — with ids from 1, the group first; nullopt: no such
// definition. What ops::resetModule rebuilds a group's values from.
std::optional<BlockSet> moduleDefinition(std::string_view key);
bool hasModuleDefinition(std::string_view key) noexcept;  // moduleDefinition(key) would give one (nothing built)

}  // namespace pq::doc
