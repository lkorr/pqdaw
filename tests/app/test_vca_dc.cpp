// VC.1 (user 2026-12-08: "we need a simple way to turn a vca into just an addition essentially; a button where there's
// a 1.0 dc signal already entered into a vca by default"; modules.h "DC IN"): the VCA's DC toggle — a constant 1 as the
// NORMAL of its signal input (model.h Wire::normal), switched on / off by the block's activator. Rendered through the
// link (every block inside RtScope, on the test builds' 2-thread chaos pool):
//   - DC on, nothing cabled into the VCA: its output IS its gain signal — the knob plus what is cabled into the gain —
//     sample for sample (a modulated gain; == the gain signal built by hand; == the VCA with a constant 1 cabled in);
//     interpreter == JIT; and the compiled unit has no op more than the gain signal alone (the multiply by the literal 1
//     is folded)
//   - DC off (the default): silence, as before; the toggle is one undo step
//   - a cable in the signal input: the normal is overridden — the same bits with DC on and off
//   - per lane: a lane cable into the gain gives one value per lane
#include <doctest/doctest.h>

#include <cstring>

#include "lanes_fixture.h"
#include "pq/document/lower.h"
#include "pq/engine/project_compile.h"
#include "pq/document/edit_devices.h"
#include "pq/document/modules.h"
#include "pq/document/modules_lanes.h"

using namespace pq;
using namespace pq::doc;
using namespace lanes_fixture;

namespace {

constexpr uint32_t kBlocks = 200;  // 12800 frames

double knob() { return dsp::curvePosition(vcaCurve(), 0.5, 0.7); }

enum class In : uint8_t { Nothing, One, Cable };
enum class Gain : uint8_t { Knob, Ramp, Lanes };

// A ramp 0 … 1 at `hz` (a phasor).
DeviceId ramp(Circuit& c, double hz) {
  const DeviceId ph = c.atom("phasor");
  c.wire(c.konst(hz), kValueOutput, ph, "hz");
  return ph;
}
const std::vector<double>& laneGains() {
  static const std::vector<double> v{0.0, 0.125, 0.25, 0.375, 0.5, 0.625, 0.75, 0.875};
  return v;
}
// The gain's modulation cabled after value block `value` (its knob's curve): nothing, a 3 Hz ramp, 8 lane values.
void modulate(Circuit& c, DeviceId value, Gain g) {
  if (g == Gain::Ramp) c.addAfter(ramp(c, 3.0), "out", value);
  if (g == Gain::Lanes) c.addAfter(c.laneValues(laneGains()), kMainPort, value);
}
void finish(Circuit& c, DeviceId from, std::string_view port, Gain g) {
  if (g == Gain::Lanes) c.out(c.lanes(LaneModule::Merge, 8, from, port).group, kMainPort);
  else c.out(from, port);
}
// The VCA (knob at 0.5) with `dc`, `in` at its signal input, `g` at its gain; the case's output is the VCA's.
void vca(Circuit& c, bool dc, In in, Gain g) {
  VcaOptions o;
  o.inGroup = c.group;
  o.value = knob();
  o.dcIn = dc;
  VcaRoles r;
  c.take(vcaBlocks(c.ids, o, &r));
  modulate(c, r.value, g);
  if (in == In::One) c.wire(c.konst(1.0), kValueOutput, r.group, kMainPort);
  if (in == In::Cable) c.wire(ramp(c, 7.0), "out", r.group, kMainPort);
  finish(c, r.group, kMainPort, g);
}
// The gain signal alone, built by hand: the same knob on the VCA's curve + the modulation.
void gainSignal(Circuit& c, Gain g) {
  const DeviceId value = c.value(vcaCurve(), knob(), "Value"), pass = c.atom("add");
  c.wire(value, kValueOutput, pass, "a");
  modulate(c, value, g);
  finish(c, pass, "out", g);
}

template <class Build>
void place(Song& s, Build&& build) {
  IdSource ids;
  Circuit c(ids);
  build(c);
  s.place(c.set);
}
template <class Build>
Rendered play(Build&& build, bool jit = false) {
  Song s;
  place(s, build);
  Rendered r = render(s, kBlocks, {}, jit);
  CHECK(r.error.empty());
  return r;
}
bool sameBits(const Rendered& a, const Rendered& b) {
  return a.L.size() == b.L.size() && !a.L.empty() && std::memcmp(a.L.data(), b.L.data(), a.L.size() * sizeof(float)) == 0 &&
         std::memcmp(a.R.data(), b.R.data(), a.R.size() * sizeof(float)) == 0;
}
// The scheduled ops of the project's units as the link compiles them.
size_t opsOf(const Project& p) {
  LowerOptions lo;
  lo.library = &playback_fixture::unitsLibrary().library();
  lo.devices = &playback_fixture::unitsLibrary();
  lo.slotOf = [](TrackId) { return 0u; };
  lo.clipSlotOf = [](TrackId) { return 0u; };
  auto low = lower(p, lo);
  REQUIRE_MESSAGE(low.ok(), (low.ok() ? std::string() : low.error().message));
  engine::ProjectCompileOptions co;
  co.sampleRate = kRate;
  co.maxBlockFrames = 1024;
  engine::ProjectCompiler compiler(co);
  auto built = compiler.build(low->graph);
  REQUIRE_MESSAGE(built.ok(), (built.ok() ? std::string() : built.error().message));
  size_t n = 0;
  for (uint32_t u = 0; u < compiler.numUnits(); ++u) n += compiler.unit(u).schedule->ops.size();
  return n;
}
DeviceId dcBlock(const Project& p) {
  DeviceId out;
  forEachDevice(p, [&](const Device& d, const Track&) {
    if (isValueDevice(d) && d.name == kVcaDcName) out = d.id;
  });
  REQUIRE(out.valid());
  return out;
}

}  // namespace

TEST_CASE("VC.1 DC in: an uncabled VCA with DC on gives its gain signal sample for sample (modulated gain; interpreter == JIT; no op more)") {
  for (const Gain g : {Gain::Knob, Gain::Ramp}) {
    CAPTURE(static_cast<int>(g));
    const Rendered dc = play([&](Circuit& c) { vca(c, true, In::Nothing, g); });
    const Rendered gain = play([&](Circuit& c) { gainSignal(c, g); });
    CHECK(peak(dc.L) > 0.4);
    CHECK(sameBits(dc, gain));                                                           // the output is the gain signal
    CHECK(sameBits(dc, play([&](Circuit& c) { vca(c, false, In::One, g); })));         // == a constant 1 cabled in
    CHECK(sameBits(dc, play([&](Circuit& c) { vca(c, true, In::Nothing, g); }, true)));  // the JIT
    // Folded: the unit computes nothing the gain signal alone does not.
    Song a, b;
    place(a, [&](Circuit& c) { vca(c, true, In::Nothing, g); });
    place(b, [&](Circuit& c) { gainSignal(c, g); });
    const size_t dcOps = opsOf(*a.store.current()), gainOps = opsOf(*b.store.current());
    CAPTURE(dcOps);
    CAPTURE(gainOps);
    CHECK(dcOps <= gainOps);
  }
  // The knob alone: a constant — the VCA's 0.5 (through the track's gain, as an impulse's peak is).
  const Rendered k = play([&](Circuit& c) { vca(c, true, In::Nothing, Gain::Knob); });
  CHECK(k.L.back() == doctest::Approx(0.5 * base().gain).epsilon(1e-4));
}

TEST_CASE("VC.1 DC in: off is silence (the default); the toggle is the DC block's activator, one undo step; a cable in the input overrides it") {
  // Off: an uncabled VCA gives nothing, as before.
  const Rendered off = play([&](Circuit& c) { vca(c, false, In::Nothing, Gain::Ramp); });
  CHECK(peak(off.L) == 0.0);
  CHECK(peak(off.R) == 0.0);
  // The toggle (what the face's DC button dispatches): the block's activator.
  {
    Song s;
    place(s, [&](Circuit& c) { vca(c, false, In::Nothing, Gain::Ramp); });
    const size_t h0 = s.store.history().cursor();
    const DeviceId dc = dcBlock(*s.store.current());
    CHECK_FALSE(findDevice(*s.store.current(), dc).device->active);
    const DeviceId one[1] = {dc};
    auto e = ops::setDevicesActive(*s.store.current(), one, true);
    REQUIRE(e.ok());
    REQUIRE(s.store.dispatch(e->command).ok());
    CHECK(s.store.history().cursor() == h0 + 1);
    const Rendered on = render(s, kBlocks);
    CHECK(sameBits(on, play([&](Circuit& c) { vca(c, true, In::Nothing, Gain::Ramp); })));
    REQUIRE(s.store.undo());
    CHECK(peak(render(s, kBlocks).L) == 0.0);
  }
  // A cable in the signal input: the button changes nothing (cable × gain either way), and it is not the DC's output.
  const Rendered cabledOn = play([&](Circuit& c) { vca(c, true, In::Cable, Gain::Ramp); });
  const Rendered cabledOff = play([&](Circuit& c) { vca(c, false, In::Cable, Gain::Ramp); });
  CHECK(peak(cabledOn.L) > 0.1);
  CHECK(sameBits(cabledOn, cabledOff));
  CHECK_FALSE(sameBits(cabledOn, play([&](Circuit& c) { vca(c, true, In::Nothing, Gain::Ramp); })));
}

TEST_CASE("VC.1 DC in: per lane — 8 lane values cabled into the gain give 8 values (knob + lane), == a constant 1 cabled in") {
  const Rendered dc = play([&](Circuit& c) { vca(c, true, In::Nothing, Gain::Lanes); });
  CHECK(sameBits(dc, play([&](Circuit& c) { vca(c, false, In::One, Gain::Lanes); })));
  CHECK(sameBits(dc, play([&](Circuit& c) { gainSignal(c, Gain::Lanes); })));
  CHECK(sameBits(dc, play([&](Circuit& c) { vca(c, true, In::Nothing, Gain::Lanes); }, true)));
  // Merge: the even lanes to L, the odd ones to R, each × its gain: Σ (0.5 + lane value).
  double even = 0.0, odd = 0.0;
  for (size_t i = 0; i < laneGains().size(); ++i) (i % 2 == 0 ? even : odd) += 0.5 + laneGains()[i];
  const double k = laneMergeGain(8) * base().gain;
  CHECK(dc.L.back() == doctest::Approx(even * k).epsilon(1e-4));
  CHECK(dc.R.back() == doctest::Approx(odd * k).epsilon(1e-4));
}
