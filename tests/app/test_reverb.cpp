// FD.6 (docs/plans/FD.md "FD.6"; pq/document/modules.h "the Reverb"): the Reverb module played through the link, every
// block inside an RtScope (no allocation on the audio thread). Offline renders of an impulse or noise through a Reverb
// on an audio track, Mix 1 (wet only) unless said:
//   RT60       the 500 Hz octave band's decay (Schroeder's backward integral, the least-squares line through −10 … −60
//              dB) is within 10 % of the Decay knob at 0.3, 1, 3 and 10 s, for Room, Hall and Plate (8 lanes) and the
//              16-lane Hall; ISO 3382's T30 (−5 … −35 dB) too from 1 s on
//   damping    well above the shelf's corner the tail decays 1 + Damp · 7 times as fast (12 kHz band, Damp 0.5, corner
//              2 kHz), below it as the knob says; at Damp 0 every band decays alike
//   modes      no ringing mode: the late tail (0.5 … 3.5 s at Decay 3 s, its decay undone), as a Welch spectrum of 4096-
//              point frames, has no bin from 100 Hz to 10 kHz more than 6 dB above the mean of the 64 bins around it
//   density    Hall: from 50 ms after the first sound the impulse response has no discrete echoes — in every 20 ms
//              window the normalised echo density (Abel & Huang 2006: the share of samples beyond one standard
//              deviation, over a Gaussian's 0.3173) and the crest (peak / RMS) are those of noise
//   stability  60 s of full-scale noise at Decay 30 s (the maximum): finite and below the Guard's bound (slow)
//   mono       L + R of the tail does not cancel
//   silence    nothing in, exactly nothing out; after an impulse or a note the tail ends in exact silence (its regions
//              sleep, CP.7: the Mod LFO with them), with idle units on or off the same samples
//   backends   the JIT plays the interpreter's samples (to rounding)
#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <complex>
#include <memory>
#include <numbers>
#include <string>
#include <utility>
#include <vector>

#include "dynamics_fixture.h"
#include "playback_fixture.h"
#include "pq/app/project_link.h"
#include "pq/core/denormal_guard.h"
#include "pq/core/rt_scope.h"
#include "pq/document/edit_devices.h"
#include "pq/document/edit_lanes.h"
#include "pq/document/edit_tracks.h"
#include "pq/document/modules_math.h"
#include "pq/document/modules_reverb.h"
#include "pq/document/lanes.h"
#include "pq/document/lower.h"
#include "pq/document/store.h"
#include "pq/engine/project_compile.h"
#include "pq/jit/compiler.h"
#include "pq/dsp/curve.h"

using namespace pq;
using namespace pq::doc;

namespace {

constexpr double kRate = 48000.0;
constexpr size_t kStart = 4096;  // where the impulse is / the noise starts

// A source group: an impulse at kStart on both channels, or noise from kStart on (two seeds), or silence.
enum class Source { Impulse, Noise, Silence };
struct SourceKit {
  IdSource& ids;
  BlockSet set;
  DeviceId group;
  explicit SourceKit(IdSource& i) : ids(i) {
    group = ids.device();
    auto g = std::make_shared<Device>(*makeGroup(group));
    g->name = "source";
    set.devices.push_back(std::move(g));
  }
  DeviceId atom(const char* name) {
    const DeviceId id = ids.device();
    auto d = std::make_shared<Device>(*makeDevice(id, std::string(kAtomDevicePrefix) + name, DeviceKind::AudioEffect));
    d->name = name;
    d->group = group;
    set.devices.push_back(std::move(d));
    return id;
  }
  void setting(DeviceId id, const char* name, double v) {
    for (DevicePtr& d : set.devices)
      if (d->id == id) {
        auto c = std::make_shared<Device>(*d);
        c->settings.push_back(DeviceValue{name, v});
        d = std::move(c);
      }
  }
  DeviceId konst(double v) {
    const DeviceId id = ids.device();
    auto d = std::make_shared<Device>(*makeDevice(id, std::string(kValueDevice), DeviceKind::AudioEffect));
    d->name = "k";
    d->group = group;
    d->params = {DeviceValue{std::string(kValueParam), 1.0}};
    d->curves = {ControlCurve{std::string(kValueParam), dsp::curvePreset(dsp::CurvePreset::Linear, v, v)}};
    set.devices.push_back(std::move(d));
    return id;
  }
  void wire(DeviceId from, std::string_view port, DeviceId to, std::string_view param) {
    Wire w;
    w.id = ids.wire();
    w.from = from;
    w.port = std::string(port);
    w.to = to;
    w.param = std::string(param);
    w.law = WireLaw::Raw;
    w.amount = 1.0;
    set.wires.push_back(std::move(w));
  }
  DeviceId op2(const char* name, DeviceId a, DeviceId b, std::string_view portA = "out", std::string_view portB = "out") {
    const DeviceId o = atom(name);
    wire(a, portA, o, "a");
    wire(b, portB, o, "b");
    return o;
  }
  // A slow phase n / 2^26 (exact in float for the first 2^24 samples: 5.8 minutes).
  DeviceId clock() {
    const DeviceId ph = atom("phasor");
    wire(konst(64.0 * 48000.0 / 4294967296.0), kValueOutput, ph, "hz");
    return ph;
  }
  // 1 on sample kStart, 0 elsewhere: 1 − min(|n − kStart|, 1).
  DeviceId impulse() {
    const DeviceId off = op2("sub", clock(), konst(static_cast<double>(kStart) / 67108864.0), "out", kValueOutput);
    const DeviceId mag = atom("abs");
    wire(off, "out", mag, "x");
    const DeviceId lim = op2("min", op2("mul", mag, konst(67108864.0), "out", kValueOutput), konst(1.0), "out", kValueOutput);
    return op2("sub", konst(1.0), lim, kValueOutput, "out");
  }
  // 1 from sample kStart on: min(max((n − kStart + 1), 0), 1).
  DeviceId gate() {
    const DeviceId off = op2("sub", clock(), konst((static_cast<double>(kStart) - 1.0) / 67108864.0), "out", kValueOutput);
    const DeviceId up = op2("max", op2("mul", off, konst(67108864.0), "out", kValueOutput), konst(0.0), "out", kValueOutput);
    return op2("min", up, konst(1.0), "out", kValueOutput);
  }
  DeviceId noise(uint32_t seed) {
    const DeviceId n = atom("noise");
    setting(n, "seed", static_cast<double>(seed));
    return n;
  }
  BlockSet finish(Source s) {
    DeviceId out;
    if (s == Source::Impulse) {
      const DeviceId x = impulse();
      out = atom("pack");
      wire(x, "out", out, "in0");
      wire(x, "out", out, "in1");
    } else if (s == Source::Noise) {
      const DeviceId g = gate();
      out = atom("pack");
      wire(op2("mul", noise(3), g), "out", out, "in0");
      wire(op2("mul", noise(7), g), "out", out, "in1");
    } else {
      out = op2("mul", noise(3), konst(0.0), "out", kValueOutput);
    }
    wire(out, "out", group, kGroupOutPort);
    return std::move(set);
  }
};

// An audio track: [the source →] a Reverb.
struct Song {
  DocumentStore store;
  TrackId track;
  DeviceId reverb;
  ReverbRoles roles;
  Song(Source source, ReverbPreset preset, uint32_t lanes = 8, bool withReverb = true) {
    store.setDeviceLibrary(&playback_fixture::unitsLibrary());
    auto t = ops::createTrack(*store.current(), store.ids(), TrackKind::Audio, {}, "Audio");
    REQUIRE(t.ok());
    REQUIRE(store.dispatch(t->command).ok());
    track = t->tracks.at(0);
    IdSource local;
    SourceKit kit(local);
    place(kit.finish(source), 0);
    if (!withReverb) return;
    ReverbOptions o;
    o.preset = preset;
    o.lanes = lanes;
    reverb = place(reverbBlocks(local, o), 1);
    const std::optional<ReverbInfo> info = reverbInfo(*store.current(), reverb);
    REQUIRE(info.has_value());
    REQUIRE(info->complete);
    roles = info->roles;
    set(roles.mix, 1.0);
  }
  DeviceId place(const BlockSet& set, uint32_t slot) {
    auto e = ops::pasteBlocks(*store.current(), store.ids(), track, set);
    REQUIRE_MESSAGE(e.ok(), (e.ok() ? std::string() : e.error().message));
    const Status st = store.dispatch(e->command);
    REQUIRE_MESSAGE(st.ok(), (st.ok() ? std::string() : st.error().message));
    const DeviceId g = e->devices.at(0);
    auto p = ops::insertOnPath(*store.current(), store.ids(), g, slot);
    REQUIRE_MESSAGE(p.ok(), (p.ok() ? std::string() : p.error().message));
    REQUIRE(store.dispatch(p->command).ok());
    return g;
  }
  // A value block to `units` (its curve's units).
  void set(DeviceId valueBlock, double units) {
    const dsp::Curve& c = *findDevice(*store.current(), valueBlock).device->curve(kValueParam);
    REQUIRE(store.dispatch(SetDeviceParam{valueBlock, std::string(kValueParam), dsp::curvePosition(c, dsp::curveOutput(c, units), 0.0)}).ok());
  }
  DeviceId inside(std::string_view name) const {
    for (const Device* d : groupMembers(findDevice(*store.current(), reverb).track->devices, reverb))
      if (d->group == reverb && d->name == name) return d->id;
    FAIL("no such block in the Reverb");
    return {};
  }
};

struct Rendered {
  std::vector<float> L, R;
};
Rendered render(Song& s, double seconds, bool jit = false, uint32_t block = 64) {
  const size_t samples = kStart + static_cast<size_t>(seconds * kRate);
  app::LinkConfig c;
  c.compileThread = false;
  c.sleepAfterMs = 0.0f;
  c.jit = jit;
  c.idleUnits = false;
  c.sampleRate = kRate;
  auto l = app::ProjectLink::create(c, s.store.current());
  REQUIRE_MESSAGE(l.ok(), (l.ok() ? std::string() : l.error().message));
  std::unique_ptr<app::ProjectLink> link = std::move(*l);
  if (jit) REQUIRE(link->waitForJit(180.0));
  link->play(0);
  Rendered out;
  out.L.reserve(samples + block);
  out.R.reserve(samples + block);
  std::vector<float> lb(block), rb(block);
  for (int64_t t = 0; static_cast<size_t>(t) < samples; t += block) {
    float* ch[2] = {lb.data(), rb.data()};
    {
      RtScope rt;
      DenormalGuard dg;
      link->engine().process(engine::AudioBlock{nullptr, 0, ch, 2, block, t});
    }
    out.L.insert(out.L.end(), lb.begin(), lb.end());
    out.R.insert(out.R.end(), rb.begin(), rb.end());
  }
  REQUIRE_MESSAGE(link->lastError().empty(), link->lastError());
  return out;
}

double energy(const std::vector<float>& x, size_t from = 0, size_t to = SIZE_MAX) {
  double s = 0.0;
  for (size_t i = from; i < std::min(to, x.size()); ++i) s += static_cast<double>(x[i]) * x[i];
  return s;
}
double peak(const std::vector<float>& x, size_t from = 0, size_t to = SIZE_MAX) {
  double m = 0.0;
  for (size_t i = from; i < std::min(to, x.size()); ++i) m = std::max(m, static_cast<double>(std::fabs(x[i])));
  return m;
}

// An octave band around `hz`: two passes of a constant-peak band-pass biquad (RBJ, Q = √2).
std::vector<double> octaveBand(const std::vector<float>& x, double hz) {
  const double w = 2.0 * std::numbers::pi * hz / kRate, alpha = std::sin(w) / (2.0 * std::numbers::sqrt2);
  const double a0 = 1.0 + alpha, b0 = alpha / a0, b2 = -alpha / a0, a1 = -2.0 * std::cos(w) / a0, a2 = (1.0 - alpha) / a0;
  std::vector<double> y(x.begin(), x.end());
  for (int pass = 0; pass < 2; ++pass) {
    double x1 = 0, x2 = 0, y1 = 0, y2 = 0;
    for (double& v : y) {
      const double in = v, out = b0 * in + b2 * x2 - a1 * y1 - a2 * y2;
      x2 = x1, x1 = in, y2 = y1, y1 = out;
      v = out;
    }
  }
  return y;
}

// T60 of `x` from sample `from`: Schroeder's backward integral in dB, the least-squares line through it from −5 to
// −35 dB (ISO 3382's T30), −60 dB over its slope. (A line, not two crossings: at a short Decay the curve is a few
// steps, one per round trip, and a crossing lands on a step's edge.)
double rt60(const std::vector<double>& x, size_t from, double topDb = -5.0, double bottomDb = -35.0) {
  std::vector<double> edc(x.size() - from);
  double acc = 0.0;
  for (size_t i = x.size(); i-- > from;) {
    acc += x[i] * x[i];
    edc[i - from] = acc;
  }
  REQUIRE(acc > 0.0);
  double n = 0, st = 0, sy = 0, stt = 0, sty = 0;
  bool reached = false;
  for (size_t i = 0; i < edc.size(); ++i) {
    const double db = 10.0 * std::log10(edc[i] / acc);
    if (db > topDb) continue;
    if (db < bottomDb) {
      reached = true;
      break;
    }
    const double time = static_cast<double>(i) / kRate;
    n += 1, st += time, sy += db, stt += time * time, sty += time * db;
  }
  REQUIRE_MESSAGE(reached, "the render is too short for this decay");
  const double slope = (n * sty - st * sy) / (n * stt - st * st);  // dB per second
  return -60.0 / slope;
}

void fft(std::vector<std::complex<double>>& a) {
  const size_t n = a.size();
  for (size_t i = 1, j = 0; i < n; ++i) {
    size_t bit = n >> 1;
    for (; j & bit; bit >>= 1) j ^= bit;
    j ^= bit;
    if (i < j) std::swap(a[i], a[j]);
  }
  for (size_t len = 2; len <= n; len <<= 1) {
    const std::complex<double> wl = std::polar(1.0, -2.0 * std::numbers::pi / static_cast<double>(len));
    for (size_t i = 0; i < n; i += len) {
      std::complex<double> w = 1.0;
      for (size_t k = 0; k < len / 2; ++k, w *= wl) {
        const std::complex<double> u = a[i + k], v = a[i + k + len / 2] * w;
        a[i + k] = u + v;
        a[i + k + len / 2] = u - v;
      }
    }
  }
}

// The worst bin of the late tail's spectrum over the mean of its neighbourhood, in dB (the "modes" check above).
double worstMode(const std::vector<float>& x, double decay, double* atHz = nullptr) {
  constexpr size_t kN = 4096, kHop = kN / 2, kAround = 32;
  const size_t from = kStart + static_cast<size_t>(0.5 * kRate), to = kStart + static_cast<size_t>(3.5 * kRate);
  REQUIRE(x.size() >= to);
  std::vector<double> power(kN / 2, 0.0);
  std::vector<std::complex<double>> frame(kN);
  for (size_t at = from; at + kN <= to; at += kHop) {
    for (size_t i = 0; i < kN; ++i) {
      const double t = static_cast<double>(at + i - kStart) / kRate;
      const double undo = std::pow(10.0, 3.0 * t / decay);  // the tail's decay undone: a stationary signal
      const double hann = 0.5 - 0.5 * std::cos(2.0 * std::numbers::pi * static_cast<double>(i) / kN);
      frame[i] = static_cast<double>(x[at + i]) * undo * hann;
    }
    fft(frame);
    for (size_t k = 0; k < kN / 2; ++k) power[k] += std::norm(frame[k]);
  }
  const size_t lo = static_cast<size_t>(100.0 * kN / kRate), hi = static_cast<size_t>(10000.0 * kN / kRate);
  double worst = -1e9;
  for (size_t k = lo; k <= hi; ++k) {
    double mean = 0.0;
    for (size_t j = k - std::min(k, kAround); j <= k + kAround; ++j)
      if (j != k) mean += power[j];
    mean /= static_cast<double>(std::min(k, kAround) + kAround);
    const double db = 10.0 * std::log10(power[k] / mean);
    if (db > worst) {
      worst = db;
      if (atHz != nullptr) *atHz = static_cast<double>(k) * kRate / kN;
    }
  }
  return worst;
}

// Where the first sound of an impulse response is (the first sample above 1e-4 of its peak).
size_t onset(const std::vector<float>& x) {
  const double p = peak(x);
  for (size_t i = 0; i < x.size(); ++i)
    if (std::fabs(x[i]) > 1e-4 * p) return i;
  return x.size();
}

constexpr ReverbPreset kPresets[] = {ReverbPreset::Room, ReverbPreset::Hall, ReverbPreset::Plate};
std::string nameOf(ReverbPreset p) { return std::string(reverbPreset(p).name); }

void checkRt60(ReverbPreset preset, uint32_t lanes) {
  for (const double decay : {0.3, 1.0, 3.0, 10.0}) {
    Song s(Source::Impulse, preset, lanes);
    s.set(s.roles.decay, decay);
    const Rendered r = render(s, std::max(1.5, decay * 1.4));
    const std::vector<double> l = octaveBand(r.L, 500.0), rr = octaveBand(r.R, 500.0);
    const double got = 0.5 * (rt60(l, onset(r.L)) + rt60(rr, onset(r.R)));
    const double wide = 0.5 * (rt60(l, onset(r.L), -10.0, -60.0) + rt60(rr, onset(r.R), -10.0, -60.0));
    MESSAGE(nameOf(preset) << ", " << lanes << " lanes, Decay " << decay << " s: RT60 at 500 Hz = " << got << " s (" << 100.0 * (got / decay - 1.0)
                           << " %); over -10 ... -60 dB " << wide << " s (" << 100.0 * (wide / decay - 1.0) << " %)");
    // The line through −10 … −60 dB is the check: at a Decay of a few round trips (the Hall's lanes are 39 … 101 ms: at
    // 0.3 s two of them span ISO's T30 range) the curve is a staircase and T30 reads its steps, 30 % off; the knob
    // sets the slope of the whole decay.
    CHECK(std::fabs(wide / decay - 1.0) < 0.10);
    if (decay >= 1.0) CHECK(std::fabs(got / decay - 1.0) < 0.10);
  }
}

}  // namespace

TEST_CASE("reverb: RT60 at 500 Hz is the Decay knob within 10 % from 0.3 to 10 s — Room, Hall, Plate") {
  for (const ReverbPreset preset : kPresets) checkRt60(preset, 8);
}

TEST_CASE("reverb: 16 lanes keep the Decay (Hall)") { checkRt60(ReverbPreset::Hall, 16); }

TEST_CASE("reverb: Damp makes the band above the shelf decay 1 + Damp · 7 times as fast; Damp 0 decays alike") {
  auto bands = [](double damp, double& low, double& high) {
    Song s(Source::Impulse, ReverbPreset::Hall);
    s.set(s.roles.decay, 3.0);
    s.set(s.roles.damp, damp);
    s.set(s.roles.mod, 0.0);
    s.set(s.inside("Damp Freq"), 2000.0);
    const Rendered r = render(s, 3.0);
    low = rt60(octaveBand(r.L, 250.0), onset(r.L));
    high = rt60(octaveBand(r.L, 12000.0), onset(r.L));
  };
  double low = 0, high = 0;
  bands(0.0, low, high);
  MESSAGE("Damp 0: RT60 250 Hz " << low << " s, 12 kHz " << high << " s");
  CHECK(std::fabs(low / 3.0 - 1.0) < 0.10);
  CHECK(std::fabs(high / 3.0 - 1.0) < 0.10);  // whole-sample times: the cubic read loses nothing
  bands(0.5, low, high);
  MESSAGE("Damp 0.5 (4.5 ×): RT60 250 Hz " << low << " s, 12 kHz " << high << " s");
  CHECK(std::fabs(low / 3.0 - 1.0) < 0.10);
  CHECK(std::fabs(high / (3.0 / 4.5) - 1.0) < 0.15);
}

TEST_CASE("reverb: no ringing mode — no bin of the late tail's spectrum is 6 dB above its neighbourhood") {
  for (const ReverbPreset preset : kPresets)
    for (const uint32_t lanes : {8u, 16u}) {
      Song s(Source::Impulse, preset, lanes);
      s.set(s.roles.decay, 3.0);
      const Rendered r = render(s, 3.6);
      double hz = 0.0;
      const double worst = std::max(worstMode(r.L, 3.0, &hz), worstMode(r.R, 3.0));
      MESSAGE(nameOf(preset) << ", " << lanes << " lanes: the strongest bin is " << worst << " dB above its neighbourhood (L: at " << hz << " Hz)");
      CHECK(worst < 6.0);
    }
}

TEST_CASE("reverb: Hall has no discrete echoes from 50 ms on (echo density and crest of noise in every 20 ms window)") {
  Song s(Source::Impulse, ReverbPreset::Hall);
  const Rendered r = render(s, 1.2);
  const size_t first = onset(r.L);
  constexpr size_t kWindow = 960, kHop = 240;  // 20 ms, 5 ms
  double leastDensity = 1e9, worstCrest = 0.0;
  size_t leastAt = 0, crestAt = 0;
  for (size_t at = first + static_cast<size_t>(0.050 * kRate); at + kWindow <= first + static_cast<size_t>(1.0 * kRate); at += kHop) {
    for (const std::vector<float>* x : {&r.L, &r.R}) {
      const double rms = std::sqrt(energy(*x, at, at + kWindow) / kWindow);
      REQUIRE(rms > 0.0);
      size_t beyond = 0;
      for (size_t i = at; i < at + kWindow; ++i) beyond += std::fabs((*x)[i]) > rms;
      const double density = static_cast<double>(beyond) / kWindow / 0.3173;  // erfc(1 / √2)
      const double crest = peak(*x, at, at + kWindow) / rms;
      if (density < leastDensity) leastDensity = density, leastAt = at - first;
      if (crest > worstCrest) worstCrest = crest, crestAt = at - first;
    }
  }
  MESSAGE("Hall, 50 ms … 1 s: least normalised echo density " << leastDensity << " (window at " << 1000.0 * static_cast<double>(leastAt) / kRate
                                                              << " ms), highest crest " << worstCrest << " (at "
                                                              << 1000.0 * static_cast<double>(crestAt) / kRate << " ms)");
  // Gaussian noise: density 1 (± 0.1 in 960 samples), crest about 3.3 (rarely above 4.5). A discrete echo is a window
  // with few samples carrying its energy: a low density and a high crest.
  CHECK(leastDensity > 0.7);
  CHECK(worstCrest < 5.0);
}

TEST_CASE("reverb: mono compatible — the tail's L + R keeps the energy of two uncorrelated channels") {
  for (const ReverbPreset preset : kPresets) {
    Song s(Source::Impulse, preset);
    const Rendered r = render(s, 1.5);
    const size_t from = kStart + 2400;
    std::vector<float> mono(r.L.size());
    for (size_t i = 0; i < mono.size(); ++i) mono[i] = r.L[i] + r.R[i];
    const double l = energy(r.L, from), rr = energy(r.R, from), m = energy(mono, from);
    MESSAGE(nameOf(preset) << ": energy of L + R over (L energy + R energy) = " << m / (l + rr) << " (1: uncorrelated, 0: cancelling, 2: mono)");
    REQUIRE(l > 0.0);
    CHECK(rr > 0.5 * l);  // both ears sound
    CHECK(rr < 2.0 * l);
    CHECK(m > 0.5 * (l + rr));
  }
}

TEST_CASE("reverb: the wet signal of steady noise is about as loud as the dry one at each preset's Decay") {
  Song plain(Source::Noise, ReverbPreset::Hall, 8, false);
  const Rendered dry = render(plain, 4.0);
  const size_t from = kStart + static_cast<size_t>(3.0 * kRate);
  const double dryRms = std::sqrt(energy(dry.L, from) / static_cast<double>(dry.L.size() - from));
  REQUIRE(dryRms > 0.1);
  for (const ReverbPreset preset : kPresets) {
    Song s(Source::Noise, preset);
    const Rendered wet = render(s, 4.0);
    const double rms = std::sqrt(energy(wet.L, from) / static_cast<double>(wet.L.size() - from));
    const double db = 20.0 * std::log10(rms / dryRms);
    MESSAGE(nameOf(preset) << ": wet / dry level of steady noise " << db << " dB");
    CHECK(db > -7.0);  // (the Room: a short Decay holds little energy)
    CHECK(db < 9.0);
  }
}

TEST_CASE("reverb: silence in, exactly silence out; a dry Mix passes the input") {
  {
    Song s(Source::Silence, ReverbPreset::Hall);
    const Rendered r = render(s, 0.5);
    CHECK(peak(r.L) == 0.0);
    CHECK(peak(r.R) == 0.0);
  }
  // Mix 0: the track without the Reverb.
  Song plain(Source::Noise, ReverbPreset::Hall, 8, false), dry(Source::Noise, ReverbPreset::Hall);
  dry.set(dry.roles.mix, 0.0);
  const Rendered a = render(plain, 0.2), b = render(dry, 0.2);
  REQUIRE(peak(a.L) > 0.1);
  double worst = 0.0;
  for (size_t i = 0; i < a.L.size(); ++i) worst = std::max(worst, static_cast<double>(std::fabs(a.L[i] - b.L[i])));
  CHECK(worst < 1e-6);
}

TEST_CASE("reverb: behind an instrument the tail ends in exact silence, the same samples whether units may idle or not") {
  // A note of 1/8 s into the Reverb (Decay 0.3 s, wet only), the next at 8 s. The tail is -60 dB after 0.3 s; once the
  // Tank's and the stage delays' last frames and the shelf are below the sleep plan's epsilon they are flushed and the
  // loop's region is skipped: the output is EXACTLY 0 from then on (left to decay it would take 3.8 s to leave float32).
  // CP.7: the Mod LFO sleeps with them, so the unit is idle as a whole (its phase moves on: the second note is the same
  // samples); tests/document/test_reverb.cpp checks which regions sleep, on an audio track too (there the test sources here,
  // made of a phasor, are never provably silent, so only this rig shows it at run time).
  namespace dyn = dynamics_fixture;
  dyn::NoteRig r("reverb", {{0, kPpq / 4}, {16 * kPpq, kPpq / 4}});
  r.set("Decay", 0.3);
  r.set("Mix", 1.0);
  const uint32_t frames = static_cast<uint32_t>(8.5 * kRate);
  const dyn::SleepRun a = dyn::sleepRender(r.store.current(), frames, true), b = dyn::sleepRender(r.store.current(), frames, false);
  REQUIRE(a.out[0].size() == b.out[0].size());
  CHECK(a.out[0] == b.out[0]);
  CHECK(a.out[1] == b.out[1]);
  const size_t second = static_cast<size_t>(8.0 * kRate);
  size_t last = 0;  // the last sample of the first note's tail that is not exactly 0
  for (size_t i = 0; i < second; ++i)
    if (a.out[0][i] != 0.0f || a.out[1][i] != 0.0f) last = i;
  MESSAGE("Decay 0.3 s: the output is exactly 0 from " << static_cast<double>(last + 1) / kRate << " s on (the note ends at 0.125 s)");
  CHECK(peak(a.out[0], 0, static_cast<size_t>(0.5 * kRate)) > 1e-3);
  CHECK(last < static_cast<size_t>(4.0 * kRate));
  const size_t silentBlock = static_cast<size_t>(5.0 * kRate) / dyn::kBlock, secondBlock = second / dyn::kBlock;
  size_t awake = 0;
  for (size_t k = silentBlock; k < secondBlock; ++k) awake += a.idle[k] ? 0u : 1u;
  CHECK(awake == 0);
  CHECK(peak(a.out[0], second) > 1e-3);  // the second note sounds
}

TEST_CASE("reverb: the JIT plays the interpreter's samples") {
  for (const ReverbPreset preset : {ReverbPreset::Hall, ReverbPreset::Plate}) {
    Song s(Source::Impulse, preset);
    const Rendered a = render(s, 0.6), b = render(s, 0.6, true, 256);
    REQUIRE(a.L.size() <= b.L.size());
    const double p = peak(a.L);
    REQUIRE(p > 1e-3);
    double worst = 0.0;
    for (size_t i = 0; i < a.L.size(); ++i)
      worst = std::max({worst, static_cast<double>(std::fabs(a.L[i] - b.L[i])), static_cast<double>(std::fabs(a.R[i] - b.R[i]))});
    MESSAGE(nameOf(preset) << ": interpreter (64-frame blocks) − JIT (256), worst " << worst / p << " of the peak");
    CHECK(worst < 1e-3 * p);
  }
}

// FD.8: a preset or N chosen again. The chip rebuilds the inside with fresh block ids (other names, other state keys:
// another unit to the project compiler), but the schedule's content is the one compiled before, and the JIT's cache
// is keyed by that: no second LLVM compile (in the app the same through the process compiler's memory and disk cache).
TEST_CASE("reverb: a preset or lane count chosen again is a JIT cache hit, another one a compile") {
  Song s(Source::Impulse, ReverbPreset::Hall);
  auto made = jit::Compiler::create({});
  REQUIRE_MESSAGE(made.ok(), (made.ok() ? std::string() : made.error().message));
  jit::Compiler& jc = **made;
  std::vector<std::unique_ptr<engine::ProgramImage>> keep;  // (a live image shares its code: the memory cache)
  // Compiles every unit of the project; the number of them LLVM compiled.
  auto compiled = [&] {
    LowerOptions lo;
    lo.library = &playback_fixture::unitsLibrary().library();
    lo.devices = &playback_fixture::unitsLibrary();
    lo.slotOf = [](TrackId) { return 0u; };
    lo.clipSlotOf = lo.slotOf;
    auto low = lower(*s.store.current(), lo);
    REQUIRE_MESSAGE(low.ok(), (low.ok() ? std::string() : low.error().message));
    engine::ProjectCompileOptions po;
    po.maxBlockFrames = 64;
    engine::ProjectCompiler pc(po);
    auto b = pc.build(low->graph);
    REQUIRE_MESSAGE(b.ok(), (b.ok() ? std::string() : b.error().message));
    uint32_t n = 0;
    for (uint32_t u = 0; u < pc.numUnits(); ++u) {
      jit::CompileOptions jo;
      jo.maxBlockFrames = 64;
      jo.maxVoiceGroups = pc.imageVoiceGroups(u);
      jit::CompileStats js;
      auto img = jc.compile(*pc.unit(u).schedule, jo, &js);
      REQUIRE_MESSAGE(img.ok(), (img.ok() ? std::string() : img.error().message));
      keep.push_back(std::move(img.value()));
      n += js.source == jit::CompileStats::Source::Compiled ? 1u : 0u;
    }
    return n;
  };
  auto set = [&](ReverbPreset p, uint32_t lanes) {
    ops::ReverbChange c;
    c.preset = p;
    c.lanes = lanes;
    auto e = ops::setReverb(*s.store.current(), s.store.ids(), s.reverb, c);
    REQUIRE_MESSAGE(e.ok(), (e.ok() ? std::string() : e.error().message));
    REQUIRE(s.store.dispatch(e->command).ok());
  };
  CHECK(compiled() >= 1);
  // The inside as the chip builds it (the six knobs kept, everything else fresh: the kept knobs' ids are older than
  // the rest, in a freshly inserted Reverb they are not — the lowering follows the ids, so that one schedule orders
  // its ops differently and is compiled on its own: Q?-FD.8-c).
  set(ReverbPreset::Hall, 8);
  const uint32_t rebuilt = compiled();
  MESSAGE("the freshly inserted Hall rebuilt by the chip: " << rebuilt << " unit(s) compiled again");
  CHECK(rebuilt <= 1);
  set(ReverbPreset::Plate, 8);
  CHECK(compiled() == 1);  // the Reverb's unit; the others are the ones compiled before
  set(ReverbPreset::Hall, 8);
  CHECK(compiled() == 0);
  set(ReverbPreset::Hall, 16);
  CHECK(compiled() == 1);
  set(ReverbPreset::Hall, 8);
  CHECK(compiled() == 0);
  set(ReverbPreset::Plate, 8);
  CHECK(compiled() == 0);
}

TEST_CASE("reverb: 60 s of full-scale noise at the longest Decay stays finite and below the Guard's bound" * doctest::test_suite("slow")) {
  // The track's gain on a full-scale signal (the pan law), measured on the same noise without the Reverb.
  Song plain(Source::Noise, ReverbPreset::Hall, 8, false);
  const double unit = peak(render(plain, 0.5).L);
  REQUIRE(unit > 0.5);
  for (const ReverbPreset preset : kPresets) {
    Song s(Source::Noise, preset);
    s.set(s.roles.decay, kReverbDecayMax);
    const Rendered r = render(s, 60.0);
    for (const float v : r.L) REQUIRE(std::isfinite(v));
    for (const float v : r.R) REQUIRE(std::isfinite(v));
    // A lane is the input (× kReverbInputGain, at most 0.25 a lane here) plus the guarded feedback (below kSoftClipBound
    // × the decay gain); an ear is 4 lanes × Merge's 1 / 2, × the wet gain.
    const double bound = (kReverbInputGain + kSoftClipBound) * 4.0 * 0.5 * kReverbWetGain * unit;
    const double p = std::max(peak(r.L), peak(r.R)), late = std::max(peak(r.L, r.L.size() - 48000), peak(r.R, r.R.size() - 48000));
    MESSAGE(nameOf(preset) << ": peak " << p / unit << " × full scale over 60 s (bound " << bound / unit << "), last second " << late / unit);
    CHECK(p < bound);
    CHECK(late > 0.1 * unit);  // still sounding
  }
}
