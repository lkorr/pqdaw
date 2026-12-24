// VS.34 (pq/document/paint_mixer.h): what a track's volume and mute make of its print in the Visualizer, and the faders of the groups it is in.
//   the factor    the volume's power, nothing at −∞ and muted; what is known of it under a lane, and once that is overridden
//   told          down always, up only by as much as a print holds more than is seen
//   without       two documents that differ in these two knobs alone are equal without them, on a track, a group and the master
//   groups        nested, split at the group they are looked at in, not for who is routed elsewhere, not the master's
#include <doctest/doctest.h>

#include <memory>
#include <string>
#include <vector>

#include "pq/document/commands.h"
#include "pq/document/edit_tracks.h"
#include "pq/document/model.h"
#include "pq/document/paint_mixer.h"
#include "pq/document/store.h"

using namespace pq::doc;

namespace {

struct Tracks {
  DocumentStore store;
  const Project& doc() const { return *store.current(); }
  void set(const Command& c) {
    const pq::Status s = store.dispatch(c);
    REQUIRE_MESSAGE(s.ok(), (s.ok() ? std::string() : s.error().message));
  }
  TrackId made(const ops::EditResult& e) {
    REQUIRE_MESSAGE(e.ok(), (e.ok() ? std::string() : e.error().message));
    set(e->command);
    return e->tracks.at(0);
  }
  TrackId track(TrackKind kind = TrackKind::Audio) { return made(ops::createTrack(doc(), store.ids(), kind, {}, "T")); }
  TrackId group(const std::vector<TrackId>& members) { return made(ops::groupTracks(doc(), store.ids(), members, "G")); }
  ParamRef lane(ParamKind kind, TrackId t, float value) {
    auto l = std::make_shared<AutomationLane>();
    l->id = store.ids().lane();
    l->param = ParamRef::track(kind, t);
    l->points = {{0, value, 0.0f, store.ids().breakpoint()}};
    set(AddAutomationLane{t, l});
    return l->param;
  }
};

}  // namespace

TEST_CASE("VS.34 mixer: the factor of volume and mute, and what is known of it under a lane") {
  Tracks d;
  const TrackId t = d.track();
  const auto now = [&](std::vector<ParamRef> by = {}) { return paintMixer(d.doc(), t, by); };
  CHECK(now() == PaintMixer{});
  CHECK(now().power() == 1.0);
  d.set(SetTrackVolume{t, -20.0f});
  CHECK(now().power() == doctest::Approx(0.01));
  d.set(SetTrackVolume{t, kMinVolumeDb});
  CHECK(now().power() == 0.0);
  d.set(SetTrackVolume{t, 6.0f});
  CHECK(now().power() == doctest::Approx(3.981).epsilon(0.001));
  d.set(SetTrackMute{t, true});
  CHECK(now().power() == 0.0);
  // A lane plays the volume: muted it is nothing all the same, else it is not told. Overridden the knob plays.
  d.set(SetTrackVolume{t, -6.0f});
  const ParamRef lane = d.lane(ParamKind::TrackVolume, t, -12.0f);
  CHECK(now().known);
  CHECK(now().power() == 0.0);
  d.set(SetTrackMute{t, false});
  CHECK_FALSE(now().known);
  CHECK(now().power() == 1.0);
  CHECK(now({lane}) == PaintMixer{-6.0f, false, true});
  // One plays the mute, too.
  const ParamRef mute = d.lane(ParamKind::TrackMute, t, 1.0f);
  d.set(SetTrackMute{t, true});
  CHECK_FALSE(now({lane}).known);
  CHECK(now({lane, mute}) == PaintMixer{-6.0f, true, true});
  CHECK(paintMixer(d.doc(), TrackId{123456}, {}) == PaintMixer{});
}

TEST_CASE("VS.34 mixer: down can always be told, up only as far as a print goes on under what is seen") {
  const auto at = [](float db, bool mute = false, bool known = true) { return PaintMixer{db, mute, known}; };
  CHECK(at(0.0f).tells(at(-40.0f)));
  CHECK(at(-12.0f).tells(at(6.0f)));
  CHECK(at(-28.0f).tells(at(0.0f)));
  CHECK_FALSE(at(-28.5f).tells(at(0.0f)));
  CHECK_FALSE(at(-24.0f).tells(at(6.0f)));
  CHECK(at(0.0f).tells(at(0.0f, true)));
  CHECK_FALSE(at(0.0f, true).tells(at(0.0f)));
  CHECK(at(0.0f, true).tells(at(-6.0f, true)));      // (nothing is nothing)
  CHECK_FALSE(at(kMinVolumeDb).tells(at(-40.0f)));
  CHECK(at(0.0f, false, false).tells(at(0.0f, false, false)));  // (the lane is an edit of its own)
  CHECK_FALSE(at(0.0f, false, false).tells(at(0.0f)));
  CHECK_FALSE(at(0.0f).tells(at(0.0f, false, false)));
  CHECK(at(0.0f, false, false).tells(at(0.0f, true)));
}

TEST_CASE("VS.34 mixer: without it two documents are equal that differ in volume and mute alone, wherever the track is") {
  Tracks d;
  const TrackId a = d.track(), b = d.track(), r = d.track(TrackKind::Return), g = d.group({a, b}), m = d.doc().master->id;
  for (const TrackId t : {a, g, r, m}) {
    CAPTURE(t.value);
    const Snapshot before = d.store.current();
    d.set(SetTrackVolume{t, -7.0f});
    if (t != m) d.set(SetTrackMute{t, true});
    CHECK_FALSE(d.doc() == *before);
    CHECK(withoutPaintMixer(d.doc(), t) == withoutPaintMixer(*before, t));
    CHECK_FALSE(withoutPaintMixer(d.doc(), b) == withoutPaintMixer(*before, b));
    d.set(SetTrackPan{t, 0.25f});
    CHECK_FALSE(withoutPaintMixer(d.doc(), t) == withoutPaintMixer(*before, t));
  }
}

TEST_CASE("VS.34 mixer: a track is as loud as it comes out of its groups, but for the group they are looked at in; not the master's") {
  Tracks d;
  const TrackId a = d.track(), b = d.track(), c = d.track(), alone = d.track();
  const TrackId in = d.group({a}), out = d.group({in, b, c}), m = d.doc().master->id;
  CHECK(groupFaders(d.doc(), {}, {}) == GroupFaders{});
  d.set(SetTrackVolume{in, -10.0f});
  d.set(SetTrackVolume{out, -20.0f});
  d.set(SetTrackVolume{m, -30.0f});
  d.set(SetTrackVolume{a, -5.0f});  // (that one is in its own print)
  const auto near = [](float power) { return doctest::Approx(power).epsilon(0.001); };
  for (const TrackId whole : {TrackId{}, m}) {
    const GroupFaders f = groupFaders(d.doc(), whole, {});
    CHECK(f.of(a) == near(0.001f));
    CHECK(f.of(b) == near(0.01f));
    CHECK(f.of(in) == near(0.01f));
    CHECK(f.of(out) == 1.0f);
    CHECK(f.of(alone) == 1.0f);
    CHECK(f.own == 1.0f);
    CHECK(f.above == 1.0f);
  }
  const GroupFaders f = groupFaders(d.doc(), out, {}), g = groupFaders(d.doc(), in, {});
  CHECK(f.of(a) == near(0.1f));
  CHECK(f.of(b) == 1.0f);
  CHECK(f.own == near(0.01f));
  CHECK(f.above == 1.0f);
  CHECK(g.of(a) == 1.0f);
  CHECK(g.own == near(0.1f));
  CHECK(g.above == near(0.01f));
  // Routed past its group; muted groups; a lane is not told yet.
  d.set(SetTrackOutput{b, {OutputKind::Master, {}}});
  CHECK(groupFaders(d.doc(), {}, {}).of(b) == 1.0f);
  d.set(SetTrackMute{in, true});
  CHECK(groupFaders(d.doc(), out, {}).of(a) == 0.0f);
  d.set(SetTrackMute{in, false});
  const ParamRef lane = d.lane(ParamKind::TrackVolume, out, -3.0f);
  CHECK(groupFaders(d.doc(), {}, {}).of(c) == 1.0f);
  const std::vector<ParamRef> by{lane};
  CHECK(groupFaders(d.doc(), {}, by).of(c) == near(0.01f));
}
