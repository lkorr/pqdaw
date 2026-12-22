// FD.4 (docs/plans/FD.md "FD.4"): the MATRIX through the link (the interpreter; every block inside RtScope: no allocation
// on the audio thread — the stage delays' rings are allocated off-thread with the unit's state):
//   - the matrix itself, measured entry by entry (lane j's impulse in its own time slot, lane i's output in its own
//     sub-slot): the identity at Mix 0, a Hadamard matrix at Mix 1 (every entry ± 1 / √N, rows orthogonal), the rotation
//     butterflies' reference (matrixMixReference) at Mix 0.3 — N = 2, 4, 8, 16
//   - energy: N independent noise bursts in, Σ out² = Σ in² — sample by sample with one stage, over the whole response
//     with 2 … 4 stages (the stage delays) — at Mix 0, 0.3, 1 and with Mix swept 0 … 1 at audio rate
//     (a 997 Hz ramp), N = 2 … 16
//   - Mix 0 (one stage) passes a lane cable bit for bit, the Guard on or off (signals inside ±1)
//   - the loop Lanes → Delay Tap (per-lane times) → Matrix → VCA g → back: with g = 1 and the Guard off the circulating
//     energy stays constant (5 s here; 60 s in the slow suite), with g < 1 it decays, with g = 1.5 it grows without the
//     Guard and stays below 2 per lane with it
//   - the Math op Soft Clip: a signal inside ±1 bit for bit, a hot one bounded by 2
//   - a cable of another width into the Matrix is cut at its input with the lane refusal's words
#include <doctest/doctest.h>

#include <algorithm>
#include <bit>
#include <cmath>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "playback_fixture.h"
#include "pq/app/project_link.h"
#include "pq/core/denormal_guard.h"
#include "pq/core/rt_scope.h"
#include "pq/document/edit_devices.h"
#include "pq/document/edit_tracks.h"
#include "pq/document/modules.h"
#include "pq/document/modules_effects.h"
#include "pq/document/modules_lanes.h"
#include "pq/document/modules_math.h"
#include "pq/document/lanes.h"
#include "pq/document/store.h"
#include "pq/dsp/curve.h"

using namespace pq;
using namespace pq::doc;

namespace {

constexpr double kRate = 48000.0;
constexpr size_t kStart = 4096;  // where the impulse / the burst's peak is

struct Circuit {
  IdSource& ids;
  BlockSet set;
  DeviceId group;
  explicit Circuit(IdSource& i) : ids(i) {
    group = ids.device();
    auto g = std::make_shared<Device>(*makeGroup(group));
    g->name = "case";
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
  WireId wire(DeviceId from, std::string_view port, DeviceId to, std::string_view param, WireLaw law = WireLaw::Raw) {
    Wire w;
    w.id = ids.wire();
    w.from = from;
    w.port = std::string(port);
    w.to = to;
    w.param = std::string(param);
    w.law = law;
    w.amount = 1.0;
    set.wires.push_back(std::move(w));
    return set.wires.back().id;
  }
  // MD.1 (the Units law is gone): `from`.`port` added to what value block `value` gives, after its curve — a Raw cable
  // into every input its output feeds.
  void addAfter(DeviceId from, std::string_view port, DeviceId value) {
    std::vector<std::pair<DeviceId, std::string>> readers;
    for (const Wire& w : set.wires)
      if (w.from == value && w.port == kValueOutput) readers.emplace_back(w.to, w.param);
    REQUIRE(!readers.empty());
    for (const auto& [to, param] : readers) wire(from, port, to, param);
  }
  // op(a, b) of two block outputs "out".
  DeviceId op2(const char* name, DeviceId a, DeviceId b, std::string_view portA = "out", std::string_view portB = "out") {
    const DeviceId o = atom(name);
    wire(a, portA, o, "a");
    wire(b, portB, o, "b");
    return o;
  }
  void take(BlockSet s) {
    for (DevicePtr& d : s.devices) set.devices.push_back(std::move(d));
    for (Wire& w : s.wires) set.wires.push_back(std::move(w));
  }
  // A slow phase n / 2^26 (exact in float for the first 2^24 samples): hz = 64 · 48000 / 2^32 gives an increment of 64.
  DeviceId clock() {
    const DeviceId ph = atom("phasor");
    wire(konst(64.0 * 48000.0 / 4294967296.0), kValueOutput, ph, "hz");
    return ph;
  }
  // 1 − min(|phase − start| · 2^26 / half, 1): a triangle of `half` samples either side of kStart (half 1: an impulse).
  DeviceId window(DeviceId clk, double half) {
    const DeviceId off = op2("sub", clk, konst(static_cast<double>(kStart) / 67108864.0), "out", kValueOutput);
    const DeviceId mag = atom("abs");
    wire(off, "out", mag, "x");
    const DeviceId scaled = op2("mul", mag, konst(67108864.0 / half), "out", kValueOutput);
    const DeviceId lim = op2("min", scaled, konst(1.0), "out", kValueOutput);
    return op2("sub", konst(1.0), lim, kValueOutput, "out");
  }
  DeviceId noise(uint32_t seed) {
    const DeviceId n = atom("noise");
    setting(n, "seed", static_cast<double>(seed));
    return n;
  }
  LaneModuleRoles lanes(LaneModule kind, uint32_t n, DeviceId in = {}, std::string_view port = "out") {
    LaneModuleOptions o;
    o.inGroup = group;
    o.lanes = n;
    LaneModuleRoles r;
    take(laneModuleBlocks(ids, kind, o, &r));
    if (in.valid()) wire(in, port, r.group, kMainPort);
    return r;
  }
  // A lane cable of the constants `values`: the Pack group.
  DeviceId laneValues(const std::vector<double>& values) {
    const LaneModuleRoles p = lanes(LaneModule::Pack, static_cast<uint32_t>(values.size()));
    for (size_t i = 0; i < values.size(); ++i) wire(konst(values[i]), kValueOutput, p.lane[i], "x");
    return p.group;
  }
  // N independent noise bursts (a triangle window of `half` samples either side of kStart) as a lane cable.
  DeviceId bursts(uint32_t n, double half, uint32_t seed0 = 1) {
    const DeviceId win = window(clock(), half);
    const LaneModuleRoles p = lanes(LaneModule::Pack, n);
    for (uint32_t i = 0; i < n; ++i) wire(op2("mul", noise(seed0 + i), win), "out", p.lane[i], "x");
    return p.group;
  }
  // A Delay Tap whose time is the lane cable `seconds` (its knob at 0).
  DelayTapRoles delayTap(DeviceId in, std::string_view port, DeviceId seconds) {
    DelayTapOptions o;
    o.inGroup = group;
    o.time = 0.0;
    DelayTapRoles r;
    take(delayTapBlocks(ids, o, &r));
    if (in.valid()) wire(in, port, r.group, kMainPort);
    addAfter(seconds, kMainPort, r.time);
    return r;
  }
  MatrixRoles matrix(uint32_t n, uint32_t stages, double mix, bool guard, DeviceId in, std::string_view port = kMainPort) {
    MatrixOptions o;
    o.inGroup = group;
    o.lanes = n;
    o.stages = stages;
    o.mix = mix;
    o.guard = guard;
    MatrixRoles r;
    take(matrixBlocks(ids, o, &r));
    if (in.valid()) wire(in, port, r.group, kMainPort);
    return r;
  }
  // Σ over the lanes of x² as a mono signal × 1 / √(N / 2): x · x on the lane cable, merged, L + R.
  DeviceId energy(DeviceId lanesFrom, std::string_view port, uint32_t n) {
    const DeviceId sq = atom("mul");
    wire(lanesFrom, port, sq, "a");
    wire(lanesFrom, port, sq, "b");
    const LaneModuleRoles m = lanes(LaneModule::Merge, n, sq, "out");
    const DeviceId l = atom("channel"), r = atom("channel");
    setting(r, "index", 1.0);
    wire(m.group, kMainPort, l, "x");
    wire(m.group, kMainPort, r, "x");
    return op2("add", l, r);
  }
  // max over the lanes of |x| as a mono signal.
  DeviceId peakOf(DeviceId lanesFrom, std::string_view port, uint32_t n) {
    const LaneModuleRoles u = lanes(LaneModule::Unpack, n);
    wire(lanesFrom, port, u.group, kMainPort);
    DeviceId best;
    for (uint32_t i = 0; i < n; ++i) {
      const DeviceId a = atom("abs");
      wire(u.lane[i], "out", a, "x");
      best = i == 0 ? a : op2("max", best, a);
    }
    return best;
  }
  // (a, b) as the case's stereo output.
  void outPair(DeviceId a, DeviceId b) {
    const DeviceId p = atom("pack");
    wire(a, "out", p, "in0");
    wire(b, "out", p, "in1");
    wire(p, "out", group, kGroupOutPort);
  }
  WireId out(DeviceId from, std::string_view port) { return wire(from, port, group, kGroupOutPort); }
};

struct Song {
  DocumentStore store;
  TrackId track;
  DeviceId group;
  std::vector<DeviceId> pasted, source;
  std::vector<std::pair<WireId, WireId>> wires;
  Song() {
    store.setDeviceLibrary(&playback_fixture::unitsLibrary());
    auto t = ops::createTrack(*store.current(), store.ids(), TrackKind::Audio, {}, "Audio");
    REQUIRE(t.ok());
    REQUIRE(store.dispatch(t->command).ok());
    track = t->tracks.at(0);
  }
  void place(const BlockSet& set) {
    std::vector<WireId> before;
    for (const Wire& w : wiresOf(*store.current())) before.push_back(w.id);
    auto e = ops::pasteBlocks(*store.current(), store.ids(), track, set);
    REQUIRE_MESSAGE(e.ok(), (e.ok() ? std::string() : e.error().message));
    const Status st = store.dispatch(e->command);
    REQUIRE_MESSAGE(st.ok(), (st.ok() ? std::string() : st.error().message));
    group = e->devices.at(0);
    pasted = e->devices;
    for (const DevicePtr& d : set.devices) source.push_back(d->id);
    std::vector<WireId> now, was;
    for (const Wire& w : wiresOf(*store.current()))
      if (std::find(before.begin(), before.end(), w.id) == before.end()) now.push_back(w.id);
    REQUIRE(now.size() == set.wires.size());
    for (const Wire& w : set.wires) was.push_back(w.id);
    std::sort(was.begin(), was.end());
    for (size_t i = 0; i < was.size(); ++i) wires.emplace_back(was[i], now[i]);
    auto p = ops::insertOnPath(*store.current(), store.ids(), group, 0);
    REQUIRE_MESSAGE(p.ok(), (p.ok() ? std::string() : p.error().message));
    REQUIRE(store.dispatch(p->command).ok());
  }
  WireId idOf(WireId was) const {
    for (const auto& [a, b] : wires)
      if (a == was) return b;
    FAIL("not a pasted wire");
    return {};
  }
};

struct Rendered {
  std::vector<float> L, R;
  std::string error;
  std::vector<std::string> cut;
};
Rendered render(Song& s, size_t samples, std::vector<WireId> ask = {}, uint32_t block = 64, bool jit = false) {
  app::LinkConfig c;
  c.compileThread = false;
  c.sleepAfterMs = 0.0f;
  c.jit = jit;
  c.idleUnits = false;
  c.sampleRate = kRate;
  auto l = app::ProjectLink::create(c, s.store.current());
  REQUIRE_MESSAGE(l.ok(), (l.ok() ? std::string() : l.error().message));
  std::unique_ptr<app::ProjectLink> link = std::move(*l);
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
  out.error = link->lastError();
  for (const WireId w : ask) out.cut.push_back(link->wireError(w));
  return out;
}

double sum(const std::vector<float>& x, size_t from = 0, size_t to = SIZE_MAX) {
  double s = 0.0;
  for (size_t i = from; i < std::min(to, x.size()); ++i) s += x[i];
  return s;
}
double peak(const std::vector<float>& x, size_t from = 0) {
  double m = 0.0;
  for (size_t i = from; i < x.size(); ++i) m = std::max(m, static_cast<double>(std::fabs(x[i])));
  return m;
}

// The track's gain on a centred signal (the pan law) and where an undelayed impulse lands: measured.
struct Base {
  size_t index = 0;
  double gain = 1.0;
};
const Base& base() {
  static const Base b = [] {
    Song s;
    IdSource ids;
    Circuit c(ids);
    c.out(c.window(c.clock(), 1.0), "out");
    s.place(c.set);
    const Rendered r = render(s, kStart + 512);
    REQUIRE(r.error.empty());
    Base out;
    for (size_t i = 0; i < r.L.size(); ++i)
      if (r.L[i] > 0.5f) {
        out.index = i;
        out.gain = r.L[i];
        return out;
      }
    FAIL("no impulse");
    return out;
  }();
  return b;
}

// A whole number of samples n ≥ `from` whose time in seconds, as the engine computes it (the float of n / sr, times
// the float sample rate), is exactly n samples: the Delay Tap then reads one sample, no interpolation, no loss.
double wholeSample(double from) {
  for (double n = std::ceil(from);; n += 1.0) {
    const float seconds = static_cast<float>(n / kRate);
    if (static_cast<double>(seconds * static_cast<float>(kRate)) == n) return n;
  }
}

// The matrix as played: m[i · n + j] = lane i's output for a unit impulse on lane j. Lane j's impulse comes in its
// own time slot (a Delay Tap with per-lane times before the Matrix), lane i's output in its own sub-slot (one after
// it), so one render holds every entry. Two lanes are a stereo cable, which gives a control its first channel only
// (lower.h "Lane cables"): there, an impulse on one lane per render, read off the two ears.
std::vector<double> measureMatrix(uint32_t n, double mix) {
  std::vector<double> m(static_cast<size_t>(n) * n);
  if (n == 2) {
    for (uint32_t j = 0; j < 2; ++j) {
      Song s;
      IdSource ids;
      Circuit c(ids);
      const LaneModuleRoles in = c.lanes(LaneModule::Pack, 2);
      c.wire(c.window(c.clock(), 1.0), "out", in.lane[j], "x");
      const MatrixRoles mx = c.matrix(2, 1, mix, false, in.group);
      c.out(mx.group, kMainPort);
      s.place(c.set);
      const Rendered r = render(s, base().index + 256);
      REQUIRE_MESSAGE(r.error.empty(), r.error);
      m[0 * 2 + j] = r.L[base().index] / base().gain;
      m[1 * 2 + j] = r.R[base().index] / base().gain;
    }
    return m;
  }
  constexpr double kSub = 16.0;  // samples between two outputs' sub-slots
  const double slot = kSub * (n + 1);
  std::vector<double> inSec, outSec;
  for (uint32_t i = 0; i < n; ++i) {
    inSec.push_back(slot * (i + 1) / kRate);
    outSec.push_back(kSub * (i + 1) / kRate);
  }
  Song s;
  IdSource ids;
  Circuit c(ids);
  const LaneModuleRoles fan = c.lanes(LaneModule::Lanes, n, c.window(c.clock(), 1.0));
  const DelayTapRoles first = c.delayTap(fan.group, kMainPort, c.laneValues(inSec));
  const MatrixRoles mx = c.matrix(n, 1, mix, false, first.group);
  const DelayTapRoles second = c.delayTap(mx.group, kMainPort, c.laneValues(outSec));
  const LaneModuleRoles merge = c.lanes(LaneModule::Merge, n, second.group, kMainPort);
  c.out(merge.group, kMainPort);
  s.place(c.set);
  const Rendered r = render(s, base().index + static_cast<size_t>(slot * (n + 2)) + 256);
  REQUIRE_MESSAGE(r.error.empty(), r.error);
  const double g = base().gain * laneMergeGain(n);
  for (uint32_t i = 0; i < n; ++i)
    for (uint32_t j = 0; j < n; ++j) {
      const size_t at = base().index + static_cast<size_t>(slot * (j + 1) + kSub * (i + 1));
      const LaneEar ear = laneEar(n, i);  // (BR22.E: an odd N's middle lane: on both ears × 1 / √2)
      m[static_cast<size_t>(i) * n + j] = static_cast<double>((ear == LaneEar::Right ? r.R : r.L)[at]) / (ear == LaneEar::Both ? g * std::sqrt(0.5) : g);
    }
  return m;
}

// Mix: a knob position, or (swept) 0 with a 997 Hz ramp 0 … 1 wired into it.
struct MixSetting {
  double mix = 1.0;
  bool swept = false;
};

// Σ in² and Σ out² (sample by sample: L the input's, R the output's) of N noise bursts through a Matrix.
Rendered energies(uint32_t n, uint32_t stages, MixSetting mix, size_t samples) {
  Song s;
  IdSource ids;
  Circuit c(ids);
  const DeviceId in = c.bursts(n, 600.0);
  const MatrixRoles mx = c.matrix(n, stages, mix.swept ? 0.0 : mix.mix, false, in);
  if (mix.swept) {
    const DeviceId ramp = c.atom("phasor");
    c.wire(c.konst(997.0), kValueOutput, ramp, "hz");
    c.addAfter(ramp, "out", mx.mix);
  }
  c.outPair(c.energy(in, kMainPort, n), c.energy(mx.group, kMainPort, n));
  s.place(c.set);
  Rendered r = render(s, samples);
  REQUIRE_MESSAGE(r.error.empty(), r.error);
  return r;
}

// The loop: a noise burst → Lanes N → Delay Tap (per-lane whole-sample times) → Matrix → VCA g → back into the tap.
// L: Σ over the lanes of the Matrix's output², R: the largest |lane| of it.
Rendered loop(uint32_t n, uint32_t stages, double g, bool guard, double seconds, double level = 0.5) {
  Song s;
  IdSource ids;
  Circuit c(ids);
  const DeviceId burst = c.op2("mul", c.op2("mul", c.noise(7), c.window(c.clock(), 2000.0)), c.konst(level), "out", kValueOutput);
  const LaneModuleRoles fan = c.lanes(LaneModule::Lanes, n, burst);
  std::vector<double> times;
  for (uint32_t i = 0; i < n; ++i) times.push_back(wholeSample(331.0 + 97.0 * i + 13.0 * (i % 3)) / kRate);  // 7 … 37 ms
  const DelayTapRoles tap = c.delayTap(fan.group, kMainPort, c.laneValues(times));
  const MatrixRoles mx = c.matrix(n, stages, 1.0, guard, tap.group);
  VcaOptions vo;
  vo.inGroup = c.group;
  vo.value = dsp::curvePosition(vcaCurve(), g, 0.7);
  VcaRoles vca;
  c.take(vcaBlocks(ids, vo, &vca));
  c.wire(mx.group, kMainPort, vca.group, kMainPort);
  c.wire(vca.group, kMainPort, tap.group, kMainPort);  // back
  c.outPair(c.energy(mx.group, kMainPort, n), c.peakOf(mx.group, kMainPort, n));
  s.place(c.set);
  Rendered r = render(s, static_cast<size_t>(seconds * kRate), {}, 256);
  REQUIRE_MESSAGE(r.error.empty(), r.error);
  return r;
}

constexpr size_t kSecond = 48000;

}  // namespace

// BR22.E: the powers of two and, between them, odd and even counts that are none.
constexpr uint32_t kCounts[] = {2, 3, 4, 5, 6, 8, 11, 16};

TEST_CASE("matrix: measured entry by entry — the identity at Mix 0, Hadamard at Mix 1, the butterflies' reference at 0.3") {
  for (const uint32_t n : kCounts) {
    CAPTURE(n);
    for (const double mix : {0.0, 0.3, 1.0}) {
      CAPTURE(mix);
      const std::vector<double> m = measureMatrix(n, mix), ref = matrixMixReference(n, mix);
      double worst = 0.0;
      for (size_t k = 0; k < m.size(); ++k) worst = std::max(worst, std::fabs(m[k] - ref[k]));
      CHECK(worst < 2e-3);  // (the taps' cubic read at a time a hair off a whole sample)
      if (mix == 1.0) {
        // Hadamard up to signs: every entry ± 1 / √N, the rows orthogonal.
        if (std::has_single_bit(n))
          for (const double v : m) CHECK(std::fabs(v) == doctest::Approx(1.0 / std::sqrt(static_cast<double>(n))).epsilon(5e-3));
        for (uint32_t i = 0; i < n; ++i)
          for (uint32_t j = 0; j < n; ++j) {
            double dot = 0.0;
            for (uint32_t k = 0; k < n; ++k) dot += m[i * n + k] * m[j * n + k];
            CHECK(dot == doctest::Approx(i == j ? 1.0 : 0.0).epsilon(1e-2).scale(1.0));
          }
      }
      if (mix == 0.0)
        for (uint32_t i = 0; i < n; ++i)
          for (uint32_t j = 0; j < n; ++j) CHECK(m[i * n + j] == doctest::Approx(i == j ? 1.0 : 0.0).epsilon(2e-3).scale(1.0));
    }
  }
}

namespace {

// ‖out‖² = ‖in‖² for every stage count and Mix setting of an N-lane Matrix.
void checkEnergy(uint32_t n) {
  const MixSetting mixes[] = {{0.0, false}, {0.3, false}, {1.0, false}, {0.0, true}};
  for (uint32_t stages = 1; stages <= kMaxMatrixStages; ++stages)
    for (const MixSetting& mix : mixes) {
      CAPTURE(n);
      CAPTURE(stages);
      CAPTURE(mix.mix);
      CAPTURE(mix.swept);
      // The burst ends at kStart + 600; the stage delays are at most 8 ms · (1 + 2 + 4) = 2688 samples plus
      // (lane cell + 1) samples a stage (FD.6: whole-sample reads, no tail).
      const Rendered r = energies(n, stages, mix, kStart + 600 + 2688 + 1024);
      const double in = sum(r.L), out = sum(r.R);
      REQUIRE(in > 1.0);
      CHECK(out == doctest::Approx(in).epsilon(2e-5));
      if (stages == 1) {
        // No memory: equal sample by sample.
        double worst = 0.0;
        for (size_t i = 0; i < r.L.size(); ++i) worst = std::max(worst, std::fabs(static_cast<double>(r.R[i]) - r.L[i]));
        CHECK(worst < 2e-5 * peak(r.L));
      } else {
        // The delays moved it: not the input's envelope sample by sample (the check above is not vacuous).
        double moved = 0.0;
        for (size_t i = 0; i < r.L.size(); ++i) moved = std::max(moved, std::fabs(static_cast<double>(r.R[i]) - r.L[i]));
        CHECK(moved > 1e-2 * peak(r.L));
        CHECK(sum(r.R, r.R.size() - 256) < 1e-9 * out);  // rung out
      }
    }
}

}  // namespace

TEST_CASE("matrix: energy out = energy in at Mix 0, 0.3, 1 and with Mix swept at audio rate, every stage count — 2 and 8 lanes") {
  checkEnergy(2);
  checkEnergy(8);
}

TEST_CASE("matrix: energy out = energy in at every Mix and stage count — 4 and 16 lanes" * doctest::test_suite("slow")) {
  checkEnergy(4);
  checkEnergy(16);
}

TEST_CASE("matrix: Mix 0 passes a lane cable bit for bit, the Guard on or off") {
  auto run = [](int matrix) {  // 0: none, 1: Guard off, 2: Guard on
    Song s;
    IdSource ids;
    Circuit c(ids);
    const DeviceId in = c.bursts(8, 600.0);
    DeviceId from = in;
    if (matrix != 0) from = c.matrix(8, 1, 0.0, matrix == 2, in).group;
    const LaneModuleRoles merge = c.lanes(LaneModule::Merge, 8, from, kMainPort);
    c.out(merge.group, kMainPort);
    s.place(c.set);
    Rendered r = render(s, kStart + 1024);
    REQUIRE_MESSAGE(r.error.empty(), r.error);
    return r;
  };
  const Rendered plain = run(0), off = run(1), on = run(2);
  REQUIRE(peak(plain.L) > 0.1);
  CHECK(off.L == plain.L);
  CHECK(off.R == plain.R);
  CHECK(on.L == plain.L);
  CHECK(on.R == plain.R);
}

TEST_CASE("matrix loop: Lanes → Delay Tap → Matrix → VCA → back — lossless at gain 1, decays below, the Guard bounds a gain above") {
  const double g0 = base().gain;
  for (const uint32_t stages : {1u, 2u}) {
    CAPTURE(stages);
    // Gain 1, Guard off: the energy that circulates after the burst stays what it is.
    const Rendered unity = loop(8, stages, 1.0, false, 3.0);
    const double early = sum(unity.L, kSecond, 2 * kSecond), late = sum(unity.L, 2 * kSecond, 3 * kSecond);
    REQUIRE(early > 1.0);
    CHECK(late == doctest::Approx(early).epsilon(0.01));
  }
  // Gain 0.9: gone (0.81 per pass, a pass at most 37 ms).
  const Rendered lossy = loop(8, 1, 0.9, false, 3.0);
  CHECK(sum(lossy.L, 2 * kSecond, 3 * kSecond) < 1e-6 * sum(lossy.L, 0, kSecond));
  // Gain 1.5: without the Guard it runs away; with it no lane ever passes 2, and the loop keeps sounding.
  const Rendered wild = loop(8, 1, 1.5, false, 0.6);
  CHECK(peak(wild.R) / g0 > 100.0);
  const Rendered held = loop(8, 1, 1.5, true, 3.0);
  CHECK(peak(held.R) / g0 < kSoftClipBound);
  CHECK(peak(held.R, 2 * kSecond) / g0 > 0.5);
  for (const float v : held.L) REQUIRE(std::isfinite(v));
}

TEST_CASE("matrix loop: the energy is constant over 60 s at gain 1 (8 and 16 lanes, one and two stages); the Guard holds "
          "a gain of 1.5 for 60 s" * doctest::test_suite("slow")) {
  for (const uint32_t n : {8u, 16u}) {
    CAPTURE(n);
    const Rendered r = loop(n, 1, 1.0, false, 60.0);
    const double early = sum(r.L, kSecond, 2 * kSecond);
    REQUIRE(early > 1.0);
    for (size_t at = 2; at < 60; ++at) {
      CAPTURE(at);
      CHECK(sum(r.L, at * kSecond, (at + 1) * kSecond) == doctest::Approx(early).epsilon(0.01));
    }
  }
  // Two stages: the whole-sample stage delays in the loop lose nothing either.
  {
    const Rendered r = loop(8, 2, 1.0, false, 60.0);
    const double early = sum(r.L, kSecond, 2 * kSecond);
    CHECK(sum(r.L, 59 * kSecond, 60 * kSecond) == doctest::Approx(early).epsilon(0.01));
    MESSAGE("two stages, 60 s at gain 1: energy of the last second / the second one = " << sum(r.L, 59 * kSecond, 60 * kSecond) / early);
  }
  for (const uint32_t stages : {1u, 3u}) {
    CAPTURE(stages);
    const Rendered held = loop(8, stages, 1.5, true, 60.0);
    CHECK(peak(held.R) / base().gain < kSoftClipBound);
    CHECK(peak(held.R, 59 * kSecond) / base().gain > 0.5);
  }
}

TEST_CASE("math: Soft Clip passes a signal inside ±1 bit for bit and keeps a hot one below 2") {
  auto run = [](bool clip, double gain) {
    Song s;
    IdSource ids;
    Circuit c(ids);
    DeviceId from = c.op2("mul", c.noise(3), c.konst(gain), "out", kValueOutput);
    std::string_view port = "out";
    if (clip) {
      MathOptions o;
      o.inGroup = c.group;
      o.equation = "softclip(A)";
      MathRoles r;
      c.take(mathBlocks(ids, o, &r));
      c.wire(from, "out", r.group, kMainPort);
      from = r.group;
      port = kMainPort;
    }
    c.out(from, port);
    s.place(c.set);
    Rendered r = render(s, 8192);
    REQUIRE_MESSAGE(r.error.empty(), r.error);
    return r;
  };
  const Rendered plain = run(false, 1.0), clipped = run(true, 1.0);
  REQUIRE(peak(plain.L) > 0.5 * base().gain);
  CHECK(clipped.L == plain.L);
  CHECK(clipped.R == plain.R);
  const Rendered hot = run(false, 50.0), held = run(true, 50.0);
  CHECK(peak(hot.L) / base().gain > 40.0);
  CHECK(peak(held.L) / base().gain < kSoftClipBound);
  CHECK(peak(held.L) / base().gain > 1.9);
  // Against the reference, sample by sample (past the track's fade-in at the start of playback: the mixer is after
  // the clip).
  const std::optional<MathExpr> softclip = parseMathExpr("softclip(A)");
  REQUIRE(softclip.has_value());
  double worst = 0.0;
  for (size_t i = kStart; i < hot.L.size(); ++i) {
    std::array<double, kMathLetters> v{};
    v[0] = hot.L[i] / base().gain;
    worst = std::max(worst, std::fabs(held.L[i] / base().gain - mathExprReference(*softclip, v, 0.0)));
  }
  CHECK(worst < 1e-5);
}

TEST_CASE("matrix: a cable of another width is cut at the Matrix's input, in the lane refusal's words") {
  Song s;
  IdSource ids;
  Circuit c(ids);
  const LaneModuleRoles fan = c.lanes(LaneModule::Lanes, 4, c.window(c.clock(), 1.0));
  MatrixOptions o;
  o.inGroup = c.group;
  o.lanes = 8;
  o.stages = 2;
  MatrixRoles mx;
  c.take(matrixBlocks(ids, o, &mx));
  const WireId in = c.wire(fan.group, kMainPort, mx.group, kMainPort);
  const LaneModuleRoles merge = c.lanes(LaneModule::Merge, 8, mx.group, kMainPort);
  c.out(merge.group, kMainPort);
  s.place(c.set);
  // The document's estimate binds the Matrix's own input (and its first Mix stage's) to 8 lanes.
  DeviceId placed;
  forEachDevice(*s.store.current(), [&](const Device& d, const Track&) {
    if (matrixInfo(*s.store.current(), d.id).has_value()) placed = d.id;
  });
  REQUIRE(placed.valid());
  CHECK(laneWidths(*s.store.current()).boundOf(placed) == 8);
  const Rendered r = render(s, 4096, {s.idOf(in)});
  CAPTURE(r.error);
  CHECK(r.error.empty());
  CHECK(r.cut.at(0) == "4 lanes into a module set to 8 lanes: set its lane count to 4");
}

namespace {

// L and R energies of a mono noise burst (broadcast to the lanes, as the bug report's synth) → Matrix (N, stages, mix,
// Smear 13 ms as in the report) → Merge.
struct Ears {
  double l = 0.0, r = 0.0;
  std::vector<float> L, R;
};
double sum2(const std::vector<float>& x) {
  double s = 0.0;
  for (const float v : x) s += static_cast<double>(v) * v;
  return s;
}
Ears monoThroughMatrix(uint32_t n, uint32_t stages, double mix) {
  Song s;
  IdSource ids;
  Circuit c(ids);
  const DeviceId burst = c.op2("mul", c.noise(5), c.window(c.clock(), 600.0));
  MatrixOptions o;
  o.inGroup = c.group;
  o.lanes = n;
  o.stages = stages;
  o.mix = mix;
  o.smearSeconds = 0.013;
  o.guard = false;
  MatrixRoles mx;
  c.take(matrixBlocks(ids, o, &mx));
  const WireId in = c.wire(burst, "out", mx.group, kMainPort);
  const LaneModuleRoles merge = c.lanes(LaneModule::Merge, n, mx.group, kMainPort);
  c.out(merge.group, kMainPort);
  s.place(c.set);
  const Rendered r = render(s, kStart + 600 + 4096, {s.idOf(in)});
  REQUIRE_MESSAGE(r.error.empty(), r.error);
  REQUIRE_MESSAGE(r.cut.at(0).empty(), r.cut.at(0));  // a mono signal broadcasts to the lanes
  Ears e;
  e.l = sum2(r.L), e.r = sum2(r.R);
  e.L = r.L, e.R = r.R;
  return e;
}

}  // namespace

// BR.N (bug report 2026-12-05 19-17-19: "when the number is set to anything other than 2 for matrix and merge, stages 1
// and 2 do absolutely nothing"): every butterfly turned the same way gathered equal lanes into the last one at Mix 1, so
// Stages 1 → Merge was hard right, and Stages 2 delayed that one lane only and Mix 2 → Merge cancelled it exactly (silent;
// at Mix 0.55 nearly so). Now (matrixButterflies) both ears sound at every N, Mix and stage count, and a second
// stage audibly smears what the first passes.
TEST_CASE("matrix: a mono signal through 2 … 16 lanes and Merge sounds on both ears at Stages 1 and 2, and Stages 2 smears it") {
  for (const uint32_t n : {2u, 4u, 8u, 16u}) {
    CAPTURE(n);
    const Ears dry = monoThroughMatrix(n, 1, 0.0);  // Mix 0: the identity
    REQUIRE(dry.l > 1.0);
    REQUIRE(dry.r == doctest::Approx(dry.l).epsilon(1e-6));
    for (const double mix : {0.55, 1.0}) {
      CAPTURE(mix);
      const Ears one = monoThroughMatrix(n, 1, mix), two = monoThroughMatrix(n, 2, mix);
      if (n > 2) {  // (2 lanes: one rotation, whose Mix 1 pans a mono signal to one side — as ever)
        CHECK(one.l > 0.24 * dry.l);  // (BR.T: 16 lanes at Mix 1 pass at −6 dB, a quarter of the energy; it was 0.25 ·)
        CHECK(one.r > 0.24 * dry.r);
      }
      if (mix == 1.0 && n > 2) {  // BR.T: Mix 1 → Merge is the pair × 1 (4 lanes), × 1 / √2 (8), × 1 / 2 (16)
        const double level = n == 4 ? 1.0 : n == 8 ? 0.5 : 0.25;
        CHECK(one.l == doctest::Approx(level * dry.l).epsilon(1e-4));
        CHECK(one.r == doctest::Approx(level * dry.r).epsilon(1e-4));
      }
      // (Smeared, the lanes no longer add up in phase at the Merge: an ear gets about one lane's energy, dry / (N / 2).)
      const double lane = dry.l / (static_cast<double>(n) / 2.0);
      CHECK(two.l > 0.25 * lane);
      CHECK(two.r > 0.25 * lane);
      // The second stage's delays moved it: not the first stage's output sample by sample.
      double moved = 0.0, top = 0.0;
      for (size_t i = 0; i < one.L.size(); ++i) {
        moved = std::max(moved, static_cast<double>(std::fabs(two.L[i] - one.L[i])));
        top = std::max(top, static_cast<double>(std::fabs(one.L[i])) + std::fabs(one.R[i]));
      }
      CHECK(moved > 0.1 * top);
    }
  }
}

namespace {

// BR.T: a STEREO burst (gains gl, gr on the two channels of one noise burst) → Lanes N → Matrix (stages, mix, Smear
// 13 ms) → Merge: the energy on each ear.
Ears stereoThroughMatrix(uint32_t n, uint32_t stages, double mix, double gl, double gr) {
  Song s;
  IdSource ids;
  Circuit c(ids);
  const DeviceId burst = c.op2("mul", c.noise(5), c.window(c.clock(), 600.0));
  const DeviceId pair = c.atom("pack");
  c.wire(c.op2("mul", burst, c.konst(gl), "out", kValueOutput), "out", pair, "in0");
  c.wire(c.op2("mul", burst, c.konst(gr), "out", kValueOutput), "out", pair, "in1");
  const LaneModuleRoles fan = c.lanes(LaneModule::Lanes, n, pair);
  MatrixOptions o;
  o.inGroup = c.group;
  o.lanes = n;
  o.stages = stages;
  o.mix = mix;
  o.smearSeconds = 0.013;
  o.guard = false;
  MatrixRoles mx;
  c.take(matrixBlocks(ids, o, &mx));
  const WireId in = c.wire(fan.group, kMainPort, mx.group, kMainPort);
  const LaneModuleRoles merge = c.lanes(LaneModule::Merge, n, mx.group, kMainPort);
  c.out(merge.group, kMainPort);
  s.place(c.set);
  const Rendered r = render(s, kStart + 600 + 8192, {s.idOf(in)});
  REQUIRE_MESSAGE(r.error.empty(), r.error);
  REQUIRE_MESSAGE(r.cut.at(0).empty(), r.cut.at(0));
  Ears e;
  e.l = sum2(r.L), e.r = sum2(r.R);
  return e;
}

// L only, R only, mid and side through N lanes at `mix`, Stages 1 … 3: nothing swaps sides, mid and side both sound.
void checkStereo(uint32_t n, double mix) {
  CAPTURE(n);
  CAPTURE(mix);
  const Ears dry = stereoThroughMatrix(n, 1, 0.0, 1.0, 0.0);  // Mix 0: L in, L out
  REQUIRE(dry.l > 1.0);
  REQUIRE(dry.r < 1e-9 * dry.l);
  const double lane = dry.l / (static_cast<double>(n) / 2.0);  // one lane's energy (an ear after the Delays: about that)
  for (uint32_t stages = 1; stages <= 3; ++stages) {
    CAPTURE(stages);
    const Ears left = stereoThroughMatrix(n, stages, mix, 1.0, 0.0), right = stereoThroughMatrix(n, stages, mix, 0.0, 1.0);
    const Ears mid = stereoThroughMatrix(n, stages, mix, 1.0, 1.0), side = stereoThroughMatrix(n, stages, mix, 1.0, -1.0);
    // L does not come out on the right alone (it did at 4 and 16 lanes, Stages 2), nor R on the left.
    CHECK(left.l > 0.3 * (left.l + left.r));
    CHECK(right.r > 0.3 * (right.l + right.r));
    CHECK(left.l + left.r > 0.2 * lane);
    CHECK(right.l + right.r > 0.2 * lane);
    if (stages == 1 && n > 2) {  // (2 lanes: one rotation, Mix 1 turns L into mid)
      CHECK(left.l > 2.0 * left.r);
      CHECK(right.r > 2.0 * right.l);
      CHECK(left.l > 0.2 * dry.l);  // ≥ −6 dB (16 lanes at Mix 1)
      CHECK(right.r > 0.2 * dry.l);
    }
    // Mid and side both pass (side was silent at 4 and 16 lanes, Stages 1 and 3) …
    const double floor = stages == 1 ? 0.2 * dry.l : 0.2 * lane;
    CHECK(mid.l + mid.r > 2.0 * floor);
    CHECK(side.l + side.r > 2.0 * floor);
    if (n > 2) {  // … on both ears (2 lanes at Mix 1: mid comes out on one ear, as ever)
      CHECK(mid.l > floor);
      CHECK(mid.r > floor);
      CHECK(side.l > floor);
      CHECK(side.r > floor);
    }
  }
}

}  // namespace

// BR.T (audit of BR.N): BR.N's pattern passed a mono signal but swapped L and R after Stages 2 at 4 and 16 lanes and
// dropped the side signal after Stages 1 and 3 there.
TEST_CASE("matrix: a stereo pair through 4 and 16 lanes at Mix 1 — L stays left, R right, mid and side both sound, Stages 1 … 3") {
  checkStereo(4, 1.0);
  checkStereo(16, 1.0);
}

TEST_CASE("matrix: a stereo pair through 2 … 16 lanes at Mix 1 and 0.55 — L stays left, R right, mid and side both sound" *
          doctest::test_suite("slow")) {
  checkStereo(2, 1.0);
  checkStereo(8, 1.0);
  for (const uint32_t n : {2u, 4u, 8u, 16u}) checkStereo(n, 0.55);
}
