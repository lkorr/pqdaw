// VS.15: the brush of the Visualizer over what a Track Delay moves: the real window over the real service and link. A track hits
// on every beat; the hit that is printed on beat 4 is painted over, all of it is played again, and that hit is the one that got
// quieter, on a track and on a group, early and late, with a latent device behind the EQ and before it. And what the window is told of the
// delay (VisualizerSource::late) follows an edit of it. VS.13: the mark of a dynamic stroke is on that hit, and what its band did there,
// read off the engine's own tap, is kept at the stroke, with the stroke's Gain. And with the window drawn while the song goes round a
// loop (Live): a stroke painted in 3D, or in the smallest window, is heard where the ring was, and the ring is where the hand is; a
// dynamic line on the master fills its mark on the beats it worked on.
#include <doctest/doctest.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "../../src/views/src/visualizer/eq_brush_tool.h"
#include "../../src/views/src/visualizer/visualizer_window.h"
#include "../views/led_to.h"
#include "pq/document/edit_eq_brush.h"
#include "pq/document/edit_panels.h"
#include "pq/document/paint_eq.h"
#include "pq/ui/overlay.h"
#include "pq/ui/test_driver.h"
#include "pq/views/fake_transport.h"
#include "pq/views/visualizer.h"
#include "visualizer_rig.h"

using namespace visualizer_rig;
using namespace pq::views::visualizer;

namespace {

constexpr uint32_t kTone = 2;

int64_t hostTicks = 0;  // 100 ns
uint64_t hostNow() noexcept { return static_cast<uint64_t>(hostTicks); }

// The view's transport is made up; where it draws the playhead is what the link says (VS.26), once it has one.
struct Drawn final : views::FakeTransport {
  ProjectLink* link = nullptr;
  views::PlayheadSnapshot shownPlayhead() override {
    views::PlayheadSnapshot s = playhead();
    if (link == nullptr || !s.playing) return s;
    const views::PlayheadSnapshot at = link->shownPlayhead();
    s.tick = at.tick, s.jumpsIn = at.jumpsIn, s.sequence = at.sequence;
    return s;
  }
};

struct Hits : Rig {
  TrackId a;
  Drawn transport;
  views::ViewContext ctx{transport};
  std::unique_ptr<ui::TestDriver> d;
  VisualizerWindow* w = nullptr;
  ListenerId edits = 0;
  bool jit = false;  // what plays is the JIT's code
  bool attached = false;  // the link is this context's (ProjectLink::attach), as in the app
  float wide = 1000.0f, high = 420.0f;  // the window
  bool stereo = false;                  // … with the stereo image
  Hits() {
    level = [](uint32_t c, int64_t t) { return c == kTone && t % 24000 < 6000 ? 1.0 : 0.0; };
    a = tone(kTone, "A");
  }
  ~Hits() {
    if (d) d->tree().setRoot(std::make_unique<ui::Widget>());
    if (attached && link) link->detach();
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
    if (attached) link->attach(ctx);
    else edits = ctx.store().subscribe([this](const StoreEvent& e) { link->onDocumentChange(e); });
    ctx.setVisualizerPort(svc.get());
    d = std::make_unique<ui::TestDriver>(1000, 420);
    auto& root = d->setRoot<ui::Widget>("root");
    root.setLayout(ui::LayoutKind::Stack);
    ui::Widget* from = &root.add<ui::Widget>("app");
    (void)root.add<ui::OverlayLayer>("overlay");
    d->tree().layoutNow();
    views::ViewPrefs p = ctx.viewPrefs();
    p.visualizerX = p.visualizerY = 0.0f, p.visualizerW = wide, p.visualizerH = high, p.visualizerStereo = stereo;
    p.visualizerFollow = false;  // (the names pick for themselves)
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

TEST_CASE("VS.27 window, service and link: an edit of what is painted on has that track's EQs read once, for all of them") {
  Hits x;
  x.attached = true;
  x.start();
  x.svc->look(true);
  x.beats(3.0);
  x.playAll();
  x.open();
  x.w->drawOn(x.a, {});
  x.w->tools().setMode(PlotMode::EqBrush);
  x.d->advance(0.2);
  DocumentStore& st = x.ctx.store();
  const auto line = [&](double hz) -> Command {
    ops::PaintBandEdit e;
    e.hz = hz, e.gainDb = -6.0;
    const auto made = ops::paintBands(*st.current(), st.ids(), PaintTarget{x.a}, std::span(&e, 1), "EQ");
    REQUIRE(made.ok());
    return made->command;
  };
  const auto reads = [&](auto&& edit) {
    const uint64_t from = paintEqReads();
    edit();
    x.d->advance(0.1);
    x.beats(0.5);
    x.d->advance(0.1);
    return paintEqReads() - from;
  };
  const auto told = [&] {  // what the service says it is heard through
    const auto& log = x.source(x.a).paint;
    REQUIRE(log != nullptr);
    REQUIRE(!log->empty());
    return log->back().eqs.empty() ? size_t{0} : log->back().eqs[0]->bands.size();
  };
  // Of the document: once. And the service takes the EQs out of what the track plays by itself, before and after an edit, to know whether anything
  // else of it is another (RevisionTracker, doc::withoutPaintEqs): those are documents of its own, read once each where there is an EQ in them.
  const Command first = line(300.0);
  CHECK(reads([&] { REQUIRE(st.dispatch(first).ok()); }) == 1 + 1);
  CHECK(told() == 1);
  const Command second = line(900.0);
  CHECK(reads([&] { REQUIRE(st.dispatch(second).ok()); }) == 1 + 2);
  CHECK(told() == 2);
  CHECK(reads([&] { REQUIRE(st.undo()); }) == 0 + 2);  // (the document before is kept)
  CHECK(told() == 1);
  CHECK(reads([&] { REQUIRE(st.dispatch(SetTrackVolume{x.a, -3.0f}).ok()); }) == 1);  // (a fader is in none of its own)
}

namespace {

// The song goes round its first eight beats while the window is drawn, a callback of 16 ms of sound a frame, each at another
// moment of it; its playhead is the engine's, as the views are shown it (VS.26).
struct Live : Hits {
  static constexpr double kFrame = 768.0 / kBeat;                             // beats
  std::vector<float> out = std::vector<float>(static_cast<size_t>(8 * kBeat));  // the last round, as it left the master
  uint32_t drawn = 0, between = 0;  // frames; and those that showed another place than the engine's last report
  bool taps = false;  // what the feeds read on their own thread matters
  bool ahead = false;  // turned, with what comes
  void start() {
    config = [this](LinkConfig& c) { c.jit = jit, c.hostClock = &hostNow; };
    Hits::start();
    transport.link = link.get();
    if (jit) REQUIRE(link->waitForJit(120.0));
    svc->look(true);
    link->setLoop({0, 8 * kPpq, true});
    beats(1.0);
    while (time % static_cast<int64_t>(8.0 * kBeat) != 0) run(1);  // (beat 0 of the song is one of the tracks' beats)
    views::ViewPrefs p = ctx.viewPrefs();
    p.visualizerMarks = pq::views::MarkLook::Outline;
    ctx.setViewPrefs(p);
    ctx.setAnalysisSource([this](DeviceId dv) { return link->deviceAnalysisTap(dv); }, kSr);
    ctx.setSignalTapSource([this](DeviceId dv, std::string_view path) { return link->metaSignalTap(dv, path, 0); });
    open();
    REQUIRE(ctx.store().dispatch(SetLoop{{0, 8 * kPpq, true}}).ok());  // (what the view goes by)
    REQUIRE(d->enableGpu().ok());
    w->brush().turnMs = 1e9;
    link->play(0);
    ctx.play();
  }
  double beat() { return static_cast<double>(link->playhead().tick) / kPpq; }
  void frame() {
    host = hostTicks = 1'000'000'000'000 + static_cast<int64_t>(static_cast<double>(time) / kSr * 1e7);
    for (int i = 0; i < 12; ++i) {
      const auto at = static_cast<size_t>(std::llround(beat() * kBeat));
      hostOffset = i * static_cast<int32_t>(kBlock);
      run(1);
      for (size_t f = 0; f < l.size(); ++f) out[(at + f) % out.size()] = l[f];
    }
    (void)svc->work();
    transport.setPlayheadTick(link->playhead().tick);
    if (taps) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    hostTicks += static_cast<int64_t>(37 * drawn % 160) * 1000;  // 0 … 15.9 ms after the callback
    link->setFrameTime(0.0);
    d->advance(0.016);
    if (transport.playhead().playing && w->turn().covers()) {  // the land, and with it all that is done on it, is where it is shown
      const Ticks shown = link->shownPlayhead().tick;
      CHECK(w->turn().window().now == static_cast<double>(shown));
      CHECK(w->print().playhead() == std::optional<Ticks>(shown));
      between += shown != link->playhead().tick ? 1u : 0u;
    }
    if (++drawn % 4 == 0) REQUIRE(d->render().ok());  // (the land is laid when it is drawn)
  }
  void frames(double beats) {
    for (int i = static_cast<int>(std::lround(beats / kFrame)); i > 0; --i) frame();
  }
  // One round: dB by half beats.
  std::array<double, 16> round() {
    frames(8.0);
    std::array<double, 16> dbs{};
    const size_t n = out.size() / dbs.size();
    for (size_t k = 0; k < dbs.size(); ++k) {
      double sum = 0.0;
      for (size_t i = k * n; i < (k + 1) * n; ++i) sum += static_cast<double>(out[i]) * out[i];
      dbs[k] = 10.0 * std::log10(std::max(sum / static_cast<double>(n) / (0.25 * kAmp * kAmp), 1e-9));  // (a hit is half of its half beat)
    }
    return dbs;
  }
  // How loud `hz` is in the k-th quarter beat of that round, dB.
  double toneDb(double hz, size_t k) const {
    const size_t n = out.size() / 32;
    double re = 0.0, im = 0.0;
    for (size_t i = 0; i < n; ++i) {
      const double x = static_cast<double>(i) / static_cast<double>(n), hann = 0.5 - 0.5 * std::cos(6.283185307179586 * x);
      const double turn = 6.283185307179586 * hz / kSr * static_cast<double>(i);
      re += hann * out[k * n + i] * std::cos(turn), im += hann * out[k * n + i] * std::sin(turn);
    }
    return 10.0 * std::log10(std::max((re * re + im * im) / (static_cast<double>(n) * static_cast<double>(n)), 1e-20));
  }
  void press(const char* name) {
    ui::Widget* b = w->find(name);
    if (b == nullptr) b = w->turn().find(name);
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
  // What the ring that is drawn has been over, in 1/64 beats, and how far from the hand it was drawn at most (beats).
  struct Ring {
    std::array<bool, 8 * 64> over{};
    double beside = 0.0;
    int drawn = 0;
    // Of the hit on that beat (a quarter of it): 0 … 1.
    double of(size_t beat) const { return static_cast<double>(std::count(over.begin() + static_cast<std::ptrdiff_t>(beat * 64), over.begin() + static_cast<std::ptrdiff_t>(beat * 64 + 16), true)) / 16.0; }
  };
  void look(Ring& ring, ui::Vec2 hand, const std::optional<Land::Place>& pressed) const {
    const TurnView& t = w->turn();
    const PlotMap m = pressed ? t.landMap() : w->print().plotMap();
    const TurnView::Window& box = t.window();
    const double tick0 = m.tick0;
    const auto beatAt = [&](float x) { return (tick0 + static_cast<double>(x - static_cast<float>(m.rect.x)) * m.ticksPerPx) / kPpq; };
    double lo = 1e9, hi = -1e9;
    w->brush().lines(m, [&](const PlotTool::Line& line) {
      for (const ui::Vec2& p : line.points) lo = std::min(lo, beatAt(p.x)), hi = std::max(hi, beatAt(p.x));
    });
    if (!(hi > lo)) return;
    ++ring.drawn;
    const double at = pressed ? (box.t0 + 0.5 * (static_cast<double>(t.ground().past(hand, *pressed).T) + 1.0) * (box.t1 - box.t0)) / kPpq : beatAt(hand.x);
    ring.beside = std::max(ring.beside, std::fabs(0.5 * (lo + hi) - at));
    for (int64_t k = std::llround(std::ceil(lo * 64.0 - 0.5)); static_cast<double>(k) + 0.5 < hi * 64.0; ++k) ring.over[static_cast<size_t>((k % 512 + 512) % 512)] = true;
  }
  struct Painted {
    std::vector<double> quieter;  // these beats are, in what is heard from then on
    std::vector<double> under;    // the ring was over the hit on these beats, as it was drawn
  };
  // Paints over the hit on beat 4 while the song goes on, `across` the end of its loop, or lets go before. The ring lay where that
  // beat's hit is seen. Quieter is what was under it, and nothing else is another by 0.1 dB.
  Painted paintBeat4(DeviceId on, bool turned, double size, const std::string& picture, bool across = true) {
    w->drawOn(a, on);
    w->tools().setMode(PlotMode::EqBrush);
    PaintSettings s = w->tools().settings();
    s.strength = 24.0, s.size = size, s.softness = 0.3;
    w->tools().setSettings(s);
    if (turned) press("turned");
    w->print().setAhead(ahead);
    frames(8.0);
    const std::array<double, 16> was = round();
    for (size_t k = 0; k < was.size(); ++k) CHECK((was[k] > -10.0) == (k % 2 == 0));
    const double begin = across ? 7.85 : 6.0;  // (it is held for long enough after the jump: the box is where it belongs by then)
    while (beat() < begin || beat() > begin + 0.05) frame();
    REQUIRE(w->tools().mode() == PlotMode::EqBrush);
    CHECK(w->turn().covers() == turned);
    const double hz = kHz[kTone];
    ui::Vec2 from = point(4.04), to = point(4.22);
    std::optional<Land::Place> place;
    if (turned) {
      TurnView& t = w->turn();
      CAPTURE(t.window().t0 / kPpq);
      CAPTURE(t.window().t1 / kPpq);
      CHECK(t.window().t0 == w->print().originTick());
      CHECK(t.window().t1 >= 7.99 * kPpq);  // (all of the loop is in it: it lies still, VS.48)
      // Where nothing of the land stands before that hit: the ring lies there, and the words at the pointer are of there.
      double seen = 0.0;
      for (double b = 4.02; b < 4.2 && seen == 0.0; b += 0.01) {
        from = t.onLand(b * kPpq, hz);
        if (const auto at = t.spotAt(from); at && std::fabs(at->tick / kPpq - b) < 0.02 && std::fabs(std::log2(at->hz / hz)) < 0.03) seen = b;
      }
      REQUIRE(seen != 0.0);
      place = t.ground().under(from);
      REQUIRE(place.has_value());
      to = pq::views::vtest::ledTo(t, from, *place, (seen + 0.12) * kPpq, hz);
    }
    d->move(from);
    d->down(from);
    Ring ring;
    look(ring, from, place);
    bool passed = false;
    ui::Vec2 hand = from;
    const int steps = across ? 40 : 6;
    for (int i = 0; i < steps; ++i) {
      const double was1 = beat();
      frame();
      look(ring, hand, place);
      passed = passed || beat() < was1;
      const float k = static_cast<float>(i) / static_cast<float>(steps - 1);
      hand = {from.x + (to.x - from.x) * k, from.y + (to.y - from.y) * k};
      d->move(hand);
      look(ring, hand, place);
      if (i == 30) save(picture + "_painting");
    }
    CHECK(passed == across);  // (the loop went round under the hand)
    CHECK(ring.drawn > 5);  // (before the jump, at least)
    CHECK(ring.beside < 0.02);
    if (turned) CHECK(between > drawn / 4);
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
    Painted p;
    for (size_t k = 0; k < now.size(); ++k)
      if (was[k] > -10.0 && now[k] < was[k] - 3.0) p.quieter.push_back(0.5 * static_cast<double>(k));
    MESSAGE(picture << ": beat 0 " << now[0] - was[0] << " dB, beat 3 " << now[6] - was[6] << ", beat 4 " << now[8] - was[8] << ", beat 5 " << now[10] - was[10] << "; beside the hand at most " << ring.beside);
    for (size_t k = 0; k < 8; ++k) {
      CAPTURE(k);
      const double under = ring.of(k);
      CHECK((under == 0.0 || under > 0.9));  // (all of a hit or none of it: what is half painted would be neither)
      if (under > 0.5) p.under.push_back(static_cast<double>(k));
      else CHECK(std::fabs(now[2 * k] - was[2 * k]) < 0.1);
    }
    CHECK(p.quieter == p.under);
    link->stop();
    ctx.togglePlay();
    return p;
  }
};

// VS.16: as in the app: a thread asks for the sound as a device does, the compile thread and the JIT work beside it, and this one draws a
// frame every 16 ms and takes the pointer. The first track hears a tone that goes on; `more` others play notes, hardly heard.
struct Running : Hits {
  using Clock = std::chrono::steady_clock;
  static constexpr double kBars = 8.0;
  std::vector<float> heard = std::vector<float>(static_cast<size_t>(120.0 * kSr));
  std::atomic<size_t> frames{0};
  std::atomic<bool> over{false};
  std::thread audio;
  Clock::time_point t0;
  std::vector<double> drawing;  // ms of every frame
  double landed = 0.0;          // when the document last changed, seconds
  ui::Vec2 pressed{};
  std::optional<Land::Place> place;
  ListenerId lands = 0;

  explicit Running(int more) {
    level = [](uint32_t c, int64_t) { return c == kTone ? 1.0 : 0.0; };
    for (int i = 0; i < more; ++i) {
      const TrackId t = notes({{0, 4 * kBar}});
      dispatch(SetTrackVolume{t, -40.0f});
    }
    config = [](LinkConfig& c) { c.jit = true, c.compileThread = true; };
    Hits::start(0.0f, true);  // (the prints on their thread too)
    REQUIRE(link->waitForJit(120.0));
    svc->look(true);
    link->setLoop({0, static_cast<Ticks>(kBars) * kBar, true});
    open();
    REQUIRE(d->enableGpu().ok());
    w->print().setTimeView(0.0, w->print().plotRect().w / (kBars * static_cast<double>(kBar)));
    lands = ctx.store().subscribe([this](const StoreEvent&) { landed = now(); });
    t0 = Clock::now();
    audio = std::thread([this] {
      while (!over.load(std::memory_order_relaxed)) {
        const size_t n = frames.load(std::memory_order_relaxed);
        if (static_cast<double>(n) >= now() * kSr || n + kBlock > heard.size()) {
          std::this_thread::yield();
          continue;
        }
        block();
        std::copy(l.begin(), l.end(), heard.begin() + static_cast<std::ptrdiff_t>(n));
        frames.store(n + kBlock, std::memory_order_release);
      }
    });
  }
  ~Running() {
    over = true;
    audio.join();
    ctx.store().unsubscribe(lands);
  }
  size_t steps() const { return ctx.store().history().cursor(); }
  double now() const { return std::chrono::duration<double>(Clock::now() - t0).count(); }
  double beat() { return static_cast<double>(link->playhead().tick) / kPpq; }
  // Where a press goes for that, and what it takes hold of in 3D: from there on, later and higher, the first place that nothing stands before.
  ui::Vec2 grip(double& b, double& hz) {
    if (!w->turn().covers()) return at(b, hz);
    for (const double begin = b, last = b + 5.0; hz < 12000.0; hz *= 1.03)
      for (b = begin; b < last; b += 0.05) {
        const ui::Vec2 p = w->turn().onLand(b * kPpq, hz);
        const auto met = w->turn().spotAt(p);
        if (!met || std::fabs(met->tick / kPpq - b) > 0.05 || std::fabs(std::log2(met->hz / hz)) > 0.05) continue;
        place = w->turn().ground().under(p);
        if (place) return pressed = p;
      }
    FAIL("nothing of it is in sight");
    return {};
  }
  // … and where the hand that did it goes for that, as the land lies now.
  ui::Vec2 at(double b, double hz) const {
    if (w->turn().covers()) return pq::views::vtest::ledTo(w->turn(), pressed, *place, b * kPpq, hz);
    const ui::IRect plot = w->print().plotRect();
    return {static_cast<float>(plot.x + b / (4.0 * kBars) * plot.w), w->print().yOfRow(dsp::sourceRowOf(static_cast<float>(hz)))};
  }
  void frame() {
    const double from = now();
    svc->pump();
    link->collect();
    transport.setPlayheadTick(link->playhead().tick);
    d->advance(0.016);
    REQUIRE(d->render().ok());
    drawing.push_back(1e3 * (now() - from));
    while (now() - from < 0.016) std::this_thread::yield();
  }
  void run(double seconds) {
    for (const double to = now() + seconds; now() < to;) frame();
  }
  void press(const char* name) {
    ui::Widget* b = w->find(name);
    REQUIRE(b != nullptr);
    const ui::IRect at = b->rect();
    d->click({static_cast<float>(at.x) + 0.5f * static_cast<float>(at.w), static_cast<float>(at.y) + 0.5f * static_cast<float>(at.h)});
    d->leave();
  }
  // The tone's level around a moment, dB.
  double toneAt(double seconds) const {
    constexpr size_t kLong = 960;
    const auto from = static_cast<size_t>(std::max(0.0, seconds * kSr - 0.5 * kLong));
    double re = 0.0, im = 0.0;
    for (size_t i = 0; i < kLong; ++i) {
      const double hann = 0.5 - 0.5 * std::cos(6.283185307179586 * static_cast<double>(i) / kLong), turn = 6.283185307179586 * kHz[kTone] / kSr * static_cast<double>(from + i);
      re += hann * heard[from + i] * std::cos(turn), im += hann * heard[from + i] * std::sin(turn);
    }
    return 10.0 * std::log10(re * re + im * im + 1e-20);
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

TEST_CASE("VS.15: … with a latent device before it: an EQ there, and one the brush makes at the end of the chain") {
  for (const bool made : {false, true}) {
    CAPTURE(made);
    Hits x;
    x.latency(x.a, 24000.0);
    CHECK(x.quieterAfterPaintingBeat4(x.a, made ? DeviceId{} : x.eq(x.a)) == std::vector<double>{4.0});
  }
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
  x.w->back().onBack();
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

TEST_CASE("VS.20: a track that is shown alone goes into a group: the service tells the window by itself, and all of them are shown, and their sum") {
  Hits x;
  const TrackId b = x.tone(4, "B");
  std::vector<std::function<void()>> posted;  // to the UI thread, as the app does it
  x.options = [&](VisualizerService::Options& o) { o.post = [&](std::function<void()> f) { posted.push_back(std::move(f)); }; };
  x.start();
  x.open();
  auto& summed = x.w->soundToggle(VisualizerWindow::Sound::Summed);
  const ui::IRect r = summed.rect();
  x.d->click({static_cast<float>(r.x) + 0.5f * static_cast<float>(r.w), static_cast<float>(r.y) + 0.5f * static_cast<float>(r.h)});
  x.beats(0.5);
  x.d->advance(0.2);
  REQUIRE(summed.on());
  const uint32_t song = x.w->print().picture().chain().sum;
  REQUIRE(song != PrintPicture::Chain::kNone);
  REQUIRE(x.w->drawn().size() == 2);
  x.w->legend().onPick(b, false);
  x.d->advance(0.2);
  REQUIRE(x.w->drawn().size() == 1);
  REQUIRE_FALSE(summed.enabled());
  // Ctrl+G. Nothing is played, edited or pointed at after it: only what was posted runs, and frames go by.
  const auto turn = [&] {
    for (const auto& f : std::exchange(posted, {})) f();
  };
  while (!posted.empty()) turn();
  DocumentStore& s = x.ctx.store();
  const TrackId members[] = {b};
  const auto g = ops::groupTracks(*s.current(), s.ids(), members, "Keys");
  REQUIRE(g.ok());
  REQUIRE(s.dispatch(g->command).ok());
  CHECK_FALSE(posted.empty());
  turn();
  x.d->advance(0.2);
  CHECK(x.w->drawn().size() == 2);  // (the group and A)
  CHECK(summed.enabled());
  CHECK(x.w->print().picture().chain().sum == song);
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
    p.visualizerMarks = pq::views::MarkLook::Outline;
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
  Live x;
  const DeviceId eq = x.eq(x.a);
  x.start();
  // VS.48: the land lies still under the hand, also where the loop goes round. (It ran on, to the next beat.)
  CHECK(x.paintBeat4(eq, true, 14.0, "3d").under == std::vector<double>{4.0});
}
TEST_CASE("VS.23: … and with what comes after now to be seen" * doctest::test_suite("slow")) {
  Live x;
  const DeviceId eq = x.eq(x.a);
  x.start();
  x.ahead = true;
  CHECK(x.paintBeat4(eq, true, 14.0, "3d_ahead").under == std::vector<double>{4.0});
}
TEST_CASE("VS.23: a stroke painted in 3D that is let go before the loop's end is on the beat it was painted over, and on no other") {
  Live x;
  const DeviceId eq = x.eq(x.a);
  x.start();
  const Live::Painted p = x.paintBeat4(eq, true, 14.0, "3d_before", false);
  CHECK(p.under == std::vector<double>{4.0});
  CHECK(p.quieter == std::vector<double>{4.0});
}
TEST_CASE("VS.13: … behind a Track Delay too, and with the JIT's code" * doctest::test_suite("slow")) {
  for (const bool jit : {false, true}) {
    CAPTURE(jit);
    Live x;
    x.jit = jit;
    const DeviceId eq = x.eq(x.a);
    if (!jit) x.dispatch(SetTrackDelay{x.a, 500.0f});
    x.start();
    const Live::Painted p = x.paintBeat4(eq, true, 14.0, jit ? "3d_jit" : "3d_late");
    REQUIRE_FALSE(p.under.empty());
    CHECK(p.under.front() == 4.0);
  }
}

TEST_CASE("VS.13: the smallest window, and the smallest one with both pictures, a tool in hand: what is painted there is heard there" * doctest::test_suite("slow")) {
  for (const bool both : {false, true})
    for (const bool turned : {false, true}) {
      CAPTURE(both);
      CAPTURE(turned);
      Live x;
      x.wide = VisualizerWindow::kMinW, x.high = VisualizerWindow::kMinH, x.stereo = true;
      const DeviceId eq = x.eq(x.a);
      x.start();
      x.w->drawOn(x.a, eq);
      x.w->tools().setMode(PlotMode::EqBrush);
      x.d->advance(0.1);
      CHECK_FALSE(x.w->stereo().visible());  // (there is no room for it)
      while (both && !x.w->stereo().visible()) {
        x.high += 1.0f;
        REQUIRE(x.high < 420.0f);
        x.w->setGeometry({0.0f, 0.0f, x.wide, x.high});
        x.d->advance(0.05);
      }
      if (both && !turned) MESSAGE("both pictures and the brush's controls from " << x.high << " px of height at " << x.wide);
      const Live::Painted p = x.paintBeat4(eq, turned, 5.0, std::string(both ? "both" : "small") + (turned ? "_3d" : "_flat"));
      REQUIRE_FALSE(p.under.empty());
      CHECK(p.under.front() == 4.0);
      if (!turned) CHECK(p.under.size() == 1);
      CHECK(x.w->stereo().visible() == both);
      CHECK(x.w->print().rect().h >= static_cast<int32_t>(PrintPane::kMinH));
    }
}

TEST_CASE("VS.13: a dynamic line on the master, drawn while the song plays: its mark is filled where it turned the sound down, and nowhere else" * doctest::test_suite("slow")) {
  Live x;
  // Loud on beats 0, 1, 4 and 5; 20 dB below that on the others. Beside it, 46 dB down, a tone that never stops: how loud that one is
  // in what leaves the master says what the line does at every moment.
  constexpr uint32_t kProbe = kTone + 1;
  x.level = [](uint32_t c, int64_t t) { return c == kProbe ? 0.005 : c == kTone && t % 24000 < 6000 ? ((t / 24000) % 4 < 2 ? 1.0 : 0.1) : 0.0; };
  (void)x.tone(kProbe, "Probe");
  x.taps = true;
  const TrackId master = x.store.current()->master->id;
  const DeviceId eq = x.eq(master);
  x.start();
  x.w->drawOn(master, eq);
  x.w->tools().setMode(PlotMode::EqLine);
  REQUIRE(x.w->target().track == master);
  PaintSettings s = x.w->tools().settings();
  s.strength = 12.0, s.width = 2.0, s.dynamic = true;
  x.w->tools().setSettings(s);
  x.frames(8.0);
  (void)x.round();
  std::array<double, 32> was{};
  for (size_t k = 0; k < was.size(); ++k) was[k] = x.toneDb(kHz[kProbe], k);
  x.d->click(x.point(5.1));  // (its Threshold is from the sound under it)
  const PaintBand* const band = x.w->lines().selectedBand();
  REQUIRE(band != nullptr);
  CHECK(band->dynamic);
  x.d->leave();
  x.link->flush();
  x.frames(8.0);
  CHECK(x.link->editsLanded());
  (void)x.round();
  std::array<double, 32> turned{};
  for (size_t k = 0; k < turned.size(); ++k) turned[k] = x.toneDb(kHz[kProbe], k) - was[k];
  x.frames(1.0);
  x.save("master_line_flat");
  EqMarks& marks = const_cast<PrintPicture&>(x.w->print().picture()).marking();
  REQUIRE(marks.size() == 1);
  // What is laid over the picture, over a grey ground: how blue it is.
  const auto row = static_cast<uint32_t>(dsp::sourceRowOf(static_cast<float>(kHz[kTone])));
  const auto blue = [&](double beat) {
    std::vector<uint32_t> texels(dsp::SourceColumn::kRows, 0xFF303030u);
    const double from = std::floor(beat * kPpq / dsp::PrintStore::kColumnTicks) * dsp::PrintStore::kColumnTicks;
    std::vector<uint32_t> strokes(texels.size());
    bool any = false;
    (void)marks.over(from, from + dsp::PrintStore::kColumnTicks, texels.data(), strokes.data(), any);
    CHECK_FALSE(any);  // (a line is in the picture itself)
    return static_cast<int>((texels[row] >> 16) & 255) - static_cast<int>(texels[row] & 255);
  };
  const int hollow = blue(3.9);
  CHECK(hollow > 0);
  int filled = 0;
  for (size_t k = 0; k < turned.size(); ++k) {
    const double middle = 0.25 * static_cast<double>(k) + 0.125;
    std::array<BandMove, 8> moves;
    const size_t n = x.w->bands().heard(BandMotion::kMaster, middle * kPpq, moves);
    MESSAGE("beat " << middle << ": the probe " << turned[k] << " dB, the band is said to do " << (n == 0 ? 0.0f : moves[0].db) << " dB, the mark " << blue(middle) << " (hollow " << hollow << ")");
    CAPTURE(middle);
    if (turned[k] < -0.5) {
      CHECK(blue(middle) > hollow + 3);
      ++filled;
    }
    if (turned[k] > -0.05) CHECK(blue(middle) == hollow);
  }
  CHECK(filled >= 4);
  CHECK(filled <= 20);
  x.press("turned");
  x.frames(5.5);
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

// From letting go until a stroke like any other is heard: a drag of a second and a half along three bars with the playhead in it (3D: five beats). The first makes
// the EQ, the others go over it. In 3D (the land is what was played: a stroke lies behind the playhead) until it is in the song.
TEST_CASE("VS.16 live perf: from letting go of an ordinary stroke until it is heard, one source and sixteen" * doctest::test_suite("perf")) {
  for (const int more : {0, 15}) {
    Running x(more);
    if (more == 0) x.w->drawOn(x.a, {});
    x.w->tools().setMode(PlotMode::EqBrush);
    PaintSettings p = x.w->tools().settings();
    p.strength = 3.0, p.size = 40.0, p.softness = 0.5;
    x.w->tools().setSettings(p);
    x.link->play(0);
    x.ctx.play();
    x.run(5.0);
    for (const bool turned : {false, true}) {
      if (turned) x.press("turned"), x.run(2.0);  // (nothing is aimed at while it is on its way)
      for (int nth = 0; nth < 4; ++nth) {
        x.link->play((turned ? 10 : 8) * kPpq);
        x.run(0.6);
        REQUIRE(x.w->turn().covers() == turned);
        REQUIRE(x.w->tools().mode() == PlotMode::EqBrush);
        double from = turned ? 1.0 : 8.0, hz = turned ? 60.0 : 480.0;
        const double beats = turned ? 5.0 : 12.0;
        const ui::Vec2 start = x.grip(from, hz);
        const size_t steps = x.steps();
        const double begun = x.now();
        x.d->move(start);
        x.d->down(start);
        while (x.now() - begun < 1.5) {
          const double k = (x.now() - begun) / 1.5;
          x.d->move(x.at(from + beats * std::min(1.0, k), hz * (1.0 + 0.125 * k)));
          x.frame();
        }
        x.drawing.clear();
        const double go = x.now();
        x.d->up(x.at(from + beats, hz * 1.125));
        const double call = x.now() - go;
        size_t waited = 0;
        for (; x.steps() == steps && x.now() < go + 5.0; ++waited) x.frame();
        x.run(1.2);
        CAPTURE(nth);
        CAPTURE(turned);
        REQUIRE(x.steps() == steps + 1);
        std::sort(x.drawing.begin(), x.drawing.end());
        const double in = x.landed - go, was = x.toneAt(go - 0.1), is = x.toneAt(go + 1.1);
        double first = 1.2, all = 0.0;
        for (double t = 0.0; t < 1.1; t += 0.0025) {
          const double db = x.toneAt(go + t);
          if (first == 1.2 && db < was - 0.5) first = t;
          if (db > is + 0.5) all = t;
        }
        MESSAGE("sources: " << 1 + more << std::string(turned ? ", 3D" : ", Flat") << ", stroke " << nth + 1 << ": in the song " << 1e3 * in << " ms after letting go (" << waited << " frames; the call of letting go "
                         << 1e3 * call << " ms)" << (turned ? std::string() : "; first heard after " + std::to_string(1e3 * first) + " ms, all of it after " + std::to_string(1e3 * all) + " ms, " + std::to_string(is - was) + " dB")
                         << "; a frame " << x.drawing[x.drawing.size() / 2] << " ms, the longest " << x.drawing.back());
        CHECK(in < 0.3);
        if (!turned) CHECK(is < was - 2.0);
        if (!turned) CHECK(first < 0.6);
      }
    }
  }
}
