// FX.1: Auto Pan and Auto Filter (pq/document/modules.h "FX.1") through the real lowering and the link, every block under
// RtScope (dynamics_fixture.h render; the chaos pool of the test main). An audio track: a tone source group, then the
// module on the path. Measured:
//   pan law      Auto Pan, Panning, the LFO held (Depth 0) at an Offset: the balance law (the far side keeps 1, the near
//                side 1 − |p|), Amount and Invert
//   tremolo      Tremolo, Amount 60 %, a 2 Hz sine LFO: each channel swings 1 … 0.4; Stereo Phase 1/2: L + R constant,
//                Stereo Phase 0: L = R
//   response     Auto Filter: low pass 1 kHz, 24 dB — 250 Hz passes, 4 kHz is ≥ 40 dB down; the LFO held at +1 with LFO
//                Amount 100 % opens the cutoff ≈ 4 octaves (4 kHz passes); Dry/Wet 0 is the input
//   envelope     Env Amount −100 % on a loud 500 Hz tone closes the filter on it (≥ 12 dB quieter than at 0)
//   knob's ends  Stereo Phase, the LFO sweeping past either end of the Frequency knob: the right channel is the left one of
//                an LFO that much further on (its cutoff on the knob's own law, held at the same ends)
//   CPU          what is compiled: one svf, no soft clip at Drive 0, no LFO path at LFO Amount 0
#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <map>
#include <string>
#include <vector>

#include "../golden/golden_audio.h"
#include "../support/blocks.h"
#include "dynamics_fixture.h"
#include "playback_fixture.h"
#include "pq/document/edit_devices.h"
#include "pq/document/edit_tracks.h"
#include "pq/document/store.h"

using namespace pq;
using namespace pq::doc;
using namespace dynamics_fixture;

namespace {

ops::Edit run(DocumentStore& s, const ops::EditResult& e) {
  REQUIRE_MESSAGE(e.ok(), (e.ok() ? std::string() : e.error().message));
  REQUIRE(s.dispatch(e->command).ok());
  return *e;
}

// Both channels: a·sin(2π hz t), or DC a (hz 0).
BlockSet toneBlocks(IdSource& ids, double hz, double a) {
  SourceKit k(ids);
  const SourceKit::Ref x = hz > 0.0 ? k.mul(k.op("sine", {{"phase", k.op("phasor", {{"hz", k.V(hz)}})}}), k.V(a)) : k.V(a);
  return k.finish(x, x);
}

struct FxRig {
  DocumentStore store;
  TrackId track;
  DeviceId mod;
  FxRig(const char* key, double hz, double a) {
    store.setDeviceLibrary(&library());
    track = run(store, ops::createTrack(*store.current(), store.ids(), TrackKind::Audio, {}, "A")).tracks.at(0);
    const DeviceId src = run(store, ops::pasteBlocks(*store.current(), store.ids(), track, toneBlocks(store.ids(), hz, a))).devices.at(0);
    run(store, ops::insertOnPath(*store.current(), store.ids(), src, 0));
    mod = test_blocks::addModule(store, track, key);
  }
  DeviceId sub(std::string_view name) const {
    const DeviceId g = test_blocks::member(*store.current(), mod, name);
    REQUIRE_MESSAGE(g.valid(), std::string(name));
    return g;
  }
  // Value block `name` of group `in` (the module by default) to `value` in its curve's units.
  void set(std::string_view name, double value, DeviceId in = {}) {
    // (BR21.B: "Mix" is the strip's — the module's Mix block —, not its Envelope Follower's sidechain Mix)
    const Device* strip = name == "Mix" && !in.valid() ? groupMixBlockOf(*findDevice(*store.current(), mod).track, mod) : nullptr;
    const DeviceId v = strip != nullptr ? strip->id : test_blocks::member(*store.current(), in.valid() ? in : mod, name);
    REQUIRE_MESSAGE(v.valid(), std::string(name));
    const dsp::Curve& c = *findDevice(*store.current(), v).device->curve(kValueParam);
    REQUIRE(store.dispatch(SetDeviceParam{v, std::string(kValueParam), dsp::curvePosition(c, dsp::curveOutput(c, value), 0.0)}).ok());
  }
  golden::Channels out(uint32_t frames) { return render(store.current(), frames); }
};

constexpr size_t kSettle = 9600;  // (the track's fade-in, the smoothers)

double rmsOf(const std::vector<float>& x, size_t from, size_t to) {
  double s = 0.0;
  for (size_t i = from; i < to; ++i) s += static_cast<double>(x[i]) * x[i];
  return std::sqrt(s / static_cast<double>(to - from));
}

int countOf(const Snapshot& s, const char* atom) {
  const std::map<std::string, int> m = atomsOf(s);
  const auto it = m.find(atom);
  return it == m.end() ? 0 : it->second;
}

}  // namespace

TEST_CASE("FX.1b Auto Pan, Panning: each side x clip(1 - Amount m); at Stereo Phase 1/2 the balance law (a held LFO)") {
  // The LFO held at its phase 0 (Hold on from the start): m_L = sin(2 pi Phase), m_R = sin(2 pi (Phase + Stereo Phase)).
  FxRig r("auto_pan", 0.0, 0.5);
  const DeviceId lfo = r.sub("LFO");
  r.set("Hold", 1.0, lfo);
  const struct {
    double phase, stereo, amount, invert, wantL, wantR;
  } cases[] = {{1.0 / 12.0, 0.5, 1.0, 0.0, 0.25, 0.5}, {0.25, 0.5, 1.0, 0.0, 0.0, 0.5}, {1.0 / 12.0, 0.5, 1.0, 1.0, 0.5, 0.25},
               {0.25, 0.5, 0.5, 0.0, 0.25, 0.5},      {0.0, 0.5, 1.0, 0.0, 0.5, 0.5},  {0.25, 0.0, 1.0, 0.0, 0.0, 0.0}};
  for (const auto& c : cases) {
    CAPTURE(c.phase);
    CAPTURE(c.stereo);
    CAPTURE(c.amount);
    CAPTURE(c.invert);
    r.set("Phase", c.phase, lfo);
    r.set("Stereo Phase", c.stereo, lfo);
    r.set("Amount", c.amount);
    r.set("Invert", c.invert);
    const golden::Channels o = r.out(static_cast<uint32_t>(kSettle + 4800));
    CHECK(o[0].back() == doctest::Approx(c.wantL).epsilon(1e-3));
    CHECK(o[1].back() == doctest::Approx(c.wantR).epsilon(1e-3));
  }
}

TEST_CASE("FX.1 Auto Pan, Tremolo: each channel swings 1 ... 1 - Amount; Stereo Phase 1/2 opposes the channels, 0 locks them") {
  FxRig r("auto_pan", 0.0, 0.5);
  const DeviceId lfo = r.sub("LFO");
  r.set("Mode", 1.0);
  r.set("Amount", 0.6);
  r.set("Rate", 2.0, lfo);
  const golden::Channels o = r.out(static_cast<uint32_t>(kSettle + 48000));
  const auto [lo, hi] = std::minmax_element(o[0].begin() + kSettle, o[0].end());
  MESSAGE("Tremolo L: " << *lo << " ... " << *hi << " (want 0.2 ... 0.5)");
  CHECK(*hi == doctest::Approx(0.5).epsilon(2e-3));
  CHECK(*lo == doctest::Approx(0.2).epsilon(2e-3));
  double sumDev = 0.0;
  for (size_t i = kSettle; i < o[0].size(); ++i) sumDev = std::max(sumDev, std::fabs(static_cast<double>(o[0][i]) + o[1][i] - 0.7));
  MESSAGE("Stereo Phase 1/2: |L + R - 0.7| <= " << sumDev);
  CHECK(sumDev < 2e-3);
  r.set("Stereo Phase", 0.0, lfo);
  const golden::Channels same = r.out(static_cast<uint32_t>(kSettle + 24000));
  double diff = 0.0;
  for (size_t i = kSettle; i < same[0].size(); ++i) diff = std::max(diff, std::fabs(static_cast<double>(same[0][i]) - same[1][i]));
  CHECK(diff < 1e-6);
}

TEST_CASE("FX.1 Auto Filter: low pass 1 kHz 24 dB — 250 Hz passes, 4 kHz falls; the LFO held at +1 opens it; Dry/Wet 0 is the input") {
  auto level = [](double hz, auto&& setup) {
    FxRig r("auto_filter", hz, 0.5);
    setup(r);
    const golden::Channels o = r.out(static_cast<uint32_t>(kSettle + 9600));
    return db(rmsOf(o[0], kSettle, o[0].size()) / (0.5 / std::sqrt(2.0)));
  };
  const double low = level(250.0, [](FxRig&) {});
  const double high = level(4000.0, [](FxRig&) {});
  MESSAGE("250 Hz: " << low << " dB, 4 kHz: " << high << " dB");
  CHECK(std::fabs(low) < 0.6);
  CHECK(high < -40.0);
  const double opened = level(4000.0, [](FxRig& r) {
    const DeviceId lfo = r.sub("LFO");
    r.set("Depth", 0.0, lfo);
    r.set("Offset", 1.0, lfo);
    r.set("LFO Amount", 1.0);
  });
  MESSAGE("4 kHz with the LFO held at +1, LFO Amount 100 %: " << opened << " dB");
  CHECK(opened > -3.0);
  FxRig dry("auto_filter", 4000.0, 0.5);
  dry.set("Mix", 0.0);  // (BR21.B: the strip's Mix)
  const golden::Channels o = dry.out(static_cast<uint32_t>(kSettle + 4800));
  FxRig ref("auto_filter", 4000.0, 0.5);
  ref.set("Mix", 0.0);
  ref.set("Frequency", 15000.0, ref.sub("Filter"));
  const golden::Channels o2 = ref.out(static_cast<uint32_t>(kSettle + 4800));
  double d = 0.0;
  for (size_t i = kSettle; i < o[0].size(); ++i) d = std::max(d, std::fabs(static_cast<double>(o[0][i]) - o2[0][i]));
  CHECK(d < 1e-6);  // dry: the filter's setting does not matter
  CHECK(rmsOf(o[0], kSettle, o[0].size()) == doctest::Approx(0.5 / std::sqrt(2.0)).epsilon(1e-3));
}

TEST_CASE("FX.1b Auto Filter: the LFO's stereo channels move L and R cutoffs apart; Stereo Phase 0 keeps them together") {
  // The LFO held (phase 0) at Phase 1/4: m_L = +1 (cutoff up ~4 octaves), m_R = sin(2 pi (1/4 + 1/2)) = -1 (down).
  auto levels = [](double stereo) {
    FxRig r("auto_filter", 4000.0, 0.5);
    const DeviceId lfo = r.sub("LFO");
    r.set("Hold", 1.0, lfo);
    r.set("Phase", 0.25, lfo);
    r.set("Stereo Phase", stereo, lfo);
    r.set("LFO Amount", 1.0);
    const golden::Channels o = r.out(static_cast<uint32_t>(kSettle + 9600));
    const double ref = 0.5 / std::sqrt(2.0);
    return std::pair{db(rmsOf(o[0], kSettle, o[0].size()) / ref), db(rmsOf(o[1], kSettle, o[1].size()) / ref)};
  };
  const auto [l, r] = levels(0.5);
  MESSAGE("4 kHz, Stereo Phase 1/2: L " << l << " dB, R " << r << " dB");
  CHECK(l > -3.0);
  CHECK(r < -40.0);
  const auto [l0, r0] = levels(0.0);
  MESSAGE("Stereo Phase 0: L " << l0 << " dB, R " << r0 << " dB");
  CHECK(std::fabs(l0 - r0) < 0.01);
}

// modules-at-rest-4: the right cutoff was the left one, already held at the knob's end, moved by the channels' difference: once
// the left met the end the right swept another range.
TEST_CASE("FX.1b Auto Filter: with Stereo Phase the right channel sweeps the Frequency knob's own law, past its ends too") {
  for (const double hz : {40.0, 1000.0, 5000.0}) {
    CAPTURE(hz);
    auto play = [&](const char* phase) {
      FxRig r("auto_filter", 700.0, 0.5);
      const DeviceId lfo = r.sub("LFO");
      r.set("Rate", 4.0, lfo);
      r.set(phase, 0.25, lfo);
      r.set("LFO Amount", 1.0);
      r.set("Frequency", hz, r.sub("Filter"));
      return r.out(static_cast<uint32_t>(kSettle + 24000));
    };
    const golden::Channels stereo = play("Stereo Phase"), late = play("Phase");  // (a mono input: L of `late` is what R must be)
    double d = 0.0, apart = 0.0;
    for (size_t i = kSettle; i < stereo[1].size(); ++i) {
      d = std::max(d, std::fabs(static_cast<double>(stereo[1][i]) - late[0][i]));
      apart = std::max(apart, std::fabs(static_cast<double>(stereo[1][i]) - stereo[0][i]));
    }
    MESSAGE("Frequency " << hz << " Hz: right against the left a quarter cycle on " << d << ", against the left " << apart);
    CHECK(d < 1e-4);
    CHECK(apart > 1e-2);
  }
}

// AQ.14: at Stereo Phase 0 without Spin the right channel's half of the LFO and its cutoff formula ran beside the left's to
// give the same values: nothing of them is compiled now, and turning either up compiles them.
TEST_CASE("AQ.14 a stereo LFO at Stereo Phase 0 and Spin 0 runs once: the right channel reads the left one") {
  constexpr int kTone = 1;  // (the input is a sine of its own)
  for (const char* key : {"auto_filter", "phaser", "auto_pan"}) {
    CAPTURE(std::string(key));
    FxRig r(key, 1000.0, 0.5);
    const DeviceId lfo = r.sub("LFO");
    r.set("Rate", 5.0, lfo);
    if (std::string(key) == "auto_filter") r.set("LFO Amount", 1.0);
    r.set("Stereo Phase", 0.0, lfo);
    CHECK(countOf(r.store.current(), "sine") == kTone + 1);
    CHECK(countOf(r.store.current(), "phasor") == kTone + 1);
    const golden::Channels one = r.out(static_cast<uint32_t>(kSettle + 9600));
    CHECK(one[0] == one[1]);  // (a mono input)
    r.set("Stereo Phase", 0.25, lfo);
    CHECK(countOf(r.store.current(), "sine") == kTone + 2);
    CHECK(r.out(static_cast<uint32_t>(kSettle + 9600))[0] == one[0]);  // the left channel is as it was
    r.set("Stereo Phase", 0.0, lfo);
    r.set("Spin", 0.5, lfo);
    CHECK(countOf(r.store.current(), "phasor") == kTone + 2);
  }
}

// Ticket 2026-12-21_22-49-09: the random shapes (and the Jitter) drew each channel's own values whatever Stereo Phase said.
TEST_CASE("FX.1 (BR22.E) a stereo LFO's random is mono at Stereo Phase 0 and comes apart as it rises") {
  auto correlation = [](const golden::Channels& o) {
    const size_t n = o[0].size();
    double ml = 0.0, mr = 0.0, ll = 0.0, rr = 0.0, lr = 0.0;
    for (size_t i = kSettle; i < n; ++i) ml += o[0][i], mr += o[1][i];
    ml /= static_cast<double>(n - kSettle), mr /= static_cast<double>(n - kSettle);
    for (size_t i = kSettle; i < n; ++i) {
      const double l = o[0][i] - ml, r = o[1][i] - mr;
      ll += l * l, rr += r * r, lr += l * r;
    }
    REQUIRE(ll > 0.0);
    REQUIRE(rr > 0.0);
    return lr / std::sqrt(ll * rr);
  };
  for (const double shape : {5.0, 6.0, 0.0}) {  // Random, Wander, and Sine with the Jitter alone (Depth's sine held)
    CAPTURE(shape);
    FxRig r("auto_pan", 0.0, 0.5);
    const DeviceId lfo = r.sub("LFO");
    r.set("Mode", 1.0);  // Tremolo: each channel is 0.5 x (1 - Amount (1 + m) / 2)
    r.set("Amount", 1.0);
    r.set("Shape", shape, lfo);
    r.set("Rate", 40.0, lfo);
    if (shape == 0.0) r.set("Jitter", 1.0, lfo);
    std::vector<double> c;
    for (const double stereo : {0.0, 0.15, 0.3, 0.5}) {
      r.set("Stereo Phase", stereo, lfo);
      const golden::Channels o = r.out(static_cast<uint32_t>(kSettle + 5 * 48000));
      c.push_back(correlation(o));
      if (stereo == 0.0) CHECK(o[0] == o[1]);
    }
    MESSAGE("shape " << shape << ": L/R correlation at Stereo Phase 0 / 0.15 / 0.3 / 0.5: " << c[0] << " " << c[1] << " " << c[2] << " " << c[3]);
    CHECK(c[1] < c[0] - 0.02);
    CHECK(c[2] < c[1] - 0.1);
    CHECK(c[3] < c[2] - 0.1);
    if (shape != 0.0) CHECK(std::fabs(c[3]) < 0.25);  // each channel's own draws
    r.set("Stereo Phase", 0.0, lfo);
    r.set("Spin", 0.5, lfo);  // its own rate: its own draws
    CHECK(correlation(r.out(static_cast<uint32_t>(kSettle + 5 * 48000))) < 0.5);
  }
  for (const char* key : {"auto_filter", "chorus", "phaser"}) {  // every module that embeds the LFO
    CAPTURE(key);
    FxRig r(key, 1000.0, 0.5);
    const DeviceId lfo = r.sub("LFO");
    r.set("Rate", 20.0, lfo);
    auto apart = [&](double shape, double stereo) {
      r.set("Shape", shape, lfo);
      r.set("Stereo Phase", stereo, lfo);
      if (std::string(key) == "auto_filter") r.set("LFO Amount", 1.0);
      const golden::Channels o = r.out(static_cast<uint32_t>(kSettle + 24000));
      double d = 0.0;
      for (size_t i = kSettle; i < o[0].size(); ++i) d = std::max(d, std::fabs(static_cast<double>(o[0][i]) - o[1][i]));
      return d;
    };
    const double sine = apart(0.0, 0.0);  // what the module itself keeps apart
    MESSAGE(key << ": |L - R| at Stereo Phase 0, Sine " << sine << ", Random " << apart(5.0, 0.0) << ", at 1/2 " << apart(5.0, 0.5));
    if (sine < 1e-6) CHECK(apart(5.0, 0.0) < 1e-6);
    CHECK(apart(5.0, 0.5) > 1e-2);
  }
}

TEST_CASE("FX.1 Auto Filter: Env Amount -100 % closes the filter on a loud tone (the Envelope Follower inside)") {
  auto level = [](double env) {
    FxRig r("auto_filter", 500.0, 0.9);
    r.set("Env Amount", env);
    const golden::Channels o = r.out(static_cast<uint32_t>(kSettle + 9600));
    return db(rmsOf(o[0], kSettle, o[0].size()));
  };
  const double open = level(0.0), closed = level(-1.0);
  MESSAGE("500 Hz at 0.9: Env Amount 0: " << open << " dB, -100 %: " << closed << " dB");
  CHECK(closed < open - 12.0);
}

TEST_CASE("FX.1 CPU: Auto Filter compiles one svf for both channels, no soft clip at Drive 0; Auto Pan's Panning no tremolo path") {
  FxRig f("auto_filter", 250.0, 0.5);
  CHECK(countOf(f.store.current(), "svf") == 1);  // (the band, each channel at its own cutoff)
  CHECK(countOf(f.store.current(), "fast_tanh") == 0);
  f.set("Drive", 6.0);
  CHECK(countOf(f.store.current(), "fast_tanh") == 1);
  FxRig p("auto_pan", 0.0, 0.5);
  const std::map<std::string, int> pan = atomsOf(p.store.current());
  p.set("Mode", 1.0);
  const std::map<std::string, int> trem = atomsOf(p.store.current());
  auto n = [](const std::map<std::string, int>& m, const char* a) {
    const auto it = m.find(a);
    return it == m.end() ? 0 : it->second;
  };
  MESSAGE("Auto Pan clips: Panning " << n(pan, "clip") << ", Tremolo " << n(trem, "clip"));
  CHECK(n(pan, "mux") == 0);
  CHECK(n(trem, "mux") == 0);
}
