#pragma once

// AL.1: Ableton Live Sets (.als: gzip'd XML) into the project (docs/plans/LX.md "AL.1", D5: pugixml + our zlib).
//
//   parseAls      the bytes (gzip'd, or plain XML) → AlsSet, an intermediate of what we import. Times stay in Live's
//                 beats (quarter notes) until the import; values stay Live's (linear gains, enum signatures).
//   importAls     AlsSet → ONE Edit (one undo step), built on a working snapshot like the MIDI import
//                 (pq/document/midi_import.h): new tracks (MIDI, audio, groups nested through MoveTrack, returns) with
//                 names, colours (Live's 70-colour palette), mute (its Speaker), solo, volume, pan and sends (send i →
//                 the i-th imported return, before or after the faders as Live's switch of that return says); the master's volume and pan; arrangement MIDI clips (notes: key through
//                 the track's input map as live input plays it — the MIDI import's rule —, velocity, release velocity,
//                 probability → chance, velocity deviation → range, disabled notes; start / end, start marker, loop)
//                 and audio clips (sample path: absolute, else relative to the .als, else in its Samples folder;
//                 warp on / off, warp mode → ours (Beats, Tones, Texture, Re-Pitch, Complex, Complex Pro), warp
//                 markers (seconds / beats → source frame / content tick), gain, transpose / detune, fades, reverse);
//                 the tempo (and its automation: points, linear between them), time signatures, locators and the
//                 arrangement loop; volume / pan automation of every track (Live's gain → dB).
//                 `replaceProject`: the project's own tracks and returns are removed in the same step and the timing
//                 always replaced (File → Import Ableton Set, an .als opened). Otherwise the set's tracks follow the
//                 project's (a drop on the arrangement) and its timing is taken only when the project has no clip.
//   The set's TUNING (Live 12's tuning system) as a main tuning of the project: the default one of a replaced project, else
//   that of the imported tracks. Its keys are Live's: every MIDI key plays and records what it does there, and a note's
//   MIDI key (midi_key.h) is the key it has in the set. A set without one: 12-EDO, as the project has it.
//   AL.2: each track's DEVICES onto its path in order, Live's stock effects as our modules with their parameters in
//   our units (importAls's table: Utility, EQ Eight → EQ (Stereo, L/R and M/S), EQ Three, Compressor and Glue Compressor → Compressor, Limiter,
//   Multiband Dynamics → Multiband Compressor (a split that is off: one band fewer; its sidechain is not ours),
//   Saturator, Auto Filter (Live 12.2's too: AutoFilter2, but for its DJ, Comb, Resampling, Notch + LP and Vowel types), Auto Pan, Chorus-Ensemble, the legacy Flanger → Phaser-Flanger, Reverb); a device switched
//   off comes in switched off (one that becomes several parallel chains of ours: inside a group that is switched off,
//   which passes its input once). Everything else is listed in the report, not imported. A MIDI track whose instrument
//   did not come in has none (never the default one): it is silent, and the report names it.
//   AL.3: and Simpler / Sampler → our Sampler (its sample found as an audio clip's; root and detune, start / end, loop,
//   playback mode, warp, transpose, gain, filter, amp envelope, voices and glide; a Sampler of several zones → an
//   Instrument Rack of one Sampler per zone with its key / velocity zone); Drum Rack → Drum Sampler (a pad per branch
//   on its key, with its Simpler, name, volume / pan, choke group and the effects after it); Instrument / Audio Effect
//   Racks → racks (racks.h: parallel chain groups) with the chains' devices, mixers, activators, solos, zones and the
//   macros mapped onto the same parameters over the same ranges (converted to our units); PhaserNew → Phaser-Flanger;
//   Operator → our Operator (its oscillators, waves, envelopes and algorithm; its filter, pitch envelope and volume as
//   blocks added inside, Spread as two channels; the LFO, noise, fixed frequencies … are not ours); Wavetable → our
//   Wavetable Synth (both oscillators and the sub, Basic Shapes made here, any other table the nearest of ours by its name,
//   unison as lanes, filters, amp envelope, the LFOs on the positions). What an Operator, a Wavetable or an Auto Filter
//   loses is named, a line a kind with its tracks: a setting off its rest, an envelope or a macro nothing of ours follows);
//   Delay → an Audio Effect Rack of a dry chain and a wet chain (Delay Tap, its filter as an EQ band, the feedback a
//   Utility looped back into the Delay Tap); VST3 plug-ins by class id (installed: the scanner's description and the
//   stored state, AlsImportReport::pluginStates; else a placeholder the host shows as missing); every mapped
//   parameter's arrangement automation as a lane on our parameter (values converted; a plug-in's by parameter id).
//   A sidechain that is on and has a source track: a cable from that track (Pre FX: its own signal; Post FX and Post
//   Mixer: the end of its devices) into our module's Sidechain section, with its gain, mix and EQ, or a plug-in's
//   sidechain input. Made when every device is in its place.
//   A plug-in that is not here lets its input pass; but on a return, where it was all wet (pluginWet), that input would
//   come out dry on top of the tracks: a muted Utility stands there, and the report names it.
//   The report counts what was imported and names what was not: session clips, devices, missing samples, missing
//   plug-ins, macro mappings and automation of other parameters.
//
// Cost: linear in the XML (pugixml's in-place parse) and the notes. Not RT code (UI thread).

#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <map>
#include <string>
#include <string_view>
#include <vector>

#include "pq/core/result.h"
#include "pq/document/edit_core.h"
#include "pq/document/samples.h"
#include "pq/tuning/rational.h"

namespace pq::doc {

struct AlsPoint {
  double time = 0.0;  // beats
  double value = 0.0;
};
struct AlsNote {
  int32_t key = 60;
  double time = 0.0, duration = 0.25;  // beats, from the clip's content origin
  float velocity = 100.0f, offVelocity = 64.0f, probability = 1.0f, velocityDeviation = 0.0f;
  bool enabled = true;
};
struct AlsWarpMarker {
  double seconds = 0.0, beats = 0.0;
};
struct AlsClip {
  double start = 0.0, end = 4.0;  // arrangement beats (CurrentStart / CurrentEnd)
  double loopStart = 0.0, loopEnd = 4.0, startRelative = 0.0;  // content beats (an unwarped audio clip: seconds)
  bool loopOn = false;
  bool disabled = false;
  std::string name;
  int32_t colour = -1;  // Live palette index (−1: the track's)
  // MIDI
  std::vector<AlsNote> notes;
  // audio
  bool audio = false;
  std::string path, relativePath;
  bool warped = true;
  int32_t warpMode = 0;  // Live: 0 Beats, 1 Tones, 2 Texture, 3 Re-Pitch, 4 Complex, 6 Complex Pro
  std::vector<AlsWarpMarker> markers;
  double gain = 1.0;                       // linear
  double pitchCoarse = 0.0, pitchFine = 0.0;  // semitones, cents
  double fadeIn = 0.0, fadeOut = 0.0;      // beats (warped) or seconds
  bool reversed = false;
};
// AL.2: a device of a track's chain: its element name ("Eq8", "Compressor2", "PluginDevice" …), its On switch and every
// parameter Live stores as <Name><Manual Value="…"/>, by path below the device ("Gain", "Lfo/Frequency",
// "Bands.0/ParameterA/Freq", "Filter/Slot/Value/SimplerFilter/Freq"; booleans 1 / 0), seven levels deep at most (not
// into a rack's branches, a sampler's sample map or a plug-in's description: those are read below).
// AL.3: what more a device carries —
//   macro maps   a parameter mapped to a macro of the rack holding the device: its <KeyMidi> on channel 16 names the
//                macro (NoteOrController, 0 …), its <MidiControllerRange> the mapped range in the parameter's units
//   automation   a parameter's arrangement envelope (its AutomationTarget id in the track's envelopes), in its units
//   chains       a rack's (InstrumentGroupDevice, AudioEffectGroupDevice, DrumGroupDevice) branches; its macros are
//                the params "MacroControls.<k>" (0 … 127), their names macroNames
//   parts        a Simpler's / Sampler's samples (MultiSampleMap/SampleParts)
//   plug-in      a PluginDevice's VST3 class id (Vst3PluginInfo/Uid: four int32 fields), name, kind and its stored
//                processor / controller state; its parameters' automation by plug-in parameter id
struct AlsMacroMap {
  int32_t macro = 0;          // 0 … 15
  double min = 0.0, max = 1.0;  // the parameter's units
};
struct AlsSamplePart {
  std::string name, path, relativePath;  // FileRef, as for audio clips
  int32_t keyMin = 0, keyMax = 127, keyFadeMin = 0, keyFadeMax = 127;
  int32_t velMin = 1, velMax = 127, velFadeMin = 1, velFadeMax = 127;
  int32_t rootKey = 60;
  double detune = 0.0;              // cents
  double volume = 1.0, pan = 0.0;   // linear, −1 … 1
  double start = 0.0, end = 0.0;    // frames of the sample (SampleStart / SampleEnd)
  double frames = 0.0, rate = 0.0;  // DefaultDuration / DefaultSampleRate (0: unknown)
  int32_t loopMode = 0;             // SustainLoop Mode: 0 off, 1 forward, 2 back-and-forth (others: off)
  double loopStart = 0.0, loopEnd = 0.0;  // frames
  bool warped = false;
  int32_t warpMode = 0;             // as AlsClip::warpMode
  std::vector<double> slices;       // SlicePoints, seconds
};
struct AlsChain;
struct AlsDevice {
  std::string name;
  std::string userName;  // the device's own name in Live ("" = its default)
  bool on = true;
  std::map<std::string, double> params;
  std::map<std::string, AlsMacroMap> macroMaps;
  std::map<std::string, std::vector<AlsPoint>> automation;
  // racks
  std::vector<AlsChain> chains;
  std::vector<std::string> macroNames;  // MacroDisplayNames.<k> ("" = Live's default)
  uint32_t returnChains = 0;            // a rack's return chains (not imported)
  // Simpler / Sampler
  std::vector<AlsSamplePart> parts;
  // Wavetable: the names of its oscillators' tables. (Its modulation matrix is in `params`: "Matrix/Osc 1 Pos/3", the
  // amount of source 3 on that target; only what is not 0.)
  std::array<std::string, 2> tables;
  // The sidechain (SideChain/RoutedInput/Routable: "AudioIn/Track.<id>/<tap>"), when it is on and has a source
  int32_t sidechainTrack = -1;     // Live's track id; −1: none
  bool sidechainPreFx = false;     // its tap: before the track's devices (PreFxOut), else after them
  std::string sidechainName;       // the track as Live's menu shows it
  // PluginDevice
  std::string pluginFormat;  // "vst3"; "vst2" / "au": a format we do not host
  std::string pluginUid;     // VST3: the class id as 32 hex digits (pq/document/model.h PluginRef::uid)
  std::string pluginName;
  bool pluginInstrument = false;  // (VST3: its DeviceType; VST2: its category)
  // Live's MpePitchBendUsesTuning: false, the plug-in gets the MIDI keys as they are (a drum plug-in: its keys are not
  // pitches). Absent (sets from before tuning systems): true.
  bool pluginUsesTuning = true;
  std::vector<uint8_t> processorState, controllerState;
  std::map<uint32_t, std::vector<AlsPoint>> pluginAutomation;  // by parameter id, values 0 … 1
  // Its dry / wet as the set stores it (a parameter named Mix, Wet, Dry/Wet …), 0 … 1; automated: the least it reaches.
  std::optional<double> pluginWet;
  double param(std::string_view path, double fallback) const;
};
// AL.3: a rack's branch (chain).
struct AlsChain {
  std::string name;
  std::vector<AlsDevice> devices;
  double volume = 1.0, pan = 0.0;  // its mixer: linear gain, −1 … 1
  bool on = true, solo = false;
  int32_t key = -1;    // a drum pad's MIDI key (Live's ReceivingNote is 128 − key); −1: not a drum pad
  int32_t choke = 0;   // a drum pad's choke group (0: none)
  int32_t keyMin = 0, keyMax = 127, keyFadeMin = 0, keyFadeMax = 127;
  int32_t velMin = 1, velMax = 127, velFadeMin = 1, velFadeMax = 127;
  int32_t selMin = 0, selMax = 0, selFadeMin = 0, selFadeMax = 0;  // BranchSelectorRange
};
struct AlsTrack {
  enum class Kind : uint8_t { Midi, Audio, Group, Return, Master };
  Kind kind = Kind::Midi;
  int32_t id = -1, groupId = -1;  // Live's track ids (TrackGroupId)
  std::string name;
  int32_t colour = -1;
  double volume = 1.0, pan = 0.0;  // linear gain, −1 … 1
  bool on = true, solo = false;
  std::vector<double> sends;  // linear gains, return order
  std::vector<AlsClip> clips;
  std::vector<AlsPoint> volumeEnv, panEnv;
  uint32_t otherEnvelopes = 0;
  uint32_t sessionClips = 0;
  std::vector<AlsDevice> devices;  // the chain's devices in order
};
// Live 12's tuning system: the notes of one pseudo-octave in cents, a reference pitch at one of them. Live counts the MIDI
// keys from its lowest allowed note, which is key 0 (checked against audio Live recorded in 15 equal steps).
struct AlsTuning {
  std::string name;
  std::vector<double> cents;                           // of the notes of an octave, ascending
  std::vector<std::optional<tuning::Rational>> ratios;  // as many: where Live has the note as a ratio
  double octaveCents = 1200.0;
  std::optional<tuning::Rational> octaveRatio;
  int32_t referenceIndex = 0;  // the note `referenceHz` belongs to
  double referenceHz = 440.0;
  int32_t firstKey = 60;  // the MIDI key of note 0 in the reference pitch's octave
  double keyHz(int32_t key) const noexcept;
};
struct AlsSet {
  std::string creator;  // "Ableton Live 12.1"
  double tempo = 120.0;
  std::vector<AlsPoint> tempoEnv;
  std::vector<AlsPoint> signatures;  // value: Live's enum (numerator − 1 + 99 · log2 denominator)
  struct Locator {
    double time = 0.0;
    std::string name;
  };
  std::vector<Locator> locators;
  std::optional<AlsTuning> tuning;  // nullopt: Live's own (12-EDO, A 440)
  bool loopOn = false;
  double loopStart = 0.0, loopLength = 16.0;
  std::vector<AlsTrack> tracks;  // the main list then the returns, in the set's order
  std::vector<bool> sendsPre;    // return order: every send to it is taken before the fader (Live has one switch a return)
  AlsTrack master;
};

// Errors: InvalidArgument (not gzip / XML, not a Live Set), Io (a damaged gzip stream).
Result<AlsSet> parseAls(std::span<const uint8_t> bytes);

// Live's colour index → an RGB colour (the 70-colour palette; out of range: grey).
Colour alsColour(int32_t index) noexcept;

namespace ops {

struct AlsImportOptions {
  bool replaceProject = false;  // see the file comment
  TrackId after;                // !replaceProject: the set's tracks follow it (invalid: the end)
  std::string alsDir;           // the .als's folder (relative sample paths, its Samples folder)
  std::string projectDir;       // where sample paths are stored relative to (empty: absolute)
  SampleProbeFn probe;          // what a sample file is (frames, rate, channels); unset: audio clips are skipped
  // AL.3: the installed plug-in of `format` with class id `uid` (the scanner's; nullopt: not installed — the device
  // comes in as a placeholder of that id, which the host shows as missing and bypasses). Unset: none installed.
  std::function<std::optional<PluginRef>(std::string_view format, std::string_view uid)> findPlugin;
};

// AL.3: a VST3 plug-in's state as the host's PluginInstance loads it (pq/plugins/instance.h saveState: "PQPS", the
// length and text of "vst3:<uid>", then the VST3 part (vst3_instance.cpp) — "PQV3", the processor state's length and
// bytes, the controller state's length and bytes). tests/app/test_als_playback.cpp holds the two together.
std::vector<uint8_t> vst3StateBlob(std::string_view uid, std::span<const uint8_t> processor,
                                   std::span<const uint8_t> controller);

struct AlsImportReport {
  uint32_t tracks = 0, returns = 0, groups = 0;
  uint32_t midiClips = 0, audioClips = 0, notes = 0;
  uint32_t sessionClips = 0;
  bool timingImported = false;
  std::string tuning;                          // the set's tuning, as imported ("": it has none)
  uint32_t automationLanes = 0, skippedAutomation = 0;
  std::vector<std::string> missingSamples;     // as the set names them
  uint32_t devices = 0;                        // AL.2: devices mapped onto ours
  std::vector<std::string> skippedDevices;     // "Collision ×2", … (no counterpart: not imported)
  std::vector<std::string> missingInstruments;  // "Bass (Collision)", …: a track or a rack's chain on it that is silent
  uint32_t sidechains = 0;                     // cables from other tracks into the devices' sidechains
  uint32_t deviceAutomation = 0;               // AL.3: device-parameter envelopes imported as lanes
  uint32_t macroMappings = 0, skippedMacroMappings = 0;  // AL.3: macro → parameter mappings made / not made
  std::vector<std::string> missingPlugins;     // AL.3: VST3 plug-ins not installed (imported as placeholders)
  // AL.3: the stored states of the imported VST3 plug-ins (vst3StateBlob), for the host to load into each instance.
  std::vector<std::pair<DeviceId, std::vector<uint8_t>>> pluginStates;
  std::vector<std::string> notes_;             // anything else (a time signature we cannot hold, "Operator: Spread not imported (Bass, Lead)" …)
  // One line per item, for the import report dialog / the log.
  std::vector<std::string> lines() const;
};

EditResult importAls(const Project& p, IdSource& ids, const AlsSet& set, const AlsImportOptions& opt,
                     AlsImportReport* report = nullptr);

}  // namespace ops
}  // namespace pq::doc
