// BR21.A (docs/plans/BR21.md "BR21.A"): audio / LFO tickets, through the real lowering and the link.
//   late       00-39-42: the ticket's basic patch plays a note at bar 322 exactly as at bar 2 (interpreter, JIT), and a
//              note held past 2^24 samples keeps its pitch and level (no position- or time-dependent drift)
//   phaser     07-52-37: Phaser / Flanger / Chorus with an audio-rate LFO (up to Nyquist) and Feedback up to 100 %:
//              finite and bounded
//   saw        07-55-54: a Saw Up on the Phaser (1 notch, a sine at Center in): one notch pass per LFO cycle in each
//              channel, the two channels together (Stereo Phase 0 by default)
//   zero       08-07-43, 08-22-05: every LFO-like rate reaches 0 Hz; at 0 the LFO's output is frozen (LFO and Audio range)
//   stopped    08-19-03: a synced LFO runs while the transport is stopped, at the note value's rate at the tempo, from
//              where it stopped; Hold freezes it
//   delay      08-24-47: Chorus Delay and Flanger / Doubler Time start at 0 ms; the Chorus at Delay 0 plays its input a
//              frame late (the line's newest frame), finite
//   followers  08-24-47, "everything should be able to start from 0ms": Attack and Release of the Compressor, the Limiter and the
//              Envelope Follower read 0 ms at the knob's start, the defaults are what they were; at 0 a Compressor is its static curve
//              frame by frame and a Limiter holds its ceiling, interpreter == JIT; a lane through 0 stays finite
#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <memory>
#include <numbers>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "../golden/golden_audio.h"
#include "../support/blocks.h"
#include "dynamics_fixture.h"
#include "effect_fixture.h"
#include "playback_fixture.h"
#include "pq/app/project_link.h"
#include "pq/core/denormal_guard.h"
#include "pq/core/rt_scope.h"
#include "pq/document/commands.h"
#include "pq/document/edit_devices.h"
#include "pq/document/edit_tracks.h"
#include "pq/document/modules_effects.h"
#include "pq/document/serialize.h"
#include "pq/dsp/curve.h"

using namespace pq;
using namespace pq::doc;

namespace {

namespace fs = std::filesystem;

constexpr double kRate = 48000.0;
constexpr uint32_t kBlock = 64;

ops::Edit run(DocumentStore& s, const ops::EditResult& e) {
  REQUIRE_MESSAGE(e.ok(), (e.ok() ? std::string() : e.error().message));
  REQUIRE(s.dispatch(e->command).ok());
  return *e;
}

void setValue(DocumentStore& s, DeviceId group, std::string_view name, double value) {
  const DeviceId v = test_blocks::member(*s.current(), group, name);
  REQUIRE_MESSAGE(v.valid(), std::string(name));
  const dsp::Curve& c = *findDevice(*s.current(), v).device->curve(kValueParam);
  REQUIRE(s.dispatch(SetDeviceParam{v, std::string(kValueParam), dsp::curvePosition(c, dsp::curveOutput(c, value), 0.0)}).ok());
}

// Value block `name`'s value (its curve at its knob position).
double valueOf(const Project& p, DeviceId group, std::string_view name) {
  const DeviceId v = test_blocks::member(p, group, name);
  REQUIRE_MESSAGE(v.valid(), std::string(name));
  const Device& d = *findDevice(p, v).device;
  for (const DeviceValue& x : d.params)
    if (x.name == kValueParam) return dsp::evalCurve(*d.curve(kValueParam), x.value);
  FAIL("no value param");
  return 0.0;
}

const dsp::Curve& curveOf(const Project& p, DeviceId group, std::string_view name) {
  const DeviceId v = test_blocks::member(p, group, name);
  REQUIRE_MESSAGE(v.valid(), std::string(name));
  return *findDevice(p, v).device->curve(kValueParam);
}

// ---- late (00-39-42) ----------------------------------------------------------------------------------------------

Snapshot loadLateTone() {
  auto r = loadProject((fs::path(PQ_TEST_DATA_DIR) / "app" / "fixtures" / "br21a_late_tone").string());
  REQUIRE_MESSAGE(r.ok(), (r.ok() ? std::string() : r.error().message));
  return r->project;
}

// One note (degree 0, `lenBeats` long) at beat `atBeat` on the ticket's track, played from a beat before it for
// `seconds` in 256-frame blocks (the ticket's device buffer was 512): the left channel.
std::vector<float> renderNoteAt(int64_t atBeat, bool jit, int64_t lenBeats, double seconds) {
  DocumentStore s(loadLateTone());
  s.setDeviceLibrary(&playback_fixture::unitsLibrary());
  const TrackId track = s.current()->tracks.at(0)->id;
  const std::vector<Note> ns = {playback_fixture::note(s.ids(), 0, lenBeats * kPpq, 0, 0)};
  REQUIRE(s.dispatch(AddClip{track, playback_fixture::clip(s.ids(), atBeat * kPpq, (lenBeats + 2) * kPpq, ns, "n")}).ok());
  app::LinkConfig c;
  c.compileThread = false;
  c.blockFrames = 256;
  c.jit = jit;
  auto l = app::ProjectLink::create(c, s.current());
  REQUIRE(l.ok());
  app::ProjectLink& link = **l;
  REQUIRE(link.waitForMetaTables());
  if (jit) REQUIRE(link.waitForJit(180.0));
  link.play((atBeat - 1) * kPpq);
  std::vector<float> L(256), R(256), out;
  int64_t t = 0;
  for (int64_t b = 0; b < static_cast<int64_t>(seconds * kRate / 256); ++b) {
    float* ch[2] = {L.data(), R.data()};
    {
      RtScope rt;
      DenormalGuard dg;
      link.engine().process(engine::AudioBlock{nullptr, 0, ch, 2, 256, t});
    }
    t += 256;
    if ((b & 63) == 0) link.collect();
    out.insert(out.end(), L.begin(), L.end());
  }
  CHECK(link.lastError().empty());
  return out;
}

// ---- effect rigs ----------------------------------------------------------------------------------------------------

// An audio track: `source` (an effect_fixture source group, or any group) → module `key`.
struct FxRig {
  DocumentStore store;
  TrackId track;
  DeviceId mod;
  FxRig(const char* key, BlockSet source) {
    store.setDeviceLibrary(&playback_fixture::unitsLibrary());
    track = run(store, ops::createTrack(*store.current(), store.ids(), TrackKind::Audio, {}, "A")).tracks.at(0);
    const DeviceId src = run(store, ops::pasteBlocks(*store.current(), store.ids(), track, source)).devices.at(0);
    run(store, ops::insertOnPath(*store.current(), store.ids(), src, 0));
    mod = test_blocks::addModule(store, track, key);
  }
  void set(std::string_view name, double value) { setValue(store, mod, name, value); }
};

BlockSet fixtureSource(effect_fixture::Source s) {
  IdSource local;
  effect_fixture::SourceKit kit(local);
  return kit.finish(s);
}

// A sine at `hz` on both channels.
BlockSet sineSource(double hz) {
  IdSource local;
  effect_fixture::SourceKit kit(local);
  const DeviceId ph = kit.atom("phasor");
  kit.wire(kit.konst(hz), kValueOutput, ph, "hz");
  const DeviceId sn = kit.atom("sine");
  kit.wire(ph, "out", sn, "phase");
  const DeviceId out = kit.atom("pack");
  kit.wire(sn, "out", out, "in0");
  kit.wire(sn, "out", out, "in1");
  kit.wire(out, "out", kit.group, kGroupOutPort);
  return std::move(kit.set);
}

double peakOf(const golden::Channels& c) {
  double p = 0.0;
  for (const auto& ch : c)
    for (const float v : ch) p = std::max(p, std::isfinite(v) ? static_cast<double>(std::fabs(v)) : 1e30);
  return p;
}

// The centres (in frames) of the runs of 240-frame windows from `from` on whose RMS is below `below` of the largest.
std::vector<double> dips(const std::vector<float>& x, size_t from, double below) {
  constexpr size_t kW = 240;
  std::vector<double> rms;
  for (size_t i = from; i + kW <= x.size(); i += kW) {
    double e = 0.0;
    for (size_t j = i; j < i + kW; ++j) e += static_cast<double>(x[j]) * x[j];
    rms.push_back(std::sqrt(e / kW));
  }
  const double top = *std::max_element(rms.begin(), rms.end());
  std::vector<double> out;
  size_t start = 0;
  bool in = false;
  for (size_t w = 0; w <= rms.size(); ++w) {
    const bool low = w < rms.size() && rms[w] < below * top;
    if (low && !in) start = w;
    if (!low && in) out.push_back(static_cast<double>(from) + (0.5 * static_cast<double>(start + w)) * kW);
    in = low;
  }
  return out;
}

// ---- LFO rig (as tests/app/test_lfo_module.cpp: the LFO off the path, cabled into a probe group on it) ------------------

struct LfoRig : dynamics_fixture::NoteRig {
  LfoRig() : NoteRig("lfo", {}, ops::kOffPath) {
    dynamics_fixture::SourceKit k(store.ids());
    const dynamics_fixture::SourceKit::Ref x = k.op("add", {{"a", k.V(0.0)}});
    const DeviceId probe = run(store, ops::pasteBlocks(*store.current(), store.ids(), track, k.finish(x, x))).devices.at(0);
    run(store, ops::insertOnPath(*store.current(), store.ids(), probe, 1));
    DeviceId add;
    for (const Device* d : groupMembers(findTrackPtr(*store.current(), track)->devices, probe))
      if (d->patch == std::string(kAtomDevicePrefix) + "add") add = d->id;
    REQUIRE(add.valid());
    run(store, ops::connectWire(*store.current(), store.ids(), mod, "y", add, "b"));
  }
  // The output (left) for `frames`, the transport playing from 0 or stopped there.
  std::vector<float> out(uint32_t frames, bool playing, bool jit = false) {
    app::LinkConfig c;
    c.compileThread = false;
    c.sleepAfterMs = 0.0f;
    c.idleUnits = false;
    c.jit = jit;
    c.sampleRate = kRate;
    auto l = app::ProjectLink::create(c, store.current());
    REQUIRE(l.ok());
    app::ProjectLink& link = **l;
    REQUIRE(link.waitForMetaTables());
    if (jit) REQUIRE(link.waitForJit(180.0));
    if (playing) link.play(0);
    std::vector<float> L(kBlock), R(kBlock), o;
    int64_t t = 0;
    for (uint32_t b = 0; b < frames / kBlock; ++b) {
      float* ch[2] = {L.data(), R.data()};
      {
        RtScope rt;
        DenormalGuard dg;
        link.engine().process(engine::AudioBlock{nullptr, 0, ch, 2, kBlock, t});
      }
      t += kBlock;
      CHECK(L == R);
      o.insert(o.end(), L.begin(), L.end());
    }
    CHECK(link.lastError().empty());
    return o;
  }
};

constexpr size_t kSettle = 4800;  // past the track's fade-in

double spread(const std::vector<float>& x, size_t from) {
  const auto [lo, hi] = std::minmax_element(x.begin() + static_cast<std::ptrdiff_t>(from), x.end());
  return static_cast<double>(*hi) - *lo;
}

}  // namespace

TEST_CASE("BR21.A (ticket 00-39-42): the basic patch plays a note at bar 322 exactly as at bar 2; a held note stays put") {
  // The ticket's report: playing at tick 285 288 618 (bar 322, 643 s after Play), peak 0.1500 — a sustained voice of
  // this patch (below: its sustain peak). Neither the song position nor the time a voice has run changes what it plays.
  for (const bool jit : {false, true}) {
    CAPTURE(jit);
    const std::vector<float> a = renderNoteAt(4, jit, 2, 2.5), b = renderNoteAt(1288, jit, 2, 2.5);
    REQUIRE(a.size() == b.size());
    CHECK(std::equal(a.begin(), a.end(), b.begin()));
  }
}

TEST_CASE("BR21.A (ticket 00-39-42): a note held 400 s (past 2^24 frames) keeps its pitch and level" * doctest::test_suite("slow")) {
  const std::vector<float> a = renderNoteAt(1, true, 900, 400.0);
  auto stats = [&](double sec, double& zcPerS, double& peak) {
    const size_t from = static_cast<size_t>(sec * kRate), n = static_cast<size_t>(kRate);
    size_t zc = 0;
    peak = 0.0;
    for (size_t i = from + 1; i < from + n; ++i) {
      zc += (a[i - 1] < 0.0f) != (a[i] < 0.0f);
      peak = std::max(peak, static_cast<double>(std::fabs(a[i])));
    }
    zcPerS = static_cast<double>(zc) * kRate / static_cast<double>(n);
  };
  double zc0 = 0.0, pk0 = 0.0;
  stats(3.0, zc0, pk0);
  MESSAGE("at 3 s: " << zc0 / 2.0 << " Hz, peak " << pk0);
  CHECK(zc0 / 2.0 == doctest::Approx(261.626).epsilon(0.01));  // the fixture's degree 0
  for (const double sec : {340.0, 360.0, 398.0}) {
    CAPTURE(sec);
    double zc = 0.0, pk = 0.0;
    stats(sec, zc, pk);
    CHECK(zc == doctest::Approx(zc0).epsilon(0.005));
    CHECK(pk == doctest::Approx(pk0).epsilon(0.005));
  }
}

TEST_CASE("BR21.A (ticket 07-52-37): Phaser, Flanger and Chorus with an audio-rate LFO up to Nyquist and Feedback up to "
          "100 % stay bounded") {
  // Noise (±0.5 peak per channel) in. Before: the Phaser's linear feedback loop round a fast-swept allpass chain (gain
  // above 1 while it moves) grew to 1e30 at Feedback 88 %.
  struct Case {
    const char* key;
    double mode;  // Phaser-Flanger's Mode (0 Phaser, 1 Flanger); the Chorus: its Mode (0 Classic)
  };
  for (const Case& c : {Case{"phaser", 0.0}, Case{"phaser", 1.0}, Case{"chorus", 0.0}}) {
    for (const double hz : {5000.0, 15000.0, 20000.0}) {
      for (const double fb : {0.88, 1.0}) {
        CAPTURE(c.key);
        CAPTURE(c.mode);
        CAPTURE(hz);
        CAPTURE(fb);
        FxRig r(c.key, fixtureSource(effect_fixture::Source::Noise));
        r.set("Mode", c.mode);
        r.set("Range", 1.0);
        r.set("Audio Rate", hz);
        r.set("Feedback", fb);
        if (std::string(c.key) == "phaser") {
          r.set("LFO Amount", 1.0);
          r.set("Notches", 12.0);
        } else {
          r.set("Amount", 1.0);
        }
        const double pk = peakOf(dynamics_fixture::render(r.store.current(), 48000, true));
        MESSAGE(std::string(c.key) << " mode " << c.mode << ", " << hz << " Hz, feedback " << fb << ": peak " << pk);
        // (Bounded by construction: the loop's input stays within |x| + 2; the worst corner, 12 notches swept at 20 kHz
        // with Feedback 100 %, peaks near 4.8 for ±0.5 in — the chain's gain while it moves that fast. Before: 1e30.)
        CHECK(pk < 6.0);
      }
    }
  }
}

TEST_CASE("BR21.A (ticket 07-55-54): a Saw Up on the Phaser sweeps once per cycle in each channel, both together") {
  // One notch (Notches 1: at the cutoff, Center · 2^(2m)), a sine at Center in, Saw Up 2 Hz, LFO Amount 100 %: the notch
  // passes the sine once per cycle (m = 0, mid-ramp) — one dip in each channel, at the same time (Stereo Phase 0 by
  // default; at 1/2 the right channel's dip came half a cycle later: two sweeps heard per cycle).
  FxRig r("phaser", sineSource(800.0));
  CHECK(valueOf(*r.store.current(), r.mod, "Stereo Phase") == 0.0);
  r.set("Notches", 1.0);
  r.set("Center", 800.0);
  r.set("LFO Amount", 1.0);
  r.set("Shape", 2.0);  // Saw Up
  r.set("Rate", 2.0);
  const golden::Channels out = dynamics_fixture::render(r.store.current(), 4 * 48000, false);
  const std::vector<double> l = dips(out[0], kSettle, 0.2), rr = dips(out[1], kSettle, 0.2);
  MESSAGE("dips L " << l.size() << ", R " << rr.size());
  const double cycles = static_cast<double>(out[0].size() - kSettle) / kRate * 2.0;
  CHECK(std::fabs(static_cast<double>(l.size()) - cycles) <= 1.0);
  REQUIRE(l.size() == rr.size());
  for (size_t i = 0; i < l.size(); ++i) CHECK(std::fabs(l[i] - rr[i]) <= 240.0);
  // One cycle apart on average (each dip located to a 240-frame window).
  REQUIRE(l.size() >= 2);
  CHECK((l.back() - l.front()) / static_cast<double>(l.size() - 1) == doctest::Approx(kRate / 2.0).epsilon(0.01));
  for (size_t i = 1; i < l.size(); ++i) CHECK((l[i] - l[i - 1]) == doctest::Approx(kRate / 2.0).epsilon(0.05));
}

TEST_CASE("BR21.A (tickets 08-07-43, 08-22-05): every LFO-like rate reaches 0 Hz; at 0 the LFO is frozen") {
  {
    DocumentStore s;
    s.setDeviceLibrary(&playback_fixture::unitsLibrary());
    const TrackId t = run(s, ops::createTrack(*s.current(), s.ids(), TrackKind::Audio, {}, "A")).tracks.at(0);
    for (const char* key : {"lfo", "phaser", "chorus", "auto_pan", "auto_filter"}) {
      CAPTURE(key);
      const DeviceId g = test_blocks::addModule(s, t, key);
      for (const char* rate : {"Rate", "Audio Rate"}) {
        CAPTURE(rate);
        const dsp::Curve& c = curveOf(*s.current(), g, rate);
        CHECK(dsp::evalCurve(c, 0.0) == 0.0);
        CHECK(dsp::evalCurve(c, 1.0) > 0.0);
      }
    }
    const DeviceId reverb = test_blocks::addModule(s, t, "reverb");
    CHECK(dsp::evalCurve(curveOf(*s.current(), reverb, "Mod Rate"), 0.0) == 0.0);
  }
  for (const bool audio : {false, true}) {
    CAPTURE(audio);
    LfoRig r;
    r.set("Range", audio ? 1.0 : 0.0);
    r.set(audio ? "Audio Rate" : "Rate", 0.0);
    r.set("Phase", 0.125);
    const std::vector<float> o = r.out(24000, true);
    CHECK(spread(o, kSettle) == 0.0);
    CHECK(o.back() == doctest::Approx(std::sin(2.0 * std::numbers::pi * 0.125)).epsilon(1e-4));  // frozen at its phase
  }
}

TEST_CASE("BR21.A (ticket 08-19-03): a synced LFO runs while the transport is stopped, at the note value's rate") {
  for (const bool jit : {false, true}) {
    CAPTURE(jit);
    LfoRig r;
    r.set("Sync", 1.0);
    size_t eighth = kLfoSyncRateCount;
    for (size_t i = 0; i < kLfoSyncRateCount; ++i)
      if (lfoSyncRateName(i) == "1/8") eighth = i;
    REQUIRE(eighth < kLfoSyncRateCount);
    r.set("Sync Rate", static_cast<double>(eighth));  // 12000 frames at 120 BPM
    const std::vector<float> o = r.out(48000, false, jit);
    // Stopped at tick 0 (song phase 0): sin(2π n / 12000), within a frame of lag.
    double best = 1e30;
    for (int lag = -2; lag <= 2; ++lag) {
      double e = 0.0;
      for (size_t n = kSettle; n < o.size(); ++n)
        e = std::max(e, std::fabs(o[n] - std::sin(2.0 * std::numbers::pi * (static_cast<double>(n) + lag) / 12000.0)));
      best = std::min(best, e);
    }
    MESSAGE("stopped, 1/8 synced: max error " << best);
    CHECK(best < 1e-3);
    // Hold freezes it.
    r.set("Hold", 1.0);
    CHECK(spread(r.out(24000, false, jit), kSettle) == 0.0);
  }
}

namespace {
// A lane on `name`'s value block: 100 ms, down to 0 over the first beat, there for half a beat, 50 ms at beat 2.
void laneThroughZero(FxRig& r, std::string_view name) {
  const DeviceId v = test_blocks::member(*r.store.current(), r.mod, name);
  const dsp::Curve& c = curveOf(*r.store.current(), r.mod, name);
  auto l = std::make_shared<AutomationLane>();
  l->id = r.store.ids().lane();
  l->param = ParamRef::device(v, kValueParam);
  l->paramName = std::string(kValueParam);
  const std::vector<std::pair<Ticks, double>> points = {{0, 0.1}, {kPpq, 0.0}, {kPpq + kPpq / 2, 0.0}, {2 * kPpq, 0.05}};
  for (const auto& [tick, seconds] : points)
    l->points.push_back(Breakpoint{tick, static_cast<float>(dsp::curvePosition(c, seconds, 0.0)), 0.0f, r.store.ids().breakpoint()});
  REQUIRE(r.store.dispatch(AddAutomationLane{r.track, l}).ok());
}

double largestDiff(const golden::Channels& a, const golden::Channels& b) {
  double d = 0.0;
  for (size_t c = 0; c < a.size(); ++c)
    for (size_t i = 0; i < a[c].size(); ++i) d = std::max(d, std::fabs(static_cast<double>(a[c][i]) - b[c][i]));
  return d;
}
}  // namespace

TEST_CASE("BR21.A (ticket 08-24-47): Attack and Release of the Compressor, Limiter and Envelope Follower start at 0 ms") {
  struct Knob {
    const char *module, *name;
    double start;
  };
  for (const Knob& k : {Knob{"compressor", "Attack", 0.002}, Knob{"compressor", "Release", 0.05}, Knob{"limiter", "Release", 0.3},
                        Knob{"envelope_follower", "Attack", 0.005}, Knob{"envelope_follower", "Release", 0.15}}) {
    CAPTURE(std::string(k.module));
    CAPTURE(std::string(k.name));
    FxRig r(k.module, fixtureSource(effect_fixture::Source::Noise));
    CHECK(dsp::evalCurve(curveOf(*r.store.current(), r.mod, k.name), 0.0) == 0.0);
    CHECK(valueOf(*r.store.current(), r.mod, k.name) == doctest::Approx(k.start).epsilon(1e-9));
    r.set(k.name, 0.0);
    CHECK(valueOf(*r.store.current(), r.mod, k.name) == 0.0);
  }
}

TEST_CASE("BR21.A (ticket 08-24-47): a Compressor at 0 / 0 ms is its static curve, frame by frame; a lane through 0 stays finite") {
  constexpr uint32_t kFrames = 48000;
  auto rig = [](double ratio) {
    auto r = std::make_unique<FxRig>("compressor", fixtureSource(effect_fixture::Source::Noise));
    r->set("Threshold", -20.0);
    r->set("Ratio", ratio);
    r->set("Knee", 0.0);
    r->set("Attack", 0.0);
    r->set("Release", 0.0);
    return r;
  };
  const golden::Channels in = dynamics_fixture::render(rig(1.0)->store.current(), kFrames, false);  // (1:1: what goes in)
  const std::unique_ptr<FxRig> r = rig(4.0);
  const golden::Channels out = dynamics_fixture::render(r->store.current(), kFrames, false);
  REQUIRE(peakOf(in) > 0.4);
  double worst = 0.0;
  for (size_t i = effect_fixture::kStart; i < kFrames; ++i) {
    const double level = 20.0 * std::log10(std::max({static_cast<double>(std::fabs(in[0][i])), static_cast<double>(std::fabs(in[1][i])), 1e-6}));
    const double g = std::pow(10.0, -0.75 * std::max(level + 20.0, 0.0) / 20.0);
    for (size_t c = 0; c < 2; ++c) worst = std::max(worst, std::fabs(out[c][i] - g * in[c][i]));
  }
  MESSAGE("0 / 0 ms against the static curve: " << worst);
  CHECK(worst < 1e-4);
  CHECK(largestDiff(out, dynamics_fixture::render(r->store.current(), kFrames, true)) <= 1e-5);
  for (const double autoRelease : {0.0, 1.0}) {
    CAPTURE(autoRelease);
    FxRig a("compressor", fixtureSource(effect_fixture::Source::Noise));
    a.set("Auto", autoRelease);
    laneThroughZero(a, "Attack");
    laneThroughZero(a, "Release");
    const golden::Channels moved = dynamics_fixture::render(a.store.current(), kFrames, false);
    CHECK(peakOf(moved) > 0.05);
    CHECK(peakOf(moved) <= peakOf(in) + 1e-5);  // (it only turns down; a value that is not finite counts as 1e30)
    CHECK(largestDiff(moved, dynamics_fixture::render(a.store.current(), kFrames, true)) <= 1e-5);
  }
}

TEST_CASE("BR21.A (ticket 08-24-47): a Limiter with a Release of 0 ms holds its ceiling, also with a lane through 0") {
  for (const double autoRelease : {0.0, 1.0})
    for (const bool moving : {false, true}) {
      CAPTURE(autoRelease);
      CAPTURE(moving);
      FxRig r("limiter", fixtureSource(effect_fixture::Source::Noise));
      r.set("Gain", 12.0);
      r.set("Ceiling", -6.0);
      r.set("Auto", autoRelease);
      if (moving) laneThroughZero(r, "Release");
      else r.set("Release", 0.0);
      const golden::Channels out = dynamics_fixture::render(r.store.current(), 48000, false);
      CHECK(peakOf(out) <= std::pow(10.0, -6.0 / 20.0) + 1e-6);
      CHECK(peakOf(out) > 0.4);
      CHECK(largestDiff(out, dynamics_fixture::render(r.store.current(), 48000, true)) <= 1e-5);
    }
}

TEST_CASE("BR21.A (ticket 08-24-47): Chorus Delay and Flanger / Doubler Time start at 0 ms; Delay 0 plays a frame late") {
  {
    FxRig r("chorus", fixtureSource(effect_fixture::Source::Impulse));
    CHECK(dsp::evalCurve(curveOf(*r.store.current(), r.mod, "Delay"), 0.0) == 0.0);
    r.set("Mode", 2.0);  // Vibrato: the tap alone
    r.set("Amount", 0.0);
    r.set("Delay", 0.0);
    r.set("Mix", 1.0);  // (BR21.B: the wet alone)
    const golden::Channels out = dynamics_fixture::render(r.store.current(), 9600, false);
    size_t at = 0;
    for (size_t i = 0; i < out[0].size(); ++i)
      if (std::fabs(out[0][i]) > std::fabs(out[0][at])) at = i;
    MESSAGE("Delay 0: the impulse at frame " << at << ", " << out[0][at]);
    CHECK(at == effect_fixture::kStart + 1);
    CHECK(out[0][at] == doctest::Approx(1.0).epsilon(0.01));  // (through the 20 Hz high pass)
  }
  {
    FxRig r("phaser", fixtureSource(effect_fixture::Source::Noise));
    CHECK(dsp::evalCurve(curveOf(*r.store.current(), r.mod, "Time"), 0.0) == 0.0);
    for (const double mode : {1.0, 2.0}) {  // Flanger, Doubler at Time 0, the LFO sweeping
      CAPTURE(mode);
      r.set("Mode", mode);
      r.set("Time", 0.0);
      r.set("Feedback", 1.0);
      const double pk = peakOf(dynamics_fixture::render(r.store.current(), 24000, false));
      CHECK(pk < 4.0);
    }
  }
}
