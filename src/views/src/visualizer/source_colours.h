#pragma once

// VS.2, VS.34: one colour per source: its track's own, as the arrangement and the mixer have it, and tellable apart in the
// picture. In OKLCH, for the sources that are shown together, the longest known first:
//   its own    Its track's colour, the lightness and the chroma only kept within what is seen on black and looks no louder than
//              the others (a pale one is lighter: it is told from a grey and from a vivid one, under the EQs' marks too). Too close to another one it moves, by no more than kOwnHue and kOwnLight: it stays the colour that the
//              user gave the track.
//   shared     The tracks of a group often all have the group's. The longest known one keeps it. The others need a hue of their
//              own, as shades of it would look like a level, and go as far as that takes (kFarApart). The same with several
//              grey ones: the first stays grey.
// Who had to move is back as soon as the reason is gone: shown alone, a track has its own colour. Until then it keeps the place
// it moved to, whoever comes and goes. Along the frequencies a source's colour runs slightly from deeper and earlier in hue
// (lows) to lighter and later (highs): one recognisable colour, with depth. Pure maths; UI thread.

#include <array>
#include <cstdint>
#include <map>
#include <span>
#include <vector>

#include "pq/document/ids.h"
#include "pq/ui/color.h"

namespace pq::views::visualizer {

struct Oklch {
  float L = 0.0f, C = 0.0f, h = 0.0f;  // h: degrees, 0 … 360
  friend bool operator==(const Oklch&, const Oklch&) = default;
};
Oklch oklchOf(uint32_t rgb) noexcept;  // 0xRRGGBB
struct Rgbf {
  float r = 0.0f, g = 0.0f, b = 0.0f;  // sRGB as it is stored (gamma), 0 … 1
};
// Outside sRGB: the most chroma that fits at this lightness and hue.
Rgbf rgbOf(Oklch c) noexcept;
ui::Rgba packed(Rgbf c) noexcept;
// Euclidean distance in OKLab: 0.02 is a just visible difference between large areas.
float distance(Oklch a, Oklch b) noexcept;

// A colour as it is seen without the red-green cones (OKLab; Machado, Oliveira, Fernandes 2009, severity 1). One in twelve
// men sees some of that; orange and yellow at one lightness are then the same colour.
struct RedGreenBlind {
  std::array<float, 3> deutan{}, protan{};
};
RedGreenBlind redGreenBlind(Oklch c) noexcept;
// Two sources count as kApart apart for them from kApart / kBlindWeight on: only what is as good as the same colour to them
// moves, so a track's own hue stays wherever it can.
inline constexpr float kBlindWeight = 2.4f;
// … and only among this many: with more there is no room, and tracks would leave their own hue for nothing (16 tracks in 8
// colours: a yellow one came out green).
inline constexpr size_t kBlindMost = 10;

inline constexpr float kApart = 0.075f;    // what two sources are kept apart by while there is room (about 30° of hue) …
inline constexpr float kFarApart = 0.11f;  // … and one that has to leave its track's colour from all the others (about 40°)
inline constexpr float kOwnHue = 18.0f;    // how far a source goes from its track's colour while nobody shares that: degrees …
inline constexpr float kOwnLight = 0.13f;  // … and lightness
// The colour a source has while nothing is in its way.
Oklch ownColour(uint32_t rgb) noexcept;

class SourceColours {
public:
  struct Source {
    doc::TrackId track;
    uint32_t rgb = 0;
    friend bool operator==(const Source&, const Source&) = default;
  };
  // The colours of what is shown together now, in its order.
  std::vector<Oklch> assign(std::span<const Source> shown);

private:
  struct Known {
    uint32_t rgb = 0;
    bool away = false;  // it had to leave its own colour at some time …
    Oklch moved;        // … and went there
    uint64_t since = 0;
  };
  std::map<doc::TrackId, Known> known_;  // every source there ever was
  uint64_t clock_ = 0;
  std::vector<Source> last_;  // what assign() was asked, and said: it is asked at every change of the song, mostly about the same
  std::vector<Oklch> said_;
};

// The colour at height u (0: 20 Hz … 1: 20 kHz).
Oklch rampAt(Oklch c, float u) noexcept;
// Outdated (an older print than its track's last edit): still itself, faded. Dimmed (another source is pointed at): nearly grey.
Oklch shade(Oklch c, bool outdated, bool dimmed) noexcept;

}  // namespace pq::views::visualizer
