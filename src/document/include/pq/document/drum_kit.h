#pragma once

// DR.1 (docs/plans/DR.md "DR · Drum Sampler"): the DRUM SAMPLER and what the document knows of a drum kit.
//
// One hierarchy: a Drum Sampler is a GROUP PRESET (modules.h `drumSamplerBlocks`, module key "drum_sampler") — an
// instrument group whose inside is a rack (racks.h: parallel chain groups fed from its In, summed into its Out) of
// kDrumPads PADS. A pad is a rack chain:
//
//   chain "Pad k"   In → Sampler (samplerBlocks with SamplerOptions::padKey: One-Shot, played at its recorded pitch,
//                   triggered only by its own key, level by velocity) → [single-signal: the voices are summed here]
//                   → Mixer (the chain's Volume / Pan / Gate: racks.h) → Out
//
// Nothing is stored about a kit beyond those blocks: a pad IS a rack chain that holds a Pad Key block, so a pad can be
// added, duplicated, deleted, re-keyed or rewired like any chain, and a kit can be built by hand in any rack.
//
//   PAD KEY   the constant value block of role RackRole::PadKey inside the chain. A note plays the pad when its
//             voice.key equals it. voice.key (NoteEvent::key, SM.1; pq/document/midi_key.h `midiKeyOf`) is the note's
//             MIDI key: a Degree note's 60 + its absolute degree in its own tuning (or the tuning's .kbm key), any
//             other pitch (Hz, ratio, cents) the nearest 12-TET key, live MIDI the raw key, a note stage's event the key
//             it writes. The same number the Sampler's Slice mode uses (slice = key − 36). The preset's pad k has key
//             kDrumFirstKey + k (36 … 51: C1 up, in 12-EDO degrees −24 … −9).
//   ROLE      the chain group's setting kDrumRoleSetting (a DrumRole; absent / 0: None): what the pad is to the Drum
//             Sequencer (DR.3). A tag: it changes no sound. Guessed from the file name when a sample is dropped on a
//             pad that has no role yet (guessDrumRole; a pad that has one keeps it); the user's to change.
//   CHOKE     the chain group's setting kChokeSetting (0: none, 1 … kMaxChokeGroup): a note on a pad of group g fades
//             every sounding voice of group g (3 ms, at the note's frame: engine VoiceConfig::choke — the closed hat
//             cuts the open hat). ops::setDrumRole puts a pad that becomes Hat / OpenHat into group kHatChokeGroup and
//             takes one that stops being either out of it; the number is the user's to change.
//   PITCH FROM NOTES  DS.4: a pad's Sampler holds a group of role RackRole::NotePitch (modules.h SamplerOptions::padKey):
//             switched on, the pad plays at the note's pitch relative to its key (a note at drumKeyHz(key) · 2^(c/1200)
//             plays c cents up) — what the Drum Sequencer's pitch values need; off (the preset's default) the pad
//             plays at its recorded pitch whatever the note, so a clip in another tuning does not detune the kit. A
//             KIT's "Pitch from notes" is on while any of its pads' groups is (ops::setDrumPitchFromNotes switches all).
//
// Not RT code (UI / compile threads). O(blocks + wires) per call.

#include <array>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "pq/document/edit_core.h"
#include "pq/document/model.h"
#include "pq/document/racks.h"

namespace pq::engine {
struct DrumSeqImage;  // pq/engine/drum_seq.h
}

namespace pq::doc {

enum class DrumRole : uint8_t { None, Kick, Snare, Hat, OpenHat, Ride, Bell, Tom, Perc, Shaker, Crash, Count };
inline constexpr uint32_t kDrumRoleCount = static_cast<uint32_t>(DrumRole::Count);
inline constexpr uint32_t kDrumPads = 16;
inline constexpr int32_t kDrumFirstKey = 36;       // pad k of the preset: key kDrumFirstKey + k
inline constexpr uint32_t kHatChokeGroup = 1;      // Hat ↔ OpenHat
inline constexpr std::string_view kDrumSamplerKey = "drum_sampler";  // the preset's module key (Device::module)
// The role menu's labels, '|'-separated, index = role.
inline constexpr std::string_view kDrumRoleChoices = "None|Kick|Snare|Hat|Open Hat|Ride|Bell|Tom|Perc|Shaker|Crash";
std::string_view drumRoleName(DrumRole r) noexcept;  // "None", "Kick", … "Open Hat" …
// The role a sample's file name suggests (case-insensitive, on word boundaries: "kick" / "bd" / "bassdrum", "snare" /
// "sd", "open" / "oh" (before the hats: "Open Hat 03"), "hat" / "hh" / "hihat" / "closed", "ride", "bell", "tom",
// "shaker", "crash", "perc" / "clap" / "rim" / "conga" / "bongo" / "cowbell" / "clave"); None: no word of it says.
DrumRole guessDrumRole(std::string_view fileName) noexcept;

// One pad of a kit: a rack chain holding a Pad Key block.
struct DrumPad {
  DeviceId chain;           // the chain group
  DeviceId sampler;         // the Sampler group the Pad Key sits in (the chain itself when it sits in no nested group)
  DeviceId engine;          // its `meta:sampler` (invalid: none)
  DeviceId keyBlock;        // the Pad Key constant
  DeviceId volume, pan;     // the chain mixer's value blocks (invalid: no chain mixer)
  int32_t key = -1;         // 0 … 127
  DrumRole role = DrumRole::None;
  uint32_t choke = 0;       // 0: none
  uint32_t sample = 0;      // the engine's SampleId value (0: empty pad)
  std::string name;         // the chain's name
  bool active = true;       // the chain plays (its activator and solo)
  DeviceId notePitch;       // DS.4: its Sampler's Pitch from notes group (invalid: none)
  bool notePitchOn = false; // … switched on
};
struct DrumKit {
  DeviceId rack;            // RackInfo::id
  DeviceId parent;          // the group the chains sit in (invalid: the track's own blocks)
  TrackId track;
  std::vector<DrumPad> pads;  // in chain order (Track::devices)
  const DrumPad* pad(DeviceId chain) const noexcept;
  bool tagged() const noexcept;  // a pad has a role
  bool pitchFromNotes() const noexcept;  // DS.4: a pad's Pitch from notes group is on
};
// The kits of track `t`: every rack with at least one pad (chains without a Pad Key are left out), in findRacks order.
std::vector<DrumKit> drumKits(const Project& p, const Track& t);
// The kit that group `group` holds (a Drum Sampler: the first kit whose chains sit in it), or the kit `group` is a
// chain of; nullopt: neither.
std::optional<DrumKit> drumKitOf(const Project& p, DeviceId group);

// The Drum Sequencer's only view of a kit (DR.3): per role the keys of the pads tagged with it that can sound (a sample
// loaded, the chain playing), in pad order — of the first role-tagged kit that comes after `device` in its track's list
// (`device` invalid, or not on `track`: the track's first). Empty arrays: no kit.
struct DrumRoleKeys {
  std::array<std::vector<int32_t>, kDrumRoleCount> keys;  // by DrumRole (None: untagged pads are not listed: empty)
  DeviceId rack;                                           // the kit they come from (invalid: none)
  bool empty() const noexcept { return !rack.valid(); }
  const std::vector<int32_t>& of(DrumRole r) const noexcept { return keys[static_cast<size_t>(r)]; }
};
DrumRoleKeys drumRoleKeys(const Project& p, TrackId track, DeviceId device);
// DS.4: the kit drumRoleKeys picks for `device` (the one a Drum Sequencer plays), nullopt: none.
std::optional<DrumKit> drumKitAfter(const Project& p, TrackId track, DeviceId device);

// DR.3 (lower.h "Note devices"; pq/engine/drum_seq.h): what Drum Sequencer `device` on `track` plays from —
//   the kit        drumRoleKeys(p, track, device) as the engine's roles: each role its first pad's key, Perc / Perc2 the
//                  first / second Perc pad, the Tom pads in PAD ORDER (the first Tom pad is the highest tom: a fill
//                  runs from it down the pads);
//   the sections   the sections of the groove the track uses (GL.5: trackGroove, while enabled; a groove with a period), each
//                  as its period's step figure (GL.6 grooveLayersFigure: the metric grid's N beats × n sub-beats,
//                  written step starts, and the length classes as the steps SOUND — the kernel's class 0 is the longer
//                  step; groove.h decides, nothing is swapped here).
// Never null.
std::shared_ptr<const engine::DrumSeqImage> drumSeqImage(const Project& p, TrackId track, DeviceId device);

// The choke groups of the notes of `t`'s instrument (lower.h: graph::ProjectTrack::choke → engine VoiceConfig::choke):
// key → group over every pad of every kit of the track; null: no pad of it chokes.
std::shared_ptr<const std::array<uint8_t, 128>> drumChokeTable(const Project& p, const Track& t);

namespace ops {

// A pad's role tag (one undo step, "Set Pad Role"). A pad that becomes Hat / OpenHat joins choke group kHatChokeGroup
// when it is in none; one that stops being either leaves it (another group, set by hand, stays).
EditResult setDrumRole(const Project& p, DeviceId chain, DrumRole role);
// A pad's choke group (0: none … kMaxChokeGroup).
EditResult setDrumChoke(const Project& p, DeviceId chain, uint32_t group);
// A pad's key (0 … 127): its Pad Key constant.
EditResult setDrumPadKey(const Project& p, DeviceId chain, int32_t key);
// DS.4: the kit's Pitch from notes ("Pitch from Notes"): every pad's group switched on / off. `group`: the Drum Sampler
// (the group the kit's chains sit in) or one of its pads. Refused for a kit none of whose pads has the group.
EditResult setDrumPitchFromNotes(const Project& p, DeviceId group, bool on);
// DS.4: a pitch value of Drum Sequencer `seq` (param `param`, at knob position `position`) and — the same undo step —
// Pitch from notes switched on in the kit it plays (drumKitAfter; nothing more when it is on, or there is none).
EditResult setDrumSeqPitch(const Project& p, DeviceId seq, std::string param, double position);
// What a sample dropped on a pad adds to ops::setSamplerSample (the same undo step): the chain takes the file's name
// and — only when the pad has NO role yet — the role the name says (guessDrumRole; as setDrumRole). A pad that has a
// role keeps it whatever the file is called. An empty edit when neither changes.
EditResult namePadFromFile(const Project& p, DeviceId chain, std::string_view fileName);

}  // namespace ops

}  // namespace pq::doc
