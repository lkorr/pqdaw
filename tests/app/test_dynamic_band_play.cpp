// VS.11: dynamic EQ bands as they are played: a bass and drums through a track's EQ each, with the JIT, edited while they sound.
// What is heard is held against links (the interpreter) that play the document of one moment from before the edit on:
//   click     what changes above 9 kHz is what the two documents do differently there
//   thump     while an edit comes in, no louder than the louder of before and after
//   settled   two seconds later, what a link gives that never knew another document
// And: a source that rests while its listener plays on (idle units); an export and the live sound; what bands cost.
#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <functional>
#include <memory>
#include <numbers>
#include <numeric>
#include <optional>
#include <random>
#include <string>
#include <utility>
#include <vector>

#include "../support/blocks.h"
#include "../ui/thread_cpu.h"
#include "dynamics_fixture.h"
#include "playback_fixture.h"
#include "pq/app/export_render.h"
#include "pq/app/project_link.h"
#include "pq/core/denormal_guard.h"
#include "pq/core/rt_scope.h"
#include "pq/document/edit_devices.h"
#include "pq/document/edit_modules.h"
#include "pq/document/edit_tracks.h"
#include "pq/document/modules_eq.h"
#include "pq/engine/offline_render.h"

using namespace pq;
using namespace pq::doc;

namespace {

constexpr double kSr = 48000.0, kBeatFrames = 24000.0, kTau = 2.0 * std::numbers::pi;  // 120 BPM
constexpr uint32_t kBlock = 128;

double toDb(double x) { return 20.0 * std::log10(std::max(x, 1e-12)); }

// Up in `rise` frames and down in as many before `length`, without a corner.
double window(double i, double length, double rise) {
  const auto s = [](double u) { return 0.5 - 0.5 * std::cos(std::numbers::pi * std::clamp(u, 0.0, 1.0)); };
  return s(i / rise) * s((length - i) / rise);
}
// Eight beats, over and over. Notes of half a beat, harmonics up to 1.2 kHz, dying away.
std::vector<float> bassLoop() {
  std::vector<float> x(static_cast<size_t>(8 * kBeatFrames));
  constexpr double kNotes[] = {55.0, 55.0, 82.4, 73.4, 55.0, 98.0, 82.4, 65.4};
  constexpr double kHalf = 0.5 * kBeatFrames;
  for (size_t n = 0; n < 16; ++n) {
    const double hz = kNotes[n % 8];
    for (size_t i = 0; i < static_cast<size_t>(kHalf); ++i) {
      double s = 0.0;
      for (int k = 1; k * hz < 1200.0; ++k) s += std::sin(kTau * k * hz * static_cast<double>(i) / kSr) / k;
      x[n * static_cast<size_t>(kHalf) + i] = static_cast<float>(0.25 * s * std::exp(-static_cast<double>(i) / 9000.0) * window(static_cast<double>(i), kHalf, 480.0));
    }
  }
  return x;
}
// A kick on every beat (170 → 50 Hz), on every other one a burst of noise under 1.5 kHz (48 dB per octave).
std::vector<float> drumLoop() {
  std::vector<float> x(static_cast<size_t>(8 * kBeatFrames));
  std::vector<double> noise(x.size());
  std::mt19937 r(4);
  for (double& v : noise) v = static_cast<double>(r() % 20001) / 10000.0 - 1.0;
  const double w = kTau * 1500.0 / kSr, co = std::cos(w), al = std::sin(w) / (2.0 * 0.7071), a0 = 1.0 + al;
  for (int stage = 0; stage < 4; ++stage) {
    double s1 = 0.0, s2 = 0.0;
    for (double& v : noise) {
      const double y = (1.0 - co) / 2.0 / a0 * v + s1;
      s1 = (1.0 - co) / a0 * v + 2.0 * co / a0 * y + s2;
      s2 = (1.0 - co) / 2.0 / a0 * v - (1.0 - al) / a0 * y;
      v = y;
    }
  }
  for (size_t b = 0; b < 8; ++b) {
    double phase = 0.0;
    for (size_t i = 0; i < 14400; ++i) {
      const double t = static_cast<double>(i);
      phase += (50.0 + 120.0 * std::exp(-t / 1400.0)) / kSr;
      double s = 0.6 * std::sin(kTau * phase) * std::exp(-t / 5000.0);
      if (b % 2 == 1) s += 2.0 * noise[b * 24000 + i] * std::exp(-t / 3000.0);
      x[b * static_cast<size_t>(kBeatFrames) + i] = static_cast<float>(s * window(t, 14400.0, 192.0));
    }
  }
  return x;
}
const std::vector<float>& input(uint32_t channel) {
  static const std::vector<float> in[2] = {bassLoop(), drumLoop()};
  return in[channel];
}

ops::Edit run(DocumentStore& s, const ops::EditResult& e) {
  REQUIRE_MESSAGE(e.ok(), (e.ok() ? std::string() : e.error().message));
  const Status st = s.dispatch(e->command);
  REQUIRE_MESSAGE(st.ok(), (st.ok() ? std::string() : st.error().message));
  return *e;
}
void removeBands(DocumentStore& s, DeviceId eq) {
  const EqInfo made = eqInfo(*s.current(), eq).value();
  for (const BandInfo& b : made.bands[0]) run(s, ops::removeBand(*s.current(), s.ids(), b.group));
}
DeviceId addBand(DocumentStore& s, DeviceId eq, double hz, double gainDb) {
  return run(s, ops::addBand(*s.current(), s.ids(), eq, 0, 4, hz, gainDb)).devices.at(0);
}
void dynamic(DocumentStore& s, DeviceId band, bool on, std::optional<double> threshold = {}) {
  run(s, ops::setBandDynamic(*s.current(), s.ids(), band, on, threshold));
}
void setValue(DocumentStore& s, DeviceId v, double units) {
  const dsp::Curve c = *findDevice(*s.current(), v).device->curve(kValueParam);
  REQUIRE(s.dispatch(SetDeviceParam{v, std::string(kValueParam), dsp::curvePosition(c, dsp::curveOutput(c, units), 0.0)}).ok());
}
// What the picker of the band's sidechain offers of `from`: its own signal, or what its last block gives (`post`).
void sidechain(DocumentStore& s, TrackId own, DeviceId band, std::optional<TrackId> from, bool post = false) {
  const DeviceId in = bandInfo(*s.current(), band)->sidechain;
  std::optional<Wire> source;
  if (from) {
    for (const ops::CableSource& c : ops::cableSources(*s.current(), own, in))
      if (c.track == *from && c.post == post) source = c.ends;
    REQUIRE(source.has_value());
  }
  run(s, ops::setCableSource(*s.current(), s.ids(), &playback_fixture::unitsLibrary(), in, std::string(kMainPort), source));
}

// Bass and Drums, an EQ without bands on both: audio tracks that hear an input each, or instruments with notes. The bass is the
// master's left, the drums its right. (Not read from their buses: while a new layout is on its way their numbers are another's.)
struct Stage {
  DocumentStore store{playback_fixture::unwiredDefaultProject()};
  TrackId track[2];
  DeviceId eq[2];
  explicit Stage(bool instruments = false) {
    store.setDeviceLibrary(&playback_fixture::unitsLibrary());
    for (uint16_t i = 0; i < 2; ++i) {
      track[i] = run(store, ops::createTrack(*store.current(), store.ids(), instruments ? TrackKind::Midi : TrackKind::Audio, {}, i == 0 ? "Bass" : "Drums")).tracks.at(0);
      if (instruments) {
        std::vector<Note> ns;
        for (int n = 0; n < 64 * (i + 1); ++n) ns.push_back(playback_fixture::note(store.ids(), n * kPpq / (i + 1), kPpq / (i == 0 ? 1 : 6), n % 3, i == 0 ? -2 : -1));
        REQUIRE(store.dispatch(AddClip{track[i], playback_fixture::clip(store.ids(), 0, 64 * kPpq, std::move(ns), "Notes")}).ok());
      } else {
        REQUIRE(store.dispatch(SetTrackAudioInput{track[i], AudioInput{i, 1}}).ok());
        REQUIRE(store.dispatch(SetTrackMonitor{track[i], MonitorMode::In}).ok());
      }
      REQUIRE(store.dispatch(SetTrackPan{track[i], i == 0 ? -1.0f : 1.0f}).ok());
    }
    playback_fixture::wireSeries(store);
    for (uint16_t i = 0; i < 2; ++i) {
      eq[i] = test_blocks::addModule(store, track[i], "eq");
      removeBands(store, eq[i]);
    }
  }
};

// A link and what a device would do; it keeps what the master gives.
struct Play {
  std::unique_ptr<app::ProjectLink> link;
  std::vector<float> out[2];
  int64_t begin = 0, time = 0;  // engine frames: of out's first, now
  double us = 0.0;              // what the last block cost this thread
  Play(const Snapshot& doc, bool jit, int64_t from) : begin(from), time(from) {
    (void)pq::test::threadCpuUs();  // (calibrates its clock once: not within an RtScope)
    app::LinkConfig c;
    c.compileThread = false, c.jit = jit, c.sleepAfterMs = 0.0f, c.blockFrames = kBlock;
    auto made = app::ProjectLink::create(c, doc);
    REQUIRE_MESSAGE(made.ok(), (made.ok() ? std::string() : made.error().message));
    link = std::move(made.value());
    link->flush();
    REQUIRE(link->waitForMetaTables());
    if (jit) REQUIRE(link->waitForJit(120.0));
    link->play(0);
  }
  void block() {
    float in[2][kBlock], l[kBlock], r[kBlock];
    for (uint32_t c = 0; c < 2; ++c)
      for (uint32_t f = 0; f < kBlock; ++f) in[c][f] = input(c)[static_cast<size_t>(time + f) % input(c).size()];
    const float* ins[2] = {in[0], in[1]};
    float* outs[2] = {l, r};
    {
      RtScope rt;
      DenormalGuard dg;
      const double t0 = pq::test::threadCpuUs();
      link->engine().process(engine::AudioBlock{ins, 2, outs, 2, kBlock, time});
      us = pq::test::threadCpuUs() - t0;
    }
    time += kBlock;
    out[0].insert(out[0].end(), l, l + kBlock), out[1].insert(out[1].end(), r, r + kBlock);
    if ((time / kBlock) % 64 == 0) link->collect();
  }
  double now() const { return static_cast<double>(time) / kSr; }
  void to(double seconds) {
    while (static_cast<double>(time) < seconds * kSr) block();
  }
  float sample(uint32_t t, int64_t frame) const { return out[t].at(static_cast<size_t>(frame - begin)); }
};
// The loudest of a - b above 9 kHz (36 dB per octave) from engine frame `from` to `to`, dBFS.
double high(const Play& a, const Play& b, uint32_t t, int64_t from, int64_t to) {
  const double w = kTau * 9000.0 / kSr, al = std::sin(w) / (2.0 * 0.7071), co = std::cos(w), a0 = 1.0 + al;
  double s1[3] = {}, s2[3] = {}, p = 0.0;
  for (int64_t i = from - 4800; i < to; ++i) {
    double x = static_cast<double>(a.sample(t, i)) - b.sample(t, i);
    for (int k = 0; k < 3; ++k) {
      const double y = (1.0 + co) / 2.0 / a0 * x + s1[k];
      s1[k] = -(1.0 + co) / a0 * x + 2.0 * co / a0 * y + s2[k];
      s2[k] = (1.0 + co) / 2.0 / a0 * x - (1.0 - al) / a0 * y;
      x = y;
    }
    if (i >= from) p = std::max(p, std::fabs(x));
  }
  return toDb(p);
}

// What an edit is known to do besides.
enum class Known : uint8_t {
  Nothing,
  Opens,  // a cut that was still becomes dynamic: its follower begins at nothing and closes it again in its Attack
  Joins,  // the two tracks become one unit, or two again (below)
};
// What is played on a stage with the JIT, one edit after the other.
struct Session {
  struct Step {
    std::string name;
    int64_t at = 0, done = 0;  // engine frames: the edit, the first block after its JIT code was there (a drag: after it)
    Snapshot doc;
    Known known = Known::Nothing;
  };
  Stage& s;
  bool instruments;
  Play p;
  ListenerId sub;
  std::vector<Step> steps;
  Session(Stage& stage, bool midi) : s(stage), instruments(midi), p(s.store.current(), true, 0) {
    sub = s.store.subscribe([this](const StoreEvent& e) { p.link->onDocumentChange(e); });
    steps.push_back({"nothing", 0, 0, s.store.current()});
    p.to(2.5);
  }
  ~Session() { s.store.unsubscribe(sub); }
  // Two seconds after the one before, anywhere in a note: heard by the interpreter first, 20 blocks later by the JIT's code.
  void edit(std::string name, const std::function<void()>& f, Known known = Known::Nothing) {
    p.to(static_cast<double>(steps.back().done) / kSr + 2.0 + 0.0137 * static_cast<double>(steps.size()));
    Step k;
    k.name = std::move(name), k.at = p.time, k.known = known;
    f();
    p.link->flush();
    for (int i = 0; i < 20; ++i) p.block();
    REQUIRE(p.link->waitForJit(120.0));
    CHECK(p.link->lastError().empty());
    k.done = p.time, k.doc = s.store.current();
    steps.push_back(std::move(k));
  }
  // Threshold, a value every 4 blocks (94 a second), none of them compiled.
  void drag(DeviceId band, double from, double to) {
    const DeviceId v = bandInfo(*s.store.current(), band)->threshold;
    const uint64_t compiles = p.link->compilesBegun();
    for (int i = 0; i <= 60; ++i) {
      setValue(s.store, v, from + (to - from) * i / 60.0);
      for (int k = 0; k < 4; ++k) p.block();
    }
    CHECK(p.link->compilesBegun() == compiles);
  }
  // The document of step k on a link of its own up to `to`; from 2 s before `from` on, instruments from the song's start.
  std::unique_ptr<Play> played(size_t k, int64_t from, int64_t to) const {
    auto q = std::make_unique<Play>(steps[k].doc, false, instruments ? 0 : (from - 96000) / kBlock * kBlock);
    while (q->time < to) q->block();
    return q;
  }
  void check() {
    p.to(static_cast<double>(steps.back().done) / kSr + 2.0);
    for (size_t k = 1; k < steps.size(); ++k) {
      const Step& e = steps[k];
      const int64_t end = k + 1 < steps.size() ? steps[k + 1].at : p.time, in = e.done + 24000;
      CAPTURE(e.name);
      const std::unique_ptr<Play> before = played(k - 1, e.at, in), after = played(k, e.at, end);
      for (uint32_t t = 0; t < 2; ++t) {
        CAPTURE(t);
        // What the edit did to the sound, where it has no business: against what the two documents do differently.
        const double click = high(p, *before, t, e.at, in), was = high(*after, *before, t, e.at, in);
        // Windows of 5 ms: over the louder of the two by at most …; from 50 ms on.
        double thump = -100.0, later = -100.0;
        for (int64_t x = e.at; x < e.done + 14400; x += 240) {
          double most[3] = {};
          const Play* of[3] = {&p, before.get(), after.get()};
          for (int j = 0; j < 3; ++j)
            for (int64_t i = x; i < x + 240; ++i) most[j] = std::max(most[j], std::fabs(static_cast<double>(of[j]->sample(t, i))));
          if (most[0] <= 0.02) continue;
          const double over = toDb(most[0] / std::max(most[1], most[2]));
          thump = std::max(thump, over);
          if (x >= e.at + 2400) later = std::max(later, over);
        }
        double diff = 0.0, peak = 0.0;
        for (int64_t i = end - 24000; i < end; ++i) {
          diff = std::max(diff, std::fabs(static_cast<double>(p.sample(t, i)) - after->sample(t, i)));
          peak = std::max(peak, std::fabs(static_cast<double>(after->sample(t, i))));
        }
        MESSAGE(e.name << ", " << std::string(t == 0 ? "bass" : "drums") << ": the change above 9 kHz " << click << " dBFS (" << was << " without the switch); over before and after " << thump
                       << " dB (" << later << " after 50 ms); settled " << toDb(diff / peak) << " dB");
        if (e.known != Known::Joins) {
          CHECK(click < std::max(was + 6.0, -75.0));
          CHECK(thump < (e.known == Known::Opens ? 6.0 : 1.0));
          CHECK(later < 1.0);
        }
        CHECK(peak > 0.05);
        CHECK(toDb(diff / peak) < -80.0);
      }
    }
  }
};

}  // namespace

TEST_CASE("VS.11 play with the JIT: Dynamic switched, bands added, Threshold dragged while bass and drums play: no click, no thump" * doctest::test_suite("slow")) {
  Stage s;
  DocumentStore& st = s.store;
  const DeviceId low = addBand(st, s.eq[0], 100.0, -12.0), body = addBand(st, s.eq[1], 250.0, 9.0);
  Session x(s, false);
  DeviceId more;
  x.edit("Dynamic on, bass", [&] { dynamic(st, low, true, -36.0); }, Known::Opens);
  x.edit("Dynamic on, drums", [&] { dynamic(st, body, true, -30.0); });
  x.edit("a band added, bass", [&] { more = addBand(st, s.eq[0], 400.0, 9.0); });
  x.edit("… and dynamic", [&] { dynamic(st, more, true, -45.0); });
  x.edit("Threshold dragged, bass", [&] { x.drag(low, -36.0, -60.0); });
  x.edit("Threshold dragged, drums", [&] { x.drag(body, -30.0, -10.0); });
  x.edit("… and back", [&] { x.drag(body, -10.0, -40.0); });
  // A cable between two tracks of which at most one is an instrument makes them one unit (SPEC §15, graph/project.h): a new
  // one, whose circuits start afresh, so both tracks are cut off for a moment. As with the Compressor's sidechain and any other
  // such cable: QUESTIONS Q?-VS.11-a. What is asked here is that they are right again after it.
  x.edit("the bass's sidechain: drums", [&] { sidechain(st, s.track[0], low, s.track[1]); }, Known::Joins);
  x.edit("… behind their EQ", [&] { sidechain(st, s.track[0], low, s.track[1], true); });
  x.edit("… None", [&] { sidechain(st, s.track[0], low, {}); }, Known::Joins);
  x.edit("undone", [&] { REQUIRE(st.undo()); }, Known::Joins);
  x.edit("redone", [&] { REQUIRE(st.redo()); }, Known::Joins);
  x.edit("Dynamic off, drums", [&] { dynamic(st, body, false); });
  x.edit("Dynamic off, bass", [&] { dynamic(st, low, false); });
  x.edit("the band removed, bass", [&] { run(st, ops::removeBand(*st.current(), st.ids(), more)); });
  x.check();
}

TEST_CASE("VS.11 play with the JIT: the sidechain of a dynamic band chosen while two instruments play: no click, no thump" * doctest::test_suite("slow")) {
  Stage s(true);
  DocumentStore& st = s.store;
  const DeviceId low = addBand(st, s.eq[0], 100.0, -15.0);
  Session x(s, true);
  x.edit("Dynamic on", [&] { dynamic(st, low, true, -30.0); }, Known::Opens);
  x.edit("its sidechain: drums", [&] { sidechain(st, s.track[0], low, s.track[1]); });
  x.edit("… behind their EQ", [&] { sidechain(st, s.track[0], low, s.track[1], true); });
  x.edit("Threshold dragged", [&] { x.drag(low, -30.0, -60.0); });
  x.edit("… None", [&] { sidechain(st, s.track[0], low, {}); });
  x.edit("undone", [&] { REQUIRE(st.undo()); });
  x.edit("Dynamic off", [&] { dynamic(st, low, false); });
  x.check();
}

TEST_CASE("VS.11 idle: a track with a dynamic band rests like any other; one that is another's sidechain moves it again when it wakes") {
  SUBCASE("the band's own track") {
    dynamics_fixture::NoteRig r("eq", {{0, kPpq / 4}, {8 * kPpq, kPpq / 4}});
    removeBands(r.store, r.mod);
    dynamic(r.store, addBand(r.store, r.mod, 260.0, -12.0), true, -50.0);
    dynamics_fixture::checkSleeps(r.store.current(), 8.0, 3.0);
  }
  SUBCASE("its sidechain's track") {
    dynamics_fixture::NoteRig r("eq", {{0, 16 * kPpq}});  // a held note
    removeBands(r.store, r.mod);
    const DeviceId band = addBand(r.store, r.mod, 260.0, -18.0);
    dynamic(r.store, band, true, -50.0);
    DocumentStore& st = r.store;
    const TrackId hits = run(st, ops::createTrack(*st.current(), st.ids(), TrackKind::Midi, {}, "Hits")).tracks.at(0);
    std::vector<Note> ns;
    for (const Ticks at : {Ticks{2 * kPpq}, Ticks{12 * kPpq}}) ns.push_back(playback_fixture::note(st.ids(), at, kPpq / 2, 0));
    REQUIRE(st.dispatch(AddClip{hits, playback_fixture::clip(st.ids(), 0, 16 * kPpq, ns, "Hits")}).ok());
    sidechain(st, r.track, band, hits);
    struct Heard {
      std::vector<float> pad, hits;
      uint64_t rested = 0;  // blocks the Hits' unit was not run
    };
    const auto play = [&](bool idleUnits) {
      app::LinkConfig c;
      c.compileThread = false, c.sleepAfterMs = 0.0f, c.jit = false, c.idleUnits = idleUnits, c.blockFrames = kBlock;
      auto l = app::ProjectLink::create(c, st.current());
      REQUIRE_MESSAGE(l.ok(), (l.ok() ? std::string() : l.error().message));
      app::ProjectLink& link = **l;
      REQUIRE(link.waitForMetaTables());
      link.play(0);
      Heard h;
      const engine::ProjectProgram& p = *link.engine().program();
      for (int64_t t = 0; t < static_cast<int64_t>(15.0 * kBeatFrames); t += kBlock) {
        float a[kBlock], b[kBlock];
        float* ch[2] = {a, b};
        {
          RtScope rt;
          DenormalGuard dg;
          link.engine().process(engine::AudioBlock{nullptr, 0, ch, 2, kBlock, t});
        }
        const float *x = p.bus(link.trackOutBus(r.track), 0), *y = p.bus(link.trackOutBus(hits), 0);
        h.pad.insert(h.pad.end(), x, x + kBlock), h.hits.insert(h.hits.end(), y, y + kBlock);
      }
      for (uint32_t u = 0; u < p.numUnits(); ++u) h.rested = std::max(h.rested, p.unitStats(u).idleBlocks);
      return h;
    };
    const Heard rests = play(true), never = play(false);
    CHECK(never.rested == 0);
    CHECK(static_cast<double>(rests.rested) * kBlock > 4.0 * kBeatFrames);
    CHECK(std::memcmp(rests.pad.data(), never.pad.data(), rests.pad.size() * sizeof(float)) == 0);
    CHECK(std::memcmp(rests.hits.data(), never.hits.data(), rests.hits.size() * sizeof(float)) == 0);
    const auto level = [&](double beat) {  // of the held note around a beat
      const size_t a = static_cast<size_t>(beat * kBeatFrames);
      return toDb(dynamics_fixture::peakOf(rests.pad, a, a + 4800));
    };
    MESSAGE("the held note: " << level(1.5) << " dB before the first hit, " << level(2.3) << " in it, " << level(11.5) << " long after it (its track rested " << static_cast<double>(rests.rested) * kBlock / kSr << " s), " << level(12.3) << " in the second");
    CHECK(level(2.3) < level(1.5) - 3.0);
    CHECK(level(11.5) > level(12.3) + 3.0);
    CHECK(std::fabs(level(11.5) - level(1.5)) < 1.5);
  }
}

TEST_CASE("VS.11 export: a track with a dynamic band and a sidechain is written as it is heard" * doctest::test_suite("slow")) {
  playback_fixture::Fixture f;
  f.store.setDeviceLibrary(&playback_fixture::unitsLibrary());
  const DeviceId eq = test_blocks::addModule(f.store, f.lead, "eq");
  removeBands(f.store, eq);
  const DeviceId own = addBand(f.store, eq, 300.0, 12.0), other = addBand(f.store, eq, 600.0, -18.0);
  const Snapshot plain = f.snap();
  dynamic(f.store, own, true, -40.0);
  dynamic(f.store, other, true, -50.0);
  sidechain(f.store, f.lead, other, f.mos);
  const Ticks to = 2 * kTicksPerWhole;
  const auto live = [&](const Snapshot& doc) {
    app::LinkConfig c;  // as the app's, but for the compile thread
    c.compileThread = false, c.blockFrames = kBlock;
    auto l = app::ProjectLink::create(c, doc);
    REQUIRE_MESSAGE(l.ok(), (l.ok() ? std::string() : l.error().message));
    app::ProjectLink& link = **l;
    REQUIRE(link.waitForMetaTables());
    REQUIRE(link.waitForJit(120.0));
    std::vector<float> out;
    int64_t t = 0;
    const auto blocks = [&](int64_t n, bool keep) {
      for (; n > 0; --n, t += kBlock) {
        float a[kBlock], b[kBlock];
        float* ch[2] = {a, b};
        {
          RtScope rt;
          DenormalGuard dg;
          link.engine().process(engine::AudioBlock{nullptr, 0, ch, 2, kBlock, t});
        }
        if (keep) out.insert(out.end(), a, a + kBlock);
      }
    };
    blocks(100, false);
    link.play(0);
    blocks(static_cast<int64_t>(8.0 * kBeatFrames) / kBlock + 40, true);
    CHECK(link.lastError().empty());
    return std::pair{std::move(out), link.outputLatency()};
  };
  const auto [heard, latency] = live(f.snap());
  auto offline = app::makeOfflineLink(f.snap(), kSr, "");
  REQUIRE_MESSAGE(offline.ok(), (offline.ok() ? std::string() : offline.error().message));
  engine::BufferSink sink;
  app::PassSpec spec;
  spec.from = 0, spec.to = to;
  spec.targets.push_back(app::PassTarget{engine::kNoBus, &sink});
  REQUIRE(app::renderPass(**offline, *f.snap(), spec).ok());
  const std::vector<float>& written = sink.channels.at(0);
  const auto off = [&](const std::vector<float>& x) {
    double diff = 0.0, peak = 0.0;
    for (size_t i = 0; i < written.size(); ++i) {
      diff = std::max(diff, std::fabs(static_cast<double>(x.at(i + latency)) - written[i]));
      peak = std::max(peak, std::fabs(static_cast<double>(written[i])));
    }
    REQUIRE(peak > 0.05);
    return toDb(diff / peak);
  };
  const double same = off(heard), without = off(live(plain).first);
  MESSAGE("the export against the live sound: " << same << " dB; against the bands switched off " << without << " dB");
  CHECK(same < -80.0);
  CHECK(without > -20.0);
}

TEST_CASE("VS.11 play perf: 1, 4 and 8 dynamic bands against static ones" * doctest::test_suite("perf")) {
  // Two tracks, on the audio thread, with the JIT: no band, `n` static, `n` dynamic, `n` dynamic with the bass's moved by the
  // drums, in turn, 11 blocks each, so that all four meet the same machine. A block of the loop is compared with itself: the
  // cheapest of 16 times round, then the mean over the loop (loud and quiet moments, awake and at rest), per track and frame.
  const auto stage = [](int bands, bool moving, bool fromOther) {
    auto s = std::make_unique<Stage>();
    for (uint32_t t = 0; t < 2; ++t)
      for (int i = 0; i < bands; ++i) {
        const DeviceId b = addBand(s->store, s->eq[t], 60.0 * std::exp2(i), i % 2 ? 6.0 : -6.0);
        if (moving) dynamic(s->store, b, true, -40.0);
        if (fromOther && t == 0) sidechain(s->store, s->track[0], b, s->track[1]);
      }
    return s;
  };
  for (const int n : {1, 4, 8}) {
    const std::unique_ptr<Stage> stages[4] = {stage(0, false, false), stage(n, false, false), stage(n, true, false), stage(n, true, true)};
    std::unique_ptr<Play> plays[4];
    constexpr size_t kLoop = 1500;
    REQUIRE(input(0).size() == kLoop * kBlock);
    std::vector<double> cheapest[4];
    for (int k = 0; k < 4; ++k) {
      plays[k] = std::make_unique<Play>(stages[k]->store.current(), true, 0), cheapest[k].assign(kLoop, 1e9);
      plays[k]->to(4.0);
    }
    while (plays[3]->time < static_cast<int64_t>(17 * kLoop * kBlock))
      for (int k = 0; k < 4; ++k) {
        for (int b = 0; b < 11; ++b) {
          double& c = cheapest[k][static_cast<size_t>(plays[k]->time / kBlock) % kLoop];
          plays[k]->block();
          c = std::min(c, plays[k]->us);
        }
        plays[k]->out[0].clear(), plays[k]->out[1].clear();
      }
    double best[4];
    for (int k = 0; k < 4; ++k) best[k] = std::accumulate(cheapest[k].begin(), cheapest[k].end(), 0.0) / kLoop;
    const auto ns = [&](int k) { return 1000.0 * (best[k] - best[0]) / kBlock / 2.0; };
    MESSAGE(n << " bands: static " << ns(1) << " ns a frame, dynamic " << ns(2) << " (" << ns(2) * kSr * 1e-7 << " % of a core), the bass's from the drums " << ns(3)
              << "; without a band " << 1000.0 * best[0] / kBlock / 2.0);
    CHECK(ns(2) < 12.0 * n + 12.0);
  }
}
