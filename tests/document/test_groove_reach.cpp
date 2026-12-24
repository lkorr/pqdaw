// BR25.C (ticket 2026-12-23 "Groove doesn't seem to work at all"): what a groove moves.
//   - a take, a Flatten or a Bounce holds a groove only where one played (its clip then stands still, BR22.M); made on a
//     straight track it follows a groove given to it later, in a file saved before too
//   - grooveReach: what of a selection moves, how far, and what keeps the rest where it is
//   - grooveSteps: a beat's pattern has no finer steps than what plays there
//   - ops::moveWithGroove: the clips that stay behind follow, in one undo step

#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <memory>
#include <string>
#include <vector>

#include "doc_fixture.h"
#include "edit_helpers.h"
#include "groove_util.h"
#include "pq/document/audio_clip.h"
#include "pq/document/audio_sequence.h"
#include "pq/document/edit_clips.h"
#include "pq/document/edit_devices.h"
#include "pq/document/edit_tracks.h"
#include "pq/document/groove_reach.h"
#include "pq/document/note_devices.h"
#include "pq/document/region_groove.h"
#include "pq/document/serialize.h"

using namespace pq;
using namespace pq::doc;
using doctest_fixture::Fixture;
using doctest_fixture::makeClip;
using doctest_fixture::makeNote;

namespace {

constexpr Ticks P = kPpq, B = 4 * kPpq;

GrooveLayers swung(int64_t steps, double by = 0.5) { return GrooveLayers{Groove{}, grooveSwing(grooveDivide(P, steps), by)}; }

struct Song : Fixture {
  const Track& track(TrackId t) const { return *findTrackPtr(doc(), t); }
  ops::Edit edit(const ops::EditResult& e) {
    (void)edit_test::commit(store, e);
    return *e;
  }
  int64_t framesOf(Ticks t) const { return std::llround(doc().timeline->tempoMap.ticksToSeconds(t) * 48000.0); }
  SampleRef sample(Ticks length) {
    SampleRef s;
    s.id = store.ids().sample();
    s.path = "samples/s" + std::to_string(s.id.value) + ".wav";
    s.frames = framesOf(length);
    s.rate = 48000.0;
    s.channels = 1;
    s.contentHash = s.id.value;
    s.size = static_cast<uint64_t>(s.frames) * 4 + 80;
    s.displayName = "Sample";
    return s;
  }
  // An audio track with one clip of `length` at each of `starts`.
  TrackId audio(std::vector<Ticks> starts, Ticks length) {
    const TrackId t = edit(ops::createTrack(doc(), store.ids(), TrackKind::Audio, bass, "Audio")).tracks.at(0);
    const SampleRef s = sample(length);
    std::vector<ops::NewAudioClip> c;
    for (const Ticks at : starts) c.push_back({t, at, s.id, {}});
    edit(ops::addAudioClips(doc(), store.ids(), std::span<const SampleRef>(&s, 1), c));
    return t;
  }
  TrackId notes(std::vector<Ticks> starts) {
    const TrackId t = edit(ops::createTrack(doc(), store.ids(), TrackKind::Midi, bass, "Notes")).tracks.at(0);
    std::vector<Note> n;
    for (const Ticks at : starts) n.push_back(makeNote(store.ids(), at, 0, P / 8));
    REQUIRE(store.dispatch(AddClip{t, makeClip(store.ids(), 0, 4 * B, n)}).ok());
    return t;
  }
  std::vector<ClipRef> clips(TrackId t) const {
    std::vector<ClipRef> out;
    for (const ClipSlot& c : track(t).clips) out.push_back({t, c.id});
    return out;
  }
  // `r` names every clip of `t` and no other.
  bool names(const std::vector<ClipRef>& r, TrackId t) const {
    const std::vector<ClipSlot>& c = track(t).clips;
    return std::equal(r.begin(), r.end(), c.begin(), c.end(), [&](const ClipRef& a, const ClipSlot& b) { return a.track == t && a.clip == b.id; });
  }
  const AudioClip& clip(TrackId t, size_t i = 0) const {
    REQUIRE(track(t).clips.size() > i);
    REQUIRE(track(t).clips[i].audio != nullptr);
    return *track(t).clips[i].audio;
  }
  // Where song tick `at` of clip `i` plays, as the engine gets it (audioClipWarps).
  Ticks plays(TrackId t, Ticks at, size_t i = 0) const {
    const AudioTrackDesc d = lowerAudioTrack(doc(), *findTrack(doc(), t));
    WarpPool pool;
    std::vector<WarpRange> r;
    const RegionWarps w(doc());
    audioClipWarps(d, w.noteWarp(t), pool, r);
    REQUIRE(r.size() > i);
    return pool.view(r[i]).fwd(at);
  }
  GrooveReach reach(TrackId t, TickRange r = {0, 4 * B}, const SampleHits& h = {}) const { return grooveReach(doc(), std::span<const TrackId>(&t, 1), r, h); }
  int64_t steps(TrackId t, int64_t grid, const SampleHits& h = {}, TickRange r = {0, 4 * B}) const {
    return grooveSteps(doc(), std::span<const TrackId>(&t, 1), r, P, grid, h);
  }
};

}  // namespace

TEST_CASE("BR25.C groove: a bounce or a flatten made on a straight track follows a groove it is given; one made under a groove stands where it is") {
  Song s;
  const ops::RenderRegion all[] = {{0, 4 * B}};
  // Bounced with no groove anywhere, then grooved and warped: its off-beats move.
  const TrackId free = s.edit(ops::bounceToNewTrack(s.doc(), s.store.ids(), s.lead, s.sample(4 * B), 0, all)).tracks.at(0);
  CHECK_FALSE(s.clip(free).playedTime);
  const std::vector<ClipRef> freeClips = s.clips(free);
  s.edit(ops::setWarpMode(s.doc(), freeClips, AudioWarp::Beats));
  groove_test::trackGroove(s.store, free, {groove_test::section({0, 4 * B}, swung(2))});
  CHECK(s.plays(free, P / 2) == P * 3 / 4);
  CHECK(s.plays(free, P) == P);
  // The bounced track's OWN groove does not play on the new track: nothing would move the render twice.
  groove_test::trackGroove(s.store, s.lead, {groove_test::section({0, 2 * B}, swung(2))});
  const TrackId own = s.edit(ops::bounceToNewTrack(s.doc(), s.store.ids(), s.lead, s.sample(4 * B), 0, all)).tracks.at(0);
  CHECK_FALSE(s.clip(own).playedTime);
  // Flatten stays on its track: held where the groove plays, free past it.
  const ops::RenderRegion two[] = {{0, 2 * B}, {2 * B, 4 * B}};
  s.edit(ops::flattenTrack(s.doc(), s.store.ids(), s.lead, s.sample(4 * B), two));
  REQUIRE(s.track(s.lead).clips.size() == 2);
  CHECK(s.clip(s.lead, 0).playedTime);
  CHECK_FALSE(s.clip(s.lead, 1).playedTime);
  CHECK(s.plays(s.lead, P / 2) == P / 2);
  // The Master's groove plays on the new track too: held.
  GrooveSlot m = *masterGrooveOf(s.doc());
  m.enabled = true;
  m.sections = {groove_test::section({0, 4 * B}, swung(2))};
  REQUIRE(s.store.dispatch(SetGroove{m}).ok());
  const TrackId held = s.edit(ops::bounceToNewTrack(s.doc(), s.store.ids(), s.kick, s.sample(4 * B), 0, all)).tracks.at(0);
  CHECK(s.clip(held).playedTime);
}

TEST_CASE("BR25.C groove: an audio take holds the groove its track played while it was made, and only then") {
  for (const bool grooved : {false, true}) {
    CAPTURE(grooved);
    Song s;
    const TrackId t = s.edit(ops::createTrack(s.doc(), s.store.ids(), TrackKind::Audio, s.bass, "In")).tracks.at(0);
    if (grooved) groove_test::trackGroove(s.store, t, {groove_test::section({0, 4 * B}, swung(2))});
    const SampleRef file = s.sample(B);
    AudioClip c;
    c.id = s.store.ids().clip();
    c.sample = file.id;
    c.start = P / 2;
    c.seconds = s.doc().timeline->tempoMap.ticksToSeconds(B);
    ops::RecordingCommit rec;
    rec.samples = {file};
    rec.tracks.push_back({t, {ClipSlot{c.id, nullptr, std::make_shared<const AudioClip>(c)}}});
    s.edit(ops::commitRecording(s.doc(), s.store.ids(), rec));
    CHECK(s.clip(t).playedTime == grooved);
  }
}

TEST_CASE("BR25.C groove: the mark is saved; the one an earlier version put on every render says nothing") {
  Song s;
  const TrackId t = s.audio({0}, B);
  AudioClip c = s.clip(t);
  c.playedTime = true;
  REQUIRE(s.store.dispatch(SetAudioClip{{t, c.id}, std::make_shared<const AudioClip>(c)}).ok());
  auto text = serializeProject(s.doc());
  REQUIRE(text.ok());
  auto back = parseProject(*text);
  REQUIRE_MESSAGE(back.ok(), (back.ok() ? std::string() : back.error().message));
  CHECK(*back->project == s.doc());
  const size_t at = text->find("heldGroove");
  REQUIRE(at != std::string::npos);
  std::string old = *text;
  old.replace(at, std::string("heldGroove").size(), "playedTime");
  auto was = parseProject(old);
  REQUIRE_MESSAGE(was.ok(), (was.ok() ? std::string() : was.error().message));
  CHECK_FALSE(findTrackPtr(*was->project, t)->clips.at(0).audio->playedTime);
}

TEST_CASE("BR25.C grooveReach: the notes that move and how far; steps no note is on move nothing") {
  Song s;
  const TrackId t = s.notes({0, P / 2, P, P + P / 2, 2 * P, 3 * P});
  GrooveReach r = s.reach(t);
  CHECK_FALSE(r.grooved);
  CHECK(r.notes == 6);
  CHECK(r.moved() == 0);
  groove_test::trackGroove(s.store, t, {groove_test::section({0, 4 * B}, swung(2))});
  r = s.reach(t);
  CHECK(r.grooved);
  CHECK(r.notesMoved == 2);
  CHECK(r.maxMs == doctest::Approx(1000.0 * s.doc().timeline->tempoMap.ticksToSeconds(P / 4)));
  CHECK(s.reach(t, {B, 2 * B}).all() == 0);  // (the clip is there, no note is)
  // The ticket: the 32nds the zoom gave.
  groove_test::trackGroove(s.store, t, {groove_test::section({0, 4 * B}, swung(8))});
  r = s.reach(t);
  CHECK(r.grooved);
  CHECK(r.moved() == 0);
  // Another track's groove, or one that does not play here, is not this selection's.
  CHECK_FALSE(s.reach(s.bass).grooved);
}

TEST_CASE("BR25.C grooveReach: one-shots move with their start; a loop without Warp and a render that holds a groove are named; one click takes both along") {
  Song s;
  const TrackId shots = s.audio({0, P / 2, P, P + P / 2}, P / 4), loop = s.audio({0}, 2 * B), take = s.audio({0}, 2 * B);
  for (const TrackId t : {shots, loop, take}) groove_test::trackGroove(s.store, t, {groove_test::section({0, 4 * B}, swung(2))});
  AudioClip c = s.clip(take);
  c.playedTime = true;
  REQUIRE(s.store.dispatch(SetAudioClip{{take, c.id}, std::make_shared<const AudioClip>(c)}).ok());
  GrooveReach r = s.reach(shots);
  CHECK(r.clips == 4);
  CHECK(r.clipsMoved == 2);
  CHECK(r.held.empty());
  CHECK(r.unwarped.empty());
  r = s.reach(loop);
  CHECK(r.clipsMoved == 0);
  CHECK(s.names(r.unwarped, loop));
  r = s.reach(take);
  CHECK(r.clipsMoved == 0);
  CHECK(s.names(r.held, take));
  CHECK(r.unwarped.empty());

  std::vector<ClipRef> both = s.clips(loop);
  both.push_back(s.clips(take).front());
  CHECK_FALSE(ops::moveWithGroove(s.doc(), both, AudioWarp::Off).ok());
  s.edit(ops::moveWithGroove(s.doc(), both, AudioWarp::Tones));
  for (const TrackId t : {loop, take}) {
    CHECK(s.clip(t).warp == AudioWarp::Tones);
    CHECK_FALSE(s.clip(t).playedTime);
    CHECK(s.clip(t).start == 0);
    CHECK(clipEnd(s.clip(t)) == 2 * B);
    CHECK(s.plays(t, P / 2) == P * 3 / 4);
    r = s.reach(t);
    CHECK(r.clipsMoved == 1);
    CHECK(r.held.empty());
    CHECK(r.unwarped.empty());
  }
  // A warped clip keeps its mode.
  s.edit(ops::moveWithGroove(s.doc(), s.clips(loop), AudioWarp::Beats));
  CHECK(s.clip(loop).warp == AudioWarp::Tones);
}

TEST_CASE("BR25.C grooveReach: a warped clip whose hits are known moves when one of them does") {
  Song s;
  const TrackId t = s.audio({0}, 2 * B);
  s.edit(ops::setWarpMode(s.doc(), s.clips(t), AudioWarp::Beats));
  auto eighths = std::make_shared<std::vector<double>>();
  for (Ticks k = 0; k < 16; ++k) eighths->push_back(static_cast<double>(s.framesOf(k * P / 2)));
  const SampleHits hits = [&](SampleId) { return eighths; };
  groove_test::trackGroove(s.store, t, {groove_test::section({0, 4 * B}, swung(8))});
  CHECK(s.reach(t).clipsMoved == 1);          // unknown: some of it does
  CHECK(s.reach(t, {0, 4 * B}, hits).clipsMoved == 0);  // the 32nds are empty
  groove_test::trackGroove(s.store, t, {groove_test::section({0, 4 * B}, swung(2))});
  CHECK(s.reach(t, {0, 4 * B}, hits).clipsMoved == 1);
  CHECK(s.steps(t, 8, hits) == 2);
}

TEST_CASE("BR25.C grooveSteps: audio with unknown hits gets the steps that move everything off the beat, wherever it began") {
  // (The window's case: a bounce from the song's start, the groove from the second bar on. It got the grid's 4, a swing of
  // the 16ths alone: its 8ths stayed, also after Move It Too.)
  Song s;
  const TrackId loop = s.audio({0}, 4 * B);
  const TickRange later{B, 3 * B};
  for (const TickRange r : {TickRange{0, 4 * B}, later}) {
    CAPTURE(r.start);
    CHECK(s.steps(loop, 8, {}, r) == 2);
  }
  groove_test::trackGroove(s.store, loop, {groove_test::section(later, swung(s.steps(loop, 8, {}, later)))});
  s.edit(ops::moveWithGroove(s.doc(), s.clips(loop), AudioWarp::Beats));
  CHECK(s.steps(loop, 8, {}, later) == 2);  // (warped, not analysed)
  CHECK(s.plays(loop, B + P / 2) == B + P * 3 / 4);
  CHECK(s.plays(loop, B + P / 4) == B + P * 3 / 8);
  CHECK(s.plays(loop, B + P) == B + P);
  // One-shots on the 16ths say it with their starts.
  CHECK(s.steps(s.audio({0, P / 4, P / 2, P * 3 / 4}, P / 8), 8) == 4);
}

TEST_CASE("BR25.C grooveSteps: no finer than what plays, 4 a beat at most; a Drum Sequencer keeps the grid's") {
  Song s;
  std::vector<Ticks> eighths, sixteenths;
  for (Ticks k = 0; k < 8; ++k) eighths.push_back(k * P / 2);
  for (Ticks k = 0; k < 16; ++k) sixteenths.push_back(k * P / 4 + (k % 3 - 1) * P / 60);  // (played, not drawn)
  sixteenths.front() = 0;
  const TrackId e = s.notes(eighths), x = s.notes(sixteenths), beats = s.notes({0, P, 2 * P, 3 * P}), none = s.audio({}, P);
  for (const int64_t grid : {4, 8, 16, 32}) {
    CAPTURE(grid);
    CHECK(s.steps(e, grid) == 2);
    CHECK(s.steps(x, grid) == 4);
    CHECK(s.steps(beats, grid) == 2);
    CHECK(s.steps(none, grid) == 4);
  }
  CHECK(s.steps(x, 2) == 2);  // the grid is the finest
  CHECK(s.steps(x, 1) == 2);
  CHECK(s.steps(x, 3) == 3);
  CHECK(s.steps(e, 12) == 3);
  s.edit(ops::addDevice(s.doc(), s.store.ids(), e, noteDevicePatch("drum_sequencer"), DeviceKind::AudioEffect));
  CHECK(s.steps(e, 8) == 4);
  groove_test::trackGroove(s.store, e, {groove_test::section({0, 4 * B}, swung(2))});
  CHECK(s.reach(e).sequencers == 1);
  CHECK(s.reach(e).moved() == 5);  // four notes and the sequencer
}

TEST_CASE("BR25.C playedEnd: a pattern over several bars moves a clip's end by bars; one that is early or held ends where it is written") {
  Song s;
  // Two steps over 4 bars, the second a bar late: bar 3 plays at bar 4.
  const auto twoSteps = [](double by) { return GrooveLayers{grooveSwing(grooveDivide(4 * B, 2), by), Groove{}}; };
  const TrackId notes = s.edit(ops::createTrack(s.doc(), s.store.ids(), TrackKind::Midi, s.bass, "Notes")).tracks.at(0);
  REQUIRE(s.store.dispatch(AddClip{notes, makeClip(s.store.ids(), 0, 2 * B + P, {makeNote(s.store.ids(), 2 * B, 0, P / 2)})}).ok());
  const TrackId shot = s.audio({2 * B}, P);
  const auto end = [&](TrackId t) { return playedEnd(RegionWarps(s.doc()).noteWarp(t), s.track(t).clips.at(0)); };
  CHECK(end(notes) == 2 * B + P);
  CHECK(end(shot) == 2 * B + P);
  for (const TrackId t : {notes, shot}) groove_test::trackGroove(s.store, t, {groove_test::section({0, 4 * B}, twoSteps(0.5))});
  REQUIRE(RegionWarps(s.doc()).noteWarp(notes).fwd(2 * B) == 3 * B);
  CHECK(end(notes) == 3 * B + P / 2);
  CHECK(end(shot) == 3 * B + P);  // Warp off: its start moves, its length stays
  AudioClip c = s.clip(shot);
  c.playedTime = true;
  REQUIRE(s.store.dispatch(SetAudioClip{{shot, c.id}, std::make_shared<const AudioClip>(c)}).ok());
  CHECK(end(shot) == 2 * B + P);
  groove_test::trackGroove(s.store, notes, {groove_test::section({0, 4 * B}, twoSteps(-0.5))});
  CHECK(end(notes) == 2 * B + P);
}
