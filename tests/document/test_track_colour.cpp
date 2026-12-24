// BR25.B: the colour a new track, group or bounce gets (ops::freeTrackColour): one no other track has while there are any left,
// and one that is told from its neighbours' at a glance.

#include <doctest/doctest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <set>
#include <vector>

#include "edit_helpers.h"
#include "pq/document/edit_tracks.h"

using namespace edit_test;

namespace {

// How far apart two colours are to the eye, near enough for a test: hue, chroma and lightness of the CIE Lab of sRGB (76).
double apart(Colour x, Colour y) {
  const auto lab = [](uint32_t rgb) {
    const auto lin = [](uint32_t c) {
      const double v = static_cast<double>(c & 0xFFu) / 255.0;
      return v <= 0.04045 ? v / 12.92 : std::pow((v + 0.055) / 1.055, 2.4);
    };
    const double r = lin(rgb >> 16), g = lin(rgb >> 8), b = lin(rgb);
    const auto f = [](double t) { return t > 0.008856 ? std::cbrt(t) : 7.787 * t + 16.0 / 116.0; };
    const double fx = f((0.4124 * r + 0.3576 * g + 0.1805 * b) / 0.95047), fy = f(0.2126 * r + 0.7152 * g + 0.0722 * b),
                 fz = f((0.0193 * r + 0.1192 * g + 0.9505 * b) / 1.08883);
    return std::array<double, 3>{116.0 * fy - 16.0, 500.0 * (fx - fy), 200.0 * (fy - fz)};
  };
  const auto a = lab(x.rgb), b = lab(y.rgb);
  return std::hypot(a[0] - b[0], a[1] - b[1], a[2] - b[2]);
}

struct Doc {
  DocumentStore store;
  const Project& p() const { return *store.current(); }
  TrackId add(TrackKind kind, TrackId after) {
    const auto e = ops::createTrack(p(), store.ids(), kind, after, {}, ops::freeTrackColour(p(), after));
    commit(store, e);
    return e->tracks.at(0);
  }
  Colour colour(TrackId t) const { return findTrackPtr(p(), t)->colour; }
};

}  // namespace

TEST_CASE("track colour (BR25.B): new tracks one after the other all differ, neighbours clearly") {
  Doc d;
  std::vector<TrackId> all;
  TrackId last;
  for (size_t i = 0; i < ops::kTrackColours.size(); ++i) all.push_back(last = d.add(i % 3 == 0 ? TrackKind::Midi : TrackKind::Audio, last));
  std::set<uint32_t> seen;
  for (const TrackId t : all) seen.insert(d.colour(t).rgb);
  CHECK(seen.size() == all.size());  // every colour once before one comes back
  // (Many more: they come back, but never beside each other.)
  for (int i = 0; i < 20; ++i) all.push_back(last = d.add(TrackKind::Audio, last));
  for (size_t i = 1; i < all.size(); ++i) {
    CAPTURE(i);
    CHECK(apart(d.colour(all[i - 1]), d.colour(all[i])) > 25.0);
  }
}

TEST_CASE("track colour (BR25.B): a track put between two others differs from both; one that was deleted frees its colour") {
  Doc d;
  std::vector<TrackId> all;
  TrackId last;
  for (int i = 0; i < 6; ++i) all.push_back(last = d.add(TrackKind::Midi, last));
  const TrackId mid = d.add(TrackKind::Midi, all[2]);
  for (const TrackId t : all) CHECK_FALSE(d.colour(mid) == d.colour(t));
  CHECK(apart(d.colour(mid), d.colour(all[2])) > 25.0);
  CHECK(apart(d.colour(mid), d.colour(all[3])) > 25.0);
  // The old rule counted the tracks: after a deletion the next one had the colour of the last.
  commit(d.store, ops::deleteTracks(d.p(), std::vector{all[1]}));
  const TrackId next = d.add(TrackKind::Midi, last);
  forEachTrack(d.p(), [&](const Track& t, const Track*) {
    if (t.id != next && t.kind != TrackKind::Master) CHECK_FALSE(t.colour == d.colour(next));
  });
}

TEST_CASE("track colour (BR25.B): a group has a colour of its own, not grey, unlike its members and the tracks beside it") {
  Doc d;
  std::vector<TrackId> all;
  TrackId last;
  for (int i = 0; i < 7; ++i) all.push_back(last = d.add(TrackKind::Midi, last));
  const auto g = ops::groupTracks(d.p(), d.store.ids(), std::vector{all[2], all[3], all[4]});
  commit(d.store, g);
  const Colour c = d.colour(g->tracks.at(0));
  CHECK_FALSE(c == Colour{});
  for (const TrackId t : all) CHECK_FALSE(c == d.colour(t));
  for (const TrackId t : {all[1], all[2], all[3], all[4], all[5]}) CHECK(apart(c, d.colour(t)) > 20.0);
  // A second one inside it, and one of a colour that is given.
  const auto inner = ops::groupTracks(d.p(), d.store.ids(), std::vector{all[3]});
  commit(d.store, inner);
  CHECK(apart(d.colour(inner->tracks.at(0)), c) > 20.0);
  const auto given = ops::groupTracks(d.p(), d.store.ids(), std::vector{all[6]}, "Mine", Colour{0x123456});
  commit(d.store, given);
  CHECK(d.colour(given->tracks.at(0)) == Colour{0x123456});
}
