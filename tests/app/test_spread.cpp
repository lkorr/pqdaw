// FD.3 (docs/plans/FD.md "FD.3"; pq/document/modules.h "Spread"): the Spread module through the link (the interpreter,
// every block inside RtScope — lanes_fixture.h — so the new render path allocates nothing on the audio thread):
//   - Lanes 8 → a Delay Tap whose Time a Spread drives → Merge 8: the eight impulses land at the Spread's eight times,
//     the even lanes left, the odd ones right — a Units wire (seconds added), an Add wire (the Tap's Time curve is
//     bent, so the cable adds knob travel: the times are the curve at knob + value_i) and a Travel wire (amount ·
//     value_i of travel), for Even, Random and Scatter; the JIT renders it as the interpreter does
//   - a Spread into a Phase Accumulator's Phase and into the LFO's Phase: N phases (the modules run per lane)
//   - the same Spread again after ops::setSpread (shape, N): the render follows the document
#include <doctest/doctest.h>

#include <optional>

#include <numbers>

#include "lanes_fixture.h"
#include "pq/document/edit_lanes.h"
#include "pq/document/modules.h"
#include "pq/document/modules_effects.h"
#include "pq/document/modules_lanes.h"

using namespace pq;
using namespace pq::doc;
using namespace lanes_fixture;

namespace {

SpreadRoles spread(Circuit& c, SpreadOptions o) {
  o.inGroup = c.group;
  SpreadRoles r;
  c.take(spreadBlocks(c.ids, o, &r));
  return r;
}

// Lane i's value as the module computes it: fma(t, max − min, min) in float32 (the lerp kernel).
std::vector<double> laneValues(SpreadShape shape, uint32_t lanes, uint32_t seed, double min, double max) {
  std::vector<double> v;
  const float a = static_cast<float>(min), b = static_cast<float>(max);
  for (const float t : spreadFractions(shape, lanes, seed)) v.push_back(static_cast<double>(std::fma(t, b - a, a)));
  return v;
}

// Lanes N ← an impulse → Delay Tap (knob at `knob`) ← Spread by `law` → Merge N.
struct TapCase {
  Song song;
  WireId drive;
};
// `law` nullopt: added after the Time knob's curve, in seconds (a Raw cable into what the knob feeds: MD.1 deleted the
// Units law that did this).
void tapCase(TapCase& tc, const SpreadOptions& so, double knob, std::optional<WireLaw> law, double amount) {
  IdSource ids;
  Circuit c(ids);
  const LaneModuleRoles lanes = c.lanes(LaneModule::Lanes, so.lanes, c.impulse());
  DelayTapOptions to;
  to.inGroup = c.group;
  to.time = knob;
  DelayTapRoles tap;
  c.take(delayTapBlocks(ids, to, &tap));
  c.wire(lanes.group, kMainPort, tap.group, kMainPort);
  const SpreadRoles sp = spread(c, so);
  const WireId drive = law ? c.wire(sp.group, "y", tap.time, kValueParam, *law, amount) : c.addAfter(sp.group, "y", tap.time);
  c.out(c.lanes(LaneModule::Merge, so.lanes, tap.group, kMainPort).group, kMainPort);
  tc.song.place(c.set);
  tc.drive = tc.song.idOf(drive);
}

// Each lane's impulse, delayed by `samples[i]` (fractional: the read interpolates), is on its ear and nowhere else:
// what the ear holds around it sums to the lane's gain and its centre of mass is the delay.
void checkImpulses(const Rendered& r, const Base& b0, const std::vector<double>& samples) {
  const double g = laneMergeGain(static_cast<uint32_t>(samples.size())) * b0.gain;
  std::vector<uint8_t> near(r.L.size(), 0);
  for (size_t i = 0; i < samples.size(); ++i) {
    CAPTURE(i);
    CAPTURE(samples[i]);
    const std::vector<float>& ear = i % 2 == 0 ? r.L : r.R;
    const std::vector<float>& other = i % 2 == 0 ? r.R : r.L;
    const long long first = static_cast<long long>(b0.index) + static_cast<long long>(std::floor(samples[i])) - 3;
    REQUIRE(first >= 0);
    REQUIRE(static_cast<size_t>(first) + 8 <= ear.size());
    double sum = 0.0, moment = 0.0, cross = 0.0;
    for (long long n = first; n < first + 8; ++n) {
      sum += ear[static_cast<size_t>(n)];
      moment += ear[static_cast<size_t>(n)] * static_cast<double>(n - static_cast<long long>(b0.index));
      cross = std::max(cross, static_cast<double>(std::fabs(other[static_cast<size_t>(n)])));
      near[static_cast<size_t>(n)] = 1;
    }
    CHECK(sum == doctest::Approx(g).epsilon(5e-3));
    CHECK(std::fabs(moment / sum - samples[i]) < 0.25);
    CHECK(cross < 2e-3);
  }
  double rest = 0.0;
  for (size_t n = 0; n < r.L.size(); ++n)
    if (near[n] == 0) rest = std::max({rest, static_cast<double>(std::fabs(r.L[n])), static_cast<double>(std::fabs(r.R[n]))});
  CHECK(rest < 2e-3);
}

// The value block named `name` of a block set at knob position `position`.
void setKnob(BlockSet& set, std::string_view name, double position) {
  for (DevicePtr& d : set.devices)
    if (isValueDevice(*d) && d->name == name) {
      auto c = std::make_shared<Device>(*d);
      c->params = {DeviceValue{std::string(kValueParam), position}};
      d = std::move(c);
      return;
    }
  FAIL("no value block " << name);
}
DeviceId blockNamed(const BlockSet& set, std::string_view name) {
  for (const DevicePtr& d : set.devices)
    if (d->name == name) return d->id;
  FAIL("no block " << name);
  return {};
}

}  // namespace

TEST_CASE("spread: into a Delay Tap's Time on a lane cable it is 8 delay times — after the curve, Raw and Depth wires, every shape") {
  const Base b0 = base();
  const dsp::Curve timeCurve = delayTimeCurve();
  struct Law {
    const char* name;
    std::optional<WireLaw> law;  // nullopt: after the curve, in seconds
    double amount;
  };
  const Law laws[] = {{"seconds", std::nullopt, 1.0}, {"raw", WireLaw::Raw, 1.0}, {"depth", WireLaw::Depth, 0.5}};
  const SpreadShape shapes[] = {SpreadShape::Even, SpreadShape::Random, SpreadShape::Scatter};
  for (const Law& law : laws)
    for (const SpreadShape shape : shapes) {
      CAPTURE(law.name);
      CAPTURE(spreadShapeName(shape));
      SpreadOptions so;
      so.lanes = 8;
      so.shape = shape;
      so.seed = 3;
      double knob = 0.0;
      if (!law.law) {  // seconds: 100 … 800 samples
        so.minCurve = so.maxCurve = dsp::curvePreset(dsp::CurvePreset::Linear, 0.0, 0.1);
        so.min = 100.0 / kRate;
        so.max = 800.0 / kRate;
      } else {  // knob travel on the Tap's bent Time curve (Min and Max on the default 0 … 1)
        so.min = law.law == WireLaw::Depth ? 0.04 : 0.02;
        so.max = law.law == WireLaw::Depth ? 0.18 : 0.09;
        knob = 0.005;
      }
      TapCase tc;
      tapCase(tc, so, knob, law.law, law.amount);
      CHECK(laneWidths(*tc.song.store.current()).of(tc.drive) == 8);
      const Rendered r = render(tc.song, 96, {tc.drive, tc.song.mixerLink()});
      CAPTURE(r.error);
      CAPTURE(r.cut[0]);
      CAPTURE(r.cut[1]);
      CHECK(r.error.empty());
      CHECK(r.cut[0].empty());
      CHECK(r.cut[1].empty());
      std::vector<double> samples;
      for (const double v : laneValues(shape, 8, so.seed, so.min, so.max)) {
        const double seconds = !law.law ? dsp::evalCurve(timeCurve, knob) + v : dsp::evalCurve(timeCurve, knob + law.amount * v);
        samples.push_back(seconds * kRate);
      }
      // (The cases are built so that the lanes are a few samples apart on each ear and all inside the render.)
      REQUIRE(*std::max_element(samples.begin(), samples.end()) < 1800.0);
      REQUIRE(*std::min_element(samples.begin(), samples.end()) > 20.0);
      checkImpulses(r, b0, samples);
      if (!law.law && shape == SpreadShape::Even) {
        // Even: 100, 200, … 800 samples.
        for (size_t i = 0; i < 8; ++i) CHECK(samples[i] == doctest::Approx(100.0 * static_cast<double>(i + 1)).epsilon(1e-5));
        // The JIT renders it as the interpreter does.
        const Rendered j = render(tc.song, 96, {}, true);
        CHECK(j.error.empty());
        double diff = 0.0;
        for (size_t n = 0; n < r.L.size(); ++n)
          diff = std::max({diff, std::fabs(static_cast<double>(j.L[n]) - r.L[n]), std::fabs(static_cast<double>(j.R[n]) - r.R[n])});
        MESSAGE("Spread into 8 delay lines, interpreter vs JIT: max |diff| = " << diff);
        CHECK(diff < 1e-6);
      }
    }
}

TEST_CASE("spread: the render follows setSpread (shape, then N with the lane modules)") {
  const Base b0 = base();
  SpreadOptions so;
  so.lanes = 8;
  so.minCurve = so.maxCurve = dsp::curvePreset(dsp::CurvePreset::Linear, 0.0, 0.1);
  so.min = 100.0 / kRate;
  so.max = 800.0 / kRate;
  TapCase tc;
  tapCase(tc, so, 0.0, std::nullopt, 1.0);
  DocumentStore& st = tc.song.store;
  DeviceId sp;
  forEachDevice(*st.current(), [&](const Device& d, const Track&) {
    if (spreadInfo(*st.current(), d.id)) sp = d.id;
  });
  REQUIRE(sp.valid());
  ops::SpreadChange c;
  c.shape = SpreadShape::Scatter;
  auto e = ops::setSpread(*st.current(), st.ids(), sp, c);
  REQUIRE(e.ok());
  REQUIRE(st.dispatch(e->command).ok());
  const Rendered r = render(tc.song, 96, {tc.drive});
  CHECK(r.error.empty());
  CHECK(r.cut[0].empty());
  std::vector<double> samples;
  for (const double v : laneValues(SpreadShape::Scatter, 8, so.seed, so.min, so.max)) samples.push_back(v * kRate);
  checkImpulses(r, b0, samples);
  // Its N alone to 4: 4 lanes meet the Tap's 8 — the usual width refusal: ONE cable is cut with a reason naming the
  // lanes. (FD.2's blame puts it where the two widths meet, which is inside the Tap — its time → delay cable — not on
  // the Spread's own cable: QUESTIONS Q?-FD.3-c.)
  // (FD.9: ops::setLaneCount — the N chip — now sets the whole lane cable, so it can no longer make this mismatch;
  // setSpread is the one-module op, and a document that holds two counts is still refused like this.)
  ops::SpreadChange four;
  four.lanes = 4;
  auto n4 = ops::setSpread(*st.current(), st.ids(), sp, four);
  REQUIRE(n4.ok());
  REQUIRE(st.dispatch(n4->command).ok());
  std::vector<WireId> all;
  for (const Wire& w : wiresOf(*st.current())) all.push_back(w.id);
  const Rendered cut = render(tc.song, 96, all);
  CHECK(cut.error.empty());
  uint32_t cuts = 0;
  for (size_t i = 0; i < all.size(); ++i)
    if (!cut.cut[i].empty()) {
      ++cuts;
      const Wire* w = findWire(*st.current(), all[i]);
      MESSAGE("a 4-lane Spread into a Tap on 8 lanes: wire " << all[i].value << " (from " << w->from.value << " '" << w->port << "' to "
                                                              << w->to.value << " '" << w->param << "'; the Spread's cable is "
                                                              << tc.drive.value << "): " << cut.cut[i]);
      CHECK(cut.cut[i].find("lanes") != std::string::npos);
    }
  CHECK(cuts == 1);
}

TEST_CASE("spread: into a Phase Accumulator's Phase and into the LFO's Phase it is N phases") {
  const Base b0 = base();
  const std::vector<double> phases = laneValues(SpreadShape::Even, 4, 0, 0.1, 0.7);  // 0.1, 0.3, 0.5, 0.7
  const double g = laneMergeGain(4) * b0.gain;
  SpreadOptions so;
  so.lanes = 4;
  so.min = 0.1;
  so.max = 0.7;
  constexpr size_t kAt = 4200;  // settled
  {  // A free Phase Accumulator at 0 Hz, amplitude × 1: its output is its phase — per lane.
    Song s;
    IdSource ids;
    Circuit c(ids);
    PhaseAccumulatorOptions po;
    po.inGroup = c.group;
    PhaseAccumulatorRoles pa;
    c.take(phaseAccumulatorBlocks(ids, po, &pa));
    const SpreadRoles sp = spread(c, so);
    const WireId drive = c.wire(sp.group, "y", pa.phase, kValueParam);
    c.out(c.lanes(LaneModule::Merge, 4, pa.group, kMainPort).group, kMainPort);
    s.place(c.set);
    CHECK(laneWidths(*s.store.current()).of(s.idOf(drive)) == 4);
    const Rendered r = render(s, 70, {s.idOf(drive), s.mixerLink()});
    CAPTURE(r.error);
    CAPTURE(r.cut[0]);
    CAPTURE(r.cut[1]);
    CHECK(r.error.empty());
    CHECK(r.cut[0].empty());
    CHECK(r.cut[1].empty());
    CHECK(r.L[kAt] == doctest::Approx(g * (phases[0] + phases[2])).epsilon(1e-4));
    CHECK(r.R[kAt] == doctest::Approx(g * (phases[1] + phases[3])).epsilon(1e-4));
  }
  {  // The LFO (a sine at its slowest rate, 0.01 Hz): offset + depth · sine(phase + phase_i) per lane.
    Song s;
    IdSource ids;
    Circuit c(ids);
    StockModuleOptions lo;
    lo.inGroup = c.group;
    BlockSet lfo = lfoBlocks(ids, lo);
    setKnob(lfo, "Rate", 0.0);
    const DeviceId lfoGroup = lfo.devices.front()->id, phase = blockNamed(lfo, "Phase");
    c.take(std::move(lfo));
    const SpreadRoles sp = spread(c, so);
    const WireId drive = c.wire(sp.group, "y", phase, kValueParam);
    c.out(c.lanes(LaneModule::Merge, 4, lfoGroup, kMainPort).group, kMainPort);
    s.place(c.set);
    CHECK(laneWidths(*s.store.current()).of(s.idOf(drive)) == 4);
    const Rendered r = render(s, 70, {s.idOf(drive), s.mixerLink()});
    CAPTURE(r.error);
    CAPTURE(r.cut[0]);
    CAPTURE(r.cut[1]);
    CHECK(r.error.empty());
    CHECK(r.cut[0].empty());
    CHECK(r.cut[1].empty());
    const double ph = 0.01 * static_cast<double>(kAt) / kRate;  // the free phase by then (0.0009 cycles)
    auto wave = [&](double p) { return std::sin(2.0 * std::numbers::pi * (ph + p)); };
    CHECK(std::fabs(r.L[kAt] - g * (wave(phases[0]) + wave(phases[2]))) < 3e-3);
    CHECK(std::fabs(r.R[kAt] - g * (wave(phases[1]) + wave(phases[3]))) < 3e-3);
    // (Not one phase on every lane: that would be 2 g sin(2 pi (ph + p)) on both ears.)
    CHECK(std::fabs(r.L[kAt] - r.R[kAt]) > 0.5 * g);
  }
}
