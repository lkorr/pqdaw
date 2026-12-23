// VS.15: the brush of the Visualizer over what a Track Delay moves: the real window over the real service and link. A track hits
// on every beat; the hit that is printed on beat 4 is painted over, all of it is played again, and that hit is the one that got
// quieter, on a track and on a group, early and late, with a latent device behind the EQ too. And what the window is told of the
// delay (VisualizerSource::late) follows an edit of it. VS.13: the mark of a dynamic stroke is on that hit, and what its band did there,
// read off the engine's own tap, is kept at the stroke, with the stroke's Gain.
#include <doctest/doctest.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <memory>
#include <string_view>
#include <thread>
#include <vector>

#include "../../src/views/src/visualizer/eq_brush_tool.h"
#include "../../src/views/src/visualizer/visualizer_window.h"
#include "pq/document/edit_eq_brush.h"
#include "pq/document/edit_panels.h"
#include "pq/ui/overlay.h"
#include "pq/ui/test_driver.h"
#include "pq/views/fake_transport.h"
#include "pq/views/visualizer.h"
#include "visualizer_rig.h"

using namespace visualizer_rig;
using namespace pq::views::visualizer;

namespace {

constexpr uint32_t kTone = 2;

struct Hits : Rig {
  TrackId a;
  views::FakeTransport transport;
  views::ViewContext ctx{transport};
  std::unique_ptr<ui::TestDriver> d;
  VisualizerWindow* w = nullptr;
  ListenerId edits = 0;
  bool jit = false;  // what plays is the JIT's code
  Hits() {
    level = [](uint32_t c, int64_t t) { return c == kTone && t % 24000 < 6000 ? 1.0 : 0.0; };
    a = tone(kTone, "A");
  }
  ~Hits() {
    if (d) d->tree().setRoot(std::make_unique<ui::Widget>());
    if (edits != 0) ctx.store().unsubscribe(edits);
  }
  void latency(TrackId t, double frames) {
    const DeviceId dv = test_blocks::appendAfter(store, t, "atom:latency");
    test_blocks::dispatchEdit(store, ops::setDeviceSetting(*store.current(), dv, "frames", frames));
  }
  DeviceId eq(TrackId t) {
    const auto made = ops::ensurePaintEq(*store.current(), store.ids(), PaintTarget{t});
    REQUIRE(made.ok());
    dispatch(made->command);
    return made->devices.at(0);
  }
  // The window over the song as it is; from here on it is its document that is edited.
  void open() {
    ctx.store().setDeviceLibrary(&playback_fixture::unitsLibrary());
    ctx.store().reset(store.current());
    edits = ctx.store().subscribe([this](const StoreEvent& e) { link->onDocumentChange(e); });
    ctx.setVisualizerPort(svc.get());
    d = std::make_unique<ui::TestDriver>(1000, 420);
    auto& root = d->setRoot<ui::Widget>("root");
    root.setLayout(ui::LayoutKind::Stack);
    ui::Widget* from = &root.add<ui::Widget>("app");
    (void)root.add<ui::OverlayLayer>("overlay");
    d->tree().layoutNow();
    views::ViewPrefs p = ctx.viewPrefs();
    p.visualizerX = p.visualizerY = 0.0f, p.visualizerW = 1000.0f, p.visualizerH = 420.0f, p.visualizerStereo = false;
    ctx.setViewPrefs(p);
    views::toggleVisualizer(*from, ctx);
    w = findVisualizer(*from);
    REQUIRE(w != nullptr);
    d->tree().layoutNow();
    w->print().setTimeView(0.0, w->print().plotRect().w / (8.0 * kPpq));
    d->advance(0.3);
  }
  ui::Vec2 point(double beat) const {
    const ui::IRect plot = w->print().plotRect();
    return {static_cast<float>(plot.x + beat / 8.0 * plot.w), w->print().yOfRow(dsp::sourceRowOf(static_cast<float>(kHz[kTone])))};
  }
  void playAll() {
    link->play(0);
    beats(10.0);
    link->stop();
    beats(3.0);
    rest();
  }
  // By half beats: how loud, dB.
  std::vector<double> halves(TrackId t) {
    std::vector<double> out;
    for (int k = 0; k < 16; ++k) out.push_back(10.0 * std::log10(std::max(at(t, kTone, k * kPpq / 2, (k + 1) * kPpq / 2), 1e-6)));
    return out;
  }
  // Paints over the hit that is printed on beat 4 and plays it all again: the beats that got quieter.
  std::vector<double> quieterAfterPaintingBeat4(TrackId t, DeviceId on) {
    if (jit) config = [](LinkConfig& c) { c.jit = true; };
    start();
    if (jit) REQUIRE(link->waitForJit(120.0));
    svc->look(true);
    beats(3.0);
    playAll();
    open();
    const std::vector<double> was = halves(t);
    for (int k = 2; k < 16; ++k) CHECK((was[static_cast<size_t>(k)] > -10.0) == (k % 2 == 0));  // (a hit on every beat, there too)
    w->drawOn(t, on);
    d->advance(0.1);
    w->tools().setMode(PlotMode::EqBrush);
    PaintSettings s = w->tools().settings();
    s.strength = 24.0, s.size = 14.0, s.softness = 0.3;
    w->tools().setSettings(s);
    w->brush().turnMs = 1e9;
    d->advance(0.1);
    d->drag(point(4.02), point(4.25));
    d->advance(0.2);
    REQUIRE(w->brush().strokes().size() == 1);
    link->flush();
    if (jit) REQUIRE(link->waitForJit(120.0));
    beats(3.0);
    playAll();
    const std::vector<double> now = halves(t);
    std::vector<double> out;
    for (size_t k = 0; k < now.size(); ++k)
      if (was[k] > -10.0 && now[k] < was[k] - 3.0) out.push_back(0.5 * static_cast<double>(k));
    return out;
  }
};

}  // namespace

TEST_CASE("VS.15: the hit that is painted over is the one that gets quieter, early and late") {
  for (const auto& [delayMs, jit] : {std::pair{500.0f, false}, std::pair{-500.0f, false}, std::pair{500.0f, true}, std::pair{-500.0f, true}}) {  // a beat
    CAPTURE(delayMs);
    CAPTURE(jit);
    Hits x;
    x.jit = jit;
    const DeviceId eq = x.eq(x.a);
    x.dispatch(SetTrackDelay{x.a, delayMs});
    CHECK(x.quieterAfterPaintingBeat4(x.a, eq) == std::vector<double>{4.0});
  }
}

TEST_CASE("VS.15: … on a group that is late, with a member that is early") {
  Hits x;
  const TrackId g = x.group({x.a});
  const DeviceId eq = x.eq(g);
  x.dispatch(SetTrackDelay{g, 500.0f});
  x.dispatch(SetTrackDelay{x.a, -250.0f});
  // (what the member hears comes on the half beats, and it plays that half a beat early: on the beats)
  x.level = [](uint32_t c, int64_t t) { return c == kTone && (t + 12000) % 24000 < 6000 ? 1.0 : 0.0; };
  CHECK(x.quieterAfterPaintingBeat4(g, eq) == std::vector<double>{4.0});
}

TEST_CASE("VS.15: … with a latent device behind the EQ") {
  Hits x;
  const DeviceId eq = x.eq(x.a);
  x.latency(x.a, 24000.0);
  x.dispatch(SetTrackDelay{x.a, 500.0f});
  CHECK(x.quieterAfterPaintingBeat4(x.a, eq) == std::vector<double>{4.0});
}

// The user's way: the song is played, and only then is Summed pressed.
TEST_CASE("VS.12: Summed pressed after the song was played without it: the sum is there, the song's and that of the group that was shown; a closed window records nothing") {
  Hits x;
  const TrackId b = x.tone(4, "B"), c = x.tone(6, "C");
  const TrackId g = x.group({x.a, b}), other = x.group({c});
  x.level = [](uint32_t, int64_t) { return 1.0; };
  x.start();
  x.open();
  auto& summed = x.w->soundToggle(VisualizerWindow::Sound::Summed);
  REQUIRE_FALSE(summed.on());
  REQUIRE_FALSE(x.w->soundToggle(VisualizerWindow::Sound::After).on());
  const auto press = [&] {
    const ui::IRect r = summed.rect();
    x.d->click({static_cast<float>(r.x) + 0.5f * static_cast<float>(r.w), static_cast<float>(r.y) + 0.5f * static_cast<float>(r.h)});
    x.d->advance(0.2);
  };
  const auto columns = [&](uint32_t source) {  // of the 8 beats in view, but for the first moment
    int64_t n = 0;
    for (int64_t k = 12; k < 8 * 48; ++k) n += x.svc->prints().view().revision(source, k) != 0 ? 1 : 0;
    return n;
  };
  constexpr int64_t kAll = 8 * 48 - 12;
  const auto drawn = [&] { return x.w->print().picture().chain().sum; };
  x.beats(1.0);
  x.playAll();
  x.d->advance(0.2);
  CHECK(drawn() == PrintPicture::Chain::kNone);
  press();
  REQUIRE(summed.on());
  REQUIRE(drawn() != PrintPicture::Chain::kNone);
  CHECK(columns(drawn()) == kAll);
  CHECK(x.w->print().hint().first == nullptr);
  const uint32_t song = drawn();
  // What leaves the master was not listened to: nobody asked.
  CHECK(columns(x.slot(x.store.current()->master->id)) == 0);

  // A group that was not shown yet: its sum is not known, and the picture says what to do.
  press();
  x.w->legend().onPick(g, true);
  x.d->advance(0.2);
  press();
  const uint32_t group = drawn();
  REQUIRE(group != PrintPicture::Chain::kNone);
  CHECK(group != song);
  CHECK(columns(group) == 0);
  CHECK(x.w->print().hint().first != nullptr);
  // Shown while the song plays, with Summed off: it is there afterwards.
  press();
  CHECK(drawn() == PrintPicture::Chain::kNone);
  x.beats(1.0);
  x.playAll();
  x.d->advance(0.2);
  press();
  CHECK(drawn() == group);
  CHECK(columns(group) == kAll);
  CHECK(x.w->print().hint().first == nullptr);
  press();

  // Another one is shown: the first is not recorded any more, the song's is.
  x.w->legend().onBack();
  x.d->advance(0.2);
  x.w->legend().onPick(other, true);
  x.d->advance(0.2);
  const auto transforms = [&](double beats) {
    const uint64_t was = x.svc->stats().transforms;
    x.beats(beats);
    return x.svc->stats().transforms - was;
  };
  const uint32_t was = x.svc->prints().view().revision(group, 5 * 48);
  x.dispatch(SetTrackVolume{b, -6.0f});  // (another revision, to tell what is printed now)
  x.beats(1.0);
  x.playAll();
  CHECK(x.svc->prints().view().revision(group, 5 * 48) == was);
  CHECK(x.svc->prints().view().revision(song, 5 * 48) > 2);

  // Closed: nothing runs.
  ui::Widget* const app = x.d->tree().find("app");
  REQUIRE(app != nullptr);
  views::toggleVisualizer(*app, x.ctx);
  x.d->advance(0.3);
  REQUIRE(findVisualizer(*app) == nullptr);
  x.link->play(0);
  x.beats(1.0);
  CHECK(transforms(2.0) == 0);
  x.link->stop();
}

TEST_CASE("VS.13: a dynamic stroke behind a Track Delay: its mark is on the hit it was painted over, and its band is known to have worked there") {
  for (const float delayMs : {500.0f, -500.0f}) {  // a beat
    CAPTURE(delayMs);
    Hits x;
    const DeviceId eq = x.eq(x.a);
    x.dispatch(SetTrackDelay{x.a, delayMs});
    x.start();
    x.svc->look(true);
    x.beats(3.0);
    x.playAll();
    views::ViewPrefs p = x.ctx.viewPrefs();
    p.visualizerMarks = true;
    x.ctx.setViewPrefs(p);
    x.open();
    x.ctx.setAnalysisSource([&](DeviceId d) { return x.link->deviceAnalysisTap(d); }, kSr);
    x.ctx.setSignalTapSource([&](DeviceId d, std::string_view path) { return x.link->metaSignalTap(d, path, 0); });
    x.w->drawOn(x.a, eq);
    x.w->tools().setMode(PlotMode::EqBrush);
    PaintSettings s = x.w->tools().settings();
    s.strength = 24.0, s.size = 14.0, s.softness = 0.3, s.dynamic = true;
    x.w->tools().setSettings(s);
    x.w->brush().turnMs = 1e9;
    x.d->advance(0.1);
    x.d->drag(x.point(4.02), x.point(4.25));
    x.d->advance(0.2);
    REQUIRE(x.w->brush().strokes().size() == 1);
    x.link->flush();
    x.beats(3.0);
    // Played again while the window looks on. (From just before the hit: the blocks come far faster than the clock goes, and a tap
    // that is silent for two seconds of sound is looked at only now and then.)
    x.link->play(2 * kPpq);
    for (double done = 0.0; done < 4.5; done += 0.25) {
      x.beats(0.25);
      std::this_thread::sleep_for(std::chrono::milliseconds(12));  // (the feed reads on a thread of its own)
      x.d->advance(0.125);
    }
    x.link->stop();
    x.beats(3.0);
    x.rest();
    x.d->advance(0.3);
    const double lane = 4.13 - static_cast<double>(delayMs) / 500.0;  // where the hit is written
    const auto did = [&](double beat) {
      std::array<BandMove, 8> out;
      const size_t n = x.w->bands().heard(x.slot(x.a), beat * kPpq, out);
      return n == 0 ? 0.0f : out[0].db;
    };
    MESSAGE("delay " << delayMs << " ms: at the stroke " << did(lane) << " dB, a beat before it " << did(lane - 1.0) << ", after it " << did(lane + 1.0));
    CHECK(did(lane) < -0.9f);  // (every hit is as loud as the others: its Threshold is 2 dB under them, band_level.h)
    for (const double beside : {lane - 1.0, lane + 1.0}) CHECK(did(beside) == 0.0f);
    EqMarks& marks = const_cast<PrintPicture&>(x.w->print().picture()).marking();
    const auto row = static_cast<uint32_t>(dsp::sourceRowOf(static_cast<float>(kHz[kTone])));
    CHECK(marks.at(4.13 * kPpq, row) > 0.9f);
    for (const double beside : {3.13, 5.13}) CHECK(marks.at(beside * kPpq, row) < 0.02f);
    CHECK(marks.did(4.1 * kPpq, 4.16 * kPpq) != 0);  // (what fills it)
    CHECK(marks.did(4.1 * kPpq - kPpq, 4.16 * kPpq - kPpq) == 0);
  }
}

TEST_CASE("VS.15 service: a source says how late it plays, at every edit of the delay, and tells the window") {
  Hits x;
  const TrackId b = x.tone(4, "B");
  x.start();
  x.svc->look(true);
  x.beats(1.0);
  CHECK(x.source(x.a).late == 0.0);
  for (const float ms : {500.0f, -250.0f, 0.0f}) {
    CAPTURE(ms);
    const uint64_t told = x.changes;
    x.dispatch(SetTrackDelay{x.a, ms});
    x.landed();
    x.rest();
    CHECK(x.source(x.a).late == doctest::Approx(static_cast<double>(ms) * 1e-3));
    CHECK(x.source(b).late == 0.0);
    CHECK(x.changes > told);
  }
}
