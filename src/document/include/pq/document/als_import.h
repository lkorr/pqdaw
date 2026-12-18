#pragma once

// AL.1: Ableton Live Sets (.als: gzip'd XML) into the project (docs/plans/LX.md "AL.1", D5: pugixml + our zlib).
//
//   parseAls      the bytes (gzip'd, or plain XML) → AlsSet, an intermediate of what we import. Times stay in Live's
//                 beats (quarter notes) until the import; values stay Live's (linear gains, enum signatures).
//   importAls     AlsSet → ONE Edit (one undo step), built on a working snapshot like the MIDI import
//                 (pq/document/midi_import.h): new tracks (MIDI, audio, groups nested through MoveTrack, returns) with
//                 names, colours (Live's 70-colour palette), mute (its Speaker), solo, volume, pan and sends (send i →
//                 the i-th imported return); the master's volume and pan; arrangement MIDI clips (notes: key through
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
//   AL.2: each track's DEVICES onto its path in order, Live's stock effects as our modules with their parameters in
//   our units (importAls's table: Utility, EQ Eight → EQ, EQ Three, Compressor and Glue Compressor → Compressor, Limiter,
//   Saturator, Auto Filter, Auto Pan, Chorus-Ensemble, the legacy Flanger → Phaser-Flanger, Reverb); a device switched
//   off comes in switched off. Instruments, racks, plug-ins and everything else are listed in the report, not imported.
//   The report counts what was imported and names what was not: session clips, devices, missing samples, automation
//   of other parameters.
//
// Cost: linear in the XML (pugixml's in-place parse) and the notes. Not RT code (UI thread).

#include <cstdint>
#include <span>
#include <map>
#include <string>
#include <string_view>
#include <vector>

#include "pq/core/result.h"
#include "pq/document/edit_ops.h"
#include "pq/document/samples.h"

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
// "Bands.0/ParameterA/Freq"; booleans 1 / 0), four levels deep at most.
struct AlsDevice {
  std::string name;
  bool on = true;
  std::map<std::string, double> params;
  double param(std::string_view path, double fallback) const;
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
  bool loopOn = false;
  double loopStart = 0.0, loopLength = 16.0;
  std::vector<AlsTrack> tracks;  // the main list then the returns, in the set's order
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
};

struct AlsImportReport {
  uint32_t tracks = 0, returns = 0, groups = 0;
  uint32_t midiClips = 0, audioClips = 0, notes = 0;
  uint32_t sessionClips = 0;
  bool timingImported = false;
  uint32_t automationLanes = 0, skippedAutomation = 0;
  std::vector<std::string> missingSamples;     // as the set names them
  uint32_t devices = 0;                        // AL.2: devices mapped onto ours
  std::vector<std::string> skippedDevices;     // "Operator ×2", … (no counterpart: not imported)
  std::vector<std::string> notes_;             // anything else (a time signature we cannot hold …)
  // One line per item, for the import report dialog / the log.
  std::vector<std::string> lines() const;
};

EditResult importAls(const Project& p, IdSource& ids, const AlsSet& set, const AlsImportOptions& opt,
                     AlsImportReport* report = nullptr);

}  // namespace ops
}  // namespace pq::doc
