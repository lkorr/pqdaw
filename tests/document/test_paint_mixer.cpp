// VS.34 (pq/document/paint_mixer.h): what a track's volume, mute and pan make of its print in the Visualizer, and the mixers of the groups it is in.
//   the factor    the volume's power, nothing at −∞ and muted; what is known of it under a lane, and once that is overridden
//   the sides     of every pan law but True Stereo off the centre: against the law's own gains, for any cell
//   told          down always, up only by as much as a print holds more than is seen; a side only as far as the pan's byte can say what is there
//   without       two documents that differ in these knobs alone are equal without them, on a track, a group and the master
//   groups        nested, split at the group they are looked at in, not for who is routed elsewhere, not the master's
#include <doctest/doctest.h>

#include <cmath>
#include <memory>
#include <ostream>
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

TEST_CASE("VS.34 mixer: the pan's sides are what its law does to a cell that lies anywhere, and out of it again") {
  const auto at = [](PanMode law, float pan, float db = 0.0f) { return PaintMixer{db, false, true, pan, law, true}; };
  for (const PanMode law : {PanMode::Balance, PanMode::ConstantPower, PanMode::Linear})
    for (const float pan : {-1.0f, -0.8f, -0.3f, 0.0f, 0.45f, 1.0f}) {
      CAPTURE(panModeKey(law));
      CAPTURE(pan);
      const PanMatrix m = panMatrix(law, pan);
      const SideGains g = at(law, pan, -6.0f).sides();
      const double volume = std::pow(10.0, -0.6);
      for (const double lies : {-1.0, -0.6, 0.0, 0.2, 1.0}) {  // of a cell of the power 1
        const double left = volume * m.ll * m.ll * 0.5 * (1.0 - lies), right = volume * m.rr * m.rr * 0.5 * (1.0 + lies);
        const double power = static_cast<double>(g.flat()) * (1.0 + static_cast<double>(g.lean()) * lies), side = static_cast<double>(g.flat()) * (lies + static_cast<double>(g.lean()));
        CHECK(std::fabs(power - (left + right)) < 1e-6);
        CHECK(std::fabs(side - (right - left)) < 1e-6);
        CHECK(static_cast<double>(g.at(static_cast<float>(lies))) == doctest::Approx(power).epsilon(1e-5));
      }
      // Out of it again: the volume's change alone, for as much of a side as came through.
      const SideGains back = at(law, pan).sides().without(g);
      CHECK(back.lean() == 0.0f);
      CHECK(back.flat() == doctest::Approx(1.0 / volume).epsilon(1e-4));
    }
  CHECK(at(PanMode::Balance, 0.0f).sides().one());
  CHECK(at(PanMode::Stereo, 0.0f).sides().one());
  CHECK(at(PanMode::Stereo, 0.7f, -10.0f).sides() == at(PanMode::Balance, 0.0f, -10.0f).sides());  // (not told: the volume alone)
  CHECK(at(PanMode::ConstantPower, 1.0f).sides().left == 0.0f);                                    // (a cosine that is not quite 0)
  CHECK(SideGains{0.0f, 0.0f}.lean() == 0.0f);
  CHECK(SideGains{0.0f, 2.0f}.lean() == 1.0f);
  CHECK(SideGains{0.5f, 0.0f}.without({0.0f, 0.0f}) == SideGains{0.5f, 0.0f});
}

TEST_CASE("VS.34 mixer: a pan can be told while the quieter side is not too far down, True Stereo only where it does nothing") {
  const auto at = [](PanMode law, float pan, float db = 0.0f, bool known = true) { return PaintMixer{db, false, true, pan, law, known}; };
  using enum PanMode;
  const PaintMixer centre = at(Balance, 0.0f), hard = at(Balance, 1.0f), much = at(Balance, 0.76f), less = at(Balance, 0.74f);  // (−12.4 dB, −11.7 dB)
  for (const PaintMixer& m : {hard, much, less, at(Balance, -1.0f), at(ConstantPower, 0.0f), at(ConstantPower, -0.6f), at(Linear, 1.0f)}) CHECK(centre.tells(m));
  CHECK(less.tells(centre));
  CHECK_FALSE(much.tells(centre));
  CHECK_FALSE(hard.tells(centre));
  CHECK_FALSE(hard.tells(at(Balance, 0.9f)));
  CHECK_FALSE(hard.tells(at(Balance, -1.0f)));
  CHECK(much.tells(hard));                              // (further still)
  CHECK(hard.tells(at(ConstantPower, 1.0f)));          // (there is nothing on that side in either)
  CHECK(hard.tells(at(Balance, 1.0f, -6.0f)));
  CHECK(at(ConstantPower, 0.0f).tells(at(Linear, 0.5f)));
  CHECK(at(Linear, 0.0f, -21.0f).tells(at(Balance, 0.0f)));  // (6 dB of the 27 are the law's)
  CHECK_FALSE(at(Linear, 0.0f, -23.0f).tells(at(Balance, 0.0f)));
  // True Stereo puts one side into the other. At the centre it does what Balance does; two equal ones are the same whatever they do.
  CHECK(centre.tells(at(Stereo, 0.0f)));
  CHECK_FALSE(centre.tells(at(Stereo, 0.3f)));
  CHECK_FALSE(at(Stereo, 0.3f).tells(centre));
  CHECK(at(Stereo, 0.3f).tells(at(Stereo, 0.3f, -12.0f)));
  // A lane plays it: the same in both, or not told.
  CHECK(at(Balance, 0.0f, 0.0f, false).tells(at(Balance, 0.0f, -9.0f, false)));
  CHECK_FALSE(at(Balance, 0.0f, 0.0f, false).tells(centre));
  CHECK_FALSE(centre.tells(at(Balance, 0.0f, 0.0f, false)));
  CHECK_FALSE(at(Balance, 0.0f, 0.0f, false).tells(at(Linear, 0.0f, 0.0f, false)));
  // Off, all of it is told.
  CHECK(hard.tells(PaintMixer{0.0f, true, true}));
  // What is taken out of a print where it cannot: the part that can, the other as it is now.
  const PaintMixer now = at(Balance, 0.0f, -3.0f);
  CHECK(at(Balance, 1.0f, -9.0f).comparable(now) == at(Balance, 0.0f, -9.0f));
  CHECK(at(Balance, 0.5f, -9.0f).comparable(now) == at(Balance, 0.5f, -9.0f));
  CHECK(PaintMixer{0.0f, true, true, 0.5f, Balance, true}.comparable(now) == at(Balance, 0.5f, -3.0f));
}

TEST_CASE("VS.34 mixer: without it two documents are equal that differ in volume, mute and pan alone, wherever the track is") {
  Tracks d;
  const TrackId a = d.track(), b = d.track(), r = d.track(TrackKind::Return), g = d.group({a, b}), m = d.doc().master->id;
  for (const TrackId t : {a, g, r, m}) {
    CAPTURE(t.value);
    const Snapshot before = d.store.current();
    d.set(SetTrackVolume{t, -7.0f});
    if (t != m) d.set(SetTrackMute{t, true});
    CHECK_FALSE(d.doc() == *before);
    CHECK(withoutPaintMixer(d.doc(), t) == withoutPaintMixer(*before, t));
    d.set(SetTrackPan{t, 0.25f});
    d.set(SetTrackPanMode{t, PanMode::Linear});
    CHECK(withoutPaintMixer(d.doc(), t) == withoutPaintMixer(*before, t));
    CHECK_FALSE(withoutPaintMixer(d.doc(), b) == withoutPaintMixer(*before, b));
    if (t == m) continue;
    d.set(SetTrackDelay{t, 5.0f});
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
  const auto even = [](const SideGains& g) {  // (none of them is panned)
    CHECK(g.lean() == 0.0f);
    return g.flat();
  };
  for (const TrackId whole : {TrackId{}, m}) {
    const GroupFaders f = groupFaders(d.doc(), whole, {});
    CHECK(even(f.of(a)) == near(0.001f));
    CHECK(even(f.of(b)) == near(0.01f));
    CHECK(even(f.of(in)) == near(0.01f));
    CHECK(f.of(out).one());
    CHECK(f.of(alone).one());
    CHECK(f.own.one());
    CHECK(f.above.one());
  }
  const GroupFaders f = groupFaders(d.doc(), out, {}), g = groupFaders(d.doc(), in, {});
  CHECK(even(f.of(a)) == near(0.1f));
  CHECK(f.of(b).one());
  CHECK(even(f.own) == near(0.01f));
  CHECK(f.above.one());
  CHECK(g.of(a).one());
  CHECK(even(g.own) == near(0.1f));
  CHECK(even(g.above) == near(0.01f));
  // Routed past its group; muted groups; a lane is not told yet.
  d.set(SetTrackOutput{b, {OutputKind::Master, {}}});
  CHECK(groupFaders(d.doc(), {}, {}).of(b).one());
  d.set(SetTrackMute{in, true});
  CHECK(groupFaders(d.doc(), out, {}).of(a) == SideGains{0.0f, 0.0f});
  d.set(SetTrackMute{in, false});
  const ParamRef lane = d.lane(ParamKind::TrackVolume, out, -3.0f);
  CHECK(groupFaders(d.doc(), {}, {}).of(c).one());
  const std::vector<ParamRef> by{lane};
  CHECK(even(groupFaders(d.doc(), {}, by).of(c)) == near(0.01f));
  // Panned: one after the other, too.
  d.set(SetTrackPan{in, 0.5f});
  d.set(SetTrackPan{out, -1.0f});
  const SideGains both = groupFaders(d.doc(), {}, by).of(a), inner = groupFaders(d.doc(), out, by).of(a);
  CHECK(inner.left == near(0.025f));
  CHECK(inner.right == near(0.1f));
  CHECK(both.left == near(0.00025f));
  CHECK(both.right == 0.0f);
}
