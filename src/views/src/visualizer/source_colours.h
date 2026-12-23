#pragma once

// VS.2: one colour per source, tellable apart. A source has its track's hue at an even lightness (OKLCH), so no source
// looks louder than another by its colour; two that are too close move apart, the later one, to the nearest hue (else the
// nearest paler or deeper shade) that is far enough from all the others. Who has a colour keeps it while others come and
// go. Along the frequencies a source's colour runs slightly from deeper and earlier in hue (lows) to lighter and later
// (highs): one recognisable colour, with depth. Pure maths; UI thread.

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

inline constexpr float kApart = 0.075f;  // what two sources are kept apart by while there is room (about 30° of hue)

class SourceColours {
public:
  struct Source {
    doc::TrackId track;
    uint32_t rgb = 0;
  };
  // The colours of what is shown now, in its order.
  std::vector<Oklch> assign(std::span<const Source> shown);

private:
  struct Given {
    uint32_t rgb = 0;
    Oklch colour;
    uint64_t since = 0;
  };
  std::map<doc::TrackId, Given> given_;  // every source that ever had one, so it gets it again
  uint64_t clock_ = 0;
};

// The colour at height u (0: 20 Hz … 1: 20 kHz).
Oklch rampAt(Oklch c, float u) noexcept;
// Outdated (an older print than its track's last edit): still itself, faded. Dimmed (another source is pointed at): nearly grey.
Oklch shade(Oklch c, bool outdated, bool dimmed) noexcept;

}  // namespace pq::views::visualizer
