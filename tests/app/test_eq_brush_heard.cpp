// VS.49: a stroke of the EQ brush is heard while the button is down: the pointer in the Visualizer's window, the link as the app has it (its compile thread, the
// JIT, strokes found on another thread) and the engine on a thread of its own, at the pace of a device. A tone goes through the track, its level is followed.
//   heard           a cut and a boost: how long from the press, and from the brush's coming over what is under the playhead later on, until the output has it;
//                   the later one compiles nothing
//   stays           what is painted already keeps its level while the brush is somewhere else, also when the stroke gets its second reserve of bands there
//   taken back      Esc with the button down: the document of the press, and its sound
//   let go          one undo step, the level that was painted, no gap and no click on the way
#include <doctest/doctest.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <complex>
#include <cstdint>
#include <memory>
#include <numbers>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "../../src/views/src/visualizer/eq_brush_tool.h"
#include "../../src/views/src/visualizer/visualizer_window.h"
#include "../support/blocks.h"
#include "../views/visualizer_fixture.h"
#include "playback_fixture.h"
#include "pq/app/project_link.h"
#include "pq/core/denormal_guard.h"
#include "pq/document/edit_tracks.h"
#include "pq/document/paint_eq.h"
#include "pq/ui/test_driver.h"
#include "pq/views/view_context.h"
#include "pq/views/visualizer.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>  // (last: it makes macros of near and far)

using namespace pq;
using namespace pq::doc;
using views::visualizer::EqBrushTool;

namespace {

constexpr double kSr = 48000.0, kBeatFrames = 24000.0, kTone = 1000.0, kShown = 32.0;  // 120 BPM; beats in the picture
constexpr uint32_t kBlock = 256;
constexpr size_t kHop = 48;

// Waits as exact as the app's own. sleep_for() comes back with the system's tick, up to 15.6 ms late: a frame of 1/60 s took 31 ms, and every time to the
// sound that is measured here had two of those ticks in it.
class Nap {
 public:
  Nap() : timer_(CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS)) { REQUIRE(timer_ != nullptr); }
  ~Nap() { CloseHandle(timer_); }
  Nap(const Nap&) = delete;
  Nap& operator=(const Nap&) = delete;
  void operator()(double ms) {
    LARGE_INTEGER due;
    due.QuadPart = -static_cast<LONGLONG>(ms * 1e4);
    if (due.QuadPart < 0 && SetWaitableTimer(timer_, &due, 0, nullptr, nullptr, FALSE) != 0) (void)WaitForSingleObject(timer_, INFINITE);
  }

 private:
  HANDLE timer_;
};

struct Rig {
  views::vtest::TestVisualizerPort prints;
  std::unique_ptr<app::ProjectLink> link;
  std::unique_ptr<views::ViewContext> ctx;
  ui::TestDriver d{1000, 420};
  views::visualizer::VisualizerWindow* w = nullptr;
  TrackId track;
  std::vector<float> out = std::vector<float>(static_cast<size_t>(60.0 * kSr));
  std::atomic<size_t> done{0};  // frames of `out`
  std::atomic<bool> stop{false};
  std::thread audio;
  Nap uiNap, audioNap;
  double longest = 0.0;  // ms, of the UI thread's frames since it was last set to 0

  Rig() {
    app::LinkConfig c;
    c.compileThread = true, c.jit = true, c.sleepAfterMs = 0.0f;
    auto made = app::ProjectLink::create(c, playback_fixture::unwiredDefaultProject());
    REQUIRE_MESSAGE(made.ok(), (made.ok() ? std::string() : made.error().message));
    link = std::move(*made);
    ctx = std::make_unique<views::ViewContext>(*link);
    link->attach(*ctx);
    ctx->setDeviceLibrary(&link->devices());
    CHECK(ctx->backgroundEdits());
    const auto t = ops::createTrack(*ctx->doc(), ctx->store().ids(), TrackKind::Audio, {}, "In");
    REQUIRE(t.ok());
    REQUIRE(ctx->store().dispatch(t->command).ok());
    track = t->tracks.at(0);
    REQUIRE(ctx->store().dispatch(SetTrackAudioInput{track, AudioInput{0, 1}}).ok());
    REQUIRE(ctx->store().dispatch(SetTrackMonitor{track, MonitorMode::In}).ok());
    playback_fixture::wireSeries(ctx->store());
    views::VisualizerSource s;
    s.source = 0, s.track = track, s.name = "In", s.rgb = 0x8499F0;
    s.paint = std::make_shared<const views::PaintLog>(views::PaintLog{{1, {}}});
    prints.list.push_back(s);
    views::vtest::print(prints.store, 0, 1, "Pad", 0.0, kShown);
    ctx->setVisualizerPort(&prints);
    views::ViewPrefs p = ctx->viewPrefs();
    p.visualizerX = p.visualizerY = 0.0f, p.visualizerW = 1000.0f, p.visualizerH = 420.0f;
    p.visualizerStereo = false, p.visualizerFollow = false;
    ctx->setViewPrefs(p);
    auto& root = d.setRoot<ui::Widget>("root");
    root.setLayout(ui::LayoutKind::Stack);
    ui::Widget& from = root.add<ui::Widget>("app");
    root.add<ui::OverlayLayer>("overlay");
    d.tree().layoutNow();
    views::toggleVisualizer(from, *ctx);
    w = views::visualizer::findVisualizer(from);
    REQUIRE(w != nullptr);
    d.tree().layoutNow();
    w->print().setTimeView(0.0, w->print().plotRect().w / (kShown * static_cast<double>(kPpq)));
    const ui::IRect name = w->legend().itemRect(0);
    d.click({static_cast<float>(name.x) + 0.5f * static_cast<float>(name.w), static_cast<float>(name.y) + 0.5f * static_cast<float>(name.h)});
    w->tools().setMode(views::visualizer::PlotMode::EqBrush);
    d.advance(0.1);
    views::visualizer::PaintSettings b = w->tools().settings();
    b.strength = 12.0, b.size = 40.0, b.softness = 1.0, b.boost = false;
    w->tools().setSettings(b);
    link->flush();
    REQUIRE(link->waitForJit(120.0));
    audio = std::thread([this] { device(); });
    link->play(0);
    frames(1.5);
  }
  ~Rig() {
    stop = true;
    if (audio.joinable()) audio.join();
    d.tree().setRoot(std::make_unique<ui::Widget>());
    link->detach();
    ctx.reset();
    link.reset();
  }
  void device() {
    DenormalGuard dg;
    const auto t0 = std::chrono::steady_clock::now();
    std::vector<float> in(kBlock), l(kBlock), r(kBlock);
    int64_t time = 0;
    while (!stop) {
      const double due = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count() * kSr;
      if (static_cast<double>(time) >= due) {
        audioNap(0.5);
        continue;
      }
      for (uint32_t f = 0; f < kBlock; ++f) in[f] = static_cast<float>(0.25 * std::sin(2.0 * std::numbers::pi * kTone / kSr * static_cast<double>(time + f)));
      const float* ins[1] = {in.data()};
      float* outs[2] = {l.data(), r.data()};
      link->engine().process(engine::AudioBlock{ins, 1, outs, 2, kBlock, time});
      time += kBlock;
      if (const size_t at = done.load(std::memory_order_relaxed); at + kBlock <= out.size()) {
        std::copy(l.begin(), l.end(), out.begin() + static_cast<std::ptrdiff_t>(at));
        done.store(at + kBlock, std::memory_order_release);
      }
    }
  }
  void frame() {
    const auto t = std::chrono::steady_clock::now();
    d.advance(1.0 / 60.0);
    (void)link->playhead();  // as a window does while it plays: the engine's queue of reports is full after 1024 blocks, later ones are lost
    link->collect();
    const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t).count();
    longest = std::max(longest, ms);
    if (ms < 1000.0 / 60.0) uiNap(1000.0 / 60.0 - ms);
  }
  void frames(double seconds) {
    const auto t = std::chrono::steady_clock::now();
    while (std::chrono::duration<double>(std::chrono::steady_clock::now() - t).count() < seconds) frame();
  }
  EqBrushTool& brush() const { return w->brush(); }
  double playing() const { return static_cast<double>(ctx->transport().playhead().tick) / static_cast<double>(kPpq); }
  ui::Vec2 at(double beat, double hz = kTone) const {
    const ui::IRect r = w->print().plotRect();
    return {static_cast<float>(r.x + beat / kShown * r.w), w->print().yOfRow(dsp::sourceRowOf(static_cast<float>(hz)))};
  }
  // The pointer goes there in so many frames.
  void sweep(double from, double to, int n) {
    for (int i = 1; i <= n; ++i) d.move(at(from + (to - from) * i / n)), frame();
  }
  size_t now() const { return done.load(std::memory_order_acquire); }
  // The tone's level, dBFS, over the 4 ms from there on.
  double level(size_t f) const {
    constexpr size_t kWin = 192;
    if (f + kWin > now()) return 0.0;
    std::complex<double> sum = 0.0;
    double weight = 0.0;
    for (size_t k = 0; k < kWin; ++k) {
      const double v = 0.5 - 0.5 * std::cos(2.0 * std::numbers::pi * (static_cast<double>(k) + 0.5) / kWin);
      sum += v * static_cast<double>(out[f + k]) * std::polar(1.0, -2.0 * std::numbers::pi * kTone / kSr * static_cast<double>(f + k));
      weight += v;
    }
    return 20.0 * std::log10(2.0 * std::abs(sum) / weight + 1e-12);
  }
  // ms from there until the level is below (above) that; < 0: not until now.
  double until(size_t from, double db, bool below) const {
    for (size_t f = from; f + 192 <= now(); f += kHop)
      if (const double x = level(f); below ? x < db : x > db) return static_cast<double>(f - from) / kSr * 1000.0;
    return -1.0;
  }
  // The loudest above 9 kHz (36 dB an octave): a click, or the edge of a gap.
  double high(size_t from, size_t to) const {
    const double v = 2.0 * std::numbers::pi * 9000.0 / kSr, al = std::sin(v) / (2.0 * 0.7071), co = std::cos(v), a0 = 1.0 + al;
    double s1[3] = {}, s2[3] = {}, p = 0.0;
    for (size_t i = from < 9600 ? 0 : from - 9600; i < std::min(to, now()); ++i) {
      double x = static_cast<double>(out[i]);
      for (int k = 0; k < 3; ++k) {
        const double y = (1.0 + co) / 2.0 / a0 * x + s1[k];
        s1[k] = -(1.0 + co) / a0 * x + 2.0 * co / a0 * y + s2[k];
        s2[k] = (1.0 + co) / 2.0 / a0 * x - (1.0 - al) / a0 * y;
        x = y;
      }
      if (i >= std::max<size_t>(from, 9600)) p = std::max(p, std::fabs(x));
    }
    return 20.0 * std::log10(p + 1e-12);
  }
};

}  // namespace

TEST_CASE("VS.49 heard: a stroke is heard while the button is down, more of it without a compile, and Esc takes it back" * doctest::test_suite("slow")) {
  double db = -12.0;  // a pass
  SUBCASE("a cut") {}
  SUBCASE("a boost") { db = 6.0; }
  const bool cut = db < 0.0;
  Rig x;
  views::visualizer::PaintSettings s = x.w->tools().settings();
  s.strength = std::fabs(db), s.boost = !cut;
  x.w->tools().setSettings(s);
  const Snapshot before = x.ctx->doc();
  const size_t steps = x.ctx->store().history().cursor();
  const double still = x.level(x.now() - 4800);
  REQUIRE(still > -14.0);  // (0.25 is -12 dBFS)
  x.longest = 0.0;
  // Where it plays, and on ahead of it.
  const double b0 = x.playing();
  const size_t press = x.now();
  x.d.move(x.at(b0 + 0.3)), x.d.down(x.at(b0 + 0.3));
  x.sweep(b0 + 0.3, b0 + 8.0, 12);
  x.frames(1.0);
  CHECK(x.brush().painting());
  CHECK(x.ctx->store().inGesture());
  CHECK(x.ctx->store().history().cursor() == steps);
  const double first = x.until(press, still + 0.5 * db, cut);
  const double frame1 = std::exchange(x.longest, 0.0);
  // A second pass, over where it is by now: as much again. The brush stands beside the playhead, and comes over it with one move.
  const uint64_t compiles = x.link->stats().compiles;
  x.sweep(b0 + 8.0, x.playing() + 2.5, 4);
  const double once = x.level(x.now() - 480);
  const size_t pass = x.now();
  x.d.move(x.at(x.playing() - 1.0));
  x.frames(0.6);
  const double second = x.until(pass, once + 0.5 * db, cut), twice = x.level(x.now() - 480);
  const double frame2 = std::exchange(x.longest, 0.0);
  CHECK(x.link->stats().compiles == compiles);
  CHECK(x.brush().painting());
  const int laid = x.brush().steps();
  // Esc.
  const size_t esc = x.now();
  x.d.press({ui::key::kEscape, ui::mod::kNone});
  CHECK(x.ctx->doc() == before);
  CHECK(x.ctx->store().history().cursor() == steps);
  CHECK_FALSE(x.ctx->store().inGesture());
  x.frames(1.0);
  const double back = x.until(esc, still + (cut ? -0.5 : 0.5), !cut);
  x.d.up(x.at(b0 + 6.0));
  MESSAGE("heard " << first << " ms after the press (the first stroke of a track: its EQ is made and compiled), a further pass " << second << " ms after the brush came over the playhead, " << once - still << " and "
                   << twice - still << " dB; gone " << back << " ms after Esc; " << laid << " steps; the longest frame " << frame1 << " ms with the press, " << frame2 << " ms later; above 9 kHz "
                   << x.high(24000, press) << " dBFS before, at most " << x.high(press, x.now()) << " dBFS");
  CHECK(first > 0.0);
  CHECK(second > 0.0);
  CHECK(second < 120.0);  // (a step begins in every second frame and is in with the next, then a block of the device: about 50 ms at the most; the rest is for a machine at work)
  CHECK(back >= 0.0);
  CHECK(once - still == doctest::Approx(db).epsilon(0.08));
  CHECK(twice - still == doctest::Approx(2.0 * db).epsilon(0.08));
  CHECK(x.high(press, x.now()) < (cut ? -70.0 : -58.0));  // (boosted, the tone is 12 dB louder than it was)
}

TEST_CASE("VS.49 heard: let go, a stroke is one undo step and goes on sounding as it did, without a gap" * doctest::test_suite("slow")) {
  Rig x;
  const Snapshot before = x.ctx->doc();
  const size_t steps = x.ctx->store().history().cursor();
  const double still = x.level(x.now() - 4800), b0 = x.playing();
  const size_t press = x.now();
  x.d.move(x.at(b0 + 0.3)), x.d.down(x.at(b0 + 0.3));
  x.sweep(b0 + 0.3, b0 + 10.0, 20);
  x.frames(1.2);
  const size_t up = x.now();
  x.d.up(x.at(b0 + 10.0));
  x.frames(1.2);
  CHECK(x.brush().waiting() == 0);
  CHECK_FALSE(x.ctx->store().inGesture());
  CHECK(x.ctx->store().history().cursor() == steps + 1);
  const std::optional<PaintEq> eq = paintEq(*x.ctx->doc(), x.track);
  REQUIRE(eq);
  CHECK(paintedStrokes(*eq).size() == 1);
  CHECK(eq->bands.size() <= 2);  // (what was made for it in vain is gone)
  double low = 0.0, high = -100.0, quickest = 0.0;
  size_t lowAt = up;
  for (size_t f = up - 4800; f + 192 <= x.now(); f += kHop) {
    const double db = x.level(f) - still;
    if (db < low) low = db, lowAt = f;
    high = std::max(high, db);
    if (f + 192 + 240 <= x.now()) quickest = std::max(quickest, std::fabs(x.level(f + 240) - still - db));  // in 5 ms
  }
  MESSAGE("from a tenth of a second before the button is up to a second after it the level lies between " << low << " (" << (static_cast<double>(lowAt) - static_cast<double>(up)) / kSr * 1000.0 << " ms after the release) and " << high
                                   << " dB, painted " << x.level(up - 480) - still << ", in the end " << x.level(x.now() - 480) - still << ", the quickest way " << quickest << " dB in 5 ms; above 9 kHz at most " << x.high(press, x.now()) << " dBFS; " << eq->bands.size() << " bands");
  CHECK(high < -11.0);
  CHECK(low > -13.0);
  CHECK(x.high(press, x.now()) < -70.0);
  REQUIRE(x.ctx->store().undo());
  CHECK(x.ctx->doc() == before);
}

TEST_CASE("VS.49 heard: what is painted already goes on sounding as it does while the brush scribbles somewhere else and gets more bands for it" * doctest::test_suite("slow")) {
  Rig x;
  views::visualizer::PaintSettings s = x.w->tools().settings();
  s.strength = views::visualizer::PaintSettings::kMaxDb;  // (as much as one band gives: no two passes can be one)
  x.w->tools().setSettings(s);
  const double still = x.level(x.now() - 4800), b0 = x.playing();
  x.d.move(x.at(b0 + 0.3)), x.d.down(x.at(b0 + 0.3));
  x.sweep(b0 + 0.3, b0 + 9.0, 14);
  x.frames(0.8);
  // To and fro over one place, far ahead of what is played: three frames a pass. After seven of them the first reserve is in use, half a second later comes
  // the second one, with a compile while the first part plays.
  const int laid = x.brush().steps();
  const uint64_t compiles = x.link->stats().compiles;
  const size_t from = x.now();
  x.longest = 0.0;
  for (int i = 0; i < 90; ++i) {
    const int pass = i / 3;
    const double way = (i % 3 + 1) / 3.0;
    x.d.move(x.at(b0 + (pass % 2 == 0 ? 11.0 + 8.0 * way : 19.0 - 8.0 * way), 150.0 * std::exp2(0.7 * (pass % 8))));
    x.frame();
  }
  const size_t to = x.now();
  CHECK(x.brush().painting());
  CHECK(x.playing() < b0 + 7.0);  // (it plays under the first part all the while)
  double low = 0.0, high = -100.0;
  size_t lowAt = from, highAt = from;
  for (size_t f = from; f + 192 <= to; f += kHop) {
    const double db = x.level(f) - still;
    if (db < low) low = db, lowAt = f;
    if (db > high) high = db, highAt = f;
  }
  const auto ms = [&](size_t f) { return static_cast<double>(f - from) / kSr * 1000.0; };
  MESSAGE((x.brush().steps() - laid) << " steps and " << (x.link->stats().compiles - compiles) << " compiles while it was elsewhere; the level under the first part between " << low << " (after " << ms(lowAt) << " ms) and " << high
                                   << " dB (after " << ms(highAt) << " ms); above 9 kHz at most " << x.high(from, to) << " dBFS; the longest frame " << x.longest << " ms");
  CHECK(x.brush().steps() - laid > 15);
  CHECK(x.link->stats().compiles == compiles + 1);  // (the second reserve, and never one more)
  CHECK(high - low < 0.1);  // (nobody can hear a tenth of a dB, and it is far more than the numbers are off by: nothing changes)
  CHECK(high < -21.0);
  CHECK(x.high(from, to) < -70.0);
  x.d.press({ui::key::kEscape, ui::mod::kNone});
  x.d.up(x.at(b0 + 15.0));
}

TEST_CASE("VS.49 heard: at the end of a scribble, where the steps had to do with the bands there were, the sound goes to that of the whole without a click" * doctest::test_suite("slow")) {
  double strength = 1.0;  // dB a pass
  int moves = 90;
  SUBCASE("many weak passes") {}
  SUBCASE("a few strong ones") { strength = 6.0, moves = 24; }
  Rig x;
  views::visualizer::PaintSettings s = x.w->tools().settings();
  s.strength = strength;
  x.w->tools().setSettings(s);
  const double still = x.level(x.now() - 4800), b0 = x.playing();
  // What the EQ does to the tone.
  const auto eqDb = [](const PaintEq& eq, double beat) {
    double db = 0.0;
    for (const PaintBand& b : eq.bands) db += bellDb(b.frequency.at(beat * static_cast<double>(kPpq)), b.q.at(beat * static_cast<double>(kPpq)), b.gain.at(beat * static_cast<double>(kPpq)), kTone);
    return db;
  };
  x.d.move(x.at(b0 + 0.5)), x.d.down(x.at(b0 + 0.5));
  for (int i = 0; i < moves; ++i) x.d.move(x.at(b0 + 5.0 + 4.5 * std::sin(0.9 * i), kTone * std::exp2(0.6 * std::sin(1.3 * i)))), x.frame();
  x.frames(0.3);
  const std::optional<PaintEq> live = paintEq(*x.ctx->doc(), x.track);
  REQUIRE(live);
  const double beat = x.playing();
  const size_t up = x.now();
  x.d.up(x.at(b0 + 5.0));
  x.frames(1.2);
  CHECK(x.brush().waiting() == 0);
  const std::optional<PaintEq> whole = paintEq(*x.ctx->doc(), x.track);
  REQUIRE(whole);
  // The step where it plays as the whole comes in (at most half a second later), and what lies between the two from the release on.
  double step = 0.0, least = 0.0, most = -200.0, quickest = 0.0, low = 0.0, high = -200.0;
  for (double b = beat - 0.2; b < x.playing(); b += 0.02) {
    const double one = eqDb(*live, b), other = eqDb(*whole, b);
    if (b >= beat && b < beat + 1.0) step = std::max(step, std::fabs(one - other));
    least = std::min({least, one, other}), most = std::max({most, one, other});
  }
  for (size_t f = up; f + 192 + 240 <= x.now(); f += kHop) {
    const double db = x.level(f) - still;
    low = std::min(low, db), high = std::max(high, db);
    quickest = std::max(quickest, std::fabs(x.level(f + 240) - still - db));  // in 5 ms
  }
  MESSAGE("live " << live->bands.size() << " bands, whole " << whole->bands.size() << "; a step of " << step << " dB at the most where it plays; the EQ between " << least << " and " << most << " dB, heard between " << low << " and " << high
                  << "; the quickest way " << quickest << " dB in 5 ms; above 9 kHz at most " << x.high(up - 480, x.now()) << " dBFS, before the end " << x.high(up - 24000, up - 480));
  CHECK(low > least - 1.0);
  CHECK(high < most + 1.0);
  CHECK(x.high(up - 480, x.now()) < -70.0);
}
