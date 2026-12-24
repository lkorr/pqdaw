// PX.8: the engine block follows the device buffer (256 from a 256-frame buffer on, 64 below: engine::engineBlockFor)
// in images of 64 / 256 frames. What is evaluated once per block must not become coarser at 256 (docs/plans/PX.md "X3
// inventory"); these cases render the same song in 256-frame images at a 16-frame block (the reference: close to
// per-sample control) and at 64 and 256, and measure:
//   - automation (one value per block, then the param ramp, which follows a lane that moves one call behind it: VS.47): a
//     block in which a lane moves runs as 64-frame sub-blocks (Timeline::subBlocksAhead, Engine::process), so a fast gain
//     zigzag, a fast low-pass sweep and a jump render at 256 as at 64; a block where no lane moves runs whole;
//   - a song-synced LFO across an arrangement-loop wrap that falls inside a 256-frame block: the transport ramp jumps
//     at the wrap's frame (TransportSnapshot::jumpFrame), so 256 renders what 16 renders;
//   - note timing: notes at ticks off every block grid start at the same sample (the voice.* signals carry the onset);
//   - CP.10: a block of any size is cut where the loop wraps and where a lane steps (Timeline::cutAhead), so all laps of a
//     loop are alike, whatever its length.
#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <memory>
#include <string>
#include <vector>

#include "../golden/golden_audio.h"
#include "playback_fixture.h"
#include "pq/app/project_link.h"
#include "pq/core/alloc_trap.h"
#include "pq/core/denormal_guard.h"
#include "pq/core/rt_scope.h"
#include "pq/document/edit_devices.h"
#include "pq/document/edit_modules.h"
#include "pq/document/modules_eq.h"
#include "pq/dsp/svf_design.h"
#include "pq/engine/block_adapter.h"

using namespace pq;
using namespace pq::doc;
using pq::app::LinkConfig;
using pq::app::ProjectLink;

namespace {

constexpr double kRate = 48000.0;
constexpr Ticks kBar = kTicksPerWhole;  // 120 BPM 4/4: 2 s

std::unique_ptr<ProjectLink> makeLink(const Snapshot& s, bool jit = false) {
  LinkConfig c;
  c.blockFrames = engine::kEngineMaxBlockFrames;  // the app's images at a device buffer ≥ 256
  c.compileThread = false;
  c.sleepAfterMs = 0.0f;
  c.jit = jit;
  auto l = ProjectLink::create(c, s);
  REQUIRE_MESSAGE(l.ok(), (l.ok() ? std::string() : l.error().message));
  REQUIRE(l.value()->config().blockFrames == engine::kEngineMaxBlockFrames);
  return std::move(l.value());
}

// One MIDI track with the default instrument group; notes at `starts` (ticks), each `len` long.
struct Song {
  DocumentStore store;
  TrackId t;
  DeviceId inst;
  explicit Song(std::vector<Ticks> starts = {0}, Ticks len = 4 * kBar) {
    IdSource& ids = store.ids();
    t = ids.track();
    inst = ids.device();
    Batch b{"song", {}};
    b.commands.push_back(SetTempoMap{{{0, 120.0, TempoCurve::Step}}});
    b.commands.push_back(AddTrack{playback_fixture::track(t, TrackKind::Midi, "T"), {}, kAppend});
    (void)playback_fixture::instrument(b, ids, t, inst);
    std::vector<Note> notes;
    for (size_t i = 0; i < starts.size(); ++i) notes.push_back(playback_fixture::note(ids, starts[i], len, static_cast<int>(i % 5)));
    b.commands.push_back(AddClip{t, playback_fixture::clip(ids, 0, 4 * kBar, notes, "notes")});
    must(b);
    playback_fixture::wireSeries(store);
  }
  void must(Command c) {
    const Status st = store.dispatch(playback_fixture::inUnits(store, std::move(c)));
    REQUIRE_MESSAGE(st.ok(), (st.ok() ? std::string() : st.error().message));
  }
  DeviceId add(const char* key, uint32_t slot = kAppend) {
    auto e = ops::addDevice(*store.current(), store.ids(), t, std::string("module:") + key, DeviceKind::AudioEffect, slot);
    REQUIRE_MESSAGE(e.ok(), (e.ok() ? std::string() : e.error().message));
    must(e->command);
    return e->devices.at(0);
  }
  // An EQ band after the instrument, set to Low Pass; its Frequency block.
  DeviceId lowPass() {
    auto p = ops::pasteBlocks(*store.current(), store.ids(), t, eqBandBlocks(store.ids()));
    REQUIRE(p.ok());
    must(p->command);
    const DeviceId g = p->devices.at(0);
    auto i = ops::insertOnPath(*store.current(), store.ids(), g, 1);
    REQUIRE(i.ok());
    must(i->command);
    auto ty = ops::setBandType(*store.current(), g, static_cast<uint32_t>(dsp::SvfMode::Lowpass));
    REQUIRE(ty.ok());
    must(ty->command);
    const auto info = bandInfo(*store.current(), g);
    REQUIRE(info.has_value());
    return info->frequency;
  }
  DeviceId control(DeviceId module, std::string_view name) const {
    const DeviceId v = test_blocks::member(*store.current(), module, name);
    REQUIRE(v.valid());
    return v;
  }
  void lane(ParamRef r, std::string name, std::vector<Breakpoint> points) {
    auto l = std::make_shared<AutomationLane>();
    l->id = store.ids().lane();
    l->param = r;
    l->paramName = std::move(name);
    for (Breakpoint& p : points) p.id = store.ids().breakpoint();
    knob_positions::lanePositions(*store.current(), r, l->paramName, points, playback_fixture::unitsLibrary());
    l->points = std::move(points);
    must(AddAutomationLane{t, l});
  }
};

// `seconds` from the start at engine blocks of `block` frames (after 0.25 s stopped: the smoothers settle), with the
// arrangement loop [0, loopEnd) when loopEnd > 0.
golden::Channels play(Song& s, uint32_t block, double seconds, Ticks loopEnd = 0, uint64_t* splits = nullptr, uint64_t* cuts = nullptr,
                      bool jit = false) {
  auto link = makeLink(s.store.current(), jit);
  std::vector<float> l(block), r(block);
  golden::Channels out(2);
  int64_t time = 0;
  auto run = [&](double sec, bool keep) {
    const auto blocks = static_cast<uint32_t>(std::llround(sec * kRate / block));
    for (uint32_t b = 0; b < blocks; ++b) {
      float* ch[2] = {l.data(), r.data()};
      {
        RtScope rt;
        DenormalGuard dg;
        link->engine().process(engine::AudioBlock{nullptr, 0, ch, 2, block, time});
      }
      time += block;
      if (!keep) continue;
      out[0].insert(out[0].end(), l.begin(), l.end());
      out[1].insert(out[1].end(), r.begin(), r.end());
    }
  };
  const uint64_t violations0 = alloc_trap::violationCount();
  run(0.25, false);
  if (loopEnd > 0) link->setLoop(views::TransportLoop{0, loopEnd, true});
  link->play(0);
  run(seconds, true);
  CHECK(alloc_trap::violationCount() == violations0);  // every block (whole or split) under RtScope allocated nothing
  CHECK(link->lastError().empty());
  if (splits != nullptr) *splits = link->engine().stats().subBlockSplits;
  if (cuts != nullptr) *cuts = link->engine().stats().cuts;
  return out;
}

size_t at(double sec) { return static_cast<size_t>(sec * kRate); }

double rms(const golden::Channels& a, size_t from, size_t to) {
  double s = 0.0;
  size_t n = 0;
  for (const auto& c : a)
    for (size_t i = from; i < to && i < c.size(); ++i, ++n) s += static_cast<double>(c[i]) * c[i];
  return n != 0 ? std::sqrt(s / static_cast<double>(n)) : 0.0;
}
double rmsDiff(const golden::Channels& a, const golden::Channels& b, size_t from, size_t to) {
  double s = 0.0;
  size_t n = 0;
  for (size_t c = 0; c < a.size(); ++c)
    for (size_t i = from; i < to && i < a[c].size() && i < b[c].size(); ++i, ++n) {
      const double d = static_cast<double>(a[c][i]) - b[c][i];
      s += d * d;
    }
  return n != 0 ? std::sqrt(s / static_cast<double>(n)) : 0.0;
}
double maxDiff(const golden::Channels& a, const golden::Channels& b, size_t from, size_t to) {
  double m = 0.0;
  for (size_t c = 0; c < a.size(); ++c)
    for (size_t i = from; i < to && i < a[c].size() && i < b[c].size(); ++i)
      m = std::max(m, std::fabs(static_cast<double>(a[c][i]) - b[c][i]));
  return m;
}
double dB(double x) { return 20.0 * std::log10(std::max(x, 1e-12)); }

// The error of the 64- and 256-frame renders against the 16-frame one over [from, to), in dB below the signal.
struct Errors {
  double e64, e256;
};
Errors errors(const golden::Channels& ref, const golden::Channels& b64, const golden::Channels& b256, size_t from, size_t to) {
  const double sig = rms(ref, from, to);
  REQUIRE(sig > 1e-3);
  return {dB(rmsDiff(b64, ref, from, to) / sig), dB(rmsDiff(b256, ref, from, to) / sig)};
}

// VS.47: a lane that moves is heard one call behind itself, 16 frames in the reference and 64 (the sub-block) in the others. With the
// reference's lane that much later the same gain is due at the same sample, and what is left is how closely the calls follow it.
constexpr Ticks kFrame = kBar / static_cast<Ticks>(2.0 * kRate), kLater = (64 - 16) * kBar / static_cast<Ticks>(2.0 * kRate);
std::vector<Breakpoint> laterBy(Ticks by, std::vector<Breakpoint> points) {
  for (Breakpoint& p : points) p.tick += by;
  return points;
}

// The gain a render applies against the reference, per sample (out / ref where |ref| is well above rounding: the
// carrier is the same, only the automated gain differs), in dB: its largest deviation, and the part of it a 5 ms moving
// average does not follow (the stepping a block rate would add: zipper), rms.
struct GainDev {
  double maxDb, zipperDb;
};
GainDev gainDev(const golden::Channels& a, const golden::Channels& ref, size_t from, size_t to) {
  std::vector<double> d;
  std::vector<size_t> idx;
  for (size_t i = from; i < to; ++i)
    if (std::fabs(ref[0][i]) > 1e-3f) {
      d.push_back(dB(std::fabs(static_cast<double>(a[0][i]) / ref[0][i])));
      idx.push_back(i);
    }
  double mx = 0.0, z = 0.0;
  size_t n = 0;
  const size_t w = 120;  // samples kept each side of the average (≈ 5 ms of the kept samples)
  for (size_t k = w; k + w < d.size(); ++k) {
    mx = std::max(mx, std::fabs(d[k]));
    double m = 0.0;
    for (size_t j = k - w; j <= k + w; ++j) m += d[j];
    m /= static_cast<double>(2 * w + 1);
    z += (d[k] - m) * (d[k] - m);
    ++n;
  }
  return {mx, n != 0 ? std::sqrt(z / static_cast<double>(n)) : 0.0};
}

}  // namespace

TEST_CASE("PX.8 engineBlockFor: below 256 frames 64; from 256 the largest divisor in [64, 256] (multiple of 16), else 64; images 64 / 256") {
  using engine::engineBlockFor;
  CHECK(engineBlockFor(256, 256) == 256);
  CHECK(engineBlockFor(512, 256) == 256);
  CHECK(engineBlockFor(1024, 256) == 256);
  CHECK(engineBlockFor(384, 256) == 192);
  CHECK(engineBlockFor(480, 256) == 240);  // 48 kHz shared WASAPI: direct, two blocks per callback
  CHECK(engineBlockFor(441, 256) == 64);   // no divisor that is a multiple of 16: the FIFO at 64, as before PX.8
  CHECK(engineBlockFor(128, 256) == 64);   // below 256: 64 (the user's choice, Q?-PX.0-c)
  CHECK(engineBlockFor(192, 256) == 64);
  CHECK(engineBlockFor(64, 256) == 64);
  CHECK(engineBlockFor(32, 256) == 64);    // FIFO
  CHECK(engineBlockFor(512, 128) == 128);  // never above the images
  CHECK(engineBlockFor(480, 64) == 64);
  CHECK(engineBlockFor(512, 32) == 32);
  using engine::engineImageBlockFor;
  CHECK(engineImageBlockFor(64) == 64);
  CHECK(engineImageBlockFor(192) == 256);
  CHECK(engineImageBlockFor(240) == 256);
  CHECK(engineImageBlockFor(256) == 256);
}

TEST_CASE("PX.8 automation at block 256: a fast gain zigzag and a fast low-pass sweep stay as close to per-sample as at 64") {
  SUBCASE("Utility Gain: 0 dB <-> -24 dB every 1/32 note (62.5 ms)") {
    // (Two frames off the grid: a corner just in the middle of a call has the same value on both sides, which is a rest to the ramp, and
    // the lane is reached again 20 ms later: test_param_ramp.cpp. On the grid that is every other corner of the reference.)
    std::vector<Breakpoint> pts{{0, 0.0f, 0.0f, {}}};
    for (int i = 0; i <= 32; ++i) pts.push_back({i * (kBar / 32) + 2 * kFrame, (i % 2) != 0 ? -24.0f : 0.0f, 0.0f, {}});
    Song s, later;
    for (Song* to : {&s, &later}) {
      const DeviceId g = to->control(to->add("utility"), "Gain");
      to->lane(ParamRef::device(g, std::string(kValueParam)), std::string(kValueParam), laterBy(to == &later ? kLater : 0, pts));
    }
    const golden::Channels ref = play(later, 16, 2.0), b64 = play(s, 64, 2.0), b256 = play(s, 256, 2.0);
    const Errors e = errors(ref, b64, b256, at(0.1), at(1.9));
    MESSAGE("gain zigzag: error vs 16-frame blocks: @64 " << e.e64 << " dB, @256 " << e.e256 << " dB");
    const GainDev g64 = gainDev(b64, ref, at(0.1), at(1.9)), g256 = gainDev(b256, ref, at(0.1), at(1.9));
    MESSAGE("gain vs 16: @64 max " << g64.maxDb << " dB, zipper " << g64.zipperDb << " dB rms; @256 max " << g256.maxDb
                                   << " dB, zipper " << g256.zipperDb << " dB rms");
    // An extreme lane (24 dB in 62.5 ms, a 16 Hz triangle). Every block of it moves: all of them run as 64-frame
    // sub-blocks, so 256 is what 64 is.
    CHECK(e.e64 < -35.0);
    CHECK(std::fabs(e.e256 - e.e64) < 0.5);
    CHECK(std::fabs(g256.maxDb - g64.maxDb) < 0.05);
    CHECK(g256.zipperDb <= g64.zipperDb + 0.001);
  }
  SUBCASE("a Low Pass band: 200 Hz -> 10 kHz -> 200 Hz in 0.5 s, four times") {
    std::vector<Breakpoint> pts;
    for (int i = 0; i <= 8; ++i) pts.push_back({i * (kBar / 8), (i % 2) != 0 ? 10000.0f : 200.0f, 0.0f, {}});
    Song s, later;
    for (Song* to : {&s, &later}) {
      const DeviceId freq = to->lowPass();
      to->lane(ParamRef::device(freq, std::string(kValueParam)), std::string(kValueParam), laterBy(to == &later ? kLater : 0, pts));
    }
    const Errors e = errors(play(later, 16, 2.0), play(s, 64, 2.0), play(s, 256, 2.0), at(0.1), at(1.9));
    MESSAGE("low-pass sweep: error vs 16-frame blocks: @64 " << e.e64 << " dB, @256 " << e.e256 << " dB");
    CHECK(e.e64 < -40.0);
    CHECK(std::fabs(e.e256 - e.e64) < 0.5);
  }
  SUBCASE("a jump (Utility Gain 0 -> -24 dB on one tick, off every block grid) between held stretches") {
    // The jump at 1 1/7 beats (≈ 27428.6 song samples: inside a block at 64 and at 256). Only the blocks that contain
    // motion split: of 2 s at 256 (375 blocks) the jump's block (one more at most where tick rounding meets a boundary).
    Song s;
    const DeviceId g = s.control(s.add("utility"), "Gain");
    const Ticks at1 = kPpq + kPpq / 7;
    s.lane(ParamRef::device(g, std::string(kValueParam)), std::string(kValueParam),
           {{0, 0.0f, 0.0f, {}}, {at1, 0.0f, 0.0f, {}}, {at1, -24.0f, 0.0f, {}}, {4 * kBar, -24.0f, 0.0f, {}}});
    uint64_t splits64 = 0, splits256 = 0;
    const golden::Channels b64 = play(s, 64, 2.0, 0, &splits64), b256 = play(s, 256, 2.0, 0, &splits256);
    CHECK(splits64 == 0);  // a 64-frame block never splits
    CHECK(splits256 >= 1);
    CHECK(splits256 <= 2);
    const double sig = rms(b64, at(0.1), at(1.9));
    REQUIRE(sig > 1e-3);
    const double d = rmsDiff(b256, b64, at(0.1), at(1.9)) / sig;
    MESSAGE("jump: |256 - 64| " << dB(d) << " dB below the signal; " << splits256 << " split block(s)");
    CHECK(dB(d) < -60.0);
  }
}

TEST_CASE("PX.8 a song-synced LFO jumps at a loop wrap inside a 256-frame block (transport ramp), not a block later") {
  Song s;
  const DeviceId lfo = s.add("lfo", ops::kOffPath);
  const DeviceId gain = s.control(s.add("utility"), "Gain");
  s.must(SetDeviceParam{s.control(lfo, "Sync"), std::string(kValueParam), 1.0});
  s.must(SetDeviceParam{gain, std::string(kValueParam), -12.0});
  auto w = ops::connectDepthWire(*s.store.current(), s.store.ids(), lfo, "y", gain, std::string(kValueParam), 1.0);
  REQUIRE(w.ok());
  s.must(w->command);
  // A loop of 3 1/3 beats = 80000 samples: the wrap is frame 128 of a 256-frame block, on a 16-frame boundary.
  const Ticks loopEnd = 3 * kPpq + kPpq / 3;
  REQUIRE(static_cast<int64_t>(80000) % 256 == 128);
  uint64_t splits = 0;
  const golden::Channels ref = play(s, 16, 2.0, loopEnd), b256 = play(s, 256, 2.0, loopEnd, &splits);
  CHECK(splits == 1);  // the wrap's block runs as 64-frame sub-blocks (no lane moves here)
  const size_t wrap = 80000;
  const double around = maxDiff(ref, b256, wrap - 512, wrap + 1024);
  const double sig = rms(ref, wrap - 4800, wrap + 4800);
  MESSAGE("synced LFO across the wrap: max |256 - 16| " << around << " (signal rms " << sig << ")");
  REQUIRE(sig > 1e-3);
  CHECK(around <= 1e-3 * sig);
}

TEST_CASE("PX.8 note timing: a note off every block grid starts at the same sample at blocks 16, 64 and 256") {
  // Starts at ticks whose samples are not multiples of 16 (120 BPM: a tick is 24000 / kPpq samples), one note per render.
  const Ticks q = kPpq / 4;
  double worst64 = 0.0, worst16 = 0.0;
  for (const Ticks start : {q / 3, kPpq + q / 7, 2 * kPpq + 5 * q / 11, 3 * kPpq + 1}) {
    CAPTURE(start);
    Song s({start}, kPpq / 4);
    const double sec = static_cast<double>(start) / kPpq * 0.5 + 0.2;
    const golden::Channels ref = play(s, 16, sec), b64 = play(s, 64, sec), b256 = play(s, 256, sec);
    auto onset = [](const golden::Channels& a) {
      for (size_t i = 0; i < a[0].size(); ++i)
        if (a[0][i] != 0.0f || a[1][i] != 0.0f) return i;
      return a[0].size();
    };
    const size_t o = onset(ref);
    const double expect = static_cast<double>(start) * 24000.0 / kPpq;  // where the tick falls (the sequencer rounds)
    CHECK(std::fabs(static_cast<double>(o) - expect) <= 2.0);
    CHECK(onset(b64) == o);
    CHECK(onset(b256) == o);
    worst64 = std::max(worst64, maxDiff(b64, b256, 0, ref[0].size()));
    worst16 = std::max(worst16, maxDiff(ref, b256, 0, ref[0].size()));
  }
  // 64 → 256 is the change PX.8 makes; 16 shows what any block does to a note's first frames (param ramps at a note-on).
  MESSAGE("one note at 4 starts: onsets equal; max |256 - 64| " << worst64 << ", max |256 - 16| " << worst16);
  CHECK(worst64 <= 1e-4);
}

// ---- CP.10 ------------------------------------------------------------------------------------------------------------

namespace {

// Frames [i·lap, (i + 1)·lap) of `x` against the lap before: the difference below the sound itself, over the lap and in its
// worst 50 ms (each window against its own sound).
struct Laps {
  double whole = -300.0, worst = -300.0;
};
Laps againstLast(const golden::Channels& x, size_t lap, size_t i) {
  Laps r;
  double ee = 0.0, aa = 0.0;
  for (size_t w = i * lap; w < (i + 1) * lap; w += 2400) {
    double e = 0.0, a = 0.0;
    for (const auto& c : x)
      for (size_t f = w; f < std::min(w + 2400, (i + 1) * lap); ++f) {
        const double now = c[f], was = c[f - lap];
        e += (now - was) * (now - was);
        a += now * now;
      }
    REQUIRE(a > 1e-6);  // it sounds in every window
    r.worst = std::max(r.worst, dB(std::sqrt(e / a)));
    ee += e;
    aa += a;
  }
  r.whole = dB(std::sqrt(ee / aa));
  return r;
}

}  // namespace

TEST_CASE("CP.10 laps of a loop that is no multiple of the block are alike: a lane's step and the wrap's are heard on their own frame") {
  // The loop ends at 2 1/7 beats (51429 samples: 803 blocks of 64 and 37 frames), the gain falls by 12 dB at 1 1/7 beats and is
  // back where the loop wraps. Read once a block, both came up to 63 frames late, in every lap by another amount.
  constexpr size_t kLap = 51429;
  Song s;
  const DeviceId g = s.control(s.add("utility"), "Gain");
  const Ticks at1 = kPpq + kPpq / 7, end = 2 * kPpq + kPpq / 7;
  s.lane(ParamRef::device(g, std::string(kValueParam)), std::string(kValueParam),
         {{0, 0.0f, 0.0f, {}}, {at1, 0.0f, 0.0f, {}}, {at1, -12.0f, 0.0f, {}}, {4 * kBar, -12.0f, 0.0f, {}}});
  for (const bool jit : {false, true})
    for (const uint32_t block : {64u, 256u}) {
      CAPTURE(jit);
      CAPTURE(block);
      uint64_t splits = 0, cuts = 0;
      const golden::Channels x = play(s, block, 5.0 * static_cast<double>(kLap) / kRate + 0.01, end, &splits, &cuts, jit);
      CHECK(cuts == 10);  // a step and a wrap in each of five laps
      if (block == 64) CHECK(splits == 0);
      const double loud = rms(x, 2 * kLap + at(0.1), 2 * kLap + at(0.5)), quiet = rms(x, 2 * kLap + at(0.65), 2 * kLap + at(1.0));
      CHECK(dB(quiet / loud) < -9.0);  // the lane is heard
      for (size_t i = 2; i < 5; ++i) {
        const Laps r = againstLast(x, kLap, i);
        MESSAGE("jit " << jit << ", block " << block << ", lap " << i << " against the one before: " << r.whole << " dB, worst 50 ms " << r.worst << " dB");
        CHECK(r.whole <= -60.0);
        CHECK(r.worst <= -60.0);
      }
    }
}

TEST_CASE("CP.10 a lane that steps more often than every kCutApart frames cuts no oftener than that; a slope cuts nothing") {
  Song s;
  const DeviceId g = s.control(s.add("utility"), "Gain");
  std::vector<Breakpoint> p{{0, 0.0f, 0.0f, {}}};
  for (int k = 0; k < 2000; ++k) {  // from beat 1 on a step about every 5 frames
    const Ticks t = kPpq + k * 47;
    p.push_back({t, k % 2 == 0 ? 0.0f : -3.0f, 0.0f, {}});
    p.push_back({t, k % 2 == 0 ? -3.0f : 0.0f, 0.0f, {}});
  }
  for (int k = 0; k < 400; ++k) p.push_back({2 * kPpq + k * 211, k % 2 == 0 ? 0.0f : -6.0f, 0.0f, {}});  // and a zigzag from beat 2 on
  s.lane(ParamRef::device(g, std::string(kValueParam)), std::string(kValueParam), std::move(p));
  for (const uint32_t block : {64u, 256u}) {
    CAPTURE(block);
    uint64_t cuts = 0;
    const golden::Channels x = play(s, block, 2.0, 0, nullptr, &cuts);
    const double stepped = 2000.0 * 47.0 / static_cast<double>(kPpq) * 0.5 * kRate;  // frames
    MESSAGE("block " << block << ": " << cuts << " cuts in " << stepped << " frames of steps");
    CHECK(static_cast<double>(cuts) <= stepped / engine::kCutApart + 8.0);
    CHECK(static_cast<double>(cuts) >= stepped / 64.0);
    CHECK(rms(x, at(0.55), at(1.9)) > 1e-3);
  }
}
