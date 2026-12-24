#pragma once

// VS.34: what a track's mixer does to its print in the Visualizer. The print is taken behind the mixer and nothing comes after that, so its volume and its
// mute are one factor for every frequency: a print is made the sound of another volume without playing, whatever the chain before it does (an EQ
// under a compressor is an estimate, the fader is not). Only of the track's own print: what it is heard in answers to it in its own way.
//
// Not RT code. O(the track's lanes); withoutPaintMixer: the way down to the track is copied.

#include <span>
#include <utility>
#include <vector>

#include "pq/document/ids.h"

namespace pq::doc {

struct Project;
struct ParamRef;
struct Track;

struct PaintMixer {
  float volumeDb = 0.0f;  // kMinVolumeDb and under: nothing comes through
  bool mute = false;
  bool known = true;      // no: a lane plays one of the two. (That one is 0 dB, on in here: its knob is not heard. No cable goes to either.)
  double power() const noexcept;  // the factor
  // Whether what was printed at this one can be made what `now` sounds like. A print holds nothing under PrintStore::kDbFloor, so it can be turned up
  // by kMostRaiseDb before there is something missing in the picture, and what was printed muted cannot at all.
  static constexpr double kMostRaiseDb = 28.0;
  bool tells(const PaintMixer& now) const noexcept;
  friend bool operator==(const PaintMixer&, const PaintMixer&) noexcept = default;
};

// As it plays while the automation of `overridden` (sorted: ViewContext::automationOverrides) is: a lane in there plays the knob.
PaintMixer paintMixer(const Project& p, TrackId track, std::span<const ParamRef> overridden);
// `p` with the volume and the mute of `track` as they are made: two documents that differ in these knobs alone come out equal. (A lane stays: the knob
// under it says only what is heard while it is overridden.)
Project withoutPaintMixer(Project p, TrackId track);

// What a track goes into is behind its print, so its own print does not say how much of it is heard. The pictures draw it as loud as it comes out of the
// groups it is in: turning a group down dims its tracks. THE RULE, whose fader counts for what goes into it: a group's. The master's does not, it is
// the same for all and says nothing about the mix; `|| t.kind == TrackKind::Master` would make it count.
bool dimsMembers(const Track& t) noexcept;

// Those faders, as factors. What a lane plays of one counts as 0 dB (it is not told yet).
struct GroupFaders {
  std::vector<std::pair<TrackId, float>> under;  // of each track: those of the groups it is in, up to and without `container`. Only what is not 1
  float own = 1.0f, above = 1.0f;                // the container's, and those of what it goes into itself
  friend bool operator==(const GroupFaders&, const GroupFaders&) = default;
  float of(TrackId track) const noexcept;
};
// `container`: the group or the master they are looked at in; invalid: none, everything is in `under`. A track that is routed elsewhere is not in its group.
GroupFaders groupFaders(const Project& p, TrackId container, std::span<const ParamRef> overridden);

}  // namespace pq::doc
