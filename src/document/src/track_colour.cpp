// The colour a new track gets (BR25.B; edit_tracks.h freeTrackColour).

#include <algorithm>
#include <cmath>
#include <limits>

#include "pq/document/edit_tracks.h"

namespace pq::doc::ops {

namespace {

// OKLab (Björn Ottosson, 2020): a distance in it is close to how different two colours look.
struct Lab {
  float l = 0.0f, a = 0.0f, b = 0.0f;
};

Lab labOf(uint32_t rgb) noexcept {
  const auto lin = [](uint32_t c) {
    const float v = static_cast<float>(c & 0xFFu) / 255.0f;
    return v <= 0.04045f ? v / 12.92f : std::pow((v + 0.055f) / 1.055f, 2.4f);
  };
  const float r = lin(rgb >> 16), g = lin(rgb >> 8), b = lin(rgb);
  const float l = std::cbrt(0.4122214708f * r + 0.5363325363f * g + 0.0514459929f * b);
  const float m = std::cbrt(0.2119034982f * r + 0.6806995451f * g + 0.1073969566f * b);
  const float s = std::cbrt(0.0883024619f * r + 0.2817188376f * g + 0.6299787005f * b);
  return {0.2104542553f * l + 0.7936177850f * m - 0.0040720468f * s, 1.9779984951f * l - 2.4285922050f * m + 0.4505937099f * s,
          0.0259040371f * l + 0.7827717662f * m - 0.8086757660f * s};
}

// How much a track of colour `x` speaks against `c`: 1 for the same colour, a tenth at the distance of neighbours in the
// palette, next to nothing across the wheel.
float clash(const Lab& c, const Lab& x) noexcept {
  constexpr float kSame = 0.02f * 0.02f;
  const float dl = c.l - x.l, da = c.a - x.a, db = c.b - x.b;
  return kSame / (dl * dl + da * da + db * db + kSame);
}

constexpr float kBeside = 6.0f;  // a neighbour counts as six tracks elsewhere

}  // namespace

Colour freeTrackColour(const Project& p, std::span<const TrackId> beside) {
  std::array<Lab, kTrackColours.size()> lab;
  for (size_t i = 0; i < lab.size(); ++i) lab[i] = labOf(kTrackColours[i]);
  std::array<float, kTrackColours.size()> cost{};
  const auto add = [&](const Track& t, float weight) {
    const Lab x = labOf(t.colour.rgb);
    for (size_t i = 0; i < cost.size(); ++i) cost[i] += weight * clash(lab[i], x);
  };
  forEachTrack(p, [&](const Track& t, const Track*) {
    if (t.kind != TrackKind::Master) add(t, 1.0f);
  });
  const auto around = [&](const std::vector<TrackPtr>& list, size_t at, const Track* parent) {
    for (size_t i = at > 0 ? at - 1 : 0; i < list.size() && i <= at + 1; ++i) add(*list[i], kBeside);
    if (parent != nullptr) add(*parent, kBeside);
  };
  for (const TrackId id : beside)
    if (const std::optional<TrackPath> path = findTrack(p, id); path && path->list != TrackList::Master) {
      const Track* parent = parentOf(p, *path);
      const std::vector<TrackPtr>& list = parent != nullptr ? parent->children : path->list == TrackList::Returns ? p.returns : p.tracks;
      around(list, path->index[path->depth - 1], parent);
    }
  if (beside.empty() && !p.tracks.empty()) around(p.tracks, p.tracks.size() - 1, nullptr);  // at the end
  // (the first of equals: one project, one answer)
  return Colour{kTrackColours[static_cast<size_t>(std::min_element(cost.begin(), cost.end()) - cost.begin())]};
}

}  // namespace pq::doc::ops
