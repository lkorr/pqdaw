#pragma once

// Built-in modules (BS.4: one part of them; what a module is, the catalogue: modules.h).

#include <array>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "pq/document/modules.h"
#include "pq/meta/sampler.h"

namespace pq::doc {

// ---- GU.8: the example instrument (docs/plans/GU.md "Phases" 8) ----------------------------------------------------
// The Wavetable Synth: an instrument group (makeInstrumentGroup: 16 voices) built only from the modules above —
//   In (the notes) → Phase Accumulator (Osc: its Pitch on the panel) → Wavetable → Envelope → Out
//   LFO n (n = 1, 2): a free Phase Accumulator (its In unplugged: a ramp at its Frequency, restarting per note) →
//                     Wavetable (oversampling ×2: an LFO) → mul ← Depth (a value block) → a Units wire into
//                     LFO 1: the oscillator Wavetable's `position` (Depth 0 … 1)
//                     LFO 2: the oscillator's Pitch value block (Depth 0 … 1200 cents: vibrato)
//                     Both Depths are off at zero (model.h kValueOffAtZeroSetting) and start there — LFO 1's at 1/4 when
//                     the table it starts with has several frames —: an LFO at Depth 0 is not compiled.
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

}  // namespace pq::doc
