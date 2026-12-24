// VS.5: strokes as the engine plays them, against the lanes they were written as: a tone through a track's EQ, its level followed
// every half millisecond. (The engine takes 20 ms to follow a value, kParamRampSeconds: the level is that much later, and a
// dab of a tenth of a second or less does not get to its full depth. That is every automation's, not the brush's.)
#include <doctest/doctest.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <complex>
#include <cstdint>
#include <functional>
#include <memory>
#include <numbers>
#include <random>
#include <span>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "../support/blocks.h"
#include "../ui/thread_cpu.h"
#include "playback_fixture.h"
#include "pq/app/project_link.h"
#include "pq/core/denormal_guard.h"
#include "pq/core/rt_scope.h"
#include "pq/document/edit_eq_brush.h"
#include "pq/document/edit_modules.h"
#include "pq/document/edit_tracks.h"
#include "pq/document/eq_brush.h"
#include "pq/document/paint_eq.h"
#include "pq/dsp/svf_design.h"

using namespace pq;
using namespace pq::doc;

namespace {

constexpr double kSr = 48000.0, kBeatFrames = 24000.0;  // 120 BPM
constexpr double kLag = 0.020 * kSr;
constexpr uint32_t kBlock = 256;
constexpr size_t kHop = 24;

struct Strokes {
  DocumentStore store{playback_fixture::unwiredDefaultProject()};
  TrackId track;
  Strokes() {
    store.setDeviceLibrary(&playback_fixture::unitsLibrary());
    const auto made = ops::createTrack(*store.current(), store.ids(), TrackKind::Audio, {}, "In");
    REQUIRE(made.ok());
    dispatch(made->command);
    track = made->tracks.at(0);
    dispatch(SetTrackAudioInput{track, AudioInput{0, 1}});
    dispatch(SetTrackMonitor{track, MonitorMode::In});
    playback_fixture::wireSeries(store);
  }
  void dispatch(const Command& c) { REQUIRE(store.dispatch(c).ok()); }
  void paint(const EqBrush& b, const std::vector<std::pair<double, double>>& way) {  // beats, Hz
    BrushMask m(b);
    for (const auto& [beat, hz] : way) m.moveTo(beat * static_cast<double>(kPpq), hz);
    const auto r = ops::paintStroke(*store.current(), store.ids(), track, fitBrush(m));
    REQUIRE_MESSAGE(r.ok(), (r.ok() ? std::string() : r.error().message));
    dispatch(r->command);
  }
  PaintEq eq() const { return paintEq(*store.current(), track).value(); }
  // What its lanes say, dB.
  static double should(const PaintEq& eq, double beat, double hz) {
    double db = 0.0;
    for (const PaintBand& b : eq.bands) {
      const double tick = beat * static_cast<double>(kPpq);
      dsp::SvfParams p;
      p.mode = dsp::SvfMode::Bell;
      p.cutoffHz = b.frequency.at(tick), p.q = b.q.at(tick), p.gainDb = b.gain.at(tick);
      db += 20.0 * std::log10(std::abs(dsp::svfResponse(p, 2.0 * std::numbers::pi * hz / kSr)));
    }
    return db;
  }
  // A tone's level from beat 0 on, dB against what it is in the first beat, every kHop frames. `first`, `second`: how loud it goes into the
  // two input channels; `at`: the side that is listened to.
  std::vector<double> level(double hz, double beats, double first = 1.0, double second = 1.0, int at = 0) const {
    app::LinkConfig c;
    c.compileThread = false, c.jit = false, c.sleepAfterMs = 0.0f;
    auto made = app::ProjectLink::create(c, store.current());
    REQUIRE_MESSAGE(made.ok(), (made.ok() ? std::string() : made.error().message));
    const std::unique_ptr<app::ProjectLink> link = std::move(made.value());
    link->flush();
    std::vector<float> in(kBlock), other(kBlock), l(kBlock), r(kBlock), out;
    int64_t time = 0;
    const auto run = [&](int blocks, bool keep) {
      for (int k = 0; k < blocks; ++k, time += kBlock) {
        for (uint32_t f = 0; f < kBlock; ++f)
          in[f] = static_cast<float>(0.25 * first * std::sin(2.0 * std::numbers::pi * hz / kSr * static_cast<double>(time + f)));
        for (uint32_t f = 0; f < kBlock; ++f)
          other[f] = static_cast<float>(0.25 * second * std::sin(2.0 * std::numbers::pi * hz / kSr * static_cast<double>(time + f)));
        const float* ins[2] = {in.data(), other.data()};
        float* outs[2] = {l.data(), r.data()};
        {
          RtScope rt;
          DenormalGuard dg;
          link->engine().process(engine::AudioBlock{ins, 2, outs, 2, kBlock, time});
        }
        if (keep) out.insert(out.end(), at == 0 ? l.begin() : r.begin(), at == 0 ? l.end() : r.end());
      }
    };
    run(100, false);
    link->play(0);
    run(static_cast<int>(beats * kBeatFrames / kBlock) + 2, true);
    std::vector<double> db = levels(out, hz);
    const double still = db[static_cast<size_t>(0.5 * kBeatFrames) / kHop];
    for (double& x : db) x -= still;
    return db;
  }
  // A tone's level in a recording, dB, every kHop frames.
  std::vector<double> levels(const std::vector<float>& out, double hz) const {
    const size_t win = static_cast<size_t>(std::max(96.0, 2.0 * kSr / hz));
    std::vector<double> db;
    for (size_t f = 0; f + win <= out.size(); f += kHop) {
      std::complex<double> sum = 0.0;
      double weight = 0.0;
      for (size_t k = 0; k < win; ++k) {
        const double w = 0.5 - 0.5 * std::cos(2.0 * std::numbers::pi * (static_cast<double>(k) + 0.5) / static_cast<double>(win));
        sum += w * static_cast<double>(out[f + k]) * std::polar(1.0, -2.0 * std::numbers::pi * hz / kSr * static_cast<double>(f + k));
        weight += w;
      }
      db.push_back(20.0 * std::log10(2.0 * std::abs(sum) / weight + 1e-12));
    }
    middle_ = 0.5 * static_cast<double>(win);
    return db;
  }
  double beatOf(size_t i) const { return (static_cast<double>(i * kHop) + middle_ - kLag) / kBeatFrames; }
  mutable double middle_ = 0.0;
};

}  // namespace

TEST_CASE("VS.5 playback: a soft dab and a diagonal are heard as their lanes say, without a step") {
  const auto beat = static_cast<double>(kPpq);
  Strokes s;
  s.paint(EqBrush{beat, 1.0, 1.0, -12.0}, {{3.0, 1000.0}});
  s.paint(EqBrush{beat, 0.8, 1.0, -6.0}, {{6.0, 300.0}, {7.0, 600.0}, {8.0, 1200.0}, {9.0, 2400.0}});
  const PaintEq eq = s.eq();
  for (const double hz : {300.0, 1000.0, 2000.0}) {
    CAPTURE(hz);
    const std::vector<double> is = s.level(hz, 11.0);
    double worst = 0.0, step = 0.0, deepest = 0.0;
    for (size_t i = 0; i < is.size(); ++i) {
      if (s.beatOf(i) < 1.0) continue;
      worst = std::max(worst, std::fabs(is[i] - Strokes::should(eq, s.beatOf(i), hz)));
      step = std::max(step, std::fabs(is[i] - is[i - 1]));
      deepest = std::min(deepest, is[i]);
    }
    MESSAGE(hz << " Hz: " << deepest << " dB at the deepest, at most " << worst << " dB off, " << step << " dB in half a millisecond");
    CHECK(worst < 0.5);
    CHECK(step < 0.1);
  }
}

TEST_CASE("VS.5 playback: from one hard stroke to the next the bell is not heard on its way") {
  const auto beat = static_cast<double>(kPpq);
  for (const double gap : {0.001, 0.04, 0.12, 0.13, 0.5}) {
    CAPTURE(gap);
    Strokes s;
    const EqBrush hard{0.5 * beat, 0.5, 0.0, 24.0};
    s.paint(hard, {{3.0, 100.0}});
    s.paint(hard, {{4.0 + gap, 8000.0}});
    const std::vector<double> is = s.level(900.0, 6.0);  // between the two
    double most = 0.0;
    for (size_t i = 0; i < is.size(); ++i)
      if (s.beatOf(i) > 1.0) most = std::max(most, std::fabs(is[i]));
    CHECK(most < 0.6);
  }
}

TEST_CASE("VS.20 playback: a scribble is heard no louder than it was painted") {
  // To and fro over a picture of 1200 x 600 px and 32 beats, +13 dB: the bells overlap, and what they play adds up. (Its passes add too, up to
  // 24 dB, VS.16: what counts is the most that was painted at that moment, at any height.)
  struct Heard {
    double most = 0.0, least = 0.0, beyond = -100.0, over = 0.0;  // dB, dB, dB over what was painted then, ms at more than 3 dB over it
  };
  const auto scribble = [](uint32_t seed, double smallest, double largest, int steps, double hz, double beats) {
    std::mt19937 rng(seed);
    const auto any = [&](double a, double b) { return a + (b - a) * static_cast<double>(rng()) / 4294967296.0; };
    const double size = any(smallest, largest), beatsPerPx = 32.0 / 1200.0, pxPerOctave = 600.0 / 9.97;
    std::vector<std::pair<double, double>> way;
    double x = 600.0, y = 400.0;
    for (int k = 0; k < steps; ++k) {
      way.emplace_back(x * beatsPerPx, 20.0 * std::exp2((600.0 - y) / pxPerOctave));
      x = std::clamp(x + any(-40.0, 40.0), 200.0, 1200.0), y = std::clamp(y + any(-40.0, 40.0), 0.0, 600.0);
    }
    Strokes s;
    const EqBrush brush{size * beatsPerPx * static_cast<double>(kPpq), size / pxPerOctave, 0.5, 13.0};
    s.paint(brush, way);
    BrushMask mask(brush);
    for (const auto& [beat, at] : way) mask.moveTo(beat * static_cast<double>(kPpq), at);
    std::vector<float> column(400);
    const auto painted = [&](double beat) {  // … within the 20 ms the engine follows a lane in
      double most = 0.0;
      for (const double ms : {-20.0, -10.0, 0.0, 10.0, 20.0}) {
        mask.column((beat + ms * 1e-3 * kSr / kBeatFrames) * static_cast<double>(kPpq), column);
        for (const float db : column) most = std::max(most, static_cast<double>(db));
      }
      return most;
    };
    const std::vector<double> is = s.level(hz, beats);
    Heard h;
    for (size_t i = 0; i < is.size(); ++i) {
      if (s.beatOf(i) < 1.0) continue;
      h.most = std::max(h.most, is[i]), h.least = std::min(h.least, is[i]);
      const double beyond = is[i] - painted(s.beatOf(i));
      h.beyond = std::max(h.beyond, beyond);
      if (beyond > 3.0) h.over += 1000.0 * static_cast<double>(kHop) / kSr;
    }
    MESSAGE("a brush of +13 dB and " << size << " px at " << hz << " Hz: " << h.most << " dB at the most, " << h.beyond << " beyond what was painted then, more than 3 of it for " << h.over
                                     << " ms; " << h.least << " dB at the least");
    CHECK(h.most > 11.0);
    CHECK(h.least > -0.5);
    return h;
  };
  // (4.5 dB before the bells had a limit; 0.5 now)
  CHECK(scribble(48, 12.0, 30.0, 100, 185.0, 21.0).beyond < 2.0);
  // A thin brush and big jumps: 10 dB before there was one, more than 3 for 59 ms. Its bells pass each other faster than the engine follows
  // a lane (20 ms), so what the lanes say is not all that is heard: for 10 ms it is still up to 4.
  CHECK(scribble(3, 4.0, 9.0, 160, 1947.0, 18.0).over < 15.0);
}

TEST_CASE("VS.20 playback: strokes on an EQ that is then switched to L/R or M/S are heard on both sides, as they were painted") {
  const auto beat = static_cast<double>(kPpq);
  for (const EqMode mode : {EqMode::LeftRight, EqMode::MidSide}) {
    CAPTURE(static_cast<int>(mode));
    Strokes s;
    s.dispatch(SetTrackAudioInput{s.track, AudioInput{0, 2}});
    s.paint(EqBrush{beat, 1.0, 1.0, -12.0}, {{3.0, 1000.0}});
    const PaintEq eq = s.eq();
    const auto split = ops::setEqMode(*s.store.current(), s.store.ids(), eq.id, mode);
    REQUIRE_MESSAGE(split.ok(), (split.ok() ? std::string() : split.error().message));
    s.dispatch(split->command);
    for (const bool other : {false, true}) {  // left and right by themselves; the middle, and what is only at the sides
      CAPTURE(other);
      const std::vector<double> is = mode == EqMode::LeftRight ? s.level(1000.0, 5.0, other ? 0.0 : 1.0, other ? 1.0 : 0.0, other ? 1 : 0)
                                                               : s.level(1000.0, 5.0, 1.0, other ? -1.0 : 1.0);
      double worst = 0.0, deepest = 0.0;
      for (size_t i = 0; i < is.size(); ++i) {
        if (s.beatOf(i) < 1.0) continue;
        worst = std::max(worst, std::fabs(is[i] - Strokes::should(eq, s.beatOf(i), 1000.0)));
        deepest = std::min(deepest, is[i]);
      }
      MESSAGE(std::string(mode == EqMode::LeftRight ? (other ? "right" : "left") : (other ? "side" : "mid")) << ": " << deepest << " dB at the deepest, at most " << worst << " dB off");
      CHECK(deepest < -10.0);
      CHECK(worst < 0.5);
    }
  }
}

// ---- live, with the JIT ------------------------------------------------------------------------------------------------------

namespace {

// The song as it plays while it is edited. What is recorded begins with the song.
struct Playing {
  Strokes& s;
  double hz;
  std::unique_ptr<app::ProjectLink> link;
  ListenerId sub = 0;
  std::vector<float> out;
  double worstUs = 0.0;  // the longest block since it was last set to 0: the audio thread's own time
  Playing(Strokes& strokes, double tone, bool compileThread) : s(strokes), hz(tone) {
    (void)pq::test::threadCpuUs();  // (calibrates its clock once: not within an RtScope)
    app::LinkConfig c;
    c.compileThread = compileThread, c.jit = true, c.sleepAfterMs = 0.0f;
    auto made = app::ProjectLink::create(c, s.store.current());
    REQUIRE_MESSAGE(made.ok(), (made.ok() ? std::string() : made.error().message));
    link = std::move(made.value());
    sub = s.store.subscribe([this](const StoreEvent& e) { link->onDocumentChange(e); });
    link->flush();
    REQUIRE(link->waitForJit(120.0));
    run(100);
    out.clear();
    link->play(0);
  }
  ~Playing() { s.store.unsubscribe(sub); }
  double beat() const { return static_cast<double>(out.size()) / kBeatFrames; }
  void block() {
    float in[kBlock], l[kBlock], r[kBlock];
    for (uint32_t f = 0; f < kBlock; ++f) in[f] = static_cast<float>(0.25 * std::sin(2.0 * std::numbers::pi * hz / kSr * static_cast<double>(time_ + f)));
    const float* ins[1] = {in};
    float* outs[2] = {l, r};
    {
      RtScope rt;
      DenormalGuard dg;
      const double t0 = pq::test::threadCpuUs();
      link->engine().process(engine::AudioBlock{ins, 1, outs, 2, kBlock, time_});
      worstUs = std::max(worstUs, pq::test::threadCpuUs() - t0);
    }
    out.insert(out.end(), l, l + kBlock);
    time_ += kBlock;
    if ((++blocks_ & 63) == 0) link->collect();
  }
  void run(int blocks) {
    for (int k = 0; k < blocks; ++k) block();
  }
  void to(double beat) {
    while (static_cast<double>(out.size()) < beat * kBeatFrames) block();
  }
  // As a device asks for it, until the song is at `beat`.
  void realTime(double beat) {
    const auto t0 = std::chrono::steady_clock::now();
    const size_t begin = out.size();
    while (static_cast<double>(out.size()) < beat * kBeatFrames) {
      const double due = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count() * kSr;
      if (static_cast<double>(out.size() - begin) < due) block();
      else std::this_thread::yield();
    }
  }
  // The loudest above 9 kHz (36 dB per octave) between two beats: a click, or the edge of a gap.
  double high(double from, double to) const {
    const double w = 2.0 * std::numbers::pi * 9000.0 / kSr, al = std::sin(w) / (2.0 * 0.7071), co = std::cos(w), a0 = 1.0 + al;
    double s1[3] = {}, s2[3] = {}, p = 0.0;
    const size_t a = static_cast<size_t>(from * kBeatFrames), b = std::min(out.size(), static_cast<size_t>(to * kBeatFrames));
    for (size_t i = a < 9600 ? 0 : a - 9600; i < b; ++i) {
      double x = out[i];
      for (int k = 0; k < 3; ++k) {
        const double y = (1.0 + co) / 2.0 / a0 * x + s1[k];
        s1[k] = -(1.0 + co) / a0 * x + 2.0 * co / a0 * y + s2[k];
        s2[k] = (1.0 + co) / 2.0 / a0 * x - (1.0 - al) / a0 * y;
        x = y;
      }
      if (i >= std::max<size_t>(a, 4800)) p = std::max(p, std::fabs(x));
    }
    return 20.0 * std::log10(p + 1e-12);
  }

private:
  int64_t time_ = 0;
  uint32_t blocks_ = 0;
};

// The EQ as it was heard from a beat on.
struct Heard {
  double from = 0.0;
  PaintEq eq;  // without bands: nothing done
};
// How far the level is from what the lanes say, dB: at most, where nothing was edited within the last `settle` beats; within them
// the level has to lie between before and after (`between`: how far it is out of that). A level's window reaches past its beat
// (by the engine's 20 ms and half its length), so it hears an edit that much before it.
struct Off {
  double worst = 0.0, between = 0.0, deepest = 0.0;
  double at = 0.0;  // the beat of `worst`
  double late = 0.0;  // ms from the last edit until the level stayed within 0.5 dB of it
};
Off offFrom(const Strokes& s, const Playing& p, const std::vector<Heard>& log, double settle) {
  std::vector<double> is = s.levels(p.out, p.hz);
  const double still = is[static_cast<size_t>(0.5 * kBeatFrames) / kHop], ahead = (kLag + s.middle_) / kBeatFrames;
  Off o;
  for (size_t i = 0; i < is.size(); ++i) {
    const double beat = s.beatOf(i);
    if (beat < 0.5) continue;
    size_t k = log.size();
    while (k > 0 && log[k - 1].from - ahead > beat) --k;
    const double now = k == 0 ? 0.0 : Strokes::should(log[k - 1].eq, beat, p.hz), db = is[i] - still;
    o.deepest = std::min(o.deepest, db);
    if (k == log.size() && k > 0 && std::fabs(db - now) > 0.5) o.late = (beat + ahead - log[k - 1].from) * 1000.0 * kBeatFrames / kSr;
    if (k == 0 || beat > log[k - 1].from + settle) {
      if (std::fabs(db - now) > o.worst) o.worst = std::fabs(db - now), o.at = beat;
    } else {
      const double before = k == 1 ? 0.0 : Strokes::should(log[k - 2].eq, beat, p.hz);
      o.between = std::max({o.between, std::min(now, before) - db, db - std::max(now, before)});
    }
  }
  return o;
}

// To and fro over the whole height and `beats`, by a hand that is in a hurry.
std::vector<std::pair<double, double>> scribbled(double from, double beats, int limbs) {
  std::mt19937 r(9);
  std::vector<std::pair<double, double>> corners{{from, 300.0}}, way;
  for (int i = 0; i < limbs; ++i) corners.push_back({from + beats * static_cast<double>(r() % 1000) / 1000.0, 100.0 * std::pow(60.0, static_cast<double>(r() % 1000) / 1000.0)});
  for (size_t i = 0; i + 1 < corners.size(); ++i)
    for (int k = 0; k < 8; ++k) {
      const double u = k / 8.0;
      way.push_back({corners[i].first + u * (corners[i + 1].first - corners[i].first), corners[i].second * std::pow(corners[i + 1].second / corners[i].second, u)});
    }
  return way;
}

}  // namespace

TEST_CASE("VS.5 playback with the JIT: painted, undone and redone while it plays: heard where it was painted, no gap, no click" * doctest::test_suite("slow")) {
  const auto beat = static_cast<double>(kPpq);
  Strokes s;
  Playing p(s, 1000.0, false);
  std::vector<Heard> log;
  const auto edited = [&](bool built) {
    p.link->flush();
    if (built) REQUIRE(p.link->waitForJit(120.0));
    const auto e = paintEq(*s.store.current(), s.track);
    log.push_back({p.beat(), e ? *e : PaintEq{}});
  };
  p.to(1.0);
  const double before = p.high(0.2, 1.0);
  s.paint(EqBrush{beat, 1.0, 1.0, -12.0}, {{4.0, 1000.0}});  // ahead of the playhead: the first one makes the EQ
  edited(false);
  p.to(2.0);
  s.paint(EqBrush{beat, 0.8, 1.0, -9.0}, {{8.0, 1000.0}, {24.0, 1000.0}});
  edited(true);
  p.to(12.0);
  REQUIRE(s.store.undo());  // in the middle of it
  edited(false);
  p.to(14.0);
  REQUIRE(s.store.redo());
  edited(true);
  p.to(16.0);
  s.paint(EqBrush{beat, 0.6, 1.0, 6.0}, {{12.0, 3000.0}, {20.0, 500.0}});  // over where it plays
  edited(false);
  p.to(18.0);
  REQUIRE(s.store.undo());
  REQUIRE(s.store.undo());
  edited(true);
  p.to(20.0);
  REQUIRE(s.store.redo());
  edited(false);
  p.to(27.0);
  const Off o = offFrom(s, p, log, 0.12);  // 60 ms: the crossfade, and the engine's 20 ms to a value
  MESSAGE("at the deepest " << o.deepest << " dB; at most " << o.worst << " dB from what the lanes say (beat " << o.at << "), " << o.between << " dB out of before and after while an edit comes in; above 9 kHz "
                            << before << " dBFS before, at most " << p.high(1.0, 27.0) << " dBFS");
  CHECK(o.deepest < -8.0);
  CHECK(o.worst < 0.5);
  CHECK(o.between < 1.0);
  CHECK(p.high(1.0, 27.0) < std::max(before + 6.0, -80.0));
}

TEST_CASE("VS.5 playback perf: a long scribble while it plays: how long until it is heard, what the audio thread's longest block is" * doctest::test_suite("perf")) {
  const auto beat = static_cast<double>(kPpq);
  Strokes s;
  Playing p(s, 1000.0, true);
  p.realTime(2.0);
  p.worstUs = 0.0;
  p.realTime(4.0);
  const double quiet = std::exchange(p.worstUs, 0.0);
  const auto now = [] { return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count(); };
  // (Found before: the app does it in pieces of 5 ms between frames, tests/views/test_eq_brush_tool.cpp.)
  BrushMask m(EqBrush{beat, 0.6, 1.0, -12.0});
  for (const auto& [b, f] : scribbled(4.0, 32.0, 24)) m.moveTo(b * beat, f);
  double t = now();
  const auto fit = fitBrush(m);
  const double fitted = now() - t;
  p.realTime(5.0);
  t = now();
  const double at = p.beat();
  const auto r = ops::paintStroke(*s.store.current(), s.store.ids(), s.track, fit);
  REQUIRE(r.ok());
  s.dispatch(r->command);
  const double call = now() - t;
  p.realTime(9.0);
  REQUIRE(p.link->waitForJit(120.0));
  p.realTime(12.0);
  const std::vector<Heard> log{{at, s.eq()}};
  size_t points = 0;
  for (const PaintBand& b : s.eq().bands)
    for (const PaintParam* q : {&b.gain, &b.frequency, &b.q}) points += q->lane ? q->lane->points.size() : 0;
  const Off o = offFrom(s, p, log, 0.5);
  MESSAGE("a scribble of 32 beats: " << s.eq().bands.size() << " bands, " << points << " points, found in " << fitted << " ms; the edit's call " << call
                                     << " ms; the audio thread's longest block of 256 frames (5333 us) " << quiet << " us before, " << p.worstUs << " us while it came in; heard " << call + o.late << " ms after the edit began (" << o.deepest << " dB at the deepest); at most " << o.worst
                                     << " dB from what the lanes say from a quarter of a second on, " << o.between << " dB out of before and after until then; above 9 kHz " << p.high(2.0, 4.9)
                                     << " dBFS before, at most " << p.high(5.0, 12.0) << " dBFS");
  CHECK(o.deepest < -6.0);
  CHECK(o.late > 0.0);
  CHECK(o.worst < 0.5);
  CHECK(o.between < 1.0);
  CHECK(p.high(5.0, 12.0) < -80.0);
  CHECK(p.worstUs < 2000.0);
}

TEST_CASE("VS.5 playback perf: 32 bands with lanes, outside the strokes and inside" * doctest::test_suite("perf")) {
  const auto beat = static_cast<double>(kPpq);
  struct Kind {
    const char* name;
    int bands;
    bool glide;
  };
  // (Of one track of many, on the audio thread: the cheapest of 40 stretches of a quarter of a beat each, in % of a core.)
  const auto cost = [&](const Kind& k) {
    Strokes s;
    for (int i = 0; i < k.bands; ++i) {
      const double hz = 40.0 * std::exp2(8.6 * i / 31.0);
      const EqBrush b{beat, 0.12, 0.3, i % 2 ? -6.0 : 6.0};
      if (k.glide) s.paint(b, {{16.0, hz}, {31.0, hz * 1.12}});
      else s.paint(b, {{16.0, hz}, {31.0, hz}});
    }
    if (k.bands > 0) REQUIRE(s.eq().bands.size() == static_cast<size_t>(k.bands));
    Playing p(s, 1000.0, false);
    std::pair<double, double> out{1e9, 1e9};
    const auto measure = [&](double from, double& best) {
      p.link->locate(static_cast<Ticks>(from * beat));
      p.run(20);
      for (int i = 0; i < 40; ++i) {
        const double t0 = pq::test::threadCpuUs();
        p.run(23);
        best = std::min(best, 1e-4 * (pq::test::threadCpuUs() - t0) / (23.0 * kBlock / kSr));
      }
    };
    measure(1.0, out.first);
    measure(17.5, out.second);
    return out;
  };
  const std::pair<double, double> none = cost({"no EQ", 0, false});
  for (const Kind& k : {Kind{"1 band, still", 1, false}, Kind{"1 band, gliding", 1, true}, Kind{"32 bands, still", 32, false}, Kind{"32 bands, gliding", 32, true}}) {
    const auto [outside, inside] = cost(k);
    MESSAGE(std::string(k.name) << ": " << outside - none.first << " % of a core outside the strokes, " << inside - none.second << " % inside (the track alone " << none.first << " %)");
    CHECK(outside - none.first < 1.5);  // (2026-12-23: 0.7 and 4.7 with 32 bands)
    CHECK(inside - none.second < 9.0);
  }
}
