// T5.6: audio clips in the arrangement and the audio Clip View (tests/views/fixtures/audio) — painting (waveforms,
// overlays, missing), the generic clip edits on audio clips (move / copy / cross-track / trim limits / split / delete /
// clipboard / range delete), the handles (fades, crossfade by dragging a fade past the edge, gain, double-click reset,
// Alt curve, Esc), the clip view's edits (gain, transpose entry, warp + BPM seed, reverse, start marker, loop brace),
// each one undo step; the arrangement-audio and clip-view-audio goldens; (perf) the 64 × 200 audio arrangement.

#include <doctest/doctest.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <memory>
#include <numbers>
#include <optional>
#include <string>
#include <vector>

#include "../document/groove_util.h"
#include "../ui/golden_check.h"
#include "../ui/thread_cpu.h"
#include "audio_fixture.h"
#include "pq/core/clip_envelope.h"
#include "pq/document/audio_clip.h"
#include "pq/document/audio_sequence.h"
#include "pq/document/edit_clips.h"
#include "pq/document/edit_tracks.h"
#include "pq/document/pitch_resolve.h"
#include "pq/ui/image.h"
#include "pq/ui/test_driver.h"
#include "pq/ui/tile_atlas.h"
#include "pq/views/arrangement/arrangement.h"
#include "pq/views/audio_clip/audio_clip_view.h"
#include "pq/views/clipboards.h"
#include "pq/views/fake_transport.h"
#include "pq/views/piano_roll/clip_view.h"
#include "pq/views/shell/shell.h"
#include "pq/views/view_scenes.h"
#include "pq/views/waveforms.h"
#include "views_test_util.h"

using namespace pq;
using namespace pq::ui;
using namespace pq::views;

namespace {

constexpr Ticks kBar = kTicksPerWhole;
constexpr const char* kArr = "main/body/top/track-area/arrangement";
constexpr double kPxPerBar = 300.0;  // the fixture's zoom: bars 0 … 3 in view
using Handle = ArrangementView::AudioHandle;

struct Fixture {
  FakeTransport port;
  ViewContext ctx{port};
  TestDriver d;
  std::unique_ptr<Shell> shell;
  ArrangementView* arr = nullptr;
  explicit Fixture(uint32_t w = 1280, uint32_t h = 800) : d(w, h) {
    REQUIRE(ctx.openProject(views::test::fixtureDir("audio")).ok());
    auto s = Shell::create(d.tree(), ctx);
    REQUIRE_MESSAGE(s.ok(), (s.ok() ? "" : s.error().message));
    shell = std::move(*s);
    arr = dynamic_cast<ArrangementView*>(d.find(kArr));
    REQUIRE(arr != nullptr);
    arr->setTimeView(-0.05 * static_cast<double>(kBar), kPxPerBar / static_cast<double>(kBar));
    d.tree().layoutNow();
    d.step();
  }
  ~Fixture() { d.tree().setRoot(std::make_unique<Widget>()); }

  size_t history() const { return ctx.store().history().cursor(); }
  const doc::Track& track(std::string_view name) const {
    const doc::Track* found = nullptr;
    doc::forEachTrack(*ctx.doc(), [&](const doc::Track& t, const doc::Track*) {
      if (!found && t.name == name) found = &t;
    });
    REQUIRE(found != nullptr);
    return *found;
  }
  doc::ClipRef clip(std::string_view trackName, size_t i) const {
    const doc::Track& t = track(trackName);
    REQUIRE(i < t.clips.size());
    return {t.id, t.clips[i].id};
  }
  const doc::AudioClip* find(doc::ClipId id, doc::TrackId* on = nullptr) const {
    const doc::AudioClip* c = nullptr;
    doc::forEachTrack(*ctx.doc(), [&](const doc::Track& t, const doc::Track*) {
      for (const doc::ClipSlot& s : t.clips)
        if (s.id == id && s.audio) {
          c = s.audio.get();
          if (on) *on = t.id;
        }
    });
    return c;
  }
  const doc::AudioClip& get(const doc::ClipRef& r) const {
    const doc::AudioClip* c = find(r.clip);
    REQUIRE(c != nullptr);
    return *c;
  }
  Vec2 title(const doc::ClipRef& r, Ticks dt) {
    const IRect box = arr->clipRect(r);
    return {arr->xOfTick(static_cast<double>(get(r).start + dt)) + 0.5f, static_cast<float>(box.y + 7)};
  }
  Vec2 body(const doc::ClipRef& r, Ticks dt) {
    const IRect box = arr->clipRect(r);
    return {arr->xOfTick(static_cast<double>(get(r).start + dt)) + 0.5f, static_cast<float>(box.bottom() - 6)};
  }
  Vec2 edge(const doc::ClipRef& r, bool right) {
    const IRect box = arr->clipRect(r);
    return {static_cast<float>(right ? box.right() - 2 : box.x + 1), static_cast<float>(box.bottom() - 6)};
  }
  Vec2 handle(const doc::ClipRef& r, Handle h) {
    const Rect hr = arr->audioHandleRect(r, h);
    REQUIRE(hr.x1 > hr.x0);
    return {0.5f * (hr.x0 + hr.x1), 0.5f * (hr.y0 + hr.y1)};
  }
  Vec2 lane(std::string_view rowName, Ticks t) {
    const auto rows = arr->rows();
    for (size_t i = 0; i < rows.size(); ++i)
      if (rows[i].track->name == rowName) {
        const IRect l = arr->rowLaneRect(static_cast<int32_t>(i));
        return {arr->xOfTick(static_cast<double>(t)) + 0.5f, static_cast<float>(l.bottom() - 6)};
      }
    FAIL("no row " << rowName);
    return {};
  }
  AudioClipView& view() {
    AudioClipView* v = findAudioClipView(*shell);
    REQUIRE(v != nullptr);
    return *v;
  }
};

}  // namespace

TEST_CASE("arrangement audio: clips draw waveforms (or the missing overlay); the audio clip view replaces the piano roll") {
  Fixture f;
  REQUIRE(f.d.enableGpu().ok());
  f.d.tree().invalidateAll();
  f.d.step();
  const ArrangementView::Stats& st = f.arr->stats();
  CHECK(st.clipsPainted >= 6);
  CHECK(st.tilesDrawn + st.wavesDirect >= 4);  // every audio clip with its sample has a waveform
  CHECK(f.ctx.missingSamples().size() == 1);
  // Selecting an audio clip shows it in the audio clip view; the piano roll hides.
  const doc::ClipRef beat = f.clip("Drums", 0);
  f.d.click(f.title(beat, kBar / 4));
  CHECK(f.arr->clipSelected(beat.clip));
  CHECK(f.ctx.detailClip().clip == beat.clip);
  CHECK(f.view().hasClip());
  CHECK(f.view().visible());
  auto* roll = dynamic_cast<ClipView*>(f.d.find("main/body/bottom/detail/clip/clip-view"));
  REQUIRE(roll != nullptr);
  CHECK_FALSE(roll->visible());
  // A MIDI clip: the piano roll again. (SX.6: the clip popup covers Keys' clip; Esc hides it first.)
  CHECK(f.arr->clipPopupShown());
  CHECK(f.d.press("Escape") == KeyResult::Action);
  const IRect keys = f.arr->clipRect(f.clip("Keys", 0));
  f.d.click({static_cast<float>(keys.x + 20), static_cast<float>(keys.y + 7)});
  CHECK(roll->visible());
  CHECK_FALSE(f.view().visible());
}

// SW.6 (SW-A-01): an idle project with an audio track draws nothing. The track header's mixer strip used to show and then
// hide its Audio From channel chooser in every layout pass (the default Audio From has no channel), which damaged and
// re-dirtied the layout, so the app redrew at the display rate forever.
TEST_CASE("arrangement audio (SW.6): an idle project with audio tracks settles and draws no frames") {
  Fixture f;
  int settle = 0;
  while ((f.d.tree().needsFrame() || settle < 2) && settle < 200) {
    f.d.advance(1.0 / 100.0);
    ++settle;
  }
  CHECK(settle < 200);
  Widget* channel = nullptr;  // the first audio track's header strip
  for (int i = 0; i < 8 && !channel; ++i)
    channel = f.d.find(std::string(kArr) + "/tracks/track[" + std::to_string(i) + "]/mixer/strip/audio-channel");
  REQUIRE(channel != nullptr);  // the input section is laid out (the header is tall enough)
  CHECK_FALSE(channel->visible());
  CHECK_FALSE(f.d.tree().needsFrame());
  const uint64_t before = f.d.framesDrawn();
  f.d.advance(1.0);
  CHECK(f.d.framesDrawn() == before);
  CHECK_FALSE(f.d.tree().needsFrame());
}

// BR.J (bug 2026-11-27_18-05-14: "when clicking on top of a sample it selects it but doesn't move the playhead there"):
// the click did locate the transport, but stopped the arrangement drew no playhead, and the ruler's start-marker triangle
// was under the clip popup (SX.6) — nothing on screen moved. A click on an audio clip — its body or its title strip,
// selected (its popup open) or not — puts the start marker and the playhead at the clicked time, and the lanes now
// draw the stopped playhead there (as the roll does, bug-paused-playhead); while playing the start marker moves
// (SPEC §15 2026-11-08, TL.4: playback goes on). A drag still moves the clip; Ctrl+click still only selects
// (SEL.1: where that makes the highlight begin earlier or later, the marker goes to its left edge; here it does not).
// BR.AD (ticket 12-12_09-07-23): a click on the title strip puts them at the clip's START (the body: at the click).
TEST_CASE("arrangement audio (BR.J, BR.AD, real dispatch): a press on an audio clip's body moves the start marker / playhead there, on its title to the clip start; drags, Ctrl+click and the popup still work") {
  Fixture f;
  GridSpec g = f.ctx.grid();
  g.mode = GridMode::Fixed;
  g.fixedExp = 3;  // 1/8
  g.off = false;
  g.snap = true;
  f.ctx.setGrid(g);
  const Ticks eighth = kBar / 8;
  const doc::ClipRef beat = f.clip("Drums", 0), second = f.clip("Drums", 1);
  auto expect = [&](Ticks at, const char* what) {
    CAPTURE(what);
    CHECK(f.ctx.startMarker() == at);
    CHECK(f.port.playhead().tick == at);
    // The lanes show it: stopped, the playhead's line stays where the transport rests (the ruler's start-marker
    // triangle is under the clip popup, which opens above the selected clip).
    CHECK(f.arr->stoppedLine() == std::optional<Ticks>(at));
  };
  // Stopped. The body of an unselected clip, then of the now selected one (its popup open), then its title strip.
  f.d.click(f.body(beat, 3 * eighth));
  f.d.step();
  CHECK(f.arr->clipSelected(beat.clip));
  CHECK(f.arr->clipPopupShown());
  expect(f.get(beat).start + 3 * eighth, "body, unselected");
  f.d.click(f.body(beat, 5 * eighth));
  f.d.step();
  expect(f.get(beat).start + 5 * eighth, "body, selected");
  f.d.click(f.title(beat, 2 * eighth));
  f.d.step();
  expect(f.get(beat).start, "title, selected");
  CHECK(f.arr->clipPopupShown());  // one audio clip selected: its popup stays
  f.d.click(f.title(second, 1 * eighth));
  f.d.step();
  CHECK(f.arr->clipSelected(second.clip));
  expect(f.get(second).start, "title, unselected");
  // Playing: the start marker moves to the click, playback goes on (TL.4).
  f.ctx.playFrom(0);
  f.d.step();
  REQUIRE(f.port.playhead().playing);
  CHECK_FALSE(f.arr->stoppedLine().has_value());  // playing: the moving playhead instead
  f.d.click(f.body(second, 2 * eighth));
  f.d.step();
  CHECK(f.port.playhead().playing);
  CHECK(f.ctx.startMarker() == f.get(second).start + 2 * eighth);
  f.d.click(f.title(beat, 6 * eighth));
  f.d.step();
  CHECK(f.port.playhead().playing);
  CHECK(f.ctx.startMarker() == f.get(beat).start);
  f.ctx.stopButton();
  f.d.step();
  CHECK(f.arr->stoppedLine() == std::optional<Ticks>(f.port.playhead().tick));  // where playback stopped
  // A drag by the title moves the clip (one undo step) and leaves the start marker where the press put it.
  const Ticks s0 = f.get(beat).start;
  const size_t h = f.history();
  const Vec2 a = f.title(beat, eighth);
  f.d.drag(a, {a.x + static_cast<float>(kPxPerBar / 4), a.y});
  f.d.step();
  CHECK(f.get(beat).start == s0 + kBar / 4);
  CHECK(f.history() == h + 1);
  // Ctrl+click adds a clip to the selection without moving anything; both stay selected.
  const Ticks marker = f.ctx.startMarker();
  f.d.click(f.title(second, eighth), mod::kCtrl);
  f.d.step();
  CHECK(f.arr->clipSelected(beat.clip));
  CHECK(f.arr->clipSelected(second.clip));
  CHECK(f.ctx.startMarker() == marker);
  CHECK_FALSE(f.arr->clipPopupShown());  // two clips: no popup
}

TEST_CASE("arrangement audio: move, Alt-copy, across audio tracks, not onto MIDI; each one undo step") {
  Fixture f;
  const doc::ClipRef rev = f.clip("Drums", 2);  // "beat rev" at bar 2.5
  const Ticks s0 = f.get(rev).start;
  size_t h = f.history();
  const Vec2 a = f.title(rev, kBar / 8);
  f.d.drag(a, {a.x + static_cast<float>(kPxPerBar / 2), a.y});  // half a bar later
  CHECK(f.get(rev).start == s0 + kBar / 2);
  CHECK(f.history() == h + 1);
  CHECK(f.ctx.undo());
  CHECK(f.get(rev).start == s0);
  // Alt-copy: the original stays.
  h = f.history();
  const size_t n0 = f.track("Drums").clips.size();
  f.d.drag(f.title(rev, kBar / 8), {f.title(rev, kBar / 8).x + static_cast<float>(kPxPerBar), a.y}, 4, mod::kAlt);
  CHECK(f.track("Drums").clips.size() == n0 + 1);
  CHECK(f.history() == h + 1);
  // Onto the Vox row (an audio track): moves there.
  const Vec2 t0 = f.title(rev, kBar / 8);
  const Vec2 voxPt = f.lane("Vox", f.get(rev).start + kBar / 8);
  h = f.history();
  f.d.drag(t0, {t0.x, voxPt.y - 20.0f});
  doc::TrackId on{};
  REQUIRE(f.find(rev.clip, &on) != nullptr);
  CHECK(on == f.track("Vox").id);
  CHECK(f.history() == h + 1);
  // Onto the Keys row (MIDI): refused, nothing changes.
  const doc::Snapshot before = f.ctx.doc();
  const doc::ClipRef moved{on, rev.clip};
  const Vec2 m0 = f.title(moved, kBar / 8);
  const Vec2 keysPt = f.lane("Keys", f.get(moved).start);
  f.d.drag(m0, {m0.x, keysPt.y - 10.0f});
  CHECK(f.ctx.doc() == before);
}

TEST_CASE("arrangement audio: trimming stops at the file's ends; split, delete, duplicate; clipboard by kind; range delete") {
  Fixture f;
  const doc::ClipRef beat = f.clip("Drums", 0);  // the whole file, 1 bar
  const doc::AudioClip b0 = f.get(beat);
  // The right edge cannot grow past the file's end; it can shrink.
  const Vec2 e = f.edge(beat, true);
  f.d.drag(e, {e.x + 150.0f, e.y});
  CHECK(f.get(beat).start + f.get(beat).length == b0.start + b0.length);
  f.d.drag(f.edge(beat, true), {f.edge(beat, true).x - 100.0f, e.y});
  CHECK(f.get(beat).length < b0.length);
  CHECK(f.ctx.undo());
  // The left edge cannot move left of the file's start either (contentStartFrame 0).
  const doc::ClipRef rev = f.clip("Drums", 2);
  const doc::AudioClip r0 = f.get(rev);
  const Vec2 l = f.edge(rev, false);
  // Reversed: the left edge shows the window's end (1.5 s of a 2 s file at +7 st): it may grow by the rest (0.5 s of
  // file = 1/3 s of clip time) but no further.
  f.d.drag(l, {l.x - 300.0f, l.y});
  const doc::AudioClip& r1 = f.get(rev);
  CHECK(r1.start < r0.start);
  const doc::SampleRef* s = doc::findSample(*f.ctx.doc(), r1.sample);
  REQUIRE(s != nullptr);
  const double speed = s->rate * std::exp2(700.0 / 1200.0);
  CHECK(r1.contentStartFrame + r1.seconds * speed <= static_cast<double>(s->frames) + 1.0);
  CHECK(r1.contentStartFrame >= -1e-6);
  CHECK(f.ctx.undo());

  // Split at the insert marker (Ctrl+E): two pieces playing what the clip played.
  f.d.click(f.body(beat, kBar / 2));
  REQUIRE(f.arr->selection().time.has_value());
  const size_t n0 = f.track("Drums").clips.size();
  size_t h = f.history();
  CHECK(f.d.press("Ctrl+E") == KeyResult::Action);
  CHECK(f.track("Drums").clips.size() == n0 + 1);
  CHECK(f.history() == h + 1);
  // Delete the first piece, duplicate the second.
  const doc::ClipRef p0 = f.clip("Drums", 0), p1 = f.clip("Drums", 1);
  f.d.click(f.title(p0, 100));
  CHECK(f.d.press("Delete") == KeyResult::Action);
  CHECK(f.find(p0.clip) == nullptr);
  f.d.click(f.title(p1, 100));
  h = f.history();
  CHECK(f.d.press("Ctrl+D") == KeyResult::Action);
  CHECK(f.history() == h + 1);

  // Copy an audio clip; paste on the Keys (MIDI) row: dropped; on Vox: pasted.
  f.d.click(f.title(f.clip("Drums", 0), 100));
  CHECK(f.d.press("Ctrl+C") == KeyResult::Action);
  f.d.click(f.lane("Keys", 2 * kBar));
  const doc::Snapshot before = f.ctx.doc();
  (void)f.d.press("Ctrl+V");
  CHECK(f.ctx.doc() == before);
  CHECK(f.ctx.status().find("kind") != std::string::npos);
  f.d.click(f.lane("Vox", 2 * kBar + kBar / 2));
  const size_t v0 = f.track("Vox").clips.size();
  CHECK(f.d.press("Ctrl+V") == KeyResult::Action);
  CHECK(f.track("Vox").clips.size() == v0 + 1);

  // A range over the Drums row, deleted: clips cut at its edges, nothing inside.
  const Vec2 r0p = f.lane("Drums", kBar / 4), r1p = f.lane("Drums", 3 * kBar / 2);
  f.d.drag({r0p.x, r0p.y + 2.0f}, {r1p.x, r1p.y + 2.0f});
  REQUIRE(f.arr->selection().range);
  h = f.history();
  CHECK(f.d.press("Delete") == KeyResult::Action);
  CHECK(f.history() == h + 1);
  for (const doc::ClipSlot& c : f.track("Drums").clips) CHECK((c.end() <= kBar / 4 || c.start() >= 3 * kBar / 2));
}

TEST_CASE("arrangement audio: fade handles (length, Alt curve, Esc), crossfade past the edge, gain handle; one undo step each") {
  Fixture f;
  const doc::ClipRef beat = f.clip("Drums", 0), beat2 = f.clip("Drums", 1);
  f.d.click(f.title(beat, kBar / 4));  // selected: handles shown
  // Fade-in: 60 px right = 60 / 300 bar longer.
  const doc::AudioClip c0 = f.get(beat);
  size_t h = f.history();
  const Vec2 fi = f.handle(beat, Handle::FadeIn);
  f.d.move(fi);
  CHECK(f.d.tree().cursor() == Cursor::ResizeEW);
  f.d.drag(fi, {fi.x + 60.0f, fi.y}, 6);
  const Ticks want = c0.fadeIn.length + static_cast<Ticks>(60.0 / kPxPerBar * static_cast<double>(kBar));
  CHECK(std::abs(f.get(beat).fadeIn.length - want) < kBar / 200);
  CHECK(f.history() == h + 1);
  // Alt-drag: the curve (up = positive for a fade-in).
  const Vec2 fi2 = f.handle(beat, Handle::FadeIn);
  f.d.drag(fi2, {fi2.x, fi2.y - 40.0f}, 4, mod::kAlt);
  CHECK(f.get(beat).fadeIn.curve > 0.2f);
  CHECK(f.history() == h + 2);
  // Esc during a drag: back to before it, nothing recorded.
  const doc::Snapshot before = f.ctx.doc();
  const Vec2 fo = f.handle(beat, Handle::FadeOut);
  f.d.move(fo);
  f.d.down(fo);
  f.d.move({fo.x - 50.0f, fo.y});
  CHECK(f.ctx.store().inGesture());
  CHECK(f.d.press("Escape") != KeyResult::Unhandled);
  CHECK_FALSE(f.ctx.store().inGesture());
  f.d.up({fo.x - 50.0f, fo.y});
  CHECK(f.ctx.doc() == before);
  CHECK(f.history() == h + 2);

  // The second clip's crossfade removed, then the first clip's fade-out dragged past its end onto it: a crossfade.
  {
    auto e = doc::ops::setAudioClipCrossfade(*f.ctx.doc(), beat2, 0);
    REQUIRE(e.ok());
    REQUIRE(f.ctx.store().dispatch(e->command).ok());
  }
  f.d.click(f.title(beat, kBar / 4));
  h = f.history();
  const Vec2 fo2 = f.handle(beat, Handle::FadeOut);
  const float endX = f.arr->xOfTick(static_cast<double>(kBar));
  f.d.drag(fo2, {endX + 25.0f, fo2.y}, 6);
  const Ticks x = f.get(beat2).crossfadeIn;
  CHECK(std::abs(x - static_cast<Ticks>(2.0 * 25.0 / kPxPerBar * static_cast<double>(kBar))) < kBar / 100);
  CHECK(f.get(beat).fadeOut.length == 0);
  CHECK(f.history() == h + 1);

  // Gain: 30 px up = +6 dB (0.2 dB per px); Shift: fine; double-click: 0 dB.
  h = f.history();
  const float g0 = f.get(beat).gainDb;
  const Vec2 g = f.handle(beat, Handle::Gain);
  f.d.move(g);
  CHECK(f.d.tree().cursor() == Cursor::ResizeNS);
  f.d.drag(g, {g.x, g.y - 30.0f}, 5);
  CHECK(f.get(beat).gainDb == doctest::Approx(g0 + 6.0f).epsilon(0.02));
  CHECK(f.history() == h + 1);
  const Vec2 g2 = f.handle(beat, Handle::Gain);
  f.d.drag(g2, {g2.x, g2.y - 30.0f}, 5, mod::kShift);
  CHECK(f.get(beat).gainDb == doctest::Approx(g0 + 6.6f).epsilon(0.02));
  f.d.doubleClick(f.handle(beat, Handle::Gain));
  CHECK(f.get(beat).gainDb == 0.0f);
  CHECK(f.history() == h + 3);
}

TEST_CASE("arrangement audio (audit ux-5): Shift in the middle of a gain handle's drag does not move the gain") {
  Fixture f;
  const doc::ClipRef beat = f.clip("Drums", 0);
  f.d.click(f.title(beat, kBar / 4));  // selected: handles shown
  f.d.step();
  const float g0 = f.get(beat).gainDb;
  const Vec2 g = f.handle(beat, Handle::Gain);
  f.d.down(g);
  f.d.move({g.x, g.y - 30.0f});
  f.d.step();
  CHECK(f.get(beat).gainDb == doctest::Approx(g0 + 6.0f).epsilon(0.02));
  f.d.move({g.x, g.y - 40.0f}, mod::kShift);  // 10 px of it fine
  f.d.step();
  CHECK(f.get(beat).gainDb == doctest::Approx(g0 + 6.2f).epsilon(0.02));
  f.d.move({g.x, g.y - 45.0f});
  f.d.step();
  CHECK(f.get(beat).gainDb == doctest::Approx(g0 + 7.2f).epsilon(0.02));
  f.d.up({g.x, g.y - 45.0f});
}

TEST_CASE("arrangement audio: a gain or fade handle's drag edits the clip once per frame; the release keeps the last value, Esc restores; an edit between stays") {
  Fixture f;
  const doc::ClipRef beat = f.clip("Drums", 0);
  f.d.click(f.title(beat, kBar / 4));  // selected: handles shown
  f.d.step();
  size_t events = 0;
  const doc::ListenerId sub = f.ctx.store().subscribe([&](const doc::StoreEvent&) { ++events; });
  f.d.setHoldMoves(true);
  const size_t h = f.history();
  const float g0 = f.get(beat).gainDb;
  const Vec2 g = f.handle(beat, Handle::Gain);
  f.d.move(g);
  f.d.down(g);
  f.d.step();
  events = 0;
  for (const float dy : {10.0f, 20.0f, 30.0f}) f.d.move({g.x, g.y - dy});
  CHECK(events == 0);
  f.d.step();
  CHECK(events == 1);
  CHECK(f.get(beat).gainDb == doctest::Approx(g0 + 6.0f).epsilon(0.02));
  // Another edit arrives while a move waits (a controller's): both are in the document.
  f.d.move({g.x, g.y - 35.0f});
  const doc::TrackId drums = f.track("Drums").id;
  REQUIRE(f.ctx.store().dispatch(doc::SetTrackVolume{drums, -12.0f}).ok());
  f.d.up({g.x, g.y - 35.0f});  // no frame between
  CHECK(f.get(beat).gainDb == doctest::Approx(g0 + 7.0f).epsilon(0.02));
  CHECK(f.track("Drums").mixer.volumeDb == doctest::Approx(-12.0f));
  CHECK(f.history() == h + 1);
  f.d.step();
  // A fade: Esc with a move waiting.
  const doc::Snapshot before = f.ctx.doc();
  const Vec2 fo = f.handle(beat, Handle::FadeOut);
  f.d.move(fo);
  f.d.down(fo);
  f.d.step();
  events = 0;
  for (const float dx : {20.0f, 40.0f, 60.0f}) f.d.move({fo.x - dx, fo.y});
  CHECK(events == 0);
  f.d.step();
  CHECK(events == 1);
  f.d.move({fo.x - 80.0f, fo.y});
  CHECK(f.d.press("Escape") != KeyResult::Unhandled);
  f.d.step();
  f.d.up({fo.x - 80.0f, fo.y});
  f.d.step();
  CHECK(f.ctx.doc() == before);
  CHECK(f.history() == h + 1);
  f.ctx.store().unsubscribe(sub);
}

TEST_CASE("audio clip view: transpose entry, gain, warp (from its shape), reverse, start marker and loop brace drags") {
  Fixture f(1280, 900);
  if (auto* body = dynamic_cast<Splitter*>(f.d.find("main/body"))) body->setPosition(420.0f);
  const doc::ClipRef vox = f.clip("Vox", 0), rev = f.clip("Drums", 2);
  f.ctx.setDetailVisible(true);
  f.ctx.setDetailClip(vox);
  f.d.tree().layoutNow();
  AudioClipView& v = f.view();
  REQUIRE(v.hasClip());
  CHECK(v.clip()->warp == doc::AudioWarp::RePitch);
  CHECK_FALSE(v.box().find("props/clip/transpose")->enabled());  // greyed in Re-Pitch (Q145)

  // Transpose parsing.
  CHECK(parseTranspose("7")->unit == doc::TransposeUnit::Steps);
  CHECK(parseTranspose("7")->steps == 7);
  CHECK(parseTranspose("-700c")->cents == -700.0);
  CHECK(parseTranspose("+7st")->cents == 700.0);
  CHECK(parseTranspose("3/2")->ratio == tuning::Rational(3, 2));
  CHECK_FALSE(parseTranspose("abc").has_value());
  CHECK_FALSE(parseTranspose("0/2").has_value());
  for (const char* two : {"+-7", "+-7st", "+-700c"}) CHECK_FALSE(parseTranspose(two).has_value());  // one sign
  CHECK(formatTranspose(*parseTranspose("3/2")) == "3/2");
  // M6 review L19: cents read as semitones when whole ("0 st", not "0c"), else with the cent sign; both parse back.
  CHECK(formatTranspose(doc::AudioTranspose::inCents(0.0)) == "0 st");
  CHECK(formatTranspose(doc::AudioTranspose{}) == "0");  // BR.Q: a clip's transpose starts in steps
  CHECK(formatTranspose(*parseTranspose("-700c")) == "-7 st");
  CHECK(formatTranspose(*parseTranspose("386.3c")) == "386.3 \xC2\xA2");
  for (const char* t : {"0 st", "-7 st", "386.3 \xC2\xA2"}) CHECK(formatTranspose(*parseTranspose(t)) == t);
  // AC.look: the transpose knob's readout (a ratio with its true size).
  CHECK(transposeReadout(*parseTranspose("5/4"), tuning::cents(tuning::Rational(5, 4))) == "5/4 \xC2\xB7 386.3 \xC2\xA2");
  CHECK(transposeReadout(*parseTranspose("7"), 700.0) == "+7 stp");
  CHECK(transposeReadout(*parseTranspose("-700c"), -700.0) == "-7 st");
  CHECK(transposeReadout(*parseTranspose("386.3c"), 386.3) == "+386.3 \xC2\xA2");
  CHECK(transposeReadout(doc::AudioTranspose::inCents(0.0), 0.0) == "0 st");
  CHECK(transposeReadout(doc::AudioTranspose{}, 0.0) == "0 stp");  // BR.Q: the default unit
  // M6 review M11: Warp as N-Bar Loop's count in the clip's signature, any whole number with a detected tempo.
  CHECK(loopBarsFor(4.0, 0.0) == 2);             // no detection: the power of two nearest 120 BPM (2 bars of 4/4)
  CHECK(loopBarsFor(6.0, 120.0) == 3);           // 3 bars of 4/4 at 120: no longer forced to 2 or 4
  CHECK(loopBarsFor(6.0, 90.0, 3.0) == 3);       // 3/4 at 90 BPM: 3 bars
  CHECK(loopBarsFor(3.5, 120.0, 3.5) == 2);      // 7/8 at 120: two bars of 3.5 quarters
  CHECK(loopBarsFor(6.0, 2000.0) <= 1024);

  size_t h = f.history();
  CHECK(v.setWarp(doc::AudioWarp::Off));
  CHECK(v.clip()->warp == doc::AudioWarp::Off);
  CHECK(v.box().find("props/clip/transpose")->enabled());
  CHECK(v.setTranspose("3/2"));
  CHECK(v.clip()->transpose.unit == doc::TransposeUnit::Ratio);
  CHECK_FALSE(v.setTranspose("nonsense"));
  CHECK(v.setGain(-3.0f));
  CHECK(v.clip()->gainDb == -3.0f);
  CHECK(v.setReverse(true));
  CHECK(v.clip()->reverse);
  CHECK(f.history() == h + 4);
  // WB: warped from the shape it has: the Off clip played 3/2 fast (its transpose is a varispeed), so Re-Pitch reads
  // the source at the same speed (the source BPM = the tempo / 1.5); the same span, start and source frame.
  const doc::AudioClip off = f.get(vox);
  const double tempo = f.ctx.doc()->timeline->tempoMap.bpmAt(off.start);
  CHECK(v.setWarp(doc::AudioWarp::RePitch));
  CHECK(v.clip()->sourceBpm == doctest::Approx(tempo / 1.5));
  CHECK(v.clip()->start == off.start);
  CHECK(v.clip()->length == off.length);
  CHECK(f.history() == h + 5);

  // The gain knob: a drag is one undo step.
  h = f.history();
  const IRect gb = f.d.rect(std::string("main/body/bottom/detail/clip/audio-clip-view/audio-box/props/clip/gain"));
  const Vec2 gc{static_cast<float>(gb.x + gb.w / 2), static_cast<float>(gb.y + gb.h / 2)};
  f.d.drag(gc, {gc.x, gc.y - 40.0f}, 8);
  CHECK(f.get(vox).gainDb > -3.0f);
  CHECK(f.history() == h + 1);

  // The loop brace's end, dragged left: the loop shrinks (on the user's grid, SW.7: here 1/32), one undo step.
  // (Switching warps left the loop off: on again first. WB: warped from its shape the clip plays the whole file, so its end is the file's: no room
  // to the right.)
  CHECK(v.setLoopEnabled(true));
  GridSpec g8;
  g8.mode = GridMode::Fixed;
  g8.fixedExp = 5;  // 1/32
  f.ctx.setGrid(g8);
  h = f.history();
  const doc::AudioClip& a = f.get(vox);
  const doc::SampleRef* s = doc::findSample(*f.ctx.doc(), a.sample);
  REQUIRE(s != nullptr);
  const double fpt = doc::framesPerContentTick(s->rate, a.sourceBpm);
  const Ticks end0 = a.loop.end;
  const IRect ru = v.rulerRect();
  const float ex = std::min(v.xOfFrame(static_cast<double>(end0) * fpt), static_cast<float>(ru.right() - 2));  // at the file's end: the ruler's edge
  f.d.drag({ex, static_cast<float>(ru.y + ru.h / 2)}, {ex - 60.0f, static_cast<float>(ru.y + ru.h / 2)}, 6);
  CHECK(f.get(vox).loop.end < end0);
  CHECK(f.get(vox).loop.end % (kPpq / 8) == 0);
  CHECK(f.history() == h + 1);

  // The start marker of a warp-Off clip, dragged right: the source window moves, the clip stays where it is.
  f.ctx.setDetailClip(rev);
  f.d.tree().layoutNow();
  REQUIRE(v.clip() != nullptr);
  const doc::AudioClip r0 = f.get(rev);
  h = f.history();
  const float mx = v.xOfFrame(v.startMarkerFrame());
  f.d.drag({mx, static_cast<float>(ru.y + 3)}, {mx + 40.0f, static_cast<float>(ru.y + 3)}, 5);
  CHECK(f.get(rev).contentStartFrame > r0.contentStartFrame);
  CHECK(f.get(rev).start == r0.start);
  CHECK(f.get(rev).length == r0.length);
  CHECK(f.history() == h + 1);

  // M5 review M8: Esc during a marker drag cancels it (the clip back as it was, no undo step, capture released).
  const doc::AudioClip r1 = f.get(rev);
  h = f.history();
  const float mx2 = v.xOfFrame(v.startMarkerFrame());
  f.d.move({mx2, static_cast<float>(ru.y + 3)});
  f.d.down({mx2, static_cast<float>(ru.y + 3)});
  f.d.move({mx2 + 25.0f, static_cast<float>(ru.y + 3)});
  f.d.move({mx2 + 50.0f, static_cast<float>(ru.y + 3)});
  CHECK(v.dragging());
  CHECK(f.get(rev).contentStartFrame != r1.contentStartFrame);
  CHECK(f.d.press("Escape") == KeyResult::Widget);
  CHECK_FALSE(v.dragging());
  CHECK(f.get(rev).contentStartFrame == r1.contentStartFrame);
  CHECK(f.history() == h);
  CHECK_FALSE(f.d.tree().captured());
  f.d.up({mx2 + 50.0f, static_cast<float>(ru.y + 3)});
  CHECK(f.history() == h);
}

namespace {

void checkGolden(const char* scene) {
  uint32_t w = 0, h = 0;
  viewSceneDefaultSize(scene, w, h);
  GpuOptions o;
  o.validation = true;
  auto img = renderViewScene(scene, views::test::fixtureDir("audio"), w, h, {}, o);
  REQUIRE_MESSAGE(img.ok(), (img.ok() ? "" : img.error().message));
  const std::string path = std::string(PQ_TEST_DATA_DIR) + "/views/golden/" + scene + ".png";
  auto ref = readPng(path);
  if (!ref) (void)writePng(std::string(scene) + ".actual.png", *img);
  REQUIRE_MESSAGE(ref.ok(), (ref.ok() ? "" : ref.error().message));
  ImageDiff d;
  CHECK(pq::ui::test::matchesGolden(scene, *img, *ref, true, &d));
  MESSAGE(std::string(scene) << ": " << pq::ui::test::describe(d));
}

}  // namespace

namespace {

// A real range drag over the lanes, from row `from` at tick a to row `to` at tick b (the clip bodies: a time selection).
void rangeDrag(Fixture& f, std::string_view from, Ticks a, std::string_view to, Ticks b) {
  const Vec2 p0 = f.lane(from, a), p1 = f.lane(to, b);
  f.d.drag({p0.x, p0.y + 2.0f}, {p1.x, p1.y + 2.0f}, 6);
  REQUIRE(f.arr->selection().range);
  REQUIRE(f.arr->selection().time.has_value());
  REQUIRE(f.arr->selection().time->start == a);
  REQUIRE(f.arr->selection().time->end == b);
}

// The track's clips as [start, end, active, reverse] (reverse false for MIDI clips).
struct Piece {
  Ticks start, end;
  bool active, reverse;
  friend bool operator==(const Piece&, const Piece&) = default;
};
std::vector<Piece> pieces(const Fixture& f, std::string_view track) {
  std::vector<Piece> out;
  for (const doc::ClipSlot& c : f.track(track).clips) out.push_back({c.start(), c.end(), c.active(), c.audio && c.audio->reverse});
  return out;
}

}  // namespace

// BR.E (bug 2026-11-19_20-32-35): `0` with a time range over part of a clip deactivated the whole clip. Now the clips
// crossing the range's edges are split there and only the part inside changes — audio and MIDI, across tracks; one undo
// step with the cuts.
TEST_CASE("arrangement audio (BR.E): 0 over a partial range splits at its edges and deactivates only the part inside") {
  Fixture f;
  const doc::AudioClip whole = f.get(f.clip("Drums", 0));
  rangeDrag(f, "Drums", kBar / 4, "Drums", kBar / 2);
  size_t h = f.history();
  CHECK(f.d.press("0") == KeyResult::Action);
  CHECK(f.history() == h + 1);
  CHECK(pieces(f, "Drums") == std::vector<Piece>{{0, kBar / 4, true, false},
                                                 {kBar / 4, kBar / 2, false, false},
                                                 {kBar / 2, kBar, true, false},
                                                 {kBar, 2 * kBar, true, false},
                                                 {5 * kBar / 2, 3 * kBar, true, true}});
  // The deactivated piece plays (would play) the frames the clip played there: a quarter bar = 0.5 s into the file.
  const doc::AudioClip& mid = f.get(f.clip("Drums", 1));
  const doc::SampleRef* s = doc::findSample(*f.ctx.doc(), mid.sample);
  REQUIRE(s != nullptr);
  CHECK(mid.contentStartFrame == doctest::Approx(0.5 * s->rate));
  CHECK(mid.seconds == doctest::Approx(0.5));
  // The range still selects what it covers: the piece. `0` again reactivates it (nothing more is cut).
  CHECK(f.arr->selection().clips.size() == 1);
  CHECK(f.d.press("0") == KeyResult::Action);
  CHECK(f.track("Drums").clips.size() == 5);
  CHECK(f.track("Drums").clips[1].active());
  // One undo step each: back to the whole clip.
  CHECK(f.ctx.undo());
  CHECK(f.ctx.undo());
  CHECK(f.track("Drums").clips.size() == 3);
  CHECK(f.get(f.clip("Drums", 0)) == whole);

  // Across tracks (Drums, Vox — Re-Pitch —, Keys — MIDI —) and across a clip boundary: every clip cut at the edges.
  rangeDrag(f, "Drums", 3 * kBar / 4, "Keys", 5 * kBar / 4);
  h = f.history();
  CHECK(f.d.press("0") == KeyResult::Action);
  CHECK(f.history() == h + 1);
  CHECK(pieces(f, "Drums") == std::vector<Piece>{{0, 3 * kBar / 4, true, false},
                                                 {3 * kBar / 4, kBar, false, false},
                                                 {kBar, 5 * kBar / 4, false, false},
                                                 {5 * kBar / 4, 2 * kBar, true, false},
                                                 {5 * kBar / 2, 3 * kBar, true, true}});
  CHECK(pieces(f, "Vox") == std::vector<Piece>{{kBar / 2, 3 * kBar / 4, true, false},
                                               {3 * kBar / 4, 5 * kBar / 4, false, false},
                                               {5 * kBar / 4, 5 * kBar / 2, true, false}});
  CHECK(pieces(f, "Keys") == std::vector<Piece>{{0, 3 * kBar / 4, true, false}, {3 * kBar / 4, kBar, false, false}});
  CHECK(f.ctx.undo());
  CHECK(f.track("Vox").clips.size() == 1);
  CHECK(f.track("Keys").clips.size() == 1);

  // Whole clips selected (a click, no range): the whole clip, as before.
  if (f.arr->clipPopupShown()) CHECK(f.d.press("Escape") == KeyResult::Action);  // SX.6: the first Esc hides the clip popup
  CHECK(f.d.press("Escape") == KeyResult::Action);  // (a click on a clip inside the range would keep the range)
  f.d.click(f.title(f.clip("Drums", 1), kBar / 8));
  REQUIRE_FALSE(f.arr->selection().range);
  CHECK(f.d.press("0") == KeyResult::Action);
  CHECK(f.track("Drums").clips.size() == 3);
  CHECK_FALSE(f.track("Drums").clips[1].active());
}

// BR.E (bug 2026-11-19_20-34-17): `R` reverses the selected audio — whole clips, or with a time range only the part
// inside it (split at its edges first); a reversed clip plays forwards again; MIDI clips are left alone. One undo step.
TEST_CASE("arrangement audio (BR.E): R reverses the selected audio clips, or only the part a range covers") {
  Fixture f;
  // Whole clips: the reversed one plays forwards, the forward one backwards.
  const doc::ClipRef rev = f.clip("Drums", 2), beat2 = f.clip("Drums", 1);
  f.d.click(f.title(rev, kBar / 8));
  f.d.click(f.title(beat2, kBar / 8), mod::kShift);
  REQUIRE(f.arr->selection().clips.size() == 2);
  size_t h = f.history();
  CHECK(f.d.press("R") == KeyResult::Action);
  CHECK(f.history() == h + 1);
  CHECK_FALSE(f.get(rev).reverse);
  CHECK(f.get(beat2).reverse);
  CHECK(f.ctx.undo());
  CHECK(f.get(rev).reverse);

  // A range over part of the first clip and the MIDI clip under it: only the audio part inside, reversed.
  const doc::AudioClip whole = f.get(f.clip("Drums", 0));
  rangeDrag(f, "Drums", kBar / 4, "Keys", kBar / 2);
  h = f.history();
  CHECK(f.d.press("R") == KeyResult::Action);
  CHECK(f.history() == h + 1);
  CHECK(pieces(f, "Drums") == std::vector<Piece>{{0, kBar / 4, true, false},
                                                 {kBar / 4, kBar / 2, true, true},
                                                 {kBar / 2, kBar, true, false},
                                                 {kBar, 2 * kBar, true, false},
                                                 {5 * kBar / 2, 3 * kBar, true, true}});
  CHECK(f.track("Keys").clips.size() == 1);  // not cut
  CHECK(pieces(f, "Vox").size() == 1);       // between the two, but its clip starts after the range
  // The reversed piece reads its own window (0.5 s … 1 s of the file) backwards: the same frames, mirrored in time.
  const doc::AudioClip& mid = f.get(f.clip("Drums", 1));
  const doc::SampleRef* s = doc::findSample(*f.ctx.doc(), mid.sample);
  REQUIRE(s != nullptr);
  CHECK(mid.contentStartFrame == doctest::Approx(0.5 * s->rate));
  CHECK(mid.seconds == doctest::Approx(0.5));
  CHECK(f.ctx.undo());
  CHECK(f.get(f.clip("Drums", 0)) == whole);

  // Only MIDI selected: nothing to reverse, the status says why, no undo step.
  CHECK(f.d.press("Escape") == KeyResult::Action);
  const IRect keys = f.arr->clipRect(f.clip("Keys", 0));
  f.d.click({static_cast<float>(keys.x + 20), static_cast<float>(keys.y + 7)});
  REQUIRE(f.arr->selection().clips.size() == 1);
  h = f.history();
  (void)f.d.press("R");
  CHECK(f.history() == h);
  CHECK(f.ctx.status().find("Reverse") != std::string::npos);
}

// BR.E audit: the arrangement's clip keys on audio clips with a partial range — each acts on exactly the range, every
// piece playing what the clip played there (split Ctrl+E at both edges, copy / paste, duplicate, cut), and the clip
// keys on whole audio clips (nudge Alt+Right, Up onto the next audio track). A double-click on an audio clip keeps the
// keys in the arrangement (it used to focus the hidden piano roll: Ctrl+E, 0, R did nothing).
TEST_CASE("arrangement audio (BR.E): clip keys on audio clips and partial ranges — split, copy / paste, duplicate, cut, nudge, track move") {
  Fixture f;
  const doc::SampleRef* s = doc::findSample(*f.ctx.doc(), f.get(f.clip("Drums", 0)).sample);
  REQUIRE(s != nullptr);
  const double rate = s->rate;
  // Ctrl+E with a range: cut at both edges.
  rangeDrag(f, "Drums", kBar / 4, "Drums", kBar / 2);
  size_t h = f.history();
  CHECK(f.d.press("Ctrl+E") == KeyResult::Action);
  CHECK(f.history() == h + 1);
  CHECK(f.track("Drums").clips.size() == 5);
  CHECK(f.get(f.clip("Drums", 2)).contentStartFrame == doctest::Approx(1.0 * rate));
  CHECK(f.ctx.undo());

  // Ctrl+C over the range, Ctrl+V in the gap after bar 2: the piece plays 0.5 s … 1 s of the file.
  rangeDrag(f, "Drums", kBar / 4, "Drums", kBar / 2);
  CHECK(f.d.press("Ctrl+C") == KeyResult::Action);
  CHECK(f.track("Drums").clips.size() == 3);  // copying cuts nothing
  const Ticks at = 2 * kBar + kBar / 8;
  f.d.click(f.lane("Drums", at));
  REQUIRE(f.arr->selection().time.has_value());
  REQUIRE(f.arr->selection().time->start == at);
  CHECK(f.d.press("Ctrl+V") == KeyResult::Action);
  REQUIRE(f.track("Drums").clips.size() == 4);
  const doc::ClipSlot& pasted = f.track("Drums").clips[2];
  REQUIRE(pasted.audio != nullptr);
  CHECK(pasted.start() == at);
  CHECK(pasted.audio->contentStartFrame == doctest::Approx(0.5 * rate));
  CHECK(pasted.audio->seconds == doctest::Approx(0.5));
  CHECK(f.ctx.undo());

  // Ctrl+D over the range: the part right after it (overwriting what lay there), the range moved along.
  rangeDrag(f, "Drums", kBar / 4, "Drums", kBar / 2);
  h = f.history();
  CHECK(f.d.press("Ctrl+D") == KeyResult::Action);
  CHECK(f.history() == h + 1);
  CHECK(f.arr->selection().time->start == kBar / 2);
  bool found = false;
  for (const doc::ClipSlot& c : f.track("Drums").clips)
    if (c.start() == kBar / 2 && c.end() == 3 * kBar / 4) {
      found = true;
      CHECK(c.audio->contentStartFrame == doctest::Approx(0.5 * rate));
    }
  CHECK(found);
  CHECK(f.ctx.undo());

  // Ctrl+X over the range: the part removed, the rest stays where it played.
  rangeDrag(f, "Drums", kBar / 4, "Drums", kBar / 2);
  CHECK(f.d.press("Ctrl+X") == KeyResult::Action);
  for (const doc::ClipSlot& c : f.track("Drums").clips) CHECK((c.end() <= kBar / 4 || c.start() >= kBar / 2));
  CHECK(f.get(f.clip("Drums", 1)).contentStartFrame == doctest::Approx(1.0 * rate));
  CHECK(f.ctx.undo());

  // Whole audio clips: Alt+Right nudges off the grid, Up moves onto the audio track above (Drums ← Vox).
  const doc::ClipRef rev = f.clip("Drums", 2);
  const Ticks r0 = f.get(rev).start;
  f.d.click(f.title(rev, kBar / 8));
  CHECK(f.d.press("Alt+Right") == KeyResult::Action);
  CHECK(f.get(rev).start > r0);
  CHECK(f.ctx.undo());
  const doc::ClipRef vox = f.clip("Vox", 0);
  f.d.click(f.title(vox, kBar / 8));
  CHECK(f.d.press("Up") == KeyResult::Action);
  doc::TrackId on{};
  REQUIRE(f.find(vox.clip, &on) != nullptr);
  CHECK(on == f.track("Drums").id);
  CHECK(f.ctx.undo());

  // A double-click on an audio clip opens its view and leaves the keys with the arrangement: R reverses it.
  f.d.doubleClick(f.title(rev, kBar / 8));
  CHECK(f.view().visible());
  const Widget* focus = f.d.tree().focus();
  REQUIRE(focus != nullptr);
  CHECK((focus == f.arr || f.arr->isAncestorOf(*focus)));
  CHECK(f.d.press("R") == KeyResult::Action);
  CHECK_FALSE(f.get(rev).reverse);
}

TEST_CASE("render: arrangement-audio (waveforms, fades, crossfade, gain, reverse, missing, MIDI between) matches the golden") {
  checkGolden("arrangement-audio");
}

TEST_CASE("render: clip-view-audio (the audio clip view on a Re-Pitch clip) matches the golden") { checkGolden("clip-view-audio"); }

TEST_CASE("render: arrangement-audio-warp (SX.3: warped tags, a marker clip, a corner mark, fade curves on the waveform) "
          "matches the golden") {
  checkGolden("arrangement-audio-warp");
}

// ---- SX.3: the waveform shows what plays ----------------------------------------------------------------------------

namespace {

// The gain the clip player applies at tick t to lowered clip i of `tr` (doc::lowerAudioTrack: its clamped fades and
// crossfade), from the shared curves (pq/core/clip_envelope.h): the crossfade windows centred on the boundary, equal
// power unless `linear`, replacing the fade on their side; elsewhere the fade or, where it is shorter than 2 ms, the
// linear edge declick.
double loweredGain(const doc::AudioTrackDesc& tr, size_t i, const TempoMap& tm, double t, bool linear) {
  const doc::AudioClipDesc& d = tr.clips[i];
  const double s0 = static_cast<double>(d.start), s1 = static_cast<double>(d.start + d.length);
  const double dIn = d.declick ? tm.secondsToTicks(tm.ticksToSeconds(d.start) + kClipEdgeDeclickSeconds) - s0 : 0.0;
  const double dOut = d.declick ? s1 - tm.secondsToTicks(tm.ticksToSeconds(d.start + d.length) - kClipEdgeDeclickSeconds) : 0.0;
  double g = d.gain;
  if (d.crossfadeIn > 0) {
    const double a = s0 - static_cast<double>(d.crossfadeIn / 2), b = a + static_cast<double>(d.crossfadeIn);
    if (t >= a && t < b) g *= clipCrossfadeInShape((t - a) / (b - a), linear);
  } else {
    const bool declick = static_cast<double>(d.fadeIn) < dIn;
    const double f = declick ? dIn : static_cast<double>(d.fadeIn);
    if (t < s0 + f) g *= clipFadeInShape((t - s0) / f, declick ? 0.0 : d.fadeInCurve);
  }
  if (i + 1 < tr.clips.size() && tr.clips[i + 1].crossfadeIn > 0) {
    const doc::AudioClipDesc& n = tr.clips[i + 1];
    const double a = static_cast<double>(n.start) - static_cast<double>(n.crossfadeIn / 2), b = a + static_cast<double>(n.crossfadeIn);
    if (t >= a && t < b) g *= clipCrossfadeOutShape((t - a) / (b - a), linear);
  } else {
    const bool declick = static_cast<double>(d.fadeOut) < dOut;
    const double f = declick ? dOut : static_cast<double>(d.fadeOut);
    if (t >= s1 - f) g *= clipFadeOutShape((t - (s1 - f)) / f, declick ? 0.0 : d.fadeOutCurve);
  }
  return g;
}

// Every clip of track `name` drawn with the lowered gain: 400 ticks across each clip plus its edges' neighbourhoods.
void checkEnvelopes(Fixture& f, std::string_view name, bool linear) {
  const doc::Track& t = f.track(name);
  const std::optional<doc::TrackPath> path = doc::findTrack(*f.ctx.doc(), t.id);
  REQUIRE(path.has_value());
  const doc::AudioTrackDesc tr = doc::lowerAudioTrack(*f.ctx.doc(), *path);
  REQUIRE(tr.clips.size() == t.clips.size());
  const TempoMap& tm = f.ctx.doc()->timeline->tempoMap;
  f.d.step();  // (the view shows this snapshot)
  for (size_t i = 0; i < tr.clips.size(); ++i) {
    const doc::AudioClipDesc& d = tr.clips[i];
    const doc::ClipRef ref{t.id, t.clips[i].id};
    std::vector<double> ts;
    for (int k = 0; k < 400; ++k) ts.push_back(static_cast<double>(d.start) + static_cast<double>(d.length) * (k + 0.37) / 400.0);
    for (const double e : {1.0, 300.0, 900.0, 5000.0, 30000.0, 60000.0}) {
      ts.push_back(static_cast<double>(d.start) + e);
      ts.push_back(static_cast<double>(d.start + d.length) - e);
    }
    for (const double x : ts) {
      CAPTURE(i);
      CAPTURE(x);
      CHECK(f.arr->audioEnvelopeAt(ref, x) == doctest::Approx(loweredGain(tr, i, tm, x, linear)).epsilon(1e-6));
    }
  }
}

}  // namespace

TEST_CASE("arrangement audio (SX.3): the waveform is drawn with the lowered clip's gain law — fades (curves -1 / 0 / 1), "
          "the edge declick, crossfades (equal power; equal gain across a split)") {
  Fixture f;
  const doc::ClipRef beat = f.clip("Drums", 0), beat2 = f.clip("Drums", 1);
  auto run = [&](const doc::ops::EditResult& e) {
    REQUIRE(e.ok());
    REQUIRE(f.ctx.store().dispatch(e->command).ok());
  };
  // The fixture: a fade-in, a fade-out the crossfade into the -6 dB second clip replaces, a reversed clip (declicks).
  checkEnvelopes(f, "Drums", false);
  CHECK(f.arr->audioEnvelopeAt(beat2, static_cast<double>(f.get(beat2).start)) ==
        doctest::Approx(doc::audioClipGain(-6.0f) * std::sin(0.25 * std::numbers::pi)));
  // Without the crossfade the fade-out plays; each curve.
  run(doc::ops::setAudioClipCrossfade(*f.ctx.doc(), beat2, 0));
  for (const float curve : {-1.0f, 0.0f, 1.0f}) {
    run(doc::ops::setAudioClipFades(*f.ctx.doc(), beat, {kBar / 4, curve}, {kBar / 3, curve}));
    CAPTURE(curve);
    checkEnvelopes(f, "Drums", false);
  }
  // Half way through a linear fade-in: half the gain.
  run(doc::ops::setAudioClipFades(*f.ctx.doc(), beat, {kBar / 4, 0.0f}, {}));
  f.d.step();
  CHECK(f.arr->audioEnvelopeAt(beat, static_cast<double>(kBar / 8)) == doctest::Approx(0.5));
  // A split crossfaded back together continues one source law: equal gain (half each at the boundary, not 0.707).
  const Ticks at = kBar / 2;
  run(doc::ops::splitClips(*f.ctx.doc(), f.ctx.store().ids(), std::span<const doc::ClipRef>(&beat, 1), std::span<const Ticks>(&at, 1)));
  const doc::ClipRef right = f.clip("Drums", 1);
  REQUIRE(f.get(right).start == at);
  run(doc::ops::setAudioClipCrossfade(*f.ctx.doc(), right, kBar / 8));
  checkEnvelopes(f, "Drums", true);
  f.d.step();
  CHECK(f.arr->audioEnvelopeAt(right, static_cast<double>(at)) == doctest::Approx(0.5));
  CHECK(f.arr->audioEnvelopeAt(beat, static_cast<double>(at) - 1e-3) == doctest::Approx(0.5).epsilon(1e-6));
}

// AQ.21 (audit views-timeline-5): the layout of a clip was kept across tuning changes, and a tuning's drag (a Param change) did
// not repaint the lanes: a clip at +7 steps went on being drawn at 12-EDO's 1.498 while it played at 31-EDO's 1.169.
TEST_CASE("arrangement audio (AQ.21): a clip transposed in steps is drawn at the speed its tuning gives it, a dragged one's too") {
  Fixture f;
  const doc::ClipRef beat = f.clip("Drums", 0);
  const auto e = doc::ops::setAudioClipTranspose(*f.ctx.doc(), std::span<const doc::ClipRef>(&beat, 1), doc::AudioTranspose{.unit = doc::TransposeUnit::Steps, .steps = -7});
  REQUIRE(e.ok());
  REQUIRE(f.ctx.store().dispatch(e->command).ok());
  f.d.step();
  const doc::TuningId tuning = f.ctx.doc()->defaultTuning;
  const double t = 0.5 * static_cast<double>(kBar);
  auto played = [&] {
    const doc::Project& p = *f.ctx.doc();
    const doc::AudioClip& c = f.get(beat);
    REQUIRE(c.warp == doc::AudioWarp::Off);
    const double seconds = p.timeline->tempoMap.ticksToSeconds(kBar / 2) - p.timeline->tempoMap.ticksToSeconds(c.start);
    return c.contentStartFrame + seconds * doc::findSample(p, c.sample)->rate * doc::audioRateRatio(p, *doc::findTrack(p, beat.track), c);
  };
  const double in12 = f.arr->audioDrawnFrameAt(beat, t);
  CHECK(in12 == doctest::Approx(played()).epsilon(1e-6));
  doc::TuningDef edo31;
  edo31.system = tuning::Edo::make(31).value();
  REQUIRE(f.ctx.store().dispatch(doc::SetTuningDef{tuning, edo31}).ok());
  CHECK(f.arr->audioDrawnFrameAt(beat, t) == doctest::Approx(played()).epsilon(1e-6));
  CHECK(f.arr->audioDrawnFrameAt(beat, t) > 1.2 * in12);
  // A drag, several steps to a frame: every step repaints, and the last is what is drawn.
  const IRect lanes = f.arr->lanesViewport();
  for (int frame = 0; frame < 3; ++frame) {
    f.d.step();
    for (int step = 0; step < 4; ++step) {
      f.d.tree().damage().clear();
      REQUIRE(f.ctx.store().dispatch(doc::SetTuningParam{tuning, doc::ParamKind::TuningEquave, 1190.0 - 10.0 * (4 * frame + step)}).ok());
      bool repainted = f.d.tree().damage().full();
      for (const ClipRect& r : f.d.tree().damage().rects())
        repainted = repainted || (r.x0 <= lanes.x && r.y0 <= lanes.y && r.x1 >= lanes.right() && r.y1 >= lanes.bottom());
      CHECK(repainted);
    }
    CHECK(f.arr->audioDrawnFrameAt(beat, t) == doctest::Approx(played()).epsilon(1e-6));
  }
}

TEST_CASE("arrangement audio (SX.3): a warped clip's waveform follows its warp markers, as the clip view maps them") {
  Fixture f;
  const doc::ClipRef beat = f.clip("Drums", 0);
  auto run = [&](const doc::ops::EditResult& e) {
    REQUIRE(e.ok());
    REQUIRE(f.ctx.store().dispatch(e->command).ok());
  };
  run(doc::ops::setAudioClipWarp(*f.ctx.doc(), std::span<const doc::ClipRef>(&beat, 1), doc::AudioWarp::ComplexPro, 120.0));
  const Ticks c0 = f.get(beat).contentStart;
  for (const Ticks t : {c0 + kPpq, c0 + 2 * kPpq, c0 + 3 * kPpq}) run(doc::ops::addWarpMarker(*f.ctx.doc(), beat, t));
  run(doc::ops::moveWarpMarker(*f.ctx.doc(), beat, 1, c0 + 2 * kPpq + kPpq / 2));
  f.d.step();
  const doc::AudioClip& c = f.get(beat);
  const doc::SampleRef* s = doc::findSample(*f.ctx.doc(), c.sample);
  REQUIRE(s != nullptr);
  const double fpt = doc::framesPerContentTick(s->rate, c.sourceBpm);
  double bent = 0.0;
  for (int k = 0; k < 200; ++k) {
    const double t = static_cast<double>(c.start) + static_cast<double>(c.length) * (k + 0.5) / 200.0;
    const double content = static_cast<double>(c.contentStart) + (t - static_cast<double>(c.start));
    // The clip view's mapping (AudioClipView::frameOf): doc::warpFrameAt through the markers.
    const double want = doc::warpFrameAt(c, s->rate, content);
    CAPTURE(t);
    CHECK(f.arr->audioDrawnFrameAt(beat, t) == doctest::Approx(want).epsilon(1e-9));
    bent = std::max(bent, std::abs(want - content * fpt));
  }
  CHECK(bent > 1000.0);  // the markers moved the audio (the one-slope mapping was off by this much)
}

// GR.13 / GL.3: a clip's anchors are its own points and the groove's divisions inside it. The Drums track's groove: a 1.5-beat cycle whose middle plays late, so
// the boundary between its first two clips (beat 4) plays 1/6 beat later.
namespace {
struct Gr13 {
  pq::WarpPool pool;
  pq::TimeWarp R;
  doc::GrooveSection region;
  doc::TrackId track;
  explicit Gr13(doc::TrackId t) : track(t) {
    constexpr Ticks P = kPpq * 3 / 2;
    region.range = {0, 64 * P};
    region.groove.beat.period = P;
    region.groove.beat = doc::grooveSwing(doc::grooveDivide(P, 2), 1.0 / 3.0);  // P / 2 plays at 2 P / 3
    const pq::WarpCycleId cy = pool.addCycle(P, std::vector<pq::WarpNode>{{P / 2, P * 2 / 3}});
    R = pool.view(pool.addWarp(std::vector<pq::WarpPiece>{{cy, 0, 64 * P, 0}}));
  }
};
}  // namespace

TEST_CASE("arrangement audio (GR.13 / GL.3): a clip under a groove is drawn where the groove plays it — its box at "
          "[R(start), R(end)), its markers and the groove's divisions at R, straight lines between them (what plays)") {
  Fixture f;
  const doc::ClipRef beat = f.clip("Drums", 0), second = f.clip("Drums", 1);
  auto run = [&](const doc::ops::EditResult& e) {
    REQUIRE(e.ok());
    REQUIRE(f.ctx.store().dispatch(e->command).ok());
  };
  run(doc::ops::setAudioClipWarp(*f.ctx.doc(), std::span<const doc::ClipRef>(&beat, 1), doc::AudioWarp::RePitch, 120.0));
  const Ticks c0 = f.get(beat).contentStart;
  const Ticks m1 = kPpq * 3 / 4, m2 = 2 * kPpq + kPpq / 4;  // (offsets into the clip)
  for (const Ticks m : {m1, m2}) run(doc::ops::addWarpMarker(*f.ctx.doc(), beat, c0 + m));
  f.d.step();
  const IRect plainFirst = f.arr->clipRect(beat), plainSecond = f.arr->clipRect(second);
  const Gr13 g(beat.track);
  (void)groove_test::trackGroove(f.ctx.store(), g.track, {g.region});  // GL.5: the track's own groove
  f.d.step();
  const doc::AudioClip& c = f.get(beat);
  const doc::SampleRef* s = doc::findSample(*f.ctx.doc(), c.sample);
  REQUIRE(s != nullptr);
  const Ticks start = c.start, end = c.start + c.length;
  REQUIRE(f.get(second).start == end);
  REQUIRE(g.R.fwd(end) - end > kPpq / 8);  // the boundary is moved

  // The boxes: the first clip ends, and the second starts, where the groove plays the boundary; they stay adjacent.
  const IRect first = f.arr->clipRect(beat), next = f.arr->clipRect(second);
  const auto px = [&](Ticks t) { return static_cast<int32_t>(std::round(f.arr->xOfTick(static_cast<double>(t)))); };
  CHECK(first.x == px(g.R.fwd(start)));
  CHECK(std::abs(first.right() - px(g.R.fwd(end))) <= 1);
  CHECK(next.x == first.right());
  CHECK(first.right() > plainFirst.right() + 3);
  CHECK(next.x > plainSecond.x + 3);
  CHECK(first.y == plainFirst.y);

  // The waveform: straight lines through (R(anchor), anchor) for the clip's anchors: its ends, its markers, the
  // groove's divisions (every P / 2; one within 1/8 of a division of a marker gives way to it). (The fixture
  // crossfades the two clips: the window's left edge is an anchor of the first clip too.)
  const Ticks xf = f.get(second).crossfadeIn, div = kPpq * 3 / 4;
  std::vector<Ticks> anchors{start, start + m1, start + m2};
  if (xf > 0) anchors.push_back(end - xf / 2);
  anchors.push_back(end);
  for (Ticks d = (start / div + 1) * div; d < end; d += div) {
    bool nearMarker = false;
    for (const Ticks m : {start + m1, start + m2}) nearMarker = nearMarker || (d != m && std::abs(d - m) < div / 8);
    if (!nearMarker) anchors.push_back(d);
  }
  std::sort(anchors.begin(), anchors.end());
  anchors.erase(std::unique(anchors.begin(), anchors.end()), anchors.end());
  auto written = [&](double t) {
    size_t k = 1;
    while (k + 1 < anchors.size() && t >= static_cast<double>(g.R.fwd(anchors[k]))) ++k;
    const double y0 = static_cast<double>(g.R.fwd(anchors[k - 1])), y1 = static_cast<double>(g.R.fwd(anchors[k]));
    return static_cast<double>(anchors[k - 1]) + (t - y0) * static_cast<double>(anchors[k] - anchors[k - 1]) / (y1 - y0);
  };
  double moved = 0.0, offGroove = 0.0;  // (offGroove: how far from reading every tick through R itself)
  int checked = 0;
  const double p0 = static_cast<double>(g.R.fwd(start)), p1 = static_cast<double>(g.R.fwd(end));
  for (int k = 0; k < 200; ++k) {
    const double t = p0 + (p1 - p0) * (k + 0.5) / 200.0;
    const double x = written(t);
    const double want = doc::warpFrameAt(c, s->rate, static_cast<double>(c.contentStart) + (x - static_cast<double>(start)));
    CAPTURE(t);
    CHECK(f.arr->audioDrawnFrameAt(beat, t) == doctest::Approx(want).epsilon(1e-9));
    moved = std::max(moved, std::abs(want - doc::warpFrameAt(c, s->rate, static_cast<double>(c.contentStart) + (t - static_cast<double>(start)))));
    const double viaGroove = static_cast<double>(g.R.inv(static_cast<Ticks>(t)));
    offGroove = std::max(offGroove, std::abs(x - viaGroove));
    ++checked;
  }
  CHECK(checked == 200);
  CHECK(moved > 1000.0);                                  // the groove moved the drawn audio
  CHECK(offGroove < 2.0);  // GL.3: the divisions are anchors, so the clip follows R itself (to a tick)
  // Each marker is drawn at R(marker).
  for (const Ticks m : {m1, m2})
    CHECK(f.arr->audioDrawnFrameAt(beat, static_cast<double>(g.R.fwd(start + m))) ==
          doctest::Approx(doc::warpFrameAt(c, s->rate, static_cast<double>(c.contentStart + m))).epsilon(1e-9));
}

TEST_CASE("arrangement audio (GR.13, real dispatch): a press where the groove draws a clip takes that clip; a Warp Off clip "
          "is moved whole (its audio at its own rate from R(start))") {
  Fixture f;
  const doc::ClipRef beat = f.clip("Drums", 0), second = f.clip("Drums", 1);
  auto run = [&](const doc::ops::EditResult& e) {
    REQUIRE(e.ok());
    REQUIRE(f.ctx.store().dispatch(e->command).ok());
  };
  const Gr13 g(beat.track);
  (void)groove_test::trackGroove(f.ctx.store(), g.track, {g.region});  // GL.5: the track's own groove
  f.d.step();
  const doc::AudioClip& a = f.get(beat);
  const doc::AudioClip& b = f.get(second);
  const Ticks boundary = b.start, played = g.R.fwd(boundary);
  REQUIRE(played - boundary > kPpq / 8);
  const IRect first = f.arr->clipRect(beat), next = f.arr->clipRect(second);
  CHECK(next.x == static_cast<int32_t>(std::round(f.arr->xOfTick(static_cast<double>(played)))));
  // Between the written boundary and where it plays, the first clip is drawn: a press there selects it.
  const float y = static_cast<float>(first.y + 7);
  f.d.click({f.arr->xOfTick(static_cast<double>(boundary + (played - boundary) / 2)), y});
  CHECK(f.arr->clipSelected(beat.clip));
  CHECK_FALSE(f.arr->clipSelected(second.clip));
  f.d.click({f.arr->xOfTick(static_cast<double>(played + kPpq / 8)), y});
  CHECK(f.arr->clipSelected(second.clip));
  CHECK_FALSE(f.arr->clipSelected(beat.clip));
  // Warp Off (the fixture's clips): the second clip's audio starts at R(start) and runs at its own rate.
  REQUIRE(b.warp == doc::AudioWarp::Off);
  const doc::SampleRef* s = doc::findSample(*f.ctx.doc(), b.sample);
  REQUIRE(s != nullptr);
  const TempoMap& tm = f.ctx.doc()->timeline->tempoMap;
  for (const Ticks dt : {kPpq / 16, kPpq / 2, kPpq}) {
    const double sec = tm.ticksToSeconds(played + dt) - tm.ticksToSeconds(played);
    CHECK(f.arr->audioDrawnFrameAt(second, static_cast<double>(played + dt)) ==
          doctest::Approx(b.contentStartFrame + sec * s->rate).epsilon(1e-9));
  }
  (void)a;
}

// ---- WF.1: zoom to the samples ---------------------------------------------------------------------------------------

TEST_CASE("audio clip view (WF.1, real dispatch): the wheel zooms about the pointer down to single samples (the body gives "
          "way to the signal: the curve, a dot per sample), Shift + wheel scrolls, the time ruler drags the view and a "
          "double-click on it shows the whole sample; nothing is an undo step") {
  Fixture f(1280, 900);
  if (auto* body = dynamic_cast<Splitter*>(f.d.find("main/body"))) body->setPosition(420.0f);
  const doc::ClipRef rev = f.clip("Drums", 2);  // warp Off: the file's frames on the axis
  f.ctx.setDetailVisible(true);
  f.ctx.setDetailClip(rev);
  f.d.tree().layoutNow();
  REQUIRE(f.d.enableGpu().ok());
  f.d.tree().invalidateAll();
  f.d.step();
  AudioClipView& v = f.view();
  REQUIRE(v.hasClip());
  const doc::SampleRef* s = doc::findSample(*f.ctx.doc(), v.clip()->sample);
  REQUIRE(s != nullptr);
  const auto frames = static_cast<double>(s->frames);
  const IRect w = v.sampleRect();
  REQUIRE(w.w > 200);
  AudioClipView::SampleView sv = v.sampleView();
  CHECK(sv.z0 == 0.0);
  CHECK(sv.z1 == 1.0);
  CHECK(static_cast<int32_t>(sv.signal.columns) >= w.w / 2);  // the whole file: its columns'
  CHECK_FALSE(sv.signal.curve);                              // min and max
  const size_t h = f.history();
  const Vec2 p{static_cast<float>(w.x) + 0.3f * static_cast<float>(w.w), static_cast<float>(w.y + w.h / 2)};
  for (int i = 0; i < 70; ++i) (void)f.d.wheel(p, 1.0f);
  f.d.step();
  sv = v.sampleView();
  const double pxPerSample = static_cast<double>(w.w) / ((sv.z1 - sv.z0) * frames);
  CHECK(pxPerSample >= 32.0);
  CHECK(pxPerSample <= 64.01);
  CHECK(sv.z0 + 0.3 * (sv.z1 - sv.z0) == doctest::Approx(0.3).epsilon(1e-4));  // the frame under the pointer stays
  CHECK(sv.signal.level == -1);
  CHECK(sv.signal.curve);
  CHECK_FALSE(sv.signal.approx);
  CHECK(sv.signal.dots >= 4);
  // Two neighbouring samples are that many px apart on the axis the markers use too.
  const double f0 = std::floor((sv.z0 + 0.5 * (sv.z1 - sv.z0)) * frames);
  CHECK(static_cast<double>(v.xOfFrame(f0 + 1.0) - v.xOfFrame(f0)) == doctest::Approx(pxPerSample).epsilon(0.01));
  // Shift + wheel down: right by an eighth of the view.
  const double span = sv.z1 - sv.z0;
  CHECK(f.d.wheel(p, -1.0f, 0.0f, mod::kShift));
  CHECK(v.sampleView().z0 == doctest::Approx(sv.z0 + span * 0.125).epsilon(1e-9));
  // The time ruler: a drag to the left scrolls right by as much; a double-click shows the whole sample.
  sv = v.sampleView();
  const IRect tr = v.timeRulerRect();
  REQUIRE(tr.h > 0);
  const float ty = static_cast<float>(tr.y + tr.h / 2);
  f.d.drag({static_cast<float>(tr.x + 300), ty}, {static_cast<float>(tr.x + 200), ty}, 5);
  CHECK(v.sampleView().z0 == doctest::Approx(sv.z0 + span * 100.0 / w.w).epsilon(1e-6));
  CHECK(v.sampleView().z1 - v.sampleView().z0 == doctest::Approx(span).epsilon(1e-9));
  f.d.doubleClick({static_cast<float>(tr.x + 300), ty});
  CHECK(v.sampleView().z0 == 0.0);
  CHECK(v.sampleView().z1 == 1.0);
  CHECK(f.history() == h);
  // Half way in (12 frames per px): the samples' columns, not the curve yet.
  for (int i = 0; i < 40 && static_cast<double>(w.w) / ((v.sampleView().z1 - v.sampleView().z0) * frames) < 1.0 / 12.5; ++i) (void)f.d.wheel(p, 1.0f);
  f.d.step();
  sv = v.sampleView();
  const double fpp = (sv.z1 - sv.z0) * frames / w.w;
  CHECK(fpp > 2.0);
  CHECK(sv.signal.level == -1);
  CHECK_FALSE(sv.signal.curve);
  CHECK(sv.signal.dots == 0);
}

// WF.2 (WF.1's leftover): no edge scroll while dragging in the clip view.
TEST_CASE("audio clip view (WF.2, real dispatch): the start marker held past the display's side scrolls the zoomed view, "
          "frame by frame, and stays under the pointer (one undo step); at fit nothing scrolls") {
  Fixture f(1280, 900);
  if (auto* body = dynamic_cast<Splitter*>(f.d.find("main/body"))) body->setPosition(420.0f);
  const doc::ClipRef rev = f.clip("Drums", 2);  // warp Off: the file's frames on the axis; 1.5 s of a 2 s file
  f.ctx.setDetailVisible(true);
  f.ctx.setDetailClip(rev);
  f.d.tree().layoutNow();
  REQUIRE(f.d.enableGpu().ok());
  f.d.tree().invalidateAll();
  f.d.step();
  AudioClipView& v = f.view();
  REQUIRE(v.hasClip());
  const doc::SampleRef* s = doc::findSample(*f.ctx.doc(), v.clip()->sample);
  REQUIRE(s != nullptr);
  const IRect w = v.sampleRect(), ru = v.rulerRect();
  REQUIRE(w.w > 200);
  REQUIRE(ru.h > 0);
  const float my = static_cast<float>(ru.y + ru.h / 2);
  auto frameAtX = [&](float x) {
    const double x0 = v.xOfFrame(0.0), x1 = v.xOfFrame(1000.0);
    return (static_cast<double>(x) - x0) / (x1 - x0) * 1000.0;
  };
  const double start0 = v.startMarkerFrame();
  // At fit: the marker dragged past the right side and held — the view stays the whole sample.
  {
    const Vec2 a{v.xOfFrame(start0), my}, out{static_cast<float>(w.right()) + 30.0f, my};
    f.d.move(a);
    f.d.down(a);
    f.d.move({out.x - 1.0f, out.y});
    f.d.move(out);
    f.d.advance(0.2);
    CHECK(v.sampleView().z0 == 0.0);
    CHECK(v.sampleView().z1 == 1.0);
    f.d.up(out);
    f.d.step();
    REQUIRE(f.ctx.undo());
    f.d.step();
    CHECK(v.startMarkerFrame() == doctest::Approx(start0));
  }
  // Zoomed in ten notches about the marker: it sits in view, a tenth of the sample shown.
  const Vec2 at{std::clamp(v.xOfFrame(start0), static_cast<float>(w.x), static_cast<float>(w.right()) - 1.0f), static_cast<float>(w.y + w.h / 2)};
  for (int i = 0; i < 10; ++i) (void)f.d.wheel(at, 1.0f);
  f.d.step();
  const AudioClipView::SampleView z = v.sampleView();
  const double span = z.z1 - z.z0;
  REQUIRE(span < 0.12);
  const float mx = v.xOfFrame(start0);
  REQUIRE(mx >= static_cast<float>(w.x) - 1.0f);
  REQUIRE(mx < static_cast<float>(w.right()));
  const size_t h = f.history();
  // Inside the display nothing scrolls: the marker moves with the pointer.
  const Vec2 a{mx, my}, in{mx + 40.0f, my};
  f.d.move(a);
  f.d.down(a);
  f.d.move({in.x - 1.0f, in.y});
  f.d.move(in);
  f.d.advance(0.1);
  CHECK(v.sampleView().z0 == z.z0);
  const double limit = static_cast<double>(s->frames) - v.clip()->seconds * s->rate * std::exp2(700.0 / 1200.0);  // (+7 st)
  CHECK(v.startMarkerFrame() == doctest::Approx(std::min(limit, start0 + frameAtX(in.x) - frameAtX(a.x))).epsilon(1e-3));
  // Past the right side, 8 % of the display out, and held there: the view scrolls right 8 % of itself per 1 / 60 s.
  const Vec2 out{static_cast<float>(w.right()) + 0.08f * static_cast<float>(w.w), my};
  f.d.move(out);
  CHECK(v.sampleView().z0 == z.z0);  // (a move alone scrolls nothing: the frames do)
  f.d.advance(6.0 / 60.0);
  const AudioClipView::SampleView z2 = v.sampleView();
  CHECK(z2.z0 > z.z0 + 0.3 * span);
  CHECK(z2.z0 < z.z0 + 0.7 * span);
  CHECK(z2.z1 - z2.z0 == doctest::Approx(span).epsilon(1e-9));
  // The marker is where the pointer is on the scrolled view (or at the end of what the file allows).
  const double want = std::min(limit, start0 + frameAtX(out.x) - (start0));
  CHECK(v.startMarkerFrame() == doctest::Approx(std::min(limit, frameAtX(out.x))).epsilon(2e-3));
  (void)want;
  // Back inside: the scrolling stops.
  f.d.move({static_cast<float>(w.x) + 0.5f * static_cast<float>(w.w), my});
  const double held = v.sampleView().z0;
  f.d.advance(0.1);
  CHECK(v.sampleView().z0 == held);
  f.d.up({static_cast<float>(w.x) + 0.5f * static_cast<float>(w.w), my});
  f.d.step();
  CHECK(f.history() == h + 1);  // the whole drag: one step
  REQUIRE(f.ctx.undo());
  f.d.step();
  CHECK(v.startMarkerFrame() == doctest::Approx(start0));
  CHECK(v.sampleView().z0 == held);  // (the view is view state)
}

TEST_CASE("arrangement audio (WF.1): the arrangement zooms in to the samples (>= 32 px per sample) — the curve with a dot "
          "per sample, from the samples, a second into the clip") {
  Fixture f;
  REQUIRE(f.d.enableGpu().ok());
  const doc::ClipRef beat = f.clip("Drums", 0);
  const doc::AudioClip c = f.get(beat);
  const doc::SampleRef* s = doc::findSample(*f.ctx.doc(), c.sample);
  REQUIRE(s != nullptr);
  namespace am = pq::views::arrangement_metrics;
  // The deepest zoom, the view starting a quarter note into the clip (its left edge is then 14 million px to the left:
  // far past the whole pixels a float holds).
  f.arr->setTimeView(static_cast<double>(c.start + kPpq), am::kMaxPxPerTick);
  f.d.tree().invalidateAll();
  f.d.step();
  CHECK(f.arr->pxPerTick() == doctest::Approx(am::kMaxPxPerTick));
  const TempoMap& tm = f.ctx.doc()->timeline->tempoMap;
  const double secondsPerTick = (tm.ticksToSeconds(c.start + 2 * kPpq) - tm.ticksToSeconds(c.start + kPpq)) / static_cast<double>(kPpq);
  const double pxPerSample = f.arr->devicePxPerTick() / (secondsPerTick * s->rate);
  MESSAGE("deepest zoom: " << pxPerSample << " px per sample");
  CHECK(pxPerSample >= 32.0);
  const ArrangementView::Stats& st = f.arr->stats();
  CHECK(st.wavesDirect >= 1);
  CHECK(st.waveSampleDraws >= 1);
  CHECK(st.waveCurveDraws >= 1);
  CHECK(st.waveApprox == 0);
  // A dot per sample in view (the lanes' width over the px per sample, give or take the ends).
  const double expect = static_cast<double>(f.arr->lanesViewport().w) / pxPerSample;
  CHECK(static_cast<double>(st.waveDots) >= expect - 1.0);
  CHECK(static_cast<double>(st.waveDots) <= expect + 4.0);
  // 16 px per sample, further along: still the curve and the dots, nothing stretched.
  f.arr->setTimeView(static_cast<double>(c.start + kPpq + kPpq / 3), am::kMaxPxPerTick * 16.0 / pxPerSample);
  f.d.tree().invalidateAll();
  f.d.step();
  CHECK(st.waveCurveDraws >= 1);
  CHECK(st.waveApprox == 0);
  CHECK(st.waveDots > 0);
}

// BR23.A (ticket 2026-12-22_17-08-03): Ctrl+E cuts an audio clip where it was clicked, nothing highlighted, in every
// mode of the rows: as they are, in groove mode (a click on a groove selects the groove's bars: the cut went to their
// edges, so nothing was cut) and in automation mode (a click over the clips left no marker at all).
TEST_CASE("arrangement audio (BR23.A, real dispatch): Ctrl+E cuts the clip at the click: plain, in groove mode, in automation mode") {
  Fixture f;
  const doc::ClipRef beat = f.clip("Drums", 0);
  const Ticks at = f.get(beat).start + kBar / 2;
  const size_t n0 = f.track("Drums").clips.size();
  auto cutAt = [&](const char* what) {
    INFO(what);
    const size_t h = f.history();
    f.d.click(f.body(beat, kBar / 2));
    f.d.step();
    f.d.tree().layoutNow();
    CHECK(f.history() == h);
    CHECK(f.d.press("Ctrl+E") != KeyResult::Unhandled);  // (the groove window hands it on when it has the keys)
    CHECK(f.history() == h + 1);
    REQUIRE(f.track("Drums").clips.size() == n0 + 1);
    CHECK(f.track("Drums").clips[0].end() == at);
    CHECK(f.track("Drums").clips[1].start() == at);
    REQUIRE(f.ctx.undo());
    CHECK(f.track("Drums").clips.size() == n0);
  };
  cutAt("plain");
  const doc::GrooveLayers swung = [] {
    doc::GrooveLayers l;
    l.beat = doc::grooveSwing(doc::grooveDivide(kPpq, 2), 0.2);
    return l;
  }();
  (void)groove_test::trackGroove(f.ctx.store(), beat.track, {groove_test::section({0, 2 * kBar}, swung)});
  f.arr->setGrooveMode(true);
  f.d.step();
  cutAt("groove mode, the window opens on the groove");
  cutAt("groove mode, the window is open on it");
  f.arr->setGrooveMode(false);
  f.d.tree().setFocus(f.arr);
  REQUIRE(f.d.press("A") == KeyResult::Action);
  f.d.tree().layoutNow();
  cutAt("automation mode");
}

// TB.10: two projects open side by side share the clipboards, as the app's tabs do. In the second one the ids of the first
// name other things.
namespace {
struct Other : Fixture {
  explicit Other(const std::shared_ptr<Clipboards>& shared) {
    ctx.setClipboards(shared);
    ctx.newProject();
    for (const auto& [kind, name] : {std::pair{doc::TrackKind::Midi, "Notes"}, std::pair{doc::TrackKind::Audio, "Sound"}}) {
      const auto e = doc::ops::createTrack(*ctx.doc(), ctx.store().ids(), kind, {}, name);
      REQUIRE(e.ok());
      REQUIRE(ctx.store().dispatch(e->command).ok());
    }
    for (int i = 0; i < 8; ++i) {
      doc::SampleRef r;
      r.id = ctx.store().ids().sample();
      r.displayName = "other " + std::to_string(i);
      r.path = "Z:/none/" + r.displayName + ".wav";
      REQUIRE(ctx.store().dispatch(doc::AddSample{r}).ok());
    }
    arr->setTimeView(0.0, 16.0 / static_cast<double>(kBar));  // some 50 bars in view
    d.tree().layoutNow();
    d.step();
  }
  // Ctrl+V at `at` on a track, one undo step: the clip that came.
  doc::ClipSlot paste(std::string_view on, Ticks at) {
    const size_t n = track(on).clips.size(), h = history();
    d.click(lane(on, at));
    CHECK(d.press("Ctrl+V") == KeyResult::Action);
    CHECK(history() == h + 1);
    REQUIRE(track(on).clips.size() == n + 1);
    return track(on).clips.back();
  }
};
}  // namespace

TEST_CASE("arrangement audio (TB.10, real dispatch): a clip copied in one project is pasted in another with its sample and in the tuning "
          "it was heard in; the first may be closed; a take of an unsaved project comes along") {
  namespace fs = std::filesystem;
  const auto shared = std::make_shared<Clipboards>();
  Other b(shared);
  auto a = std::make_unique<Fixture>();
  a->ctx.setClipboards(shared);
  const auto copy = [&](std::string_view track) {
    a->d.click(a->lane("Vox", 2 * kBar + kBar / 2));  // (closes the panel of the clip clicked before, which lies over the rows below)
    a->d.step();
    const doc::ClipRef r = a->clip(track, 0);
    const IRect box = a->arr->clipRect(r);
    a->d.click({static_cast<float>(box.x + 20), static_cast<float>(box.y + 7)});
    CHECK(a->d.press("Ctrl+C") == KeyResult::Action);
  };
  const size_t samples = doc::samplesOf(*b.ctx.doc()).size(), tunings = b.ctx.doc()->tunings->size();

  // An audio clip: its file is this project's too, once. Nothing in it asks for a tuning.
  copy("Drums");
  const doc::AudioClip was = a->get(a->clip("Drums", 0));
  const doc::AudioClip one = *b.paste("Sound", kBar).audio;
  CHECK(b.ctx.status() == "Paste: 1 sample added to the project");
  CHECK(one.tuning == doc::TuningAssignment::inherit());
  CHECK(one.warp == was.warp);
  const doc::SampleRef* there = doc::findSample(*a->ctx.doc(), was.sample);
  const doc::SampleRef* now = doc::findSample(*b.ctx.doc(), one.sample);
  REQUIRE(there != nullptr);
  REQUIRE(now != nullptr);
  CHECK(now->displayName == there->displayName);
  CHECK(fs::exists(fs::path(std::u8string(now->path.begin(), now->path.end()))));
  CHECK(b.paste("Sound", 6 * kBar).audio->sample == one.sample);
  CHECK(doc::samplesOf(*b.ctx.doc()).size() == samples + 1);
  // Onto a MIDI track: nothing, and no sample is left behind.
  REQUIRE(b.ctx.undo());
  REQUIRE(b.ctx.undo());
  CHECK(doc::samplesOf(*b.ctx.doc()).size() == samples);
  const doc::Snapshot before = b.ctx.doc();
  b.d.click(b.lane("Notes", kBar));
  (void)b.d.press("Ctrl+V");
  size_t audio = 0;
  doc::forEachTrack(*b.ctx.doc(), [&](const doc::Track& t, const doc::Track*) { audio += t.kind == doc::TrackKind::Audio ? 1 : 0; });
  if (audio > 0 && b.ctx.doc() != before) FAIL_CHECK("an audio clip went onto a MIDI track, or a sample was left behind");
  CHECK(b.ctx.status().find("no track of their kind") != std::string::npos);

  // The first project plays 19-EDO: its clips keep it here, in a tuning added once under its name.
  doc::TuningDef nineteen;
  nineteen.system = *tuning::Edo::make(19);
  const auto add = doc::ops::addMainTuning(*a->ctx.doc(), a->ctx.store().ids(), "Nineteen", nineteen, doc::Colour{0x123456});
  REQUIRE(add.ok());
  REQUIRE(a->ctx.store().dispatch(add->command).ok());
  REQUIRE(a->ctx.store().dispatch(doc::SetDefaultTuning{add->tunings.at(0)}).ok());
  const doc::TrackPath keys = *doc::findTrack(*a->ctx.doc(), a->track("Keys").id);
  REQUIRE(doc::effectiveTuning(*a->ctx.doc(), keys)->edo()->n() == 19);
  copy("Keys");
  const doc::ClipSlot chords = b.paste("Notes", kBar);
  CHECK(b.ctx.status() == "Paste: 1 tuning added to the project");
  REQUIRE(chords.clip->tuning.mode == doc::TuningMode::Main);
  const doc::TuningSlot* t = doc::findTuning(*b.ctx.doc(), chords.clip->tuning.main);
  REQUIRE(t != nullptr);
  CHECK(t->name == "Nineteen");
  CHECK(t->def == nineteen);
  CHECK(chords.clip->notes.size() == a->track("Keys").clips.front().clip->notes.size());
  CHECK(b.paste("Notes", 9 * kBar).clip->tuning.main == t->id);
  CHECK(b.ctx.doc()->tunings->size() == tunings + 1);
  // Where the track already plays in it, the clip goes on following its track.
  REQUIRE(b.ctx.store().dispatch(doc::SetDefaultTuning{t->id}).ok());
  CHECK(b.paste("Notes", 17 * kBar).clip->tuning == doc::TuningAssignment::inherit());
  // A tuning of its own stays one; steps of an audio clip ask for theirs.
  REQUIRE(a->ctx.store().dispatch(doc::SetClipTuning{a->clip("Keys", 0), doc::TuningAssignment::mainTuning(add->tunings.at(0))}).ok());
  a->d.step();
  copy("Keys");
  CHECK(b.paste("Notes", 25 * kBar).clip->tuning == doc::TuningAssignment::mainTuning(t->id));
  REQUIRE(b.ctx.store().dispatch(doc::SetDefaultTuning{b.ctx.doc()->tunings->front()->id}).ok());
  REQUIRE(b.ctx.doc()->tunings->front()->id != t->id);
  doc::AudioClip up = was;
  up.warp = doc::AudioWarp::Off;
  up.transpose = {};  // (Steps)
  up.transpose.steps = 3;
  ClipClipboard cb;
  doc::ClipSlot slot;
  slot.id = up.id;
  up.start = 0;
  slot.audio = std::make_shared<const doc::AudioClip>(up);
  cb.clips.push_back({0, slot, a->track("Drums").id, 0, nullptr});
  cb.length = up.length;
  a->ctx.setClipClipboard(cb);
  const doc::ClipSlot third = b.paste("Sound", kBar);
  CHECK(third.audio->transpose.steps == 3);
  CHECK(third.audio->tuning == doc::TuningAssignment::mainTuning(t->id));

  // A take of the first project, never saved; that project is closed and its folder goes.
  const fs::path home = fs::temp_directory_path() / "pq_test_carry_clips";
  std::error_code ec;
  fs::remove_all(home, ec);
  const auto u8 = [](const fs::path& p) {
    const std::u8string s = p.generic_u8string();
    return std::string(s.begin(), s.end());
  };
  for (const char* d : {"a/1", "b/2"}) fs::create_directories(home / d);
  std::ofstream(home / "a/1/take.wav", std::ios::binary) << "a take, as bytes";
  shared->setFolder(u8(home / "clipboard"));
  const auto unsaved = [&](ViewContext& c, const char* root, const char* dir) {
    ViewContext::UnsavedRecordings un;
    un.root = u8(home / root);
    un.current = u8(home / root / dir);
    c.setUnsavedRecordings(un);
  };
  unsaved(a->ctx, "a", "1");
  unsaved(b.ctx, "b", "2");
  doc::SampleRef take;
  take.id = a->ctx.store().ids().sample();
  take.displayName = "take";
  take.path = u8(home / "a/1/take.wav");
  REQUIRE(a->ctx.store().dispatch(doc::AddSample{take}).ok());
  up.sample = take.id;
  up.transpose.steps = 0;
  slot.audio = std::make_shared<const doc::AudioClip>(up);
  cb.clips.front().clip = slot;
  a->ctx.setClipClipboard(cb);
  a.reset();
  fs::remove_all(home / "a", ec);
  const doc::ClipSlot recorded = b.paste("Sound", 40 * kBar);
  const doc::SampleRef* mine = doc::findSample(*b.ctx.doc(), recorded.audio->sample);
  REQUIRE(mine != nullptr);
  CHECK(mine->displayName == "take");
  CHECK(fs::exists(home / "b/2/take.wav"));
  CHECK(fs::equivalent(fs::path(std::u8string(mine->path.begin(), mine->path.end())), home / "b/2/take.wav"));
  CHECK(fs::exists(home / "clipboard"));
  b.ctx.setClipClipboard({});  // the clipboard's own link goes with the entry
  CHECK_FALSE(fs::exists(home / "clipboard"));
  fs::remove_all(home, ec);
}

TEST_CASE("arrangement audio (real dispatch): a clip pasted in another project brings its tuning's automation, and plays straight in no tuning that has some") {
  const auto shared = std::make_shared<Clipboards>();
  Other b(shared);
  Fixture a;
  a.ctx.setClipboards(shared);
  const auto automate = [](Fixture& f, doc::TuningId t, doc::TrackId on, float to) {
    auto l = std::make_shared<doc::AutomationLane>();
    l->id = f.ctx.store().ids().lane();
    l->param = doc::ParamRef::tuning(doc::ParamKind::TuningReference, t);
    l->points = {{0, 440.0f, 0.5f, f.ctx.store().ids().breakpoint()}, {8 * kBar, to, 0.0f, f.ctx.store().ids().breakpoint()}};
    REQUIRE(f.ctx.store().dispatch(doc::AddAutomationLane{on, l}).ok());
    f.d.step();
  };
  const doc::TrackPath keys = *doc::findTrack(*a.ctx.doc(), a.track("Keys").id);
  doc::TuningDef nineteen;
  nineteen.system = *tuning::Edo::make(19);
  const auto add = doc::ops::addMainTuning(*a.ctx.doc(), a.ctx.store().ids(), "Nineteen", nineteen, doc::Colour{0x123456});
  REQUIRE(add.ok());
  REQUIRE(a.ctx.store().dispatch(add->command).ok());
  REQUIRE(a.ctx.store().dispatch(doc::SetDefaultTuning{add->tunings.at(0)}).ok());
  const doc::TuningId there = doc::effectiveTuningRef(*a.ctx.doc(), keys).main;
  REQUIRE(there == add->tunings.at(0));
  automate(a, there, a.track("Keys").id, 220.0f);
  // The second project plays 19 steps too, without automation.
  doc::TuningSlot own;
  own.id = b.ctx.store().ids().tuning();
  own.name = "Nineteen";
  own.def = nineteen;
  REQUIRE(b.ctx.store().dispatch(doc::AddTuning{own}).ok());
  REQUIRE(b.ctx.store().dispatch(doc::SetDefaultTuning{own.id}).ok());
  const auto copy = [&] {
    a.d.click(a.lane("Vox", 2 * kBar + kBar / 2));
    a.d.step();
    const IRect box = a.arr->clipRect(a.clip("Keys", 0));
    a.d.click({static_cast<float>(box.x + 20), static_cast<float>(box.y + 7)});
    CHECK(a.d.press("Ctrl+C") == KeyResult::Action);
  };
  copy();
  const doc::TuningAssignment in = b.paste("Notes", kBar).clip->tuning;
  REQUIRE(in.mode == doc::TuningMode::Main);
  CHECK(in.main != own.id);
  CHECK(doc::equalCurves(doc::curvesOf(*b.ctx.doc(), in.main), doc::curvesOf(*a.ctx.doc(), there)));
  CHECK_FALSE(doc::curvesOf(*b.ctx.doc(), in.main).empty());
  // Again: the one that came; undone twice, nothing of it is left.
  CHECK(b.paste("Notes", 9 * kBar).clip->tuning.main == in.main);
  REQUIRE(b.ctx.undo());
  REQUIRE(b.ctx.undo());
  CHECK(doc::findTuning(*b.ctx.doc(), in.main) == nullptr);
  CHECK(b.track("Notes").lanes.empty());
  // The other way round: heard straight there, while the same steps have automation here.
  automate(b, own.id, b.track("Notes").id, 300.0f);
  REQUIRE(a.ctx.undo());
  a.d.step();
  REQUIRE(doc::curvesOf(*a.ctx.doc(), there).empty());
  copy();
  const doc::TuningAssignment straight = b.paste("Notes", kBar).clip->tuning;
  REQUIRE(straight.mode == doc::TuningMode::Main);
  CHECK(straight.main != own.id);
  CHECK(doc::curvesOf(*b.ctx.doc(), straight.main).empty());
  CHECK_FALSE(doc::curvesOf(*b.ctx.doc(), own.id).empty());
}
