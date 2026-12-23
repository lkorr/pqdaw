// FX.2 (docs/plans/LX.md "FX.2"): Chorus-Ensemble, Phaser-Flanger and EQ Three through the real lowering and the link
// (dynamics_fixture.h render: every block under RtScope, on the 2-thread chaos pool). An Audio track plays ONE impulse
// (a delayed step minus itself a sample later) into the module; its impulse response, read at chosen frequencies, gives
// the measurements:
//   phaser   Notches N (static: LFO Amount 0): exactly N notches (≤ −20 dB) over 20 Hz … 20 kHz, geometric about Center
//   flanger  Time T, no feedback: a comb with its notches at (k + ½) / T
//   EQ Three every gain at 0 dB: flat within 0.05 dB (the crossover's bands sum to an allpass); Low killed: ≤ −40 dB at
//            40 Hz; every band killed: silence; Low +6 dB: +6 dB at 40 Hz
//   chorus   Dry/Wet 0: the input exactly; Vibrato with Amount 0: the input Delay late (7 ms = 336 frames)
#include <doctest/doctest.h>

#include <cmath>
#include <complex>
#include <numbers>
#include <string>
#include <vector>

#include "../support/blocks.h"
#include "dynamics_fixture.h"
#include "pq/document/edit_devices.h"
#include "pq/document/edit_tracks.h"

using namespace pq;
using namespace pq::doc;
using namespace dynamics_fixture;

namespace {

constexpr uint32_t kAt = 9600;     // the impulse's frame (past the track's fade-in and the smoothers)
constexpr uint32_t kLen = 16384;   // the impulse response read

ops::Edit run(DocumentStore& s, const ops::EditResult& e) {
  REQUIRE_MESSAGE(e.ok(), (e.ok() ? std::string() : e.error().message));
  REQUIRE(s.dispatch(e->command).ok());
  return *e;
}

struct Rig {
  DocumentStore store;
  TrackId track;
  DeviceId mod;
  explicit Rig(const char* key, double right = 1.0) {  // `right`: the right input, times the left one
    store.setDeviceLibrary(&library());
    track = run(store, ops::createTrack(*store.current(), store.ids(), TrackKind::Audio, {}, "A")).tracks.at(0);
    SourceKit k(store.ids());
    const auto step = k.op("delay", {{"x", k.V(1.0)}, {"time", k.V(kAt / kRate)}});
    const auto x = k.op("sub", {{"a", step}, {"b", k.op("z1", {{"x", step}})}});
    const DeviceId src = run(store, ops::pasteBlocks(*store.current(), store.ids(), track, k.finish(x, k.op("mul", {{"a", x}, {"b", k.V(right)}})))).devices.at(0);
    run(store, ops::insertOnPath(*store.current(), store.ids(), src, 0));
    mod = test_blocks::addModule(store, track, key);
  }
  // Value block `name` (inside the module, at any depth) to `value` in its curve's units.
  void set(std::string_view name, double value) {
    const DeviceId v = test_blocks::member(*store.current(), mod, name);
    REQUIRE_MESSAGE(v.valid(), std::string(name));
    const dsp::Curve& c = *findDevice(*store.current(), v).device->curve(kValueParam);
    REQUIRE(store.dispatch(SetDeviceParam{v, std::string(kValueParam), dsp::curvePosition(c, dsp::curveOutput(c, value), 0.0)}).ok());
  }
  // The left channel's impulse response (from the impulse's frame).
  std::vector<double> response() {
    const golden::Channels out = render(store.current(), kAt + kLen + kBlock);
    std::vector<double> h(kLen);
    for (uint32_t i = 0; i < kLen; ++i) h[i] = out[0][kAt + i];
    return h;
  }
};

double gainDbAt(const std::vector<double>& h, double hz) {
  std::complex<double> s = 0.0;
  const double w = 2.0 * std::numbers::pi * hz / kRate;
  for (size_t n = 0; n < h.size(); ++n) s += h[n] * std::polar(1.0, -w * static_cast<double>(n));
  return 20.0 * std::log10(std::max(std::abs(s), 1e-12));
}

// The notches (local minima of |H| below `depth` dB) over 20 Hz … 20 kHz, on `points` log-spaced frequencies.
std::vector<double> notches(const std::vector<double>& h, double depth, uint32_t points = 600) {
  std::vector<double> f(points), g(points);
  for (uint32_t i = 0; i < points; ++i) {
    f[i] = 20.0 * std::pow(1000.0, static_cast<double>(i) / (points - 1));
    g[i] = gainDbAt(h, f[i]);
  }
  std::vector<double> out;
  for (uint32_t i = 1; i + 1 < points; ++i)
    if (g[i] < depth && g[i] <= g[i - 1] && g[i] < g[i + 1]) out.push_back(f[i]);
  return out;
}

}  // namespace

TEST_CASE("FX.2 Phaser-Flanger, phaser: Notches N give exactly N notches over the audio band, geometric about Center") {
  for (const double n : {2.0, 4.0, 8.0}) {
    CAPTURE(n);
    Rig r("phaser");
    r.set("LFO Amount", 0.0);
    r.set("Notches", n);
    r.set("Center", 800.0);
    const std::vector<double> nt = notches(r.response(), -20.0);
    std::string list;
    for (const double f : nt) list += " " + std::to_string(static_cast<int>(f));
    MESSAGE(n << " notches:" << list << " Hz");
    REQUIRE(nt.size() == static_cast<size_t>(n));
    CHECK(std::sqrt(nt.front() * nt.back()) == doctest::Approx(800.0).epsilon(0.1));
  }
}

TEST_CASE("FX.2 Phaser-Flanger, flanger: Time T without feedback is a comb, its notches at (k + 1/2) / T") {
  Rig r("phaser");
  r.set("Mode", 1.0);
  r.set("LFO Amount", 0.0);
  r.set("Time", 0.001);
  const std::vector<double> nt = notches(r.response(), -20.0, 2000);
  REQUIRE(nt.size() >= 3);
  for (size_t k = 0; k < 3; ++k) CHECK(nt[k] == doctest::Approx((k + 0.5) / 0.001).epsilon(0.02));
}

// AQ.14: a press of one of these compiled the whole track anew (heard 60 to 200 ms later): they are params now, and the
// Utility's matrix written without choices is the one it was: with (l, r) the inputs by the channel mode, then each side times
// its phase, m = (l + r) / 2 and s = (l - r) / 2 by the width or the Mid/Side balance; L = m + s, R = m - s, by balance and gain.
TEST_CASE("AQ.14 the Utility's and the EQ Three's switches are params: a press compiles nothing, and the matrix is as it was") {
  auto press = [](Rig& r, const char* name, double value) {
    CAPTURE(std::string(name));
    const DeviceId v = test_blocks::member(*r.store.current(), r.mod, name);
    REQUIRE(v.valid());
    const Snapshot before = r.store.current();
    REQUIRE(r.store.dispatch(SetDeviceParam{v, std::string(kValueParam), dsp::curvePosition(*findDevice(*before, v).device->curve(kValueParam), value, 0.0)}).ok());
    if (r.store.current() != before) CHECK((r.store.lastChanges().flags & kChangeStructural) == 0);
  };
  Rig u("utility", -0.5);  // L 1, R -0.5
  const struct {
    int chan;
    double invL, invR, mono, msMode, width, ms, balance, mute;
  } cases[] = {{0, 0, 0, 0, 0, 1.0, 0.0, 0.0, 0},  {1, 0, 0, 0, 0, 1.0, 0.0, 0.0, 0}, {2, 0, 1, 0, 0, 1.0, 0.0, 0.0, 0},  {3, 1, 0, 0, 0, 1.0, 0.0, 0.3, 0},
               {0, 0, 0, 0, 0, 0.25, 0.0, 0.0, 0}, {0, 1, 0, 1, 0, 2.0, 0.0, 0.0, 0}, {3, 0, 1, 0, 1, 1.0, -0.6, 0.0, 0}, {0, 0, 0, 0, 1, 3.0, 0.4, -0.5, 0},
               {1, 1, 1, 1, 1, 0.5, 0.4, 0.0, 0},  {0, 0, 0, 0, 0, 1.0, 0.0, 0.0, 1}};
  for (const auto& c : cases) {
    CAPTURE(c.chan);
    CAPTURE(c.invL);
    CAPTURE(c.invR);
    CAPTURE(c.mono);
    CAPTURE(c.msMode);
    CAPTURE(c.mute);
    press(u, "Channel Mode", c.chan);
    press(u, "Phase L", c.invL);
    press(u, "Phase R", c.invR);
    press(u, "Mono", c.mono);
    press(u, "Mid/Side Mode", c.msMode);
    press(u, "Mute", c.mute);
    press(u, "Width", c.width);
    press(u, "Mid/Side", c.ms);
    press(u, "Balance", c.balance);
    const double l = (c.chan < 2 ? 1.0 : -0.5) * (c.invL != 0.0 ? -1.0 : 1.0), r = (c.chan % 2 == 1 ? 1.0 : -0.5) * (c.invR != 0.0 ? -1.0 : 1.0);
    const double gm = c.mono != 0.0 ? 1.0 : c.msMode != 0.0 ? std::min(1.0, 1.0 - c.ms) : 1.0;
    const double gs = c.mono != 0.0 ? 0.0 : c.msMode != 0.0 ? std::min(1.0, 1.0 + c.ms) : c.width;
    const double mid = 0.5 * gm * (l + r), side = 0.5 * gs * (l - r), g = c.mute != 0.0 ? 0.0 : 1.0;
    const golden::Channels o = render(u.store.current(), kAt + 2 * kBlock);
    CHECK(o[0][kAt] == doctest::Approx(g * std::min(1.0, 1.0 - c.balance) * (mid + side)).epsilon(1e-5));
    CHECK(o[1][kAt] == doctest::Approx(g * std::min(1.0, 1.0 + c.balance) * (mid - side)).epsilon(1e-5));
  }
  Rig e("eq_three");
  for (const char* kill : {"Kill Low", "Kill Mid", "Kill High"}) press(e, kill, 1.0);  // (what a kill does: below)
}

TEST_CASE("FX.2 EQ Three: flat at 0 dB; a kill takes its band out; every kill: silence; +6 dB on Low") {
  {
    Rig r("eq_three");
    const std::vector<double> h = r.response();
    double worst = 0.0;
    for (const double f : {20.0, 40.0, 100.0, 250.0, 600.0, 1000.0, 2500.0, 5000.0, 10000.0, 18000.0}) worst = std::max(worst, std::fabs(gainDbAt(h, f)));
    MESSAGE("EQ Three at 0 dB: worst deviation " << worst << " dB");
    CHECK(worst <= 0.05);
  }
  {
    Rig r("eq_three");
    r.set("Kill Low", 1.0);
    const std::vector<double> h = r.response();
    MESSAGE("Low killed: " << gainDbAt(h, 40.0) << " dB at 40 Hz, " << gainDbAt(h, 1000.0) << " dB at 1 kHz");
    CHECK(gainDbAt(h, 40.0) <= -40.0);
    CHECK(std::fabs(gainDbAt(h, 1000.0)) <= 0.5);
  }
  {
    Rig r("eq_three");
    r.set("Kill Low", 1.0);
    r.set("Kill Mid", 1.0);
    r.set("Kill High", 1.0);
    double peak = 0.0;
    for (const double v : r.response()) peak = std::max(peak, std::fabs(v));
    CHECK(peak == 0.0);
  }
  {
    Rig r("eq_three");
    r.set("Low", 6.0);
    const std::vector<double> h = r.response();
    CHECK(gainDbAt(h, 40.0) == doctest::Approx(6.0).epsilon(0.05));
    CHECK(std::fabs(gainDbAt(h, 10000.0)) <= 0.1);
  }
}

TEST_CASE("FX.2 Chorus-Ensemble: Mix 0 is the input; Vibrato with Amount 0 is the input Delay late") {
  {
    Rig r("chorus");
    r.set("Mix", 0.0);  // (BR21.B: the strip's Mix)
    const std::vector<double> h = r.response();
    CHECK(h[0] == doctest::Approx(1.0).epsilon(1e-6));
    double rest = 0.0;
    for (size_t i = 1; i < h.size(); ++i) rest = std::max(rest, std::fabs(h[i]));
    CHECK(rest <= 1e-6);
  }
  {
    Rig r("chorus");
    r.set("Mode", 2.0);
    r.set("Amount", 0.0);
    r.set("Delay", 0.007);
    r.set("Mix", 1.0);  // (BR21.B: Vibrato is the wet alone: the strip's Mix at 100 %)
    const std::vector<double> h = r.response();
    size_t at = 0;
    for (size_t i = 0; i < h.size(); ++i)
      if (std::fabs(h[i]) > std::fabs(h[at])) at = i;
    CHECK(at == 336);
    CHECK(h[at] == doctest::Approx(1.0).epsilon(1e-3));
  }
}

TEST_CASE("FX.2 the three modules play their defaults without NaN or a refused wire, every block allocation-free") {
  for (const char* key : {"chorus", "phaser", "eq_three"}) {
    CAPTURE(key);
    Rig r(key);
    const std::vector<double> h = r.response();
    double peak = 0.0;
    for (const double v : h) {
      REQUIRE(std::isfinite(v));
      peak = std::max(peak, std::fabs(v));
    }
    CHECK(peak > 0.05);
  }
}
