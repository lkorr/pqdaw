#pragma once

// VS.34: what a track's mixer does to its print in the Visualizer. The print is taken behind the mixer and nothing comes after that, so its volume, its
// mute and its pan are one factor for each side, the same at every frequency: a print is made the sound of another setting without playing, whatever the
// chain before it does (an EQ under a compressor is an estimate, the fader is not). Only of the track's own print: what it is heard in answers to it in
// its own way.
//
// Not RT code. O(the track's lanes); withoutPaintMixer: the way down to the track is copied.

#include <cstdint>
#include <span>
#include <utility>
#include <vector>

#include "pq/document/ids.h"

namespace pq::doc {

struct Project;
struct ParamRef;
struct Track;
enum class PanMode : uint8_t;

// Power factors for the two sides. A printed cell holds the power of both together, P, and right less left, S (its pan · P); through these it is
//   P' = flat · (P + lean · S),   S' = flat · (S + lean · P):
// linear, so as right for many cells added up, and for a mean weighted by their power (the PrintStore's coarse columns).
struct SideGains {
  float left = 1.0f, right = 1.0f;
  float flat() const noexcept { return 0.5f * (left + right); }
  float lean() const noexcept;  // −1 … 1; exactly 0 where both sides get as much
  float at(float pan) const noexcept { return 0.5f * (left * (1.0f - pan) + right * (1.0f + pan)); }  // flat · (1 + lean · pan): the factor for a cell there
  bool one() const noexcept { return left == 1.0f && right == 1.0f; }
  friend bool operator==(const SideGains&, const SideGains&) noexcept = default;
  friend SideGains operator*(const SideGains& a, const SideGains& b) noexcept { return {a.left * b.left, a.right * b.right}; }
  // `was` taken out. A side it let nothing of through: as the other one (there is nothing in the print to be made more of); both: not divided.
  SideGains without(const SideGains& was) const noexcept;
};

struct PaintMixer {
  float volumeDb = 0.0f;  // kMinVolumeDb and under: nothing comes through
  bool mute = false;
  bool known = true;      // no: a lane plays one of these two. (That one is 0 dB, on in here: its knob is not heard. No cable goes to either.)
  float pan = 0.0f;       // −1 … 1
  PanMode law{};
  bool panKnown = true;   // no: a lane plays it (0 in here)
  double power() const noexcept;     // what the volume and the mute do
  // With the pan. That is left out where it cannot be told: under a lane, and where True Stereo is off the centre: it puts one side into the other,
  // and what comes of that depends on their phase, which no print has.
  SideGains sides() const noexcept;
  // Whether what was printed at this one can be made what `now` sounds like. A print holds nothing under PrintStore::kDbFloor, so it can be turned up
  // by kMostRaiseDb before there is something missing in the picture, and what was printed muted cannot at all.
  static constexpr double kMostRaiseDb = 28.0;
  // … and a side that lay further than this under the other one through the pan cannot be brought back: a cell has its pan in 127 steps a side.
  static constexpr double kMostUnderDb = 12.0;
  bool tells(const PaintMixer& now) const noexcept;
  // This one as it is taken out of a print that `now` is applied to. What cannot be told of the two is what it is now: in both, so it stays as printed.
  PaintMixer comparable(const PaintMixer& now) const noexcept;
  friend bool operator==(const PaintMixer&, const PaintMixer&) noexcept = default;
};

// As it plays while the automation of `overridden` (sorted: ViewContext::automationOverrides) is: a lane in there plays the knob.
PaintMixer paintMixer(const Project& p, TrackId track, std::span<const ParamRef> overridden);
// `p` with the volume, the mute and the pan of `track` as they are made: two documents that differ in these knobs alone come out equal. (A lane stays:
// the knob under it says only what is heard while it is overridden.)
Project withoutPaintMixer(Project p, TrackId track);

// What a track goes into is behind its print, so its own print does not say how much of it is heard. The pictures draw it as loud as it comes out of the
// groups it is in, and where: turning a group down dims its tracks, its pan moves them. THE RULE, whose mixer counts for what goes into it: a group's.
// The master's does not, it is the same for all and says nothing about the mix; `|| t.kind == TrackKind::Master` would make it count.
bool dimsMembers(const Track& t) noexcept;

// Those faders with their pans. What a lane plays of one counts as 0 dB, the centre (it is not told yet).
struct GroupFaders {
  std::vector<std::pair<TrackId, SideGains>> under;  // of each track: those of the groups it is in, up to and without `container`. Only what is not 1
  SideGains own, above;                              // the container's, and those of what it goes into itself
  friend bool operator==(const GroupFaders&, const GroupFaders&) = default;
  SideGains of(TrackId track) const noexcept;
};
// `container`: the group or the master they are looked at in; invalid: none, everything is in `under`. A track that is routed elsewhere is not in its group.
GroupFaders groupFaders(const Project& p, TrackId container, std::span<const ParamRef> overridden);

}  // namespace pq::doc
