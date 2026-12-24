// VS.31: a clip that is moved, deleted, cut shorter or switched off leaves nothing of its print at its old place, and is there again when it
// is back (visualizer_clips.h; PrintStore::hide / show). The service with the real link; the tracker by itself for the steps of a drag.
#include <doctest/doctest.h>

#include <algorithm>
#include <chrono>
#include <functional>
#include <mutex>
#include <thread>
#include <utility>
#include <vector>

#include "../../src/app/src/visualizer_clips.h"
#include "visualizer_rig.h"

using namespace visualizer_rig;

namespace {

struct Clips : Rig {
  // A MIDI track with a held note in each of its clips: (from, to) in bars.
  TrackId track(const std::vector<std::pair<double, double>>& bars) {
    const TrackId id = store.ids().track();
    const Batch made = playback_fixture::midiWithInstrument(store.ids(), id, "Notes");
    dispatch(made);
    playback_fixture::wireSeries(store);
    for (const auto& [from, to] : bars) {
      const auto length = static_cast<Ticks>((to - from) * static_cast<double>(kBar));
      std::vector<Note> ns{playback_fixture::note(store.ids(), 0, length, 0)};
      dispatch(AddClip{id, playback_fixture::clip(store.ids(), static_cast<Ticks>(from * static_cast<double>(kBar)), length, std::move(ns), "notes"), nullptr, {}});
    }
    return id;
  }
  ClipRef clip(TrackId t, size_t i) { return {t, findTrackPtr(*store.current(), t)->clips.at(i).id}; }
  void edit(const Command& c) {
    dispatch(c);
    settled();
  }
  void settled() {
    flush();
    rest();
  }
  void play(double from, double bars) {
    link->play(static_cast<Ticks>(from * static_cast<double>(kBar)));
    beats(4.0 * bars);
    link->stop();
    beats(1.0);
    rest();
  }
  double heard(TrackId t, double from, double to) { return all(t, static_cast<Ticks>(from * static_cast<double>(kBar)), static_cast<Ticks>(to * static_cast<double>(kBar))); }
  int64_t printed(TrackId t, double from, double to) { return count(t, static_cast<Ticks>(from * static_cast<double>(kBar)), static_cast<Ticks>(to * static_cast<double>(kBar))); }
};

}  // namespace

TEST_CASE("visualizer clips: moved, shortened, switched off, deleted: its old place is empty at once; undo brings it back") {
  Clips s;
  const TrackId a = s.track({{1.0, 2.0}}), b = s.track({{1.5, 3.0}}), g = s.group({a, b});
  s.start();
  s.svc->look(true);
  s.play(0.0, 4.0);
  const double was = s.heard(a, 1.0, 2.0), both = s.heard(g, 1.0, 2.0), other = s.heard(b, 1.5, 3.0);
  REQUIRE(was > 0.0);
  REQUIRE(both > 0.0);
  const ClipRef c = s.clip(a, 0);
  const auto back = [&] {
    REQUIRE(s.store.undo());
    s.settled();
    CHECK(s.heard(a, 1.0, 2.0) == doctest::Approx(was));
    CHECK(s.heard(g, 1.0, 2.0) == doctest::Approx(both));
  };
  const auto gone = [&](double from) {
    CHECK(s.heard(a, from, 3.5) == 0.0);
    CHECK(s.printed(a, std::max(from, 1.0), 1.95) == 0);
    CHECK(s.heard(g, from, 1.44) == 0.0);                    // of the group where the other one has no clip and does not begin yet …
    CHECK(s.printed(g, 1.5, 2.0) == 96);                    // … and where it has one it stays
    CHECK(s.heard(g, 1.55, 2.0) > 0.0);
    CHECK(s.heard(b, 1.5, 3.0) == doctest::Approx(other));
  };
  s.edit(MoveClip{c, a, 6 * kBar});
  gone(0.9);
  back();
  s.edit(SetClipActive{c, false});
  gone(0.9);
  back();
  s.edit(RemoveClip{c});
  gone(0.9);
  back();
  const double first = s.heard(a, 0.9, 1.25);
  s.edit(SetClipBounds{c, kBar, kBar / 4, 0});
  CHECK(s.heard(a, 0.9, 1.25) == doctest::Approx(first));  // (its beginning, and what the analysis has of that before it)
  gone(1.25);
  back();
  // Switched off and played: that is what is there then, also when it is on again, until it is played.
  s.edit(SetClipActive{c, false});
  s.play(0.0, 4.0);
  CHECK(s.printed(a, 1.0, 2.0) == 192);
  s.edit(SetClipActive{c, true});
  CHECK(s.printed(a, 1.0, 2.0) == 192);
  CHECK(s.heard(a, 1.0, 2.0) == 0.0);
  s.play(0.0, 4.0);
  CHECK(s.heard(a, 1.0, 2.0) == doctest::Approx(was).epsilon(0.02));
}

TEST_CASE("visualizer clips: of two in a row the second goes with what rings on after it; a deleted track goes from its group") {
  Clips s;
  const TrackId a = s.track({{1.0, 1.5}, {1.5, 2.0}}), b = s.track({{3.0, 3.5}}), g = s.group({a, b});
  s.start();
  s.svc->look(true);
  s.play(0.0, 4.0);
  REQUIRE(s.heard(a, 2.0, 2.02) > 0.0);  // (its release)
  const double first = s.heard(a, 1.0, 1.45), other = s.heard(g, 2.9, 3.6), whole = s.heard(g, 0.9, 2.5);
  s.edit(RemoveClip{s.clip(a, 1)});
  CHECK(s.heard(a, 1.5, 3.0) == 0.0);
  CHECK(s.heard(g, 1.5, 2.8) == 0.0);
  CHECK(s.heard(a, 1.0, 1.45) == doctest::Approx(first));
  REQUIRE(s.store.undo());
  s.settled();
  CHECK(s.heard(g, 0.9, 2.5) == doctest::Approx(whole));
  s.edit(RemoveTrack{a});
  CHECK(s.heard(g, 0.9, 2.5) == 0.0);
  CHECK(s.heard(g, 2.9, 3.6) == doctest::Approx(other));
  REQUIRE(s.store.undo());
  s.settled();
  CHECK(s.heard(g, 0.9, 2.5) == doctest::Approx(whole));
}

TEST_CASE("visualizer clips: switched off while it plays, nothing of it stands there, before now or behind it") {
  Clips s;
  const TrackId a = s.track({{0.0, 2.0}});
  s.start();
  s.svc->look(true);
  s.link->setLoop({0, 2 * kBar, true});
  s.link->play(0);
  s.beats(8.0 + 3.0);  // the second time, in its first bar
  REQUIRE(s.heard(a, 0.0, 2.0) > 0.0);
  s.dispatch(SetClipActive{s.clip(a, 0), false});
  s.landed();
  s.beats(0.75);
  CHECK(s.heard(a, 0.0, 0.7) == 0.0);  // (what was printed before the edit)
  CHECK(s.heard(a, 1.1, 2.0) == 0.0);  // (what the first pass had printed)
  s.beats(8.0);
  CHECK(s.heard(a, 0.0, 2.0) == doctest::Approx(0.0));
  s.link->stop();
}

TEST_CASE("visualizer clips: what came from no clip stays: live notes a clip is dragged over, another track's sound in the group") {
  Clips s;
  const TrackId a = s.track({{0.0, 1.0}}), live = s.tone(0, "Live"), g = s.group({a, live});
  s.level = [](uint32_t, int64_t f) { return static_cast<double>(f) < 2.0 * kBeat ? 1.0 : 0.0; };  // the first half of the bar
  s.start();
  s.svc->look(true);
  s.play(0.0, 2.0);
  const double was = s.heard(live, 0.0, 0.5), both = s.heard(g, 0.0, 0.45);
  REQUIRE(was > 0.5);
  REQUIRE(s.heard(g, 0.6, 1.0) > 0.0);
  s.edit(MoveClip{s.clip(a, 0), a, 4 * kBar});
  CHECK(s.heard(a, 0.0, 2.0) == 0.0);
  CHECK(s.heard(live, 0.0, 0.5) == doctest::Approx(was));
  CHECK(s.heard(g, 0.0, 0.45) == doctest::Approx(both));  // where the other one sounds it stays, as one from before the edit
  CHECK(s.heard(g, 0.55, 2.0) == 0.0);                    // … and where the clip was alone it goes
  REQUIRE(s.store.undo());
  s.settled();
  CHECK(s.heard(g, 0.0, 0.45) == doctest::Approx(both));
  CHECK(s.heard(g, 0.6, 1.0) > 0.0);
}

TEST_CASE("visualizer clips: in a group with another one in its middle, off and on and off") {
  Clips s;
  const TrackId a = s.track({{1.0, 3.0}}), b = s.track({{1.5, 2.0}}), g = s.group({a, b});
  s.start();
  s.svc->look(true);
  s.play(0.0, 4.0);
  const double was = s.heard(g, 0.9, 3.5);
  const ClipRef c = s.clip(a, 0);
  for (int i = 0; i < 3; ++i) {
    CAPTURE(i);
    s.edit(SetClipActive{c, false});
    CHECK(s.heard(g, 0.9, 1.45) == 0.0);
    CHECK(s.heard(g, 1.55, 2.0) > 0.0);
    CHECK(s.heard(g, 2.2, 3.5) == 0.0);
    s.edit(SetClipActive{c, true});
    CHECK(s.heard(g, 0.9, 3.5) == doctest::Approx(was));
  }
}

TEST_CASE("visualizer clips: only what was printed while the clip lay there") {
  Clips s;
  const TrackId a = s.track({{0.0, 1.0}, {4.0, 5.0}});
  s.start();
  s.svc->look(true);
  s.play(0.0, 6.0);
  const double was = s.heard(a, 4.0, 5.0);
  REQUIRE(was > 0.0);
  const ClipRef first = s.clip(a, 0), second = s.clip(a, 1);
  // Moved to a free place, over which nothing was played since, and away: the place in between has nothing of it.
  s.edit(MoveClip{first, a, 2 * kBar});
  s.edit(MoveClip{first, a, 8 * kBar});
  CHECK(s.heard(a, 0.0, 1.5) == 0.0);
  CHECK(s.printed(a, 2.0, 3.0) == 192);  // (silence, and heard so)
  CHECK(s.heard(a, 4.0, 5.0) == doctest::Approx(was));
  // Other notes in it: the same place, another sound. It is seen as before the edit, and goes with the clip.
  const Note n = playback_fixture::note(s.store.ids(), kBar / 2, kBar / 4, 7);
  s.edit(AddNotes{second, {n}});
  CHECK(s.heard(a, 4.0, 5.0) == doctest::Approx(was));
  s.edit(SetClipActive{second, false});
  CHECK(s.heard(a, 3.9, 6.0) == 0.0);
  s.edit(SetClipActive{second, true});
  CHECK(s.heard(a, 4.0, 5.0) == doctest::Approx(was));
}

TEST_CASE("visualizer clips: as the app runs it: stopped, the worker on its own thread") {
  Clips s;
  const TrackId a = s.track({{0.0, 0.5}});
  std::mutex mutex;
  std::vector<std::function<void()>> posted;
  s.options = [&](VisualizerService::Options& o) {
    o.post = [&](std::function<void()> f) {
      std::lock_guard lock(mutex);
      posted.push_back(std::move(f));
    };
  };
  s.start(0.0f, true);
  const auto turn = [&] {  // of the app's loop; the device plays on
    std::vector<std::function<void()>> now;
    {
      std::lock_guard lock(mutex);
      now.swap(posted);
    }
    for (const auto& p : now) p();
    s.block();
    std::this_thread::sleep_for(std::chrono::milliseconds(3));
  };
  const auto until = [&](const std::function<bool()>& f) {
    for (int i = 0; i < 1500 && !f(); ++i) turn();
    return f();
  };
  s.svc->look(true);
  for (int k = 0; k < 40; ++k) turn();
  s.link->play(0);
  for (int k = 0; k < static_cast<int>(4.0 * kBeat / kBlock); ++k) turn();
  s.link->stop();
  for (int k = 0; k < 60; ++k) turn();
  REQUIRE(s.heard(a, 0.0, 0.5) > 0.0);
  const double was = s.heard(a, 0.0, 1.0);
  s.dispatch(SetClipActive{s.clip(a, 0), false});
  CHECK(until([&] { return s.heard(a, 0.0, 1.0) == 0.0; }));
  REQUIRE(s.store.undo());
  CHECK(until([&] { return s.heard(a, 0.0, 1.0) == doctest::Approx(was); }));
}

TEST_CASE("visualizer clips: a long drag, stopped and while it plays, and undone: it is all there again") {
  Clips s;
  const TrackId a = s.track({{1.0, 2.0}}), g = s.group({a});
  s.start();
  s.svc->look(true);
  s.play(0.0, 4.0);
  const double was = s.heard(a, 0.9, 3.0), both = s.heard(g, 0.9, 3.0);
  const ClipRef c = s.clip(a, 0);
  bool plays = false;
  SUBCASE("stopped") {}
  SUBCASE("while it plays") { plays = true; }
  if (plays) s.link->play(20 * kBar);
  for (int i = 1; i <= 400; ++i) {
    s.dispatch(MoveClip{c, a, kBar + i * kBar / 32});
    if (plays) s.block();
    (void)s.svc->work();
    if ((i & 31) == 0) s.flush();
  }
  s.settled();
  CHECK(s.heard(a, 0.9, 3.0) == 0.0);
  CHECK(s.heard(g, 0.9, 3.0) == 0.0);
  s.dispatch(MoveClip{c, a, kBar});
  s.settled();
  CHECK(s.heard(a, 0.9, 3.0) == doctest::Approx(was));
  CHECK(s.heard(g, 0.9, 3.0) == doctest::Approx(both));
}

TEST_CASE("visualizer clips: the steps of a drag, and back") {
  Clips s;
  const TrackId a = s.track({{2.0, 4.0}}), b = s.track({{8.0, 9.0}});
  const ClipRef c = s.clip(a, 0);
  const uint32_t t = a.value, master = s.store.current()->master->id.value;
  const app::RevisionTracker::Edges edges{{t, master}, {b.value, master}};
  app::ClipPrints clips;
  doc::Snapshot last = s.store.current();
  CHECK(clips.changed(nullptr, last, edges).empty());
  const auto changed = [&](const Command& k) {
    s.dispatch(k);
    const doc::Snapshot now = s.store.current();
    const auto out = clips.changed(last, now, edges);
    last = now;
    return out;
  };
  const auto step = [&](double bar) { return changed(MoveClip{c, a, static_cast<Ticks>(bar * static_cast<double>(kBar))}); };
  const Ticks smear = 16 * dsp::PrintStore::kColumnTicks;
  // Half over its old place.
  const std::vector<app::ClipStep> one = step(3.0);
  REQUIRE(one.size() == 4);
  CHECK(one[0].left);
  CHECK(one[0].track == t);
  CHECK(one[0].from == 2 * kBar);
  CHECK(one[0].early == 2 * kBar - smear);
  CHECK(one[0].to == 3 * kBar);
  CHECK(one[0].until == 3 * kBar);  // (it is there itself)
  CHECK(one[0].cutRight);
  CHECK(one[0].others.empty());
  CHECK(one[1].track == master);
  CHECK(one[1].others == std::vector<uint32_t>{b.value});
  CHECK_FALSE(one[2].left);
  CHECK_FALSE(one[3].left);
  const uint32_t was = one[0].id;
  // Away: what lay under it goes as well.
  const std::vector<app::ClipStep> two = step(5.0);
  bool rest = false;
  for (const app::ClipStep& x : two) {
    if (!x.left || x.id != was || x.track != t) continue;
    rest = true;
    CHECK_FALSE(x.first);
    CHECK(x.uncovered == one[2].id);
    CHECK(x.from == 3 * kBar);
    CHECK(x.to == 4 * kBar);
    CHECK(x.until == 5 * kBar);
    CHECK(x.joined);
  }
  CHECK(rest);
  // Back: the same clip in the same place.
  const std::vector<app::ClipStep> back = step(2.0);
  REQUIRE(back.size() >= 2);
  CHECK_FALSE(back[back.size() - 2].left);
  CHECK(back[back.size() - 2].id == was);
  // Names, colours, notes and other tracks' names: nothing.
  CHECK(changed(RenameClip{c, "other"}).empty());
  CHECK(changed(RenameTrack{a, "other"}).empty());
  CHECK(changed(AddNotes{c, {playback_fixture::note(s.store.ids(), kBar, kBar / 4, 7)}}).empty());
  // Up to the next clip of another track in the master, and beyond it in the track.
  (void)step(7.0);
  const std::vector<app::ClipStep> far = step(20.0);
  for (const app::ClipStep& x : far) {
    if (!x.left || !x.first) continue;
    CHECK(x.from == 7 * kBar);
    CHECK(x.to == (x.track == master ? 8 : 9) * kBar);
    CHECK(x.until == (x.track == master ? 8 : 20) * kBar);
  }
}
