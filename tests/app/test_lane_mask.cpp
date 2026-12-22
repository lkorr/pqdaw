// FD.5 (docs/plans/FD.md "FD.5"): the LANE MASK through the link (the interpreter; every block inside RtScope: a masked
// module's lanes are allocated off-thread with the unit's state, the audio thread allocates nothing):
//   - an All Pass on lanes 0–3 and a Low Pass on lanes 4–7 of ONE 8-lane cable render what 8 separate mono paths render,
//     bit for bit
//   - a masked-out lane is its input, bit for bit; a processed lane is the unmasked module's lane, bit for bit
//   - a mask change in the middle of a render keeps the filter and delay state of the lanes that stay processed: they
//     are the uninterrupted render, bit for bit; the lane switched out fades to its input over the engine's 10 ms
//     program-swap crossfade
//   - a lane cable of 8 delay times into a masked Delay Tap's Time: lane i keeps time i (lanes 4–7 processed)
//   - a feedback loop around a masked Delay Tap plays (the passing lanes loop through the cable's z⁻¹)
//   - the refusals: a Compressor, a Limiter and an EQ in L/R mode on a lane cable are cut with the "merge the lanes
//     first" reason; a 4-lane Spread into the Time of a Delay Tap on 8 lanes is cut on the SPREAD'S cable with its reason
//   - the Saturator on a lane cable is a Saturator per lane
#include <doctest/doctest.h>

#include <cstring>
#include <functional>

#include "lanes_fixture.h"
#include "pq/document/edit_lanes.h"
#include "pq/document/edit_modules.h"
#include "pq/document/modules.h"
#include "pq/document/modules_dynamics.h"
#include "pq/document/modules_effects.h"
#include "pq/document/modules_eq.h"
#include "pq/document/modules_lanes.h"

using namespace pq;
using namespace pq::doc;
using namespace lanes_fixture;

namespace {

// The pasted copy of block `was` of the set (ops::pasteBlocks lists a group's inside after it: the fixture's index map
// holds for wires only), found through a wire of the set that ends on it.
DeviceId pastedOf(const Song& s, const Circuit& c, DeviceId was) {
  for (const Wire& w : c.set.wires) {
    if (w.to != was && w.from != was) continue;
    const Wire* now = findWire(*s.store.current(), s.idOf(w.id));
    REQUIRE(now != nullptr);
    return w.to == was ? now->to : now->from;
  }
  FAIL("no wire of the set ends on the block");
  return {};
}

void setMask(Song& s, DeviceId pasted, uint32_t off) {
  auto e = ops::setLaneMask(*s.store.current(), pasted, off);
  REQUIRE_MESSAGE(e.ok(), (e.ok() ? std::string() : e.error().message));
  REQUIRE(s.store.dispatch(e->command).ok());
}

// Eight different signals as one lane cable (a Pack of 8): the Pack's group.
enum class Source { Impulses, Ramps };
DeviceId source8(Circuit& c, Source kind) {
  const LaneModuleRoles p = c.lanes(LaneModule::Pack, 8);
  const DeviceId imp = kind == Source::Impulses ? c.impulse() : DeviceId{};
  for (uint32_t i = 0; i < 8; ++i) {
    if (kind == Source::Impulses) {
      const DeviceId g = c.atom("mul");
      c.wire(imp, "out", g, "a");
      c.wire(c.konst(1.0 - 0.1 * i), kValueOutput, g, "b");
      c.wire(g, "out", p.lane[i], "x");
    } else {  // a ramp per lane, each at its own rate (a sustained signal: state matters at every sample)
      const DeviceId ph = c.atom("phasor");
      c.wire(c.konst(97.0 + 61.0 * i), kValueOutput, ph, "hz");
      c.wire(ph, "out", p.lane[i], "x");
    }
  }
  return p.group;
}

// Lanes `a` and `b` of the lane cable (`from`, `port`) as the case's stereo output.
void takeLanes(Circuit& c, DeviceId from, std::string_view port, uint32_t a, uint32_t b) {
  const LaneModuleRoles u = c.lanes(LaneModule::Unpack, 8, from, port);
  const DeviceId p = c.atom("pack");
  c.wire(u.lane[a], "out", p, "in0");
  c.wire(u.lane[b], "out", p, "in1");
  c.out(p, "out");
}

// A case: what comes after the 8-lane source (its last block and port), and the masks to set once it is placed.
struct Tail {
  DeviceId last;
  std::string port;
  std::vector<std::pair<DeviceId, uint32_t>> masks;  // (the block in the set, its off bits)
};
using Build = std::function<Tail(Circuit&, DeviceId source)>;

// The eight lanes a case renders (four renders, two lanes each: left and right of the track).
std::vector<std::vector<float>> lanesOf(Source kind, const Build& build, uint32_t blocks) {
  std::vector<std::vector<float>> out(8);
  for (uint32_t pair = 0; pair < 4; ++pair) {
    Song s;
    IdSource ids;
    Circuit c(ids);
    const Tail t = build(c, source8(c, kind));
    takeLanes(c, t.last, t.port, 2 * pair, 2 * pair + 1);
    s.place(c.set);
    for (const auto& [dev, off] : t.masks) setMask(s, pastedOf(s, c, dev), off);
    const Rendered r = render(s, blocks);
    CAPTURE(r.error);
    REQUIRE(r.error.empty());
    out[2 * pair] = r.L;
    out[2 * pair + 1] = r.R;
  }
  return out;
}

bool sameBits(const std::vector<float>& a, const std::vector<float>& b, size_t from = 0, size_t to = SIZE_MAX) {
  if (a.size() != b.size()) return false;
  to = std::min(to, a.size());
  return from >= to || std::memcmp(a.data() + from, b.data() + from, (to - from) * sizeof(float)) == 0;
}
double maxDiff(const std::vector<float>& a, const std::vector<float>& b) {
  double d = 0.0;
  for (size_t i = 0; i < a.size() && i < b.size(); ++i) d = std::max(d, std::fabs(static_cast<double>(a[i]) - b[i]));
  return d;
}

DeviceId band(Circuit& c, DeviceId in, std::string_view port, uint32_t type, double hz) {
  EqBandOptions eo;
  eo.inGroup = c.group;
  eo.type = type;
  eo.freqHz = hz;
  BlockSet b = eqBandBlocks(c.ids, eo);
  const DeviceId g = b.devices.front()->id;
  c.take(std::move(b));
  c.wire(in, port, g, kMainPort);
  return g;
}

constexpr uint32_t kAllPass = 7, kLowPass = 0;

}  // namespace

TEST_CASE("lane mask: an All Pass on lanes 0-3 and a Low Pass on lanes 4-7 of one cable are 8 separate paths, bit for bit") {
  const std::vector<std::vector<float>> got = lanesOf(Source::Impulses, [](Circuit& c, DeviceId src) {
    const DeviceId ap = band(c, src, kMainPort, kAllPass, 900.0);
    const DeviceId lp = band(c, ap, kMainPort, kLowPass, 2000.0);
    return Tail{lp, std::string(kMainPort), {{ap, 0xF0u}, {lp, 0x0Fu}}};
  }, 80);
  // The reference: lane i's signal alone (mono) through its one filter, two paths a render.
  for (uint32_t pair = 0; pair < 4; ++pair) {
    Song s;
    IdSource ids;
    Circuit c(ids);
    const DeviceId imp = c.impulse();
    const DeviceId p = c.atom("pack");
    for (uint32_t k = 0; k < 2; ++k) {
      const uint32_t lane = 2 * pair + k;
      const DeviceId g = c.atom("mul");
      c.wire(imp, "out", g, "a");
      c.wire(c.konst(1.0 - 0.1 * lane), kValueOutput, g, "b");
      const DeviceId f = lane < 4 ? band(c, g, "out", kAllPass, 900.0) : band(c, g, "out", kLowPass, 2000.0);
      c.wire(f, kMainPort, p, k == 0 ? "in0" : "in1");
    }
    c.out(p, "out");
    s.place(c.set);
    const Rendered r = render(s, 80);
    CAPTURE(r.error);
    REQUIRE(r.error.empty());
    CAPTURE(pair);
    REQUIRE(peak(r.L) > 0.01);
    REQUIRE(peak(r.R) > 0.01);
    MESSAGE("lanes " << 2 * pair << ", " << 2 * pair + 1 << ": max |lane - path| = " << std::max(maxDiff(got[2 * pair], r.L), maxDiff(got[2 * pair + 1], r.R)));
    CHECK(sameBits(got[2 * pair], r.L));
    CHECK(sameBits(got[2 * pair + 1], r.R));
  }
  // And the two filters do differ (the test would pass on two all-passes otherwise): lane 4 is not lane 0 scaled.
  double differ = 0.0;
  for (size_t i = 0; i < got[0].size(); ++i) differ = std::max(differ, std::fabs(static_cast<double>(got[4][i]) - 0.6 * got[0][i]));
  CHECK(differ > 0.01);
}

TEST_CASE("lane mask: a masked-out lane is its input and a processed lane the unmasked module's, bit for bit") {
  auto tap = [](uint32_t off) {
    return [off](Circuit& c, DeviceId src) {
      const DelayTapRoles t = c.delayTap(src, kMainPort, 240.0 / kRate);
      Tail tail{t.group, std::string(kMainPort), {}};
      if (off != 0) tail.masks.emplace_back(t.group, off);
      return tail;
    };
  };
  const std::vector<std::vector<float>> input = lanesOf(Source::Impulses, [](Circuit&, DeviceId src) { return Tail{src, std::string(kMainPort), {}}; }, 80);
  const std::vector<std::vector<float>> whole = lanesOf(Source::Impulses, tap(0), 80);
  const uint32_t off = 0b10111001u;  // lanes 1, 2 and 6 processed
  const std::vector<std::vector<float>> masked = lanesOf(Source::Impulses, tap(off), 80);
  for (uint32_t i = 0; i < 8; ++i) {
    CAPTURE(i);
    REQUIRE(peak(input[i]) > 0.1);
    CHECK_FALSE(sameBits(input[i], whole[i]));  // (the Tap does delay)
    if ((off >> i & 1u) != 0) CHECK(sameBits(masked[i], input[i]));
    else CHECK(sameBits(masked[i], whole[i]));
  }
  // No lane processed: the module is bypassed.
  const std::vector<std::vector<float>> none = lanesOf(Source::Impulses, tap(0xFFu), 80);
  for (uint32_t i = 0; i < 8; ++i) CHECK(sameBits(none[i], input[i]));
}

TEST_CASE("lane mask: a mask change mid-render keeps the state of the lanes that stay processed") {
  constexpr uint32_t kBefore = 40, kAfter = 40;
  constexpr uint32_t kMaskA = 0b11010000u;  // lanes 0, 1, 2, 3 and 5 processed
  constexpr uint32_t kMaskB = 0b11010010u;  // lane 1 switched out: 0, 2, 3 and 5 stay
  const Build chain = [](Circuit& c, DeviceId src) {
    const DeviceId lp = band(c, src, kMainPort, kLowPass, 1200.0);
    const DelayTapRoles t = c.delayTap(lp, kMainPort, 333.0 / kRate);
    return Tail{t.group, std::string(kMainPort), {{lp, kMaskA}, {t.group, kMaskA}}};
  };
  const std::vector<std::vector<float>> steady = lanesOf(Source::Ramps, chain, kBefore + kAfter);
  const std::vector<std::vector<float>> input =
      lanesOf(Source::Ramps, [](Circuit&, DeviceId src) { return Tail{src, std::string(kMainPort), {}}; }, kBefore + kAfter);
  std::vector<std::vector<float>> changed(8);
  for (uint32_t pair = 0; pair < 4; ++pair) {
    Song s;
    IdSource ids;
    Circuit c(ids);
    const Tail t = chain(c, source8(c, Source::Ramps));
    takeLanes(c, t.last, t.port, 2 * pair, 2 * pair + 1);
    s.place(c.set);
    for (const auto& [dev, off] : t.masks) setMask(s, pastedOf(s, c, dev), off);
    Player p(s.store.current());
    const ListenerId sub = s.store.subscribe([&](const StoreEvent& e) { p.link->onDocumentChange(e); });
    p.run(kBefore, changed[2 * pair], changed[2 * pair + 1]);
    for (const auto& [dev, off] : t.masks) setMask(s, pastedOf(s, c, dev), kMaskB);
    p.link->flush();
    p.run(kAfter, changed[2 * pair], changed[2 * pair + 1]);
    CAPTURE(p.link->lastError());
    CHECK(p.link->lastError().empty());
    s.store.unsubscribe(sub);
  }
  const size_t at = static_cast<size_t>(kBefore) * kBlock;
  for (const uint32_t lane : {0u, 2u, 3u, 5u}) {
    CAPTURE(lane);
    REQUIRE(peak(steady[lane]) > 0.1);
    MESSAGE("lane " << lane << ": max |changed - uninterrupted| = " << maxDiff(changed[lane], steady[lane]));
    CHECK(sameBits(changed[lane], steady[lane]));  // no click: the filter and the delay line went on where they were
  }
  // Lane 1: processed until the change, then its input …
  size_t swap = changed[1].size();
  while (swap > 0 && changed[1][swap - 1] == input[1][swap - 1]) --swap;
  MESSAGE("lane 1 is its input from sample " << swap << " on (the change was dispatched at " << at << ")");
  CHECK(sameBits(changed[1], steady[1], 0, at));
  // … through the engine's program-swap crossfade (10 ms): no step — every sample of the fade lies between what the
  // lane was (processed) and what it becomes (its input).
  CHECK(swap > at);
  CHECK(swap <= at + static_cast<size_t>(0.010 * kRate));
  CHECK(sameBits(changed[1], input[1], swap));
  for (size_t i = at; i < swap; ++i) {
    const float lo = std::min(steady[1][i], input[1][i]) - 1e-6f, hi = std::max(steady[1][i], input[1][i]) + 1e-6f;
    if (changed[1][i] < lo || changed[1][i] > hi) FAIL_CHECK("lane 1 leaves the fade at sample " << i);
  }
  CHECK_FALSE(sameBits(steady[1], input[1], at));
  // The lanes that never were processed are their input throughout.
  for (const uint32_t lane : {4u, 6u, 7u}) CHECK(sameBits(changed[lane], input[lane]));
}

TEST_CASE("lane mask: a per-lane control keeps its lane under a mask (lane 5's delay time stays lane 5's)") {
  const Base b0 = base();
  const std::vector<double> samples = {100.0, 230.0, 370.0, 480.0, 610.0, 750.0, 880.0, 990.0};
  std::vector<double> seconds;
  for (const double n : samples) seconds.push_back(n / kRate);
  Song s;
  IdSource ids;
  Circuit c(ids);
  const LaneModuleRoles lanes = c.lanes(LaneModule::Lanes, 8, c.impulse());
  DelayTapRoles tap = c.delayTap(lanes.group, kMainPort, 0.0);
  const WireId times = c.addAfter(c.laneValues(seconds), kMainPort, tap.time);
  c.out(c.lanes(LaneModule::Merge, 8, tap.group, kMainPort).group, kMainPort);
  s.place(c.set);
  setMask(s, pastedOf(s, c, tap.group), 0x0Fu);  // lanes 4–7 processed
  const Rendered r = render(s, 90, {s.idOf(times)});
  CAPTURE(r.error);
  CHECK(r.error.empty());
  CHECK(r.cut[0].empty());
  const double g = laneMergeGain(8) * b0.gain;
  // Lanes 0–3 pass: two undelayed impulses an ear.
  CHECK(r.L[b0.index] == doctest::Approx(2.0 * g).epsilon(1e-5));
  CHECK(r.R[b0.index] == doctest::Approx(2.0 * g).epsilon(1e-5));
  for (size_t i = 0; i < samples.size(); ++i) {
    CAPTURE(i);
    const size_t at = b0.index + static_cast<size_t>(samples[i]);
    const std::vector<float>& ear = i % 2 == 0 ? r.L : r.R;
    if (i >= 4) CHECK(ear[at] == doctest::Approx(g).epsilon(2e-3));  // at its own lane's time
    else CHECK(std::fabs(ear[at]) < 2e-3);                           // nothing at the times of the lanes that pass
  }
}

TEST_CASE("lane mask: a feedback loop around a masked Delay Tap plays; the passing lanes loop through the cable's z^-1") {
  const Base b0 = base();
  Song s;
  IdSource ids;
  Circuit c(ids);
  const LaneModuleRoles lanes = c.lanes(LaneModule::Lanes, 4, c.impulse());
  const DeviceId sum = c.atom("add");
  c.wire(lanes.group, kMainPort, sum, "a");
  const size_t d = 300;
  DelayTapRoles tap = c.delayTap(sum, "out", static_cast<double>(d) / kRate);
  VcaOptions vo;
  vo.inGroup = c.group;
  vo.value = dsp::curvePosition(vcaCurve(), 0.5, 0.5);
  VcaRoles vr;
  c.take(vcaBlocks(ids, vo, &vr));
  c.wire(tap.group, kMainPort, vr.group, kMainPort);
  const WireId back = c.wire(vr.group, kMainPort, sum, "b");
  c.out(c.lanes(LaneModule::Merge, 4, tap.group, kMainPort).group, kMainPort);
  s.place(c.set);
  setMask(s, pastedOf(s, c, tap.group), 0b1100u);  // lanes 0 and 1 delayed; 2 and 3 pass
  const Rendered r = render(s, 110, {s.idOf(back)});
  CAPTURE(r.error);
  CAPTURE(r.cut[0]);
  CHECK(r.error.empty());
  CHECK(r.cut[0].empty());
  const double g = laneMergeGain(4) * b0.gain;
  for (const std::vector<float>* ear : {&r.L, &r.R}) {
    // The passing lane: y[n] = x[n] + 0.5 y[n − 1].
    CHECK((*ear)[b0.index] == doctest::Approx(g).epsilon(1e-4));
    CHECK((*ear)[b0.index + 1] == doctest::Approx(0.5 * g).epsilon(1e-3));
    CHECK((*ear)[b0.index + 2] == doctest::Approx(0.25 * g).epsilon(1e-3));
    // The delayed lane: at d, then × 0.5 every d + 1 (the loop's z⁻¹).
    CHECK((*ear)[b0.index + d] == doctest::Approx(g).epsilon(5e-3));
    CHECK((*ear)[b0.index + 2 * d + 1] == doctest::Approx(0.5 * g).epsilon(5e-3));
    CHECK((*ear)[b0.index + 3 * d + 2] == doctest::Approx(0.25 * g).epsilon(5e-3));
  }
  CHECK(peak(r.L) < 1.5);
}

TEST_CASE("lane mask: stereo-only modules and a mismatched Spread refuse with a reason on the cable the user sees") {
  // (SL.1: the plan's words for a module bound to a left / right pair on mono lanes)
  constexpr const char* kMerge = "8 mono lanes into a stereo input: switch the lanes to Stereo, or merge them first";
  for (const int which : {0, 1, 2}) {
    CAPTURE(which);
    Song s;
    IdSource ids;
    Circuit c(ids);
    const LaneModuleRoles lanes = c.lanes(LaneModule::Lanes, 8, c.impulse());
    StockModuleOptions o;
    o.inGroup = c.group;
    BlockSet m = which == 0 ? compressorBlocks(ids, o) : which == 1 ? limiterBlocks(ids, o) : eqBlocks(ids, o);
    const DeviceId g = m.devices.front()->id;
    c.take(std::move(m));
    const WireId in = c.wire(lanes.group, kMainPort, g, kMainPort);
    c.out(c.lanes(LaneModule::Merge, 8, g, kMainPort).group, kMainPort);
    s.place(c.set);
    if (which == 2) {
      // Stereo mode: an EQ per lane, nothing refused.
      const Rendered ok = render(s, 70, {s.idOf(in)});
      CHECK(ok.error.empty());
      CHECK(ok.cut[0].empty());
      CHECK(peak(ok.L) > 0.01);
      auto e = ops::setEqMode(*s.store.current(), s.store.ids(), pastedOf(s, c, g), EqMode::LeftRight);
      REQUIRE_MESSAGE(e.ok(), (e.ok() ? std::string() : e.error().message));
      REQUIRE(s.store.dispatch(e->command).ok());
    }
    const Rendered r = render(s, 70, {s.idOf(in)});
    CAPTURE(r.error);
    CHECK(r.error.empty());
    CHECK(r.cut[0] == kMerge);
  }
  // A Spread of 4 into the Time of a Delay Tap on 8 lanes: the Spread's cable is cut (not a cable inside the Tap), the
  // Tap plays at its own time.
  {
    const Base b0 = base();
    Song s;
    IdSource ids;
    Circuit c(ids);
    const LaneModuleRoles lanes = c.lanes(LaneModule::Lanes, 8, c.impulse());
    DelayTapRoles tap = c.delayTap(lanes.group, kMainPort, 240.0 / kRate);
    SpreadOptions so;
    so.inGroup = c.group;
    so.lanes = 4;
    SpreadRoles sr;
    c.take(spreadBlocks(ids, so, &sr));
    const WireId outer = c.wire(sr.group, kMainPort, tap.time, kValueParam);
    c.out(c.lanes(LaneModule::Merge, 8, tap.group, kMainPort).group, kMainPort);
    s.place(c.set);
    // Every other cable plays (the Tap's inner ones among them).
    std::vector<WireId> ask{s.idOf(outer)};
    for (const Wire& w : wiresOf(*s.store.current()))
      if (w.id != s.idOf(outer)) ask.push_back(w.id);
    const Rendered r = render(s, 80, ask);
    CAPTURE(r.error);
    CHECK(r.error.empty());
    CHECK(r.cut[0] == "4 lanes into a module that runs 8 lanes: give both the same lane count (the N chip)");
    for (size_t i = 1; i < r.cut.size(); ++i) {
      CAPTURE(ask[i].value);
      CHECK(r.cut[i].empty());
    }
    size_t first = 0;
    while (first < r.L.size() && r.L[first] == 0.0f) ++first;
    MESSAGE("first sound at base + " << static_cast<long long>(first) - static_cast<long long>(b0.index) << ", peak " << peak(r.L));
    const double g = 4.0 * laneMergeGain(8) * b0.gain;
    CHECK(r.L[b0.index + 240] == doctest::Approx(g).epsilon(2e-3));
  }
}

TEST_CASE("lane mask: the Saturator on a lane cable is a Saturator per lane") {
  Rendered got[2];
  for (const bool lanes : {false, true}) {
    Song s;
    IdSource ids;
    Circuit c(ids);
    // A loud ramp (the curve bends) on the left, a quieter one on the right.
    const DeviceId ph = c.atom("phasor"), amp = c.atom("mul");
    c.wire(c.konst(220.0), kValueOutput, ph, "hz");
    c.wire(ph, "out", amp, "a");
    c.wire(c.konst(1.8), kValueOutput, amp, "b");
    const DeviceId src = c.stereo(amp, -0.4);
    StockModuleOptions o;
    o.inGroup = c.group;
    BlockSet sat = saturatorBlocks(ids, o);
    const DeviceId g = sat.devices.front()->id;
    c.take(std::move(sat));
    WireId in;
    if (lanes) {
      in = c.wire(c.lanes(LaneModule::Lanes, 4, src).group, kMainPort, g, kMainPort);
      c.out(c.lanes(LaneModule::Merge, 4, g, kMainPort).group, kMainPort);
    } else {
      in = c.wire(src, "out", g, kMainPort);
      c.out(g, kMainPort);
    }
    s.place(c.set);
    got[lanes ? 1 : 0] = render(s, 60, {s.idOf(in)});
    CAPTURE(got[lanes ? 1 : 0].error);
    CHECK(got[lanes ? 1 : 0].error.empty());
    CHECK(got[lanes ? 1 : 0].cut[0].empty());
  }
  REQUIRE(peak(got[0].L) > 0.1);
  REQUIRE(peak(got[0].R) > 0.05);
  // Two lanes an ear × 1/√2: √2 × the stereo Saturator, sample by sample.
  const double k = 2.0 * laneMergeGain(4);
  double worst = 0.0;
  for (size_t i = 0; i < got[0].L.size(); ++i) {
    worst = std::max(worst, std::fabs(static_cast<double>(got[1].L[i]) - k * got[0].L[i]));
    worst = std::max(worst, std::fabs(static_cast<double>(got[1].R[i]) - k * got[0].R[i]));
  }
  MESSAGE("Saturator, 4 lanes vs stereo: max |diff| = " << worst);
  CHECK(worst < 1e-5);
}
