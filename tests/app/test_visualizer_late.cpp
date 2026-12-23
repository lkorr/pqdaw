// VS.15: the brush of the Visualizer over what a Track Delay moves: the real window over the real service and link. A track hits
// on every beat; the hit that is printed on beat 4 is painted over, all of it is played again, and that hit is the one that got
// quieter, on a track and on a group, early and late, with a latent device behind the EQ too. And what the window is told of the
// delay (VisualizerSource::late) follows an edit of it. VS.13: the mark of a dynamic stroke is on that hit, and what its band did there,
// read off the engine's own tap, is kept at the stroke, with the stroke's Gain. And with the window drawn while the song goes round a
// loop (Live): a stroke painted in 3D, or in the smallest window, is heard where the ring was; a dynamic line on the master fills its
// mark on the beats it worked on.
#include <doctest/doctest.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <memory>
#include <string>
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
  float wide = 1000.0f, high = 420.0f;  // the window
  bool stereo = false;                  // … with the stereo image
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
    p.visualizerX = p.visualizerY = 0.0f, p.visualizerW = wide, p.visualizerH = high, p.visualizerStereo = stereo;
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

// The song goes round its first eight beats while the window is drawn, 16 ms of sound a frame; its playhead is the engine's.
struct Live : Hits {
  static constexpr double kFrame = 768.0 / kBeat;  // beats
  std::array<double, 16> power{};                  // what came out of the master, by half beats
  void start() {
    if (jit) config = [](LinkConfig& c) { c.jit = true; };
    Hits::start();
    if (jit) REQUIRE(link->waitForJit(120.0));
    svc->look(true);
    link->setLoop({0, 8 * kPpq, true});
    beats(1.0);
    while (time % static_cast<int64_t>(8.0 * kBeat) != 0) run(1);  // (beat 0 of the song is one of the tracks' beats)
    views::ViewPrefs p = ctx.viewPrefs();
    p.visualizerMarks = true;
    ctx.setViewPrefs(p);
    ctx.setAnalysisSource([this](DeviceId dv) { return link->deviceAnalysisTap(dv); }, kSr);
    ctx.setSignalTapSource([this](DeviceId dv, std::string_view path) { return link->metaSignalTap(dv, path, 0); });
    open();
    w->brush().turnMs = 1e9;
    link->play(0);
    ctx.play();
  }
  double beat() { return static_cast<double>(link->playhead().tick) / kPpq; }
  void frame() {
    for (int i = 0; i < 12; ++i) {
      run(1);
      double sum = 0.0;
      for (const float v : l) sum += static_cast<double>(v) * v;
      power[static_cast<size_t>(std::clamp(static_cast<int>(2.0 * beat()), 0, 15))] += sum;
    }
    (void)svc->work();
    transport.setPlayheadTick(link->playhead().tick);
    std::this_thread::sleep_for(std::chrono::milliseconds(1));  // (the feeds read on a thread of their own)
    d->advance(0.016);
  }
  void frames(double beats) {
    for (int i = static_cast<int>(std::lround(beats / kFrame)); i > 0; --i) frame();
  }
  // One round: dB by half beats.
  std::array<double, 16> round() {
    power.fill(0.0);
    frames(8.0);
    std::array<double, 16> out;
    for (size_t k = 0; k < out.size(); ++k) out[k] = 10.0 * std::log10(std::max(power[k] / (0.5 * kBeat) / (0.5 * kAmp * kAmp * 0.5), 1e-9));
    return out;
  }
  void press(const char* name) {
    ui::Widget* b = w->find(name);
    REQUIRE(b != nullptr);
    const ui::IRect at = b->rect();
    d->click({static_cast<float>(at.x) + 0.5f * static_cast<float>(at.w), static_cast<float>(at.y) + 0.5f * static_cast<float>(at.h)});
    d->leave();
  }
  void save(const std::string& name) {
    auto img = d->render();
    REQUIRE(img.ok());
    (void)ui::writePng("visualizer_live_" + name + ".png", *img);
  }
  // Paints over the hit on beat 4 while the song goes on, and over the end of its loop; the beats that are quieter in what is heard
  // from then on. The ring lay where that beat's hit is seen.
  std::vector<double> quieterAfterPaintingBeat4(DeviceId on, bool turned, double size, const std::string& picture) {
    w->drawOn(a, on);
    w->tools().setMode(PlotMode::EqBrush);
    PaintSettings s = w->tools().settings();
    s.strength = 24.0, s.size = size, s.softness = 0.3;
    w->tools().setSettings(s);
    if (turned) press("turned");
    frames(8.0);
    const std::array<double, 16> was = round();
    for (size_t k = 0; k < was.size(); ++k) CHECK((was[k] > -10.0) == (k % 2 == 0));
    while (beat() < 7.3) frame();
    REQUIRE(w->tools().mode() == PlotMode::EqBrush);
    CHECK(w->turn().covers() == turned);
    const double hz = kHz[kTone];
    ui::Vec2 from = point(4.04), to = point(4.22);
    if (turned) {
      TurnView& t = w->turn();
      CAPTURE(t.window().t0 / kPpq);
      CAPTURE(t.window().t1 / kPpq);
      from = t.onLand(4.04 * kPpq, hz);
      const auto at = t.spotAt(from);
      REQUIRE(at.has_value());
      CHECK(at->tick / kPpq == doctest::Approx(4.04).epsilon(0.01));
      CHECK(at->hz == doctest::Approx(hz).epsilon(0.03));
      const auto place = t.ground().under(from);
      REQUIRE(place.has_value());
      const auto& box = t.window();
      to = t.projector()(t.across().at(static_cast<double>(dsp::sourceRowOf(static_cast<float>(hz)))), place->H, static_cast<float>(2.0 * (4.22 * kPpq - box.t0) / (box.t1 - box.t0) - 1.0));
    }
    d->move(from);
    d->down(from);
    bool passed = false;
    for (int i = 0; i < 40; ++i) {
      const double was1 = beat();
      frame();
      passed = passed || beat() < was1;
      const float k = static_cast<float>(i) / 39.0f;
      d->move({from.x + (to.x - from.x) * k, from.y + (to.y - from.y) * k});
      if (i == 30) save(picture + "_painting");
    }
    CHECK(passed);  // (the loop went round under the hand)
    d->up(to);
    d->advance(0.05);
    REQUIRE(w->brush().strokes().size() == 1);
    link->flush();
    if (jit) REQUIRE(link->waitForJit(120.0));
    d->leave();
    frames(8.0);
    CHECK(link->editsLanded());
    const std::array<double, 16> now = round();
    save(picture);
    std::vector<double> out;
    for (size_t k = 0; k < now.size(); ++k)
      if (was[k] > -10.0 && now[k] < was[k] - 3.0) out.push_back(0.5 * static_cast<double>(k));
    MESSAGE(picture << ": beat 3 " << now[6] - was[6] << " dB, beat 4 " << now[8] - was[8] << ", beat 5 " << now[10] - was[10]);
    for (size_t k = 0; k < now.size(); k += 2)
      if (k != 8) CHECK(std::fabs(now[k] - was[k]) < 0.1);
    link->stop();
    ctx.togglePlay();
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

TEST_CASE("VS.13: a stroke painted in 3D while the song goes round a loop is heard where the ring was") {
  for (const auto& [delayMs, jit] : {std::pair{0.0f, false}, std::pair{500.0f, false}, std::pair{0.0f, true}}) {
    CAPTURE(delayMs);
    CAPTURE(jit);
    Live x;
    x.jit = jit;
    const DeviceId eq = x.eq(x.a);
    if (delayMs != 0.0f) x.dispatch(SetTrackDelay{x.a, delayMs});
    x.start();
    CHECK(x.quieterAfterPaintingBeat4(eq, true, 14.0, "3d" + std::string(delayMs != 0.0f ? "_late" : "") + (jit ? "_jit" : "")) == std::vector<double>{4.0});
  }
}

TEST_CASE("VS.13: the smallest window with both pictures, a tool in hand: what is painted there is heard there") {
  for (const bool turned : {false, true}) {
    CAPTURE(turned);
    Live x;
    x.wide = VisualizerWindow::kMinW, x.high = VisualizerWindow::kMinH, x.stereo = true;
    const DeviceId eq = x.eq(x.a);
    x.start();
    CHECK(x.w->stereo().visible());
    CHECK(x.w->print().visible());
    x.frames(1.0);
    x.save("small");
    CHECK(x.quieterAfterPaintingBeat4(eq, turned, 5.0, turned ? "small_3d" : "small_flat") == std::vector<double>{4.0});
    CHECK(x.w->print().rect().h >= static_cast<int32_t>(PrintPane::kMinH));
  }
}

TEST_CASE("VS.13: a dynamic line on the master, drawn while the song plays: its mark is filled on the beats it worked on, and on no other") {
  Live x;
  // Loud on beats 0, 1, 4 and 5; 20 dB below that on the others.
  x.level = [](uint32_t c, int64_t t) { return c == kTone && t % 24000 < 6000 ? ((t / 24000) % 4 < 2 ? 1.0 : 0.1) : 0.0; };
  const TrackId master = x.store.current()->master->id;
  const DeviceId eq = x.eq(master);
  x.start();
  x.w->drawOn(master, eq);
  x.w->tools().setMode(PlotMode::EqLine);
  REQUIRE(x.w->target().track == master);
  PaintSettings s = x.w->tools().settings();
  s.strength = 12.0, s.dynamic = true;
  x.w->tools().setSettings(s);
  x.frames(8.0);
  const std::array<double, 16> was = x.round();
  x.d->click(x.point(5.1));  // (its Threshold is from the sound under it)
  REQUIRE(x.w->lines().eq().has_value());
  const PaintBand* const band = x.w->lines().selectedBand();
  REQUIRE(band != nullptr);
  CHECK(band->dynamic);
  x.d->leave();
  x.link->flush();
  x.frames(8.0);
  CHECK(x.link->editsLanded());
  const std::array<double, 16> now = x.round();
  x.frames(1.0);
  x.save("master_line_flat");
  EqMarks& marks = const_cast<PrintPicture&>(x.w->print().picture()).marking();
  REQUIRE(marks.size() == 1);
  // The picture's own columns, over a grey ground: how much stronger than the hollow mark.
  const auto row = static_cast<uint32_t>(dsp::sourceRowOf(static_cast<float>(kHz[kTone])));
  const auto tint = [&](double beat) {
    std::vector<uint32_t> texels(dsp::SourceColumn::kRows, 0xFF303030u);
    const double from = std::floor(beat * kPpq / dsp::PrintStore::kColumnTicks) * dsp::PrintStore::kColumnTicks;
    (void)marks.over(from, from + dsp::PrintStore::kColumnTicks, texels.data());
    return static_cast<int>((texels[row] >> 16) & 255) - 0x30 + (static_cast<int>(texels[row] & 255) - 0x30) * -1;
  };
  std::string seen;
  for (int k = 0; k < 32; ++k) seen += " " + std::to_string(tint(0.25 * k + 0.1));
  MESSAGE("the tint by quarter beats:" << seen);
  const int hollow = tint(2.6);
  for (int k = 0; k < 8; ++k) {
    CAPTURE(k);
    const bool loud = k % 4 < 2;
    const double gain = now[static_cast<size_t>(2 * k)] - was[static_cast<size_t>(2 * k)];
    MESSAGE("beat " << k << ": " << gain << " dB heard, tint " << tint(k + 0.12) << ", between the hits " << tint(k + 0.7));
    CHECK((gain < -0.5) == loud);
    CHECK((std::abs(tint(k + 0.12)) > std::abs(hollow) + 5) == loud);
    CHECK(tint(k + 0.7) == hollow);
    CHECK((marks.did((k + 0.1) * kPpq, (k + 0.16) * kPpq) != 0) == loud);
  }
  x.press("turned");
  x.frames(8.0);
  x.save("master_line_3d");
  x.link->stop();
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
