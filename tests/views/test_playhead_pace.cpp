// VS.26: the playhead's line in the views: in every frame of the display it stands on the pixel where the song is then, at
// every zoom, through a loop's jump, and it is looked at and redrawn once per pixel, not more (src/common/playhead_pace.h,
// Widget::requestFrameTimer). A made-up port whose position runs with the clock, as ProjectLink::shownPlayhead's does.

#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <limits>
#include <memory>

#include "../../src/views/src/common/playhead_pace.h"
#include "piano_roll_fix.h"
#include "pq/views/arrangement/arrangement.h"
#include "pq/views/audio_clip/audio_clip_view.h"

using namespace roll_fix;

namespace {

// At 120 BPM. playhead(): the last block's (512 frames at 48 kHz), as an engine reports it.
struct RunningPort final : TransportPort {
  const TestDriver* d = nullptr;
  bool playing = false;
  double from = 0.0, perSecond = 2.0 * static_cast<double>(kPpq);
  double loopEnd = 0.0;  // ticks (the loop starts at 0; 0: none)
  double tickAt(double t) const {
    const double x = (t - from) * perSecond;
    return loopEnd > 0.0 ? std::fmod(x, loopEnd) : x;
  }
  PlayheadSnapshot at(double t) {
    PlayheadSnapshot s;
    if (!playing) return s;
    s.playing = true;
    const double x = std::max(0.0, tickAt(t));
    s.tick = static_cast<Ticks>(std::llround(x));
    s.sequence = static_cast<uint64_t>(s.tick) + 1;
    if (loopEnd > 0.0) s.jumpsIn = (loopEnd - x) / perSecond;
    return s;
  }
  void play(Ticks) override { playing = true; }
  void stop() override { playing = false; }
  void continuePlayback() override { playing = true; }
  void locate(Ticks) override {}
  void setLoop(const TransportLoop&) override {}
  void auditionHz(float, float, float) override {}
  void releaseAuditions() override {}
  PlayheadSnapshot playhead() override { return at(from + std::floor((d->now() - from) * 93.75) / 93.75); }
  PlayheadSnapshot shownPlayhead() override { return at(d->now()); }
};

struct Stage {
  RunningPort port;
  ViewContext ctx{port};
  TestDriver d{1280, 800};
  std::unique_ptr<Shell> shell;
  ArrangementView* arr = nullptr;
  ClipView* roll = nullptr;

  Stage() {
    port.d = &d;
    REQUIRE(ctx.openProject(views::test::fixtureDir("empty")).ok());
    auto s = Shell::create(d.tree(), ctx);
    REQUIRE_MESSAGE(s.ok(), (s.ok() ? "" : s.error().message));
    shell = std::move(*s);
    doc::DocumentStore& st = ctx.store();
    auto t = doc::ops::createTrack(*ctx.doc(), st.ids(), doc::TrackKind::Midi, {}, "Line", doc::Colour{0x5FA8D8});
    REQUIRE(t.ok());
    REQUIRE(st.dispatch(t->command).ok());
    auto c = doc::ops::insertEmptyClip(*ctx.doc(), st.ids(), t->tracks.at(0), 0, 16 * kTicksPerWhole, "Clip");
    REQUIRE(c.ok());
    REQUIRE(st.dispatch(c->command).ok());
    ctx.setDetailClip(c->clips.at(0));
    d.tree().layoutNow();
    arr = dynamic_cast<ArrangementView*>(d.find("main/body/top/track-area/arrangement"));
    roll = dynamic_cast<ClipView*>(d.find("main/body/bottom/detail/clip/clip-view"));
    REQUIRE(arr != nullptr);
    REQUIRE(roll != nullptr);
    REQUIRE(roll->hasClip());
    if (ctx.follow()) ctx.setFollow(false);
  }
  ~Stage() { d.tree().setRoot(std::make_unique<Widget>()); }

  // Plays from 0, on a display of `hz` whose refreshes have their ticks (half a period before the pass) at the clock's steps.
  void play(double hz) {
    d.advance(0.5);
    d.setFrameRate(hz);
    d.tree().setReadoutRefresh(1.0 / hz, d.now() + 0.5 / hz);
    port.from = d.now() - 0.00123;  // (off the pixels' edges: 1 px a frame would stand on one in every frame)
    d.press("Space");
    REQUIRE(arr->playhead().has_value());
  }
  double pixel(double tick) const { return std::floor(static_cast<double>(arr->xOfTick(tick))); }
  double rollPixel(double tick) const { return std::floor(static_cast<double>(roll->xOfTick(tick))); }
};

}  // namespace

TEST_CASE("playhead pace: the wait is until the line's next pixel, no later than the loop's jump or a tenth of a second") {
  const double inf = std::numeric_limits<double>::infinity();
  CHECK(playheadWait(10.0, 100.0, inf) == doctest::Approx(0.01).epsilon(0.01));
  CHECK(playheadWait(10.75, 100.0, inf) == doctest::Approx(0.0025).epsilon(0.01));
  CHECK(playheadWait(10.75, 100.0, inf) > 0.0025);  // (past the edge for sure)
  CHECK(playheadWait(-0.25, 100.0, inf) == doctest::Approx(0.0025).epsilon(0.01));
  CHECK(playheadWait(10.0, 1.0, inf) == kPlayheadLook);
  CHECK(playheadWait(10.0, 0.0, inf) == kPlayheadLook);
  CHECK(playheadWait(10.0, 1.0, 0.03) == doctest::Approx(0.0301));
  CHECK(playheadWait(10.0, 1e9, 0.0) >= 0.0);
}

TEST_CASE("playhead pace: in every frame the line is on the pixel where the song is, and it is drawn once per pixel") {
  for (const double hz : {60.0, 144.0})
    for (const double zoom : {0.35, 1.0, 2.7, 9.0}) {  // pixels per frame at 144 Hz
      CAPTURE(hz);
      CAPTURE(zoom);
      Stage s;
      const double pxPerTick = zoom * 144.0 / s.port.perSecond;
      s.arr->setTimeView(0.0, pxPerTick);
      s.roll->setZoom(0.61 * pxPerTick, 0.0);
      s.roll->scrollToTick(0.0);
      s.play(hz);
      s.d.advance(3.0 / hz);

      const uint64_t frames = s.d.framesDrawn(), looks = s.arr->stats().playheadReads, rollLooks = s.roll->playheadReads();
      const double x0 = s.pixel(s.port.tickAt(s.d.now())), r0 = s.rollPixel(s.port.tickAt(s.d.now()));
      const int n = static_cast<int>(0.5 * hz);
      int off = 0, rollOff = 0, drawnFor = 0;
      double was = x0, rollWas = r0;
      for (int i = 0; i < n; ++i) {
        s.d.advance(1.0 / hz);
        const double now = s.port.tickAt(s.d.now()), x = s.pixel(now), r = s.rollPixel(now);
        off += s.pixel(static_cast<double>(*s.arr->playhead())) != x ? 1 : 0;
        rollOff += s.rollPixel(static_cast<double>(s.roll->playheadTick().value_or(-kPpq))) != r ? 1 : 0;
        drawnFor += x != was || r != rollWas ? 1 : 0;
        was = x, rollWas = r;
      }
      CHECK(off <= 1);  // (a tick rounded the other way at a pixel's edge)
      CHECK(rollOff <= 1);
      const double moved = std::min(was - x0, static_cast<double>(n)), rollMoved = std::min(rollWas - r0, static_cast<double>(n));
      REQUIRE(moved > 10.0);
      CHECK(static_cast<double>(s.arr->stats().playheadReads - looks) <= moved + 2.0);
      CHECK(static_cast<double>(s.roll->playheadReads() - rollLooks) <= rollMoved + 2.0);
      const auto drawn = static_cast<int>(s.d.framesDrawn() - frames);
      CHECK(drawn >= drawnFor - 1);
      CHECK(drawn <= drawnFor + 6);  // (the position in the control bar: every sixteenth)
    }
}

TEST_CASE("playhead pace: the line in an audio clip's sample goes with them (ZW.4)") {
  RunningPort port;
  ViewContext ctx{port};
  TestDriver d{1280, 1000};
  port.d = &d;
  REQUIRE(ctx.openProject(views::test::fixtureDir("audio")).ok());
  auto shell = Shell::create(d.tree(), ctx);
  REQUIRE_MESSAGE(shell.ok(), (shell.ok() ? "" : shell.error().message));
  const AudioClipView* panel = findAudioClipView(**shell);
  REQUIRE(panel != nullptr);
  doc::ClipRef ref{};
  const doc::AudioClip* clip = nullptr;
  doc::forEachTrack(*ctx.doc(), [&](const doc::Track& t, const doc::Track*) {
    for (const auto& c : t.clips)
      if (c.audio != nullptr && clip == nullptr && c.audio->length >= 2 * kPpq) ref = {t.id, c.id}, clip = c.audio.get();
  });
  REQUIRE(clip != nullptr);
  ctx.setDetailClip(ref);
  d.tree().layoutNow();
  d.advance(0.5);
  const double hz = 144.0;
  d.setFrameRate(hz);
  d.tree().setReadoutRefresh(1.0 / hz, d.now() + 0.5 / hz);
  port.from = d.now() - (static_cast<double>(clip->start) + 100.0) / port.perSecond - 0.00123;
  ctx.play();
  d.advance(3.0 / hz);
  const auto pixel = [&](double tick) { return std::round(panel->xOfSong(static_cast<Ticks>(std::llround(tick)))); };
  const float x0 = pixel(port.tickAt(d.now()));
  int off = 0;
  for (int i = 0; i < 72; ++i) {
    d.advance(1.0 / hz);
    REQUIRE(panel->playheadTick().has_value());
    off += pixel(static_cast<double>(*panel->playheadTick())) != pixel(port.tickAt(d.now())) ? 1 : 0;
  }
  CHECK(off <= 1);
  CHECK(pixel(port.tickAt(d.now())) > x0 + 10.0f);
  d.tree().setRoot(std::make_unique<Widget>());
}

TEST_CASE("playhead pace: at a loop's end the line is back at its start in the frame where the song is") {
  Stage s;
  s.port.loopEnd = 1.3 * static_cast<double>(kPpq);
  s.arr->setTimeView(0.0, 12.0 / s.port.perSecond);  // zoomed out: a pixel every 83 ms, so nothing else wakes it
  s.play(144.0);
  int jumps = 0, off = 0;
  double was = 0.0;
  for (int i = 0; i < 5 * 144; ++i) {
    s.d.advance(1.0 / 144.0);
    const double now = s.port.tickAt(s.d.now());
    off += s.pixel(static_cast<double>(*s.arr->playhead())) != s.pixel(now) ? 1 : 0;
    jumps += now < was ? 1 : 0;
    was = now;
  }
  CHECK(jumps == 7);
  CHECK(off <= 1);
}
