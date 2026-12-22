// FD.10 / FD.11 (docs/plans/FD.md "FD.11"; lanes.h "Lane tabs"; lower.h "Lane tabs"): PER-LANE OFFSETS through the link
// (the interpreter; every block inside RtScope; a lane = clamp01(All + its offset) through the control's curve atom):
//   - an EQ Band on 8 lanes with 8 hand-set frequencies renders what 8 mono EQ Bands at those frequencies render, to
//     float rounding (8 different signals: one per lane)
//   - a Low Pass with four hand-set lanes (0–3) and four that follow All: each lane its own mono path, to float rounding
//   - a lane cable into the control adds on top: a Delay Tap's Time with 8 lane overrides and a Pack of 8 times wired into
//     it (Units): lane i is delayed by its override plus its cable's time
//   - a change of an offset while it plays is a param write: no compile; the edited lane changes, a neighbour is the
//     unedited render bit for bit
//   - FD.11 the master page: All automated (a lane on the Frequency block) moves every lane — a Low Pass on 8 lanes with
//     offsets renders what 8 mono Low Passes at clamp01(automated All + offset) render (one lane clamped at the top);
//     an edit of All while it plays is a param write (no compile) that moves every lane
//   - FD.12 a live spread: an EQ Band on 8 lanes with an Even spread on its frequency renders what 8 mono bands at
//     clamp01(All + lo + (hi - lo) * i / 7) render (All stored, and All automated: the range moves with it); an end moved
//     while it plays is a param write (no compile): the other end's lane is the unedited render bit for bit
#include <doctest/doctest.h>

#include <algorithm>
#include <cstring>
#include <functional>
#include <optional>

#include "lanes_fixture.h"
#include "pq/document/edit_lanes.h"
#include "pq/document/edit_panels.h"
#include "pq/document/modules_effects.h"
#include "pq/document/modules_eq.h"
#include "pq/document/modules_lanes.h"

using namespace pq;
using namespace pq::doc;
using namespace lanes_fixture;

namespace {

// Lane i's signal: a ramp at its own rate (a sustained signal: a filter's state matters at every sample).
DeviceId ramp(Circuit& c, uint32_t i) {
  const DeviceId ph = c.atom("phasor");
  c.wire(c.konst(97.0 + 61.0 * i), kValueOutput, ph, "hz");
  return ph;
}
// The eight as one lane cable (a Pack of 8): the Pack's group.
DeviceId ramps8(Circuit& c) {
  const LaneModuleRoles p = c.lanes(LaneModule::Pack, 8);
  for (uint32_t i = 0; i < 8; ++i) c.wire(ramp(c, i), "out", p.lane[i], "x");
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

// Lanes of a block of the set (before it is placed) at knob positions (lane → position): each its offset from the
// block's All (FD.11).
void setLanes(Circuit& c, DeviceId block, const std::vector<std::pair<uint32_t, double>>& lanes) {
  for (DevicePtr& d : c.set.devices) {
    if (d->id != block) continue;
    auto n = std::make_shared<Device>(*d);
    const DeviceValue* all = d->param(kValueParam);
    for (const auto& [lane, pos] : lanes)
      n->params.push_back(DeviceValue{laneParamName(kValueParam, lane), pos - (all != nullptr ? all->value : 0.0)});
    std::sort(n->params.begin(), n->params.end(), [](const DeviceValue& a, const DeviceValue& b) { return a.name < b.name; });
    d = std::move(n);
    return;
  }
  FAIL("no such block in the set");
}

// An EQ band of `type` at `hz` on (`in`, `port`); `frequency`: its Frequency block.
DeviceId band(Circuit& c, DeviceId in, std::string_view port, uint32_t type, double hz, DeviceId* frequency = nullptr) {
  EqBandOptions eo;
  eo.inGroup = c.group;
  eo.type = type;
  eo.freqHz = hz;
  BlockSet b = eqBandBlocks(c.ids, eo);
  const DeviceId g = b.devices.front()->id;
  if (frequency != nullptr)
    for (const DevicePtr& d : b.devices)
      if (bandRole(*d) == BandRole::Frequency) *frequency = d->id;
  c.take(std::move(b));
  c.wire(in, port, g, kMainPort);
  return g;
}
// The Frequency knob position a band made at `hz` stores (the builder's own conversion).
double frequencyPosition(double hz) {
  IdSource ids;
  EqBandOptions eo;
  eo.freqHz = hz;
  for (const DevicePtr& d : eqBandBlocks(ids, eo).devices)
    if (bandRole(*d) == BandRole::Frequency) return d->param(kValueParam)->value;
  FAIL("no Frequency block");
  return 0.0;
}

bool sameBits(const std::vector<float>& a, const std::vector<float>& b) {
  return a.size() == b.size() && std::memcmp(a.data(), b.data(), a.size() * sizeof(float)) == 0;
}
double maxDiff(const std::vector<float>& a, const std::vector<float>& b) {
  double d = 0.0;
  for (size_t i = 0; i < a.size() && i < b.size(); ++i) d = std::max(d, std::fabs(static_cast<double>(a[i]) - b[i]));
  return d;
}

constexpr uint32_t kLowPass = 0, kBell = 4;

// A filter on the 8 ramps, with per-lane frequencies `hz` (lane → Hz; the others follow `all`): the eight lanes it
// renders (four renders of two lanes) against eight mono bands at each lane's frequency.
void checkAgainstMono(uint32_t type, double all, const std::vector<std::pair<uint32_t, double>>& hz) {
  std::vector<std::pair<uint32_t, double>> positions;
  for (const auto& [lane, f] : hz) positions.emplace_back(lane, frequencyPosition(f));
  auto hzOf = [&](uint32_t lane) {
    for (const auto& [l, f] : hz)
      if (l == lane) return f;
    return all;
  };
  for (uint32_t pair = 0; pair < 4; ++pair) {
    CAPTURE(pair);
    Song lanes;
    {
      IdSource ids;
      Circuit c(ids);
      DeviceId freq;
      const DeviceId b = band(c, ramps8(c), kMainPort, type, all, &freq);
      setLanes(c, freq, positions);
      takeLanes(c, b, kMainPort, 2 * pair, 2 * pair + 1);
      lanes.place(c.set);
    }
    const Rendered got = render(lanes, 60);
    REQUIRE(got.error.empty());
    Song mono;
    {
      IdSource ids;
      Circuit c(ids);
      const DeviceId p = c.atom("pack");
      for (uint32_t k = 0; k < 2; ++k) {
        const uint32_t lane = 2 * pair + k;
        const DeviceId f = band(c, ramp(c, lane), "out", type, hzOf(lane));
        c.wire(f, kMainPort, p, k == 0 ? "in0" : "in1");
      }
      c.out(p, "out");
      mono.place(c.set);
    }
    const Rendered ref = render(mono, 60);
    REQUIRE(ref.error.empty());
    REQUIRE(peak(ref.L) > 0.01);
    REQUIRE(peak(ref.R) > 0.01);
    MESSAGE("lanes " << 2 * pair << ", " << 2 * pair + 1 << ": max |lane - mono| = " << std::max(maxDiff(got.L, ref.L), maxDiff(got.R, ref.R)));
    // FD.11: a lane is float(All) + float(offset) through the control's curve atom, the mono band's value the curve
    // evaluated off-thread: equal up to float rounding (QUESTIONS Q?-FD.11-a), not bit for bit.
    CHECK(std::max(maxDiff(got.L, ref.L), maxDiff(got.R, ref.R)) < 1e-5);
  }
}

}  // namespace

TEST_CASE("lane tabs: an EQ Band on 8 lanes with 8 hand-set frequencies is 8 mono EQ Bands (to float rounding)") {
  checkAgainstMono(kLowPass, 1000.0, {{0, 180.0}, {1, 260.0}, {2, 410.0}, {3, 650.0}, {4, 1100.0}, {5, 1900.0}, {6, 3300.0}, {7, 5800.0}});
}

TEST_CASE("lane tabs: a Low Pass with four hand-set lanes and four that follow All is each lane's own mono path (to float rounding)") {
  checkAgainstMono(kLowPass, 700.0, {{0, 200.0}, {1, 3000.0}, {2, 450.0}, {3, 9000.0}});
}

TEST_CASE("lane tabs: a lane cable into the control adds on top — lane i delayed by its override plus its cable's time") {
  const Base b0 = base();
  // Each lane's own Time (an override; lane 2 follows All's 40 samples) and the cable's 8 times on top.
  const std::vector<double> own = {100.0, 150.0, 40.0, 260.0, 310.0, 370.0, 430.0, 480.0};
  const std::vector<double> cable = {7.0, 11.0, 13.0, 17.0, 19.0, 23.0, 29.0, 31.0};
  Song s;
  IdSource ids;
  Circuit c(ids);
  const LaneModuleRoles lanes = c.lanes(LaneModule::Lanes, 8, c.impulse());
  DelayTapRoles tap = c.delayTap(lanes.group, kMainPort, 40.0 / kRate);
  std::vector<double> seconds;
  for (const double n : cable) seconds.push_back(n / kRate);
  (void)c.addAfter(c.laneValues(seconds), kMainPort, tap.time);
  std::vector<std::pair<uint32_t, double>> over;
  for (uint32_t i = 0; i < 8; ++i)
    if (i != 2) over.emplace_back(i, dsp::curvePosition(delayTimeCurve(), own[i] / kRate, 0.0));
  setLanes(c, tap.time, over);
  c.out(c.lanes(LaneModule::Merge, 8, tap.group, kMainPort).group, kMainPort);
  s.place(c.set);
  const Rendered r = render(s, 90);
  CAPTURE(r.error);
  REQUIRE(r.error.empty());
  const double g = laneMergeGain(8) * b0.gain;
  for (size_t i = 0; i < 8; ++i) {
    CAPTURE(i);
    // The Time curve gives the override's seconds to float precision: the read lands within a sample of it.
    const double at = static_cast<double>(b0.index) + own[i] + cable[i];
    const std::vector<float>& ear = i % 2 == 0 ? r.L : r.R;
    double energyNear = 0.0;
    for (size_t k = static_cast<size_t>(at) - 1; k <= static_cast<size_t>(at) + 2; ++k) energyNear += std::fabs(ear[k]);
    CHECK(energyNear == doctest::Approx(g).epsilon(2e-2));
    CHECK(std::fabs(ear[static_cast<size_t>(b0.index + own[i])]) < 2e-3);  // not at its own time alone
  }
}

TEST_CASE("lane tabs: an override changed while it plays is a param write — no compile; only that lane changes") {
  constexpr uint32_t kBefore = 30, kAfter = 30;
  auto build = [](Song& s, DeviceId& freqOut) {
    IdSource ids;
    Circuit c(ids);
    DeviceId freq;
    const DeviceId b = band(c, ramps8(c), kMainPort, kBell, 800.0, &freq);
    setLanes(c, freq, {{3, frequencyPosition(500.0)}, {4, frequencyPosition(2500.0)}});
    takeLanes(c, b, kMainPort, 3, 4);
    s.place(c.set);
    // The pasted Frequency block: the only value block with lane overrides.
    forEachDevice(*s.store.current(), [&](const Device& d, const Track&) {
      if (isValueDevice(d) && laneOffsetMask(d) != 0) freqOut = d.id;
    });
    REQUIRE(freqOut.valid());
  };
  // The Bell has gain 0 dB by default: give it some so a frequency change is heard.
  auto boost = [](Song& s) {
    forEachDevice(*s.store.current(), [&](const Device& d, const Track&) {
      if (isValueDevice(d) && bandRole(d) == BandRole::Gain) {
        const dsp::Curve* c = d.curve(kValueParam);
        REQUIRE(c != nullptr);
        REQUIRE(s.store.dispatch(SetDeviceParam{d.id, std::string(kValueParam), dsp::curvePosition(*c, dsp::curveOutput(*c, 12.0), 0.0)}).ok());
      }
    });
  };
  auto play = [&](bool edit, uint64_t& compilesBefore, uint64_t& compilesAfter) {
    Song s;
    DeviceId freq;
    build(s, freq);
    boost(s);
    Player p(s.store.current());
    const ListenerId sub = s.store.subscribe([&](const StoreEvent& e) { p.link->onDocumentChange(e); });
    std::vector<float> L, R;
    p.run(kBefore, L, R);
    p.link->flush();
    compilesBefore = p.link->stats().compiles;
    if (edit) {
      auto e = ops::setLaneParam(*s.store.current(), freq, 3, frequencyPosition(4000.0));
      REQUIRE_MESSAGE(e.ok(), (e.ok() ? std::string() : e.error().message));
      REQUIRE(s.store.dispatch(e->command).ok());
      p.link->flush();
    }
    compilesAfter = p.link->stats().compiles;
    p.run(kAfter, L, R);
    CHECK(p.link->lastError().empty());
    s.store.unsubscribe(sub);
    return std::make_pair(L, R);
  };
  uint64_t a0 = 0, a1 = 0, b0 = 0, b1 = 0;
  const auto [L0, R0] = play(false, a0, a1);
  const auto [L1, R1] = play(true, b0, b1);
  CHECK(b1 == b0);  // no compile for the edit
  REQUIRE(peak(L0) > 0.01);
  // Lane 4 (R) is the unedited render bit for bit; lane 3 (L) is until the edit and differs after it.
  CHECK(sameBits(R0, R1));
  const size_t cut = static_cast<size_t>(kBefore) * kBlock;
  CHECK(std::memcmp(L0.data(), L1.data(), cut * sizeof(float)) == 0);
  double after = 0.0;
  for (size_t i = cut; i < L0.size(); ++i) after = std::max(after, std::fabs(static_cast<double>(L0[i]) - L1[i]));
  CHECK(after > 1e-3);
}

namespace {
// FD.11: a Low Pass on the 8 ramps with lane offsets (lane → offset, from a stored All of `stored`), All driven to `all`
// (an automation lane holding it, or an edit while it plays), against 8 mono Low Passes at clamp01(all + offset).
struct MasterCase {
  double stored = 0.2, all = 0.62;
  std::vector<std::pair<uint32_t, double>> offsets = {{0, -0.3}, {2, 0.15}, {5, 0.5}, {7, -0.05}};  // lane 6: clamped at 1
  double offsetOf(uint32_t lane) const {
    for (const auto& [l, o] : offsets)
      if (l == lane) return o;
    return 0.0;
  }
};
// The lanes song (lanes `a`, `b` out); `freq`: the pasted Frequency block.
void lanesSong(Song& s, const MasterCase& mc, uint32_t a, uint32_t b, DeviceId& freq) {
  IdSource ids;
  Circuit c(ids);
  DeviceId f;
  const DeviceId g = band(c, ramps8(c), kMainPort, kLowPass, 1000.0, &f);
  for (DevicePtr& d : c.set.devices) {
    if (d->id != f) continue;
    auto n = std::make_shared<Device>(*d);
    for (DeviceValue& v : n->params)
      if (v.name == kValueParam) v.value = mc.stored;
    for (const auto& [lane, o] : mc.offsets) n->params.push_back(DeviceValue{laneParamName(kValueParam, lane), o});
    std::sort(n->params.begin(), n->params.end(), [](const DeviceValue& x, const DeviceValue& y) { return x.name < y.name; });
    d = std::move(n);
  }
  takeLanes(c, g, kMainPort, a, b);
  s.place(c.set);
  forEachDevice(*s.store.current(), [&](const Device& d, const Track&) {
    if (isValueDevice(d) && laneOffsetMask(d) != 0) freq = d.id;
  });
  REQUIRE(freq.valid());
}
// Mono Low Passes for lanes `a`, `b` at clamp01(all + offset).
Rendered monoRender(const MasterCase& mc, uint32_t a, uint32_t b, uint32_t blocks) {
  Song mono;
  IdSource ids;
  Circuit c(ids);
  const DeviceId p = c.atom("pack");
  for (uint32_t k = 0; k < 2; ++k) {
    const uint32_t lane = k == 0 ? a : b;
    DeviceId f;
    const DeviceId g = band(c, ramp(c, lane), "out", kLowPass, 1000.0, &f);
    for (DevicePtr& d : c.set.devices) {
      if (d->id != f) continue;
      auto n = std::make_shared<Device>(*d);
      for (DeviceValue& v : n->params)
        if (v.name == kValueParam) v.value = std::clamp(mc.all + mc.offsetOf(lane), 0.0, 1.0);
      d = std::move(n);
    }
    c.wire(g, kMainPort, p, k == 0 ? "in0" : "in1");
  }
  c.out(p, "out");
  mono.place(c.set);
  return render(mono, blocks);
}
double maxDiffFrom(const std::vector<float>& a, const std::vector<float>& b, size_t from) {
  double d = 0.0;
  for (size_t i = from; i < a.size() && i < b.size(); ++i) d = std::max(d, std::fabs(static_cast<double>(a[i]) - b[i]));
  return d;
}
}  // namespace

TEST_CASE("lane tabs (FD.11): All automated moves every lane — a Low Pass on 8 lanes with offsets is 8 mono Low Passes at All + offset") {
  const MasterCase mc;
  constexpr uint32_t kBlocks = 60;
  for (uint32_t pair = 0; pair < 4; ++pair) {
    CAPTURE(pair);
    const uint32_t a = 2 * pair, b = 2 * pair + 1;
    Song s;
    DeviceId freq;
    lanesSong(s, mc, a, b, freq);
    // An automation lane on All holding mc.all (a lane holds knob positions, GU.1); the stored All is elsewhere.
    auto lane = std::make_shared<AutomationLane>();
    lane->id = s.store.ids().lane();
    lane->param = ParamRef::device(freq, std::string(kValueParam));
    lane->paramName = std::string(kValueParam);
    lane->points = {Breakpoint{0, static_cast<float>(mc.all), 0.0f, s.store.ids().breakpoint()}};
    REQUIRE(s.store.dispatch(AddAutomationLane{s.track, lane}).ok());
    const Rendered got = render(s, kBlocks);
    REQUIRE(got.error.empty());
    const Rendered ref = monoRender(mc, a, b, kBlocks);
    REQUIRE(ref.error.empty());
    REQUIRE(peak(ref.L) > 0.01);
    REQUIRE(peak(ref.R) > 0.01);
    // (The second half: the first blocks may still ramp from the stored All to the automated one.)
    const size_t from = got.L.size() / 2;
    const double diff = std::max(maxDiffFrom(got.L, ref.L, from), maxDiffFrom(got.R, ref.R, from));
    MESSAGE("lanes " << a << ", " << b << ": max |lane - mono| = " << diff);
    CHECK(diff < 1e-5);
  }
}

TEST_CASE("lane tabs (FD.11): an edit of All while it plays is a param write — no compile; every lane moves to All + offset") {
  const MasterCase mc;
  constexpr uint32_t kBefore = 20, kAfter = 60;
  const uint32_t a = 4, b = 5;  // lane 5 (index 5) clamps at the top after the edit
  Song s;
  DeviceId freq;
  lanesSong(s, mc, a, b, freq);
  Player p(s.store.current());
  const ListenerId sub = s.store.subscribe([&](const StoreEvent& e) { p.link->onDocumentChange(e); });
  std::vector<float> L, R;
  p.run(kBefore, L, R);
  p.link->flush();
  const uint64_t compiles = p.link->stats().compiles;
  auto e = ops::setDeviceParam(*s.store.current(), freq, std::string(kValueParam), mc.all);
  REQUIRE(e.ok());
  REQUIRE(s.store.dispatch(e->command).ok());
  p.link->flush();
  CHECK(p.link->stats().compiles == compiles);  // a param write
  p.run(kAfter, L, R);
  CHECK(p.link->lastError().empty());
  s.store.unsubscribe(sub);
  const Rendered ref = monoRender(mc, a, b, kBefore + kAfter);
  REQUIRE(ref.error.empty());
  const size_t from = L.size() - static_cast<size_t>(kAfter / 2) * kBlock;
  const double diff = std::max(maxDiffFrom(L, ref.L, from), maxDiffFrom(R, ref.R, from));
  MESSAGE("lanes " << a << ", " << b << " after the edit: max |lane - mono| = " << diff);
  CHECK(diff < 1e-5);
}

// ---- FD.12: a control's live spread through the link (lanes.h "Lane tabs"; lower.h "Lane tabs") ----------------------

namespace {
// An EQ Band (`type`) on the 8 ramps whose Frequency has a spread lo .. hi (shape Even) around a stored All of
// `stored` (knob positions), lanes `a`, `b` out; `freq`: the pasted Frequency block.
struct SpreadCase {
  uint32_t type = kLowPass;
  double stored = 0.3, lo = -0.25, hi = 0.3;
  double lane(double all, uint32_t i) const { return std::clamp(all + lo + (hi - lo) * static_cast<double>(i) / 7.0, 0.0, 1.0); }
};
void spreadSong(Song& s, const SpreadCase& sc, uint32_t a, uint32_t b, DeviceId& freq) {
  IdSource ids;
  Circuit c(ids);
  DeviceId f;
  const DeviceId g = band(c, ramps8(c), kMainPort, sc.type, 1000.0, &f);
  for (DevicePtr& d : c.set.devices) {
    if (d->id != f) continue;
    auto n = std::make_shared<Device>(*d);
    for (DeviceValue& v : n->params)
      if (v.name == kValueParam) v.value = sc.stored;
    n->params.push_back(DeviceValue{laneSpreadParamName(kValueParam, LaneSpreadPart::Lo), sc.lo});
    n->params.push_back(DeviceValue{laneSpreadParamName(kValueParam, LaneSpreadPart::Hi), sc.hi});
    std::sort(n->params.begin(), n->params.end(), [](const DeviceValue& x, const DeviceValue& y) { return x.name < y.name; });
    d = std::move(n);
  }
  takeLanes(c, g, kMainPort, a, b);
  s.place(c.set);
  forEachDevice(*s.store.current(), [&](const Device& d, const Track&) {
    if (isValueDevice(d) && laneSpread(d).on) freq = d.id;
  });
  REQUIRE(freq.valid());
}
// Mono bands for lanes `a`, `b`, their Frequency at knob position pos(lane).
Rendered monoAt(uint32_t type, uint32_t a, uint32_t b, uint32_t blocks, const std::function<double(uint32_t)>& pos) {
  Song mono;
  IdSource ids;
  Circuit c(ids);
  const DeviceId p = c.atom("pack");
  for (uint32_t k = 0; k < 2; ++k) {
    const uint32_t lane = k == 0 ? a : b;
    DeviceId f;
    const DeviceId g = band(c, ramp(c, lane), "out", type, 1000.0, &f);
    for (DevicePtr& d : c.set.devices) {
      if (d->id != f) continue;
      auto n = std::make_shared<Device>(*d);
      for (DeviceValue& v : n->params)
        if (v.name == kValueParam) v.value = pos(lane);
      d = std::move(n);
    }
    c.wire(g, kMainPort, p, k == 0 ? "in0" : "in1");
  }
  c.out(p, "out");
  mono.place(c.set);
  return render(mono, blocks);
}
}  // namespace

TEST_CASE("lane spread (FD.12): an EQ Band on 8 lanes with an Even spread on its frequency is 8 mono EQ Bands at those frequencies; All automated moves the range") {
  const SpreadCase sc;
  constexpr uint32_t kBlocks = 60;
  for (const bool automated : {false, true}) {
    CAPTURE(automated);
    const double all = automated ? 0.55 : sc.stored;  // automated: lane 8 (0.55 + 0.3) stays below the top
    for (uint32_t pair = 0; pair < 4; ++pair) {
      CAPTURE(pair);
      const uint32_t a = 2 * pair, b = 2 * pair + 1;
      Song s;
      DeviceId freq;
      spreadSong(s, sc, a, b, freq);
      if (automated) {  // an automation lane on All holding `all` (knob positions, GU.1); the stored All is elsewhere
        auto lane = std::make_shared<AutomationLane>();
        lane->id = s.store.ids().lane();
        lane->param = ParamRef::device(freq, std::string(kValueParam));
        lane->paramName = std::string(kValueParam);
        lane->points = {Breakpoint{0, static_cast<float>(all), 0.0f, s.store.ids().breakpoint()}};
        REQUIRE(s.store.dispatch(AddAutomationLane{s.track, lane}).ok());
      }
      const Rendered got = render(s, kBlocks);
      REQUIRE(got.error.empty());
      const Rendered ref = monoAt(sc.type, a, b, kBlocks, [&](uint32_t i) { return sc.lane(all, i); });
      REQUIRE(ref.error.empty());
      REQUIRE(peak(ref.L) > 0.01);
      REQUIRE(peak(ref.R) > 0.01);
      // (Automated: the second half — the first blocks may still ramp from the stored All.)
      const size_t from = automated ? got.L.size() / 2 : 0;
      const double diff = std::max(maxDiffFrom(got.L, ref.L, from), maxDiffFrom(got.R, ref.R, from));
      MESSAGE("lanes " << a << ", " << b << ": max |lane - mono| = " << diff);
      // (float(All) + float(spread) through the curve atom against the curve evaluated off-thread: Q?-FD.11-a.)
      CHECK(diff < 1e-5);
    }
  }
}

TEST_CASE("lane spread (FD.12): an end moved while it plays is a param write - no compile; lane 8 (the high end) moves, lane 1 (the low end: lo + (hi - lo) * 0) is the unedited render bit for bit") {
  constexpr uint32_t kBefore = 20, kAfter = 40;
  SpreadCase sc;
  sc.type = kBell;
  auto play = [&](bool edit, uint64_t& before, uint64_t& after) {
    Song s;
    DeviceId freq;
    spreadSong(s, sc, 0, 7, freq);
    forEachDevice(*s.store.current(), [&](const Device& d, const Track&) {  // a Bell needs gain to be heard
      if (isValueDevice(d) && bandRole(d) == BandRole::Gain) {
        const dsp::Curve* c = d.curve(kValueParam);
        REQUIRE(c != nullptr);
        REQUIRE(s.store.dispatch(SetDeviceParam{d.id, std::string(kValueParam), dsp::curvePosition(*c, dsp::curveOutput(*c, 12.0), 0.0)}).ok());
      }
    });
    Player p(s.store.current());
    const ListenerId sub = s.store.subscribe([&](const StoreEvent& e) { p.link->onDocumentChange(e); });
    std::vector<float> L, R;
    p.run(kBefore, L, R);
    p.link->flush();
    before = p.link->stats().compiles;
    if (edit) {
      ops::LaneSpreadChange c;
      c.hi = sc.hi + 0.15;  // the high end up; the low end as it is
      auto e = ops::setLaneSpread(*s.store.current(), freq, c);
      REQUIRE_MESSAGE(e.ok(), (e.ok() ? std::string() : e.error().message));
      REQUIRE(s.store.dispatch(e->command).ok());
      p.link->flush();
    }
    after = p.link->stats().compiles;
    p.run(kAfter, L, R);
    CHECK(p.link->lastError().empty());
    s.store.unsubscribe(sub);
    return std::make_pair(L, R);
  };
  uint64_t a0 = 0, a1 = 0, b0 = 0, b1 = 0;
  const auto [L0, R0] = play(false, a0, a1);
  const auto [L1, R1] = play(true, b0, b1);
  CHECK(b1 == b0);  // no compile for the edit
  REQUIRE(peak(L0) > 0.01);
  CHECK(sameBits(L0, L1));  // lane 1: the low end, unmoved
  const size_t cut = static_cast<size_t>(kBefore) * kBlock;
  CHECK(std::memcmp(R0.data(), R1.data(), cut * sizeof(float)) == 0);
  CHECK(maxDiffFrom(R0, R1, cut) > 1e-3);
}

// SW-B-09: a spread's shape and seed set its fractions, runtime params of the lowering: a change while it plays is a
// param write (no compile), and the lanes then sound as a spread made with that shape and seed from the start.
TEST_CASE("lane spread (SW.3): a shape or seed change while it plays is a param write - no compile; the lanes then play the new fractions") {
  constexpr uint32_t kBefore = 20, kAfter = 120;
  const SpreadCase sc;
  auto play = [&](std::optional<ops::LaneSpreadChange> atStart, std::optional<ops::LaneSpreadChange> edit, uint64_t& compiles) {
    Song s;
    DeviceId freq;
    spreadSong(s, sc, 0, 7, freq);
    if (atStart) REQUIRE(s.store.dispatch(ops::setLaneSpread(*s.store.current(), freq, *atStart)->command).ok());
    Player p(s.store.current());
    const ListenerId sub = s.store.subscribe([&](const StoreEvent& e) { p.link->onDocumentChange(e); });
    std::vector<float> L, R;
    p.run(kBefore, L, R);
    p.link->flush();
    const uint64_t before = p.link->stats().compiles;
    if (edit) {
      auto e = ops::setLaneSpread(*s.store.current(), freq, *edit);
      REQUIRE_MESSAGE(e.ok(), (e.ok() ? std::string() : e.error().message));
      REQUIRE(s.store.dispatch(e->command).ok());
      p.link->flush();
    }
    compiles = p.link->stats().compiles - before;
    p.run(kAfter, L, R);
    CHECK(p.link->lastError().empty());
    s.store.unsubscribe(sub);
    return std::make_pair(L, R);
  };
  ops::LaneSpreadChange random;
  random.shape = SpreadShape::Random;
  random.seed = 5;
  ops::LaneSpreadChange seed9;
  seed9.seed = 9;
  ops::LaneSpreadChange random9 = random;
  random9.seed = 9;
  uint64_t n = 0;
  const auto [L0, R0] = play(std::nullopt, std::nullopt, n);                // Even throughout
  const auto [L1, R1] = play(std::nullopt, random, n);                      // Even, then Random seed 5
  CHECK(n == 0);
  const auto [L2, R2] = play(random, std::nullopt, n);                      // Random seed 5 from the start
  const auto [L3, R3] = play(random, seed9, n);                             // then seed 9
  CHECK(n == 0);
  const auto [L4, R4] = play(random9, std::nullopt, n);                     // seed 9 from the start
  const size_t cut = static_cast<size_t>(kBefore) * kBlock, settled = cut + 80 * kBlock;  // (the 20 ms glide; the bands' memory of it)
  REQUIRE(peak(R0) > 0.01);
  CHECK(std::memcmp(R0.data(), R1.data(), cut * sizeof(float)) == 0);  // the same until the edit
  CHECK(maxDiffFrom(R0, R1, settled) > 1e-3);                           // Even and Random differ on lane 8 …
  CHECK(maxDiffFrom(R1, R2, settled) < 1e-4);                           // … and then play what Random plays
  CHECK(maxDiffFrom(L1, L2, settled) < 1e-4);
  CHECK(maxDiffFrom(R2, R3, settled) + maxDiffFrom(L2, L3, settled) > 1e-3);  // another seed: other fractions
  CHECK(maxDiffFrom(R3, R4, settled) < 1e-4);
  CHECK(maxDiffFrom(L3, L4, settled) < 1e-4);
}
