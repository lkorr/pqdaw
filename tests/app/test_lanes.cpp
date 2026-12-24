// FD.2 (docs/plans/FD.md "FD.2"): LANE CABLES through the link (the interpreter; every block inside RtScope: no
// allocation on the audio thread — a width-8 path's N delay rings are allocated off-thread with the unit's state):
//   - Lanes 8 → a Delay Tap whose Time is driven by a lane cable of 8 times (Pack 8, a Units wire) → Merge 8: the eight
//     impulses land at their lanes' own samples, the even lanes on the left, the odd ones on the right, each × 1/√4
//   - a lane cable into a control in every wire mode (Raw on a linear curve, Raw on a curved one, Depth): the
//     control is per lane
//   - Unpack → Pack is the identity (bit for bit)
//   - a feedback loop on the lane cable (Lanes → Delay Tap → VCA × 0.5 → back) decays 1, 0.5, 0.25 per lane time
//   - VCA, EQ Band, EQ, Math and a Delay Tap on a lane cable are those modules per lane: Lanes 4 → … → Merge 4 of a
//     stereo signal is √2 × the stereo chain
//   - a switched-off block on a lane cable passes every lane
//   - a lane cable into the mixer, into a module that is stereo by nature (Utility), into a fixed-width native engine's
//     input (Noise) is merged there (BR25.A: tests/app/test_lane_merge.cpp); one into a Merge whose N is not the cable's is
//     CUT with a readable reason, and the rest of the project plays
//   - the Envelope (an engine that runs per channel) on a lane cable is an envelope per lane
//   - a stereo signal into a control still gives its left channel (the rule before lanes); the JIT renders the 8-lane
//     path as the interpreter does
// Each case is a group on an audio track (its blocks pasted as the node menu pastes them).
#include <doctest/doctest.h>

#include "lanes_fixture.h"
#include "pq/document/edit_tracks.h"
#include "pq/document/modules.h"
#include "pq/document/modules_effects.h"
#include "pq/document/modules_eq.h"
#include "pq/document/modules_lanes.h"
#include "pq/document/modules_math.h"

using namespace pq;
using namespace pq::doc;
using namespace lanes_fixture;

namespace {

// The per-lane delays of the cases: distinct whole numbers of samples.
const std::vector<double> kLaneSamples = {100.0, 230.0, 370.0, 480.0, 610.0, 750.0, 880.0, 990.0};
std::vector<double> laneSeconds() {
  std::vector<double> s;
  for (const double n : kLaneSamples) s.push_back(n / kRate);
  return s;
}

}  // namespace

TEST_CASE("lanes: 8 impulses through one Delay Tap with 8 per-lane times land at their lanes' samples after Merge") {
  const Base b0 = base();
  Song s;
  IdSource ids;
  Circuit c(ids);
  const LaneModuleRoles lanes = c.lanes(LaneModule::Lanes, 8, c.impulse());
  DelayTapRoles tap = c.delayTap(lanes.group, kMainPort, 0.0);
  const WireId times = c.addAfter(c.laneValues(laneSeconds()), kMainPort, tap.time);
  const LaneModuleRoles merge = c.lanes(LaneModule::Merge, 8, tap.group, kMainPort);
  c.out(merge.group, kMainPort);
  s.place(c.set);
  // The document's estimate: the lane cables are 8 wide, the merged one is not a lane cable.
  const LaneWidths lw = laneWidths(*s.store.current());
  CHECK(lw.of(s.idOf(times)) == 8);
  CHECK(lw.of(s.mixerLink()) == 0);
  const Rendered r = render(s, 90, {s.idOf(times), s.mixerLink()});
  CAPTURE(r.error);
  CAPTURE(r.cut[0]);
  CAPTURE(r.cut[1]);
  CHECK(r.error.empty());
  CHECK(r.cut[0].empty());
  CHECK(r.cut[1].empty());
  const double g = laneMergeGain(8) * b0.gain;  // 1/√4 per ear
  for (size_t i = 0; i < kLaneSamples.size(); ++i) {
    CAPTURE(i);
    const size_t at = b0.index + static_cast<size_t>(kLaneSamples[i]);
    const std::vector<float>& ear = i % 2 == 0 ? r.L : r.R;    // even lanes left, odd lanes right
    const std::vector<float>& other = i % 2 == 0 ? r.R : r.L;
    CHECK(ear[at] == doctest::Approx(g).epsilon(2e-3));
    CHECK(std::fabs(other[at]) < 2e-3);
  }
  // Nothing but the eight impulses (± the read's interpolation around a time that is not exactly a whole sample).
  double rest = 0.0;
  for (size_t n = 0; n < r.L.size(); ++n) {
    bool near = false;
    for (const double d : kLaneSamples) near = near || std::llabs(static_cast<long long>(n) - static_cast<long long>(b0.index + d)) <= 2;
    if (!near) rest = std::max({rest, static_cast<double>(std::fabs(r.L[n])), static_cast<double>(std::fabs(r.R[n]))});
  }
  CHECK(rest < 2e-3);
  // The JIT renders the lane path as the interpreter does.
  const Rendered j = render(s, 90, {}, true);
  CHECK(j.error.empty());
  double diff = 0.0;
  for (size_t n = 0; n < r.L.size(); ++n)
    diff = std::max({diff, std::fabs(static_cast<double>(j.L[n]) - r.L[n]), std::fabs(static_cast<double>(j.R[n]) - r.R[n])});
  MESSAGE("8 lanes, interpreter vs JIT: max |diff| = " << diff);
  CHECK(diff < 1e-6);
}

TEST_CASE("lanes: a lane cable into the mixer plays, merged (BR25.A; it was cut)") {
  const Base b0 = base();
  Song s;
  IdSource ids;
  Circuit c(ids);
  const LaneModuleRoles lanes = c.lanes(LaneModule::Lanes, 8, c.impulse());
  c.out(lanes.group, kMainPort);
  s.place(c.set);
  CHECK(laneWidths(*s.store.current()).of(s.mixerLink()) == 8);
  const Rendered r = render(s, 80, {s.mixerLink()});
  CHECK(r.error.empty());
  CHECK(r.cut[0].empty());
  const double g = 4.0 * laneMergeGain(8) * b0.gain;  // four lanes an ear, as a Merge
  CHECK(r.L[b0.index] == doctest::Approx(g).epsilon(1e-5));
  CHECK(r.R[b0.index] == doctest::Approx(g).epsilon(1e-5));
}

TEST_CASE("lanes: a lane cable into a control makes it per lane in every wire mode; a stereo cable still gives its left") {
  const Base b0 = base();
  const std::vector<double> u = {0.1, 0.2, 0.3, 0.4};
  const dsp::Curve lin = dsp::curvePreset(dsp::CurvePreset::Linear, 0.0, 10.0);
  const dsp::Curve bent = dsp::curvePreset(dsp::CurvePreset::Exp0, 0.0, 10.0, 3.0);
  struct Mode {
    const char* name;
    WireLaw law;
    double amount;
    const dsp::Curve* curve;
  };
  const Mode modes[] = {{"raw, linear curve", WireLaw::Raw, 1.0, &lin},
                        {"raw, bent curve", WireLaw::Raw, 1.0, &bent},
                        {"depth (bipolar, a ±1 source)", WireLaw::Depth, 0.5, &lin}};
  constexpr double kKnob = 0.2;
  for (const Mode& m : modes) {
    CAPTURE(m.name);
    auto want = [&](double x) {
      if (m.law == WireLaw::Depth) return dsp::evalCurve(*m.curve, kKnob + m.amount * x);
      return dsp::curveIsLinear(*m.curve) ? dsp::evalCurve(*m.curve, kKnob) + x : dsp::evalCurve(*m.curve, kKnob + x);
    };
    for (const bool lanes : {true, false}) {
      CAPTURE(lanes);
      Song s;
      IdSource ids;
      Circuit c(ids);
      const DeviceId v = c.value(*m.curve, kKnob, "gain"), mul = c.atom("mul");
      c.wire(v, kValueOutput, mul, "b");
      WireId drive;
      if (lanes) {  // 1 on four lanes × the per-lane control, merged
        c.wire(c.lanes(LaneModule::Lanes, 4, c.konst(1.0), kValueOutput).group, kMainPort, mul, "a");
        drive = c.wire(c.laneValues(u), "y", v, kValueParam, m.law, m.amount);  // (a Depth wire names its port)
        c.out(c.lanes(LaneModule::Merge, 4, mul).group, kMainPort);
      } else {  // a stereo cable (0.3, 0.9) into the control: its left (the rule before lanes), on a mono 1
        c.wire(c.konst(1.0), kValueOutput, mul, "a");
        const DeviceId st = c.atom("pack");
        c.wire(c.konst(0.3), kValueOutput, st, "in0");
        c.wire(c.konst(0.9), kValueOutput, st, "in1");
        drive = c.wire(st, "out", v, kValueParam, m.law, m.amount);
        c.out(mul, "out");
      }
      s.place(c.set);
      CHECK((laneWidths(*s.store.current()).of(s.idOf(drive)) == 4) == lanes);
      const Rendered r = render(s, 70, {s.idOf(drive)});
      CAPTURE(r.error);
      CAPTURE(r.cut[0]);
      CHECK(r.error.empty());
      CHECK(r.cut[0].empty());
      const size_t at = 4200;  // settled (param smoothing, the fade-in of the first image)
      if (lanes) {
        const double g = laneMergeGain(4) * b0.gain;
        CHECK(r.L[at] == doctest::Approx(g * (want(u[0]) + want(u[2]))).epsilon(1e-4));
        CHECK(r.R[at] == doctest::Approx(g * (want(u[1]) + want(u[3]))).epsilon(1e-4));
      } else {
        CHECK(r.L[at] == doctest::Approx(b0.gain * want(0.3)).epsilon(1e-4));
        CHECK(r.R[at] == doctest::Approx(b0.gain * want(0.3)).epsilon(1e-4));
      }
    }
  }
}

TEST_CASE("lanes: Unpack -> Pack is the identity, bit for bit") {
  Rendered got[2];
  for (const bool round : {false, true}) {
    Song s;
    IdSource ids;
    Circuit c(ids);
    const LaneModuleRoles lanes = c.lanes(LaneModule::Lanes, 8, c.impulse());
    DelayTapRoles tap = c.delayTap(lanes.group, kMainPort, 0.0);
    c.addAfter(c.laneValues(laneSeconds()), kMainPort, tap.time);
    DeviceId last = tap.group;
    if (round) {
      const LaneModuleRoles un = c.lanes(LaneModule::Unpack, 8, tap.group, kMainPort);
      const LaneModuleRoles pk = c.lanes(LaneModule::Pack, 8);
      REQUIRE(un.lane.size() == 8);
      REQUIRE(pk.lane.size() == 8);
      for (size_t i = 0; i < 8; ++i) c.wire(un.lane[i], "out", pk.lane[i], "x");
      last = pk.group;
    }
    c.out(c.lanes(LaneModule::Merge, 8, last, kMainPort).group, kMainPort);
    s.place(c.set);
    got[round ? 1 : 0] = render(s, 90);
    CHECK(got[round ? 1 : 0].error.empty());
  }
  CHECK(peak(got[0].L) > 0.1);
  CHECK(got[0].L == got[1].L);
  CHECK(got[0].R == got[1].R);
}

TEST_CASE("lanes: a feedback loop on the lane cable (Lanes -> Delay Tap -> VCA x 0.5 -> back) decays per lane") {
  const Base b0 = base();
  Song s;
  IdSource ids;
  Circuit c(ids);
  const LaneModuleRoles lanes = c.lanes(LaneModule::Lanes, 4, c.impulse());
  const DeviceId sum = c.atom("add");
  c.wire(lanes.group, kMainPort, sum, "a");
  DelayTapRoles tap = c.delayTap(sum, "out", 0.0);
  // Per-lane loop times: 300, 420, 540, 660 samples.
  const std::vector<double> d = {300.0, 420.0, 540.0, 660.0};
  std::vector<double> sec;
  for (const double n : d) sec.push_back(n / kRate);
  c.addAfter(c.laneValues(sec), kMainPort, tap.time);
  VcaOptions vo;
  vo.inGroup = c.group;
  vo.value = dsp::curvePosition(vcaCurve(), 0.5, 0.5);
  VcaRoles vr;
  c.take(vcaBlocks(ids, vo, &vr));
  c.wire(tap.group, kMainPort, vr.group, kMainPort);
  const WireId back = c.wire(vr.group, kMainPort, sum, "b");
  c.out(c.lanes(LaneModule::Merge, 4, tap.group, kMainPort).group, kMainPort);
  s.place(c.set);
  CHECK(laneWidths(*s.store.current()).of(s.idOf(back)) == 4);
  const Rendered r = render(s, 110, {s.idOf(back)});
  CAPTURE(r.error);
  CAPTURE(r.cut[0]);
  CHECK(r.error.empty());
  CHECK(r.cut[0].empty());
  const double g = laneMergeGain(4) * b0.gain;
  for (size_t i = 0; i < d.size(); ++i) {
    CAPTURE(i);
    const std::vector<float>& ear = i % 2 == 0 ? r.L : r.R;
    double amp = g;
    for (int k = 1; k <= 3; ++k, amp *= 0.5) {
      CAPTURE(k);
      CHECK(ear[b0.index + static_cast<size_t>(d[i]) * static_cast<size_t>(k)] == doctest::Approx(amp).epsilon(5e-3));
    }
  }
}

namespace {

// VCA x 2 -> EQ Band (low pass 2 kHz) -> EQ (Stereo mode) -> Math (x 0.5 typed) -> Delay Tap (240 samples) after
// (`in`, `port`): the last block and its output port.
std::pair<DeviceId, std::string> moduleChain(Circuit& c, DeviceId in, std::string_view port) {
  VcaOptions vo;
  vo.inGroup = c.group;
  vo.value = dsp::curvePosition(vcaCurve(), 2.0, 0.7);
  VcaRoles vr;
  c.take(vcaBlocks(c.ids, vo, &vr));
  c.wire(in, port, vr.group, kMainPort);
  EqBandOptions eo;
  eo.inGroup = c.group;
  eo.type = 0;  // low pass
  eo.freqHz = 2000.0;
  BlockSet band = eqBandBlocks(c.ids, eo);
  const DeviceId bandGroup = band.devices.front()->id;
  c.take(std::move(band));
  c.wire(vr.group, kMainPort, bandGroup, kMainPort);
  // The EQ (Stereo mode: four bands in series and its output gain).
  StockModuleOptions qo;
  qo.inGroup = c.group;
  BlockSet eq = eqBlocks(c.ids, qo);
  const DeviceId eqGroup = eq.devices.front()->id;
  c.take(std::move(eq));
  c.wire(bandGroup, kMainPort, eqGroup, kMainPort);
  MathOptions mo;
  mo.inGroup = c.group;
  mo.equation = "A * B";
  mo.values = {{'B', 0.5}};
  MathRoles mr;
  c.take(mathBlocks(c.ids, mo, &mr));
  c.wire(eqGroup, kMainPort, mr.group, kMainPort);
  const DelayTapRoles tap = c.delayTap(mr.group, kMainPort, 240.0 / kRate);
  return {tap.group, std::string(kMainPort)};
}

}  // namespace

TEST_CASE("lanes: VCA, EQ Band, EQ, Math and Delay Tap on a lane cable are those modules per lane") {
  Rendered got[2];
  for (const bool lanes : {false, true}) {
    Song s;
    IdSource ids;
    Circuit c(ids);
    const DeviceId src = c.stereo(c.impulse(), -0.5);
    if (lanes) {
      const LaneModuleRoles fan = c.lanes(LaneModule::Lanes, 4, src);
      const auto [last, port] = moduleChain(c, fan.group, kMainPort);
      c.out(c.lanes(LaneModule::Merge, 4, last, port).group, kMainPort);
    } else {
      const auto [last, port] = moduleChain(c, src, "out");
      c.out(last, port);
    }
    s.place(c.set);
    got[lanes ? 1 : 0] = render(s, 100);
    CAPTURE(got[lanes ? 1 : 0].error);
    CHECK(got[lanes ? 1 : 0].error.empty());
  }
  // Lanes 4 puts L on two lanes and R on two; Merge 4 sums each pair x 1/sqrt 2: sqrt 2 x the stereo chain.
  REQUIRE(peak(got[0].L) > 0.01);
  REQUIRE(peak(got[0].R) > 0.005);
  double worst = 0.0;
  const double k = 2.0 * laneMergeGain(4);
  for (size_t i = 0; i < got[0].L.size(); ++i) {
    worst = std::max(worst, std::fabs(static_cast<double>(got[1].L[i]) - k * got[0].L[i]));
    worst = std::max(worst, std::fabs(static_cast<double>(got[1].R[i]) - k * got[0].R[i]));
  }
  CHECK(worst < 1e-6);
}

TEST_CASE("lanes: the Envelope module on a lane cable runs per lane (its engine takes its width from what it reads)") {
  const Base b0 = base();
  Rendered got[2];
  for (const bool lanes : {false, true}) {
    Song s;
    IdSource ids;
    Circuit c(ids);
    const DeviceId src = c.stereo(c.konst(1.0), -0.5);
    EngineModuleOptions o;
    o.inGroup = c.group;
    EngineRoles er;
    c.take(engineModuleBlocks(ids, ModuleKind::Envelope, o, &er));
    WireId in;
    if (lanes) {
      in = c.wire(c.lanes(LaneModule::Lanes, 4, src).group, kMainPort, er.group, kMainPort);
      c.out(c.lanes(LaneModule::Merge, 4, er.group, kMainPort).group, kMainPort);
    } else {
      in = c.wire(src, "out", er.group, kMainPort);
      c.out(er.group, kMainPort);
    }
    s.place(c.set);
    CHECK((laneWidths(*s.store.current()).of(s.idOf(in)) == 4) == lanes);
    got[lanes ? 1 : 0] = render(s, 80, {s.idOf(in)});
    CAPTURE(got[lanes ? 1 : 0].error);
    CHECK(got[lanes ? 1 : 0].error.empty());
    CHECK(got[lanes ? 1 : 0].cut[0].empty());
  }
  (void)b0;
  // Two lanes an ear x 1/sqrt 2: sqrt 2 x the stereo envelope, sample by sample.
  const double k = 2.0 * laneMergeGain(4);
  double worst = 0.0;
  for (size_t i = 0; i < got[0].L.size(); ++i) {
    worst = std::max(worst, std::fabs(static_cast<double>(got[1].L[i]) - k * got[0].L[i]));
    worst = std::max(worst, std::fabs(static_cast<double>(got[1].R[i]) - k * got[0].R[i]));
  }
  CHECK(worst < 1e-6);
}

TEST_CASE("lanes: a switched-off module on a lane cable passes every lane") {
  const Base b0 = base();
  Song s;
  IdSource ids;
  Circuit c(ids);
  const LaneModuleRoles lanes = c.lanes(LaneModule::Lanes, 8, c.stereo(c.impulse(), -0.5));
  DelayTapOptions o;
  o.inGroup = c.group;
  o.active = false;
  DelayTapRoles tap;
  c.take(delayTapBlocks(ids, o, &tap));
  c.wire(lanes.group, kMainPort, tap.group, kMainPort);
  c.out(c.lanes(LaneModule::Merge, 8, tap.group, kMainPort).group, kMainPort);
  s.place(c.set);
  const Rendered r = render(s, 70);
  CAPTURE(r.error);
  CHECK(r.error.empty());
  const double g = 4.0 * laneMergeGain(8) * b0.gain;  // four lanes an ear
  CHECK(r.L[b0.index] == doctest::Approx(g).epsilon(1e-5));
  CHECK(r.R[b0.index] == doctest::Approx(-0.5 * g).epsilon(1e-5));
}

TEST_CASE("lanes: a consumer that takes a stereo signal gets a lane cable merged; a mismatched one refuses it with a readable reason") {
  const Base b0 = base();
  SUBCASE("a module that is stereo by nature (Utility)") {
    Song s;
    IdSource ids;
    Circuit c(ids);
    const LaneModuleRoles lanes = c.lanes(LaneModule::Lanes, 8, c.impulse());
    StockModuleOptions o;
    o.inGroup = c.group;
    BlockSet util = utilityBlocks(ids, o);
    const DeviceId u = util.devices.front()->id;
    c.take(std::move(util));
    const WireId in = c.wire(lanes.group, kMainPort, u, kMainPort);
    c.out(u, kMainPort);
    s.place(c.set);
    const Rendered r = render(s, 70, {s.idOf(in)});
    CAPTURE(r.error);
    CHECK(r.error.empty());
    CHECK(r.cut[0].empty());  // (BR25.A: it was cut)
    CHECK(r.L[b0.index] == doctest::Approx(4.0 * laneMergeGain(8) * b0.gain).epsilon(1e-5));
  }
  SUBCASE("a fixed-width native engine's module (Noise: mono)") {
    Song s;
    IdSource ids;
    Circuit c(ids);
    const LaneModuleRoles lanes = c.lanes(LaneModule::Lanes, 4, c.impulse());
    EngineModuleOptions o;
    o.inGroup = c.group;
    EngineRoles er;
    c.take(engineModuleBlocks(ids, ModuleKind::Noise, o, &er));
    const WireId in = c.wire(lanes.group, kMainPort, er.group, kMainPort);
    c.out(er.group, kMainPort);
    s.place(c.set);
    const Rendered r = render(s, 70, {s.idOf(in)});
    CAPTURE(r.error);
    CHECK(r.error.empty());
    CHECK(r.cut[0].empty());  // (BR25.A: merged, then the engine's mid; it was cut)
  }
  SUBCASE("a bare fixed-width engine block's input") {
    Song s;
    IdSource ids;
    Circuit c(ids);
    const LaneModuleRoles lanes = c.lanes(LaneModule::Lanes, 4, c.impulse());
    const DeviceId env = ids.device();
    {
      auto d = std::make_shared<Device>(*makeDevice(env, std::string(kMetaDevicePrefix) + "noise", DeviceKind::AudioEffect));
      d->group = c.group;
      c.set.devices.push_back(std::move(d));
    }
    const WireId in = c.wire(lanes.group, kMainPort, env, kMainPort);
    c.out(env, kMainPort);
    s.place(c.set);
    const Rendered r = render(s, 70, {s.idOf(in)});
    CAPTURE(r.error);
    CHECK(r.error.empty());
    CHECK(r.cut[0].empty());  // (the same)
  }
  SUBCASE("a Merge set to another lane count") {
    Song s;
    IdSource ids;
    Circuit c(ids);
    const LaneModuleRoles lanes = c.lanes(LaneModule::Lanes, 4, c.impulse());
    LaneModuleOptions mo;
    mo.inGroup = c.group;
    mo.lanes = 8;
    LaneModuleRoles merge;
    c.take(laneModuleBlocks(ids, LaneModule::Merge, mo, &merge));
    const WireId in = c.wire(lanes.group, kMainPort, merge.group, kMainPort);
    c.out(merge.group, kMainPort);
    s.place(c.set);
    const Rendered r = render(s, 70, {s.idOf(in)});
    CAPTURE(r.error);
    CHECK(r.error.empty());
    CHECK(r.cut[0] == "4 lanes into a module set to 8 lanes: set its lane count to 4");
  }
  // (counts whose bound group no library holds ready: devices.cpp has 2, 4, 8 and 16)
  SUBCASE("a Merge set to 3 of 5 lanes, one of 5 to 3") {
    for (const uint32_t n : {5u, 3u}) {
      const uint32_t set = 8u - n;
      CAPTURE(n);
      Song s;
      IdSource ids;
      Circuit c(ids);
      const LaneModuleRoles lanes = c.lanes(LaneModule::Lanes, n, c.impulse());
      const LaneModuleRoles merge = c.lanes(LaneModule::Merge, set);
      const WireId in = c.wire(lanes.group, kMainPort, merge.group, kMainPort);
      c.out(merge.group, kMainPort);
      s.place(c.set);
      const Rendered r = render(s, 70, {s.idOf(in)});
      CAPTURE(r.error);
      CHECK(r.error.empty());
      CHECK(r.cut[0] == std::to_string(n) + " lanes into a module set to " + std::to_string(set) + " lanes: set its lane count to " + std::to_string(n));
    }
  }
  // BR.Z2 (user 2026-12-07; this subcase asserted FD.2's "4 lanes and a stereo signal meet here: … the second is
  // cut"): a stereo cable joining a lane cable is fanned out as Lanes does — L on the even lanes, R on the odd. Here
  // L = imp, R = 0.5 · imp: Merge's left sums the even lanes (2 × (imp + imp)), its right the odd ones (2 × 1.5 · imp).
  SUBCASE("a stereo cable joins a lane cable at a block: fanned out, both play") {
    Song s;
    IdSource ids;
    Circuit c(ids);
    const DeviceId imp = c.impulse();
    const LaneModuleRoles lanes = c.lanes(LaneModule::Lanes, 4, imp);
    const DeviceId sum = c.atom("add");
    const WireId wide = c.wire(lanes.group, kMainPort, sum, "a");
    const WireId narrow = c.wire(c.stereo(imp, 0.5), "out", sum, "b");
    c.out(c.lanes(LaneModule::Merge, 4, sum).group, kMainPort);
    s.place(c.set);
    const Rendered r = render(s, 70, {s.idOf(wide), s.idOf(narrow)});
    CAPTURE(r.error);
    CHECK(r.error.empty());
    CHECK(r.cut[0].empty());
    CHECK(r.cut[1].empty());
    CHECK(r.L[b0.index] == doctest::Approx(4.0 * laneMergeGain(4) * b0.gain).epsilon(1e-5));
    CHECK(r.R[b0.index] == doctest::Approx(3.0 * laneMergeGain(4) * b0.gain).epsilon(1e-5));
  }
  SUBCASE("two lane counts at one block: the second is cut, the first plays") {
    Song s;
    IdSource ids;
    Circuit c(ids);
    const DeviceId imp = c.impulse();
    const LaneModuleRoles lanes = c.lanes(LaneModule::Lanes, 4, imp);
    const DeviceId sum = c.atom("add");
    const WireId wide = c.wire(lanes.group, kMainPort, sum, "a");
    const WireId other = c.wire(c.lanes(LaneModule::Lanes, 8, imp).group, kMainPort, sum, "b");
    c.out(c.lanes(LaneModule::Merge, 4, sum).group, kMainPort);
    s.place(c.set);
    const Rendered r = render(s, 70, {s.idOf(wide), s.idOf(other)});
    CAPTURE(r.error);
    CHECK(r.error.empty());
    CHECK((r.cut[0] + r.cut[1]).find("8 lanes and 4 lanes meet here") != std::string::npos);
  }
}

TEST_CASE("lanes: a lane cable into another track's mixer is merged on its way (BR25.A; it was cut there)") {
  const Base b0 = base();
  Song s;
  IdSource ids;
  Circuit c(ids);
  const DeviceId imp = c.impulse();
  const LaneModuleRoles lanes = c.lanes(LaneModule::Lanes, 8, imp);
  c.out(c.lanes(LaneModule::Merge, 8, lanes.group, kMainPort).group, kMainPort);
  s.place(c.set);
  auto t = ops::createTrack(*s.store.current(), s.store.ids(), TrackKind::Audio, {}, "Other");
  REQUIRE(t.ok());
  REQUIRE(s.store.dispatch(t->command).ok());
  Wire w;
  w.id = s.store.ids().wire();
  w.from = s.idOf(lanes.group);
  w.mixer = t->tracks.at(0);
  const Status st = s.store.dispatch(AddWire{w});
  REQUIRE_MESSAGE(st.ok(), (st.ok() ? std::string() : st.error().message));
  const Rendered r = render(s, 70, {w.id});
  CAPTURE(r.error);
  CHECK(r.error.empty());
  CHECK(r.cut[0].empty());
  CHECK(r.L[b0.index] == doctest::Approx(2.0 * 4.0 * laneMergeGain(8) * b0.gain).epsilon(1e-5));  // the first track's own path and the cable
}

// BR22.E (bug report 2026-12-21 23-09-57): any lane count. A stereo impulse (left 1, right ½) → Lanes N → a Delay Tap
// timed per lane by a Pack of N → Merge N: every lane's impulse lands at its own sample on its ear(s) (lanes.h laneEar),
// the middle lane of an odd N — (L + R) / 2 — on both × 1 / √2; the JIT renders it as the interpreter does.
TEST_CASE("lanes (BR22.E): 1, 3, 5, 6 and 13 lanes — Lanes, a module per lane, a per-lane control and Merge") {
  const Base b0 = base();
  for (const uint32_t n : {1u, 3u, 5u, 6u, 13u}) {
    CAPTURE(n);
    std::vector<double> samples, seconds;
    for (uint32_t i = 0; i < n; ++i) samples.push_back(100.0 + 70.0 * i), seconds.push_back(samples.back() / kRate);
    Song s;
    IdSource ids;
    Circuit c(ids);
    const LaneModuleRoles lanes = c.lanes(LaneModule::Lanes, n, c.stereo(c.impulse(), 0.5));
    DelayTapRoles tap = c.delayTap(lanes.group, kMainPort, 0.0);
    c.addAfter(c.laneValues(seconds), kMainPort, tap.time);
    c.out(c.lanes(LaneModule::Merge, n, tap.group, kMainPort).group, kMainPort);
    s.place(c.set);
    const Rendered r = render(s, 90, {s.mixerLink()});
    CAPTURE(r.error);
    CAPTURE(r.cut[0]);
    CHECK(r.error.empty());
    CHECK(r.cut[0].empty());
    const double g = laneMergeGain(n) * b0.gain, half = n == 1 ? 1.0 : std::sqrt(0.5);
    std::vector<uint8_t> near(r.L.size(), 0);
    for (uint32_t i = 0; i < n; ++i) {
      CAPTURE(i);
      const LaneEar ear = laneEar(n, i);
      const size_t at = b0.index + static_cast<size_t>(samples[i]);
      REQUIRE(at + 3 < r.L.size());
      double l = 0.0, rt = 0.0;  // (summed: the read interpolates around a time that is not exactly a whole sample)
      for (size_t k = at - 3; k <= at + 3; ++k) l += r.L[k], rt += r.R[k], near[k] = 1;
      CHECK(l == doctest::Approx(ear == LaneEar::Left ? g : ear == LaneEar::Both ? 0.75 * half * g : 0.0).epsilon(5e-3).scale(1.0));
      CHECK(rt == doctest::Approx(ear == LaneEar::Right ? 0.5 * g : ear == LaneEar::Both ? 0.75 * half * g : 0.0).epsilon(5e-3).scale(1.0));
    }
    double rest = 0.0;
    for (size_t k = 0; k < r.L.size(); ++k)
      if (near[k] == 0) rest = std::max({rest, static_cast<double>(std::fabs(r.L[k])), static_cast<double>(std::fabs(r.R[k]))});
    CHECK(rest < 2e-3);
    const Rendered j = render(s, 90, {}, true);
    CHECK(j.error.empty());
    double diff = 0.0;
    for (size_t k = 0; k < r.L.size(); ++k)
      diff = std::max({diff, std::fabs(static_cast<double>(j.L[k]) - r.L[k]), std::fabs(static_cast<double>(j.R[k]) - r.R[k])});
    CHECK(diff < 1e-6);
  }
}

// BR22.E: a stereo cable straight into a Matrix of N lanes is fanned out as Lanes does it.
TEST_CASE("lanes (BR22.E): a stereo cable into a Merge of 1, 3 and 6 lanes gives what Lanes of that N before it gives") {
  for (const uint32_t n : {1u, 3u, 6u}) {
    CAPTURE(n);
    Rendered out[2];
    for (const bool through : {false, true}) {
      Song s;
      IdSource ids;
      Circuit c(ids);
      const DeviceId in = c.stereo(c.impulse(), 0.5);
      const LaneModuleRoles m = through ? c.lanes(LaneModule::Merge, n, c.lanes(LaneModule::Lanes, n, in).group, kMainPort) : c.lanes(LaneModule::Merge, n, in);
      c.out(m.group, kMainPort);
      s.place(c.set);
      out[through] = render(s, 80, {s.mixerLink()});
      REQUIRE_MESSAGE(out[through].error.empty(), out[through].error);
      CHECK_MESSAGE(out[through].cut[0].empty(), out[through].cut[0]);
    }
    double diff = 0.0, top = 0.0;
    for (size_t k = 0; k < out[0].L.size(); ++k) {
      diff = std::max({diff, std::fabs(static_cast<double>(out[0].L[k]) - out[1].L[k]), std::fabs(static_cast<double>(out[0].R[k]) - out[1].R[k])});
      top = std::max(top, static_cast<double>(std::fabs(out[1].L[k])));
    }
    CHECK(top > 0.5);
    CHECK(diff == 0.0);
  }
}
