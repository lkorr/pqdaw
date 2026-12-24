// VS.11 (docs/plans/VS.md; pq/document/modules_eq.h "DYNAMIC BAND"; the law: pq/dsp/band_dynamics.h): EQ bands that answer to the
// sound, through the link (the interpreter; the JIT where a case says so), every block inside RtScope:
//   off        a band switched on and off again compiles to the units of the band before (node for node, type for type, state
//              keys included), for every type and in Stereo, L/R and M/S, and plays its bits; a type without a gain does so
//              with the switch on
//   law        a steady tone is moved by what bandDynamicsActionDb says, cuts and boosts, bell and shelves; the JIT plays the
//              interpreter's bits
//   channels   Stereo moves both sides by the louder one; in L/R and M/S each chain hears its own signal
//   the input  a band hears what comes into the EQ, whatever the bands before it do
//   sidechain  another track's signal moves the band, its own no longer does; without the cable its own does again
//   lanes      a lane on Threshold and on Gain moves what the band does, without a step; at a Gain of 0 dB it is its input,
//              bit for bit
//   time       no latency, with and without the EQ's oversampling
//   switching  Dynamic on and off while it plays: no click
//   mono lanes each lane is an EQ of its own: moved by its own level, bit for bit the EQ alone on it; by the sidechain where it has
//              one; an EQ in L/R takes them merged (BR25.A)
#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <map>
#include <numbers>
#include <string>
#include <tuple>
#include <vector>

#include "lanes_fixture.h"
#include "pq/document/change_set.h"
#include "pq/document/edit_modules.h"
#include "pq/document/lanes.h"
#include "pq/document/lower.h"
#include "pq/document/modules_eq.h"
#include "pq/dsp/band_dynamics.h"
#include "pq/dsp/svf_design.h"
#include "pq/engine/project_compile.h"
#include "pq/graph/atoms.h"

using namespace pq;
using namespace pq::doc;
using namespace lanes_fixture;

namespace {

constexpr double kPi = std::numbers::pi;

ops::Edit run(DocumentStore& s, const ops::EditResult& e) {
  REQUIRE_MESSAGE(e.ok(), (e.ok() ? std::string() : e.error().message));
  const Status st = s.dispatch(e->command);
  REQUIRE_MESSAGE(st.ok(), (st.ok() ? std::string() : st.error().message));
  return *e;
}
void set(DocumentStore& s, DeviceId v, double units) {
  const Device* d = findDevice(*s.current(), v).device;
  REQUIRE(d != nullptr);
  const dsp::Curve& c = *d->curve(kValueParam);
  REQUIRE(s.dispatch(SetDeviceParam{v, std::string(kValueParam), dsp::curvePosition(c, dsp::curveOutput(c, units), 0.0)}).ok());
}
double db(double x) { return 20.0 * std::log10(std::max(x, 1e-12)); }
double gainOf(double dB) { return std::pow(10.0, dB / 20.0); }

struct Tone {
  double hz = 1000.0, left = 0.0, right = 0.0;  // dB of full scale
};
// Sines (phase 0 at the start) added up, as a stereo signal.
DeviceId tones(Circuit& c, const std::vector<Tone>& t) {
  DeviceId l, r;
  auto add = [&](DeviceId& sum, DeviceId x) {
    if (!sum.valid()) {
      sum = x;
      return;
    }
    const DeviceId a = c.atom("add");
    c.wire(sum, "out", a, "a");
    c.wire(x, "out", a, "b");
    sum = a;
  };
  for (const Tone& x : t) {
    const DeviceId ph = c.atom("phasor"), s = c.atom("sine");
    c.wire(c.konst(x.hz), kValueOutput, ph, "hz");
    c.wire(ph, "out", s, "phase");
    for (const bool right : {false, true}) {
      const DeviceId m = c.atom("mul");
      c.wire(s, "out", m, "a");
      c.wire(c.konst(gainOf(right ? x.right : x.left)), kValueOutput, m, "b");
      add(right ? r : l, m);
    }
  }
  const DeviceId p = c.atom("pack");
  c.wire(l, "out", p, "in0");
  c.wire(r, "out", p, "in1");
  return p;
}

// Tones → an EQ without bands → the track.
struct Rig {
  Song s;
  DeviceId eq;
  explicit Rig(const std::vector<Tone>& t) {
    IdSource ids;
    Circuit c(ids);
    StockModuleOptions o;
    o.inGroup = c.group;
    BlockSet m = eqBlocks(ids, o);
    const DeviceId g = m.devices.front()->id;
    c.take(std::move(m));
    c.wire(tones(c, t), "out", g, kMainPort);
    c.out(g, kMainPort);
    s.place(c.set);
    eq = s.idOf(g);
    const EqInfo made = info();
    for (const BandInfo& b : made.bands[0]) run(s.store, ops::removeBand(doc(), s.store.ids(), b.group));
  }
  const Project& doc() const { return *s.store.current(); }
  EqInfo info() const {
    const std::optional<EqInfo> e = eqInfo(doc(), eq);
    REQUIRE(e.has_value());
    return *e;
  }
  BandInfo band(DeviceId b) const {
    const std::optional<BandInfo> x = bandInfo(doc(), b);
    REQUIRE(x.has_value());
    return *x;
  }
  DeviceId add(uint32_t type, double hz, double q, double gain, uint32_t chain = 0) {
    const DeviceId b = run(s.store, ops::addBand(doc(), s.store.ids(), eq, chain, type, hz, gain)).devices.at(0);
    set(s.store, band(b).q, q);
    return b;
  }
  void dynamic(DeviceId b, bool on, std::optional<double> threshold = {}) {
    run(s.store, ops::setBandDynamic(doc(), s.store.ids(), b, on, threshold));
    CHECK(band(b).isDynamic == (on && bandTypeHasGain(static_cast<uint32_t>(std::lround(valueBlockUnits(*findDevice(doc(), band(b).type).device))))));
  }
  Rendered play(uint32_t blocks = 400, bool jit = false) {
    Rendered r = render(s, blocks, {}, jit);
    CAPTURE(r.error);
    REQUIRE(r.error.empty());
    return r;
  }
};

// The peak of the sine of `hz` in the last `seconds` of `x` (least squares over them), in dB; `rest`: what is left of it.
double toneDb(const std::vector<float>& x, double hz, double seconds = 0.1, double* rest = nullptr) {
  const size_t n = static_cast<size_t>(seconds * kRate), from = x.size() - n;
  double ss = 0, cc = 0, sc = 0, xs = 0, xc = 0;
  for (size_t i = from; i < x.size(); ++i) {
    const double p = 2.0 * kPi * hz * static_cast<double>(i) / kRate, s = std::sin(p), c = std::cos(p);
    ss += s * s, cc += c * c, sc += s * c, xs += x[i] * s, xc += x[i] * c;
  }
  const double det = ss * cc - sc * sc, a = (xs * cc - xc * sc) / det, b = (xc * ss - xs * sc) / det;
  if (rest != nullptr) {
    double e = 0;
    for (size_t i = from; i < x.size(); ++i) {
      const double p = 2.0 * kPi * hz * static_cast<double>(i) / kRate, d = x[i] - a * std::sin(p) - b * std::cos(p);
      e += d * d;
    }
    *rest = db(std::sqrt(2.0 * e / static_cast<double>(n)) / std::hypot(a, b));
  }
  return db(std::hypot(a, b));
}

bool sameBits(const std::vector<float>& a, const std::vector<float>& b) {
  return a.size() == b.size() && std::memcmp(a.data(), b.data(), a.size() * sizeof(float)) == 0;
}
double maxDiff(const std::vector<float>& a, const std::vector<float>& b) {
  REQUIRE(a.size() == b.size());
  double m = 0.0;
  for (size_t i = 0; i < a.size(); ++i) m = std::max(m, std::fabs(static_cast<double>(a[i]) - b[i]));
  return m;
}

// Everything the compiler makes of `s`, as text: per unit every node (its name, atom, constant; the key of its state), its port
// types and what drives its inputs, but for controls nothing reads (they have no op). Nodes are named by what they are, not by
// where they stand in the list.
std::vector<std::string> compiled(const Snapshot& s) {
  LowerOptions lo;
  lo.library = &playback_fixture::unitsLibrary().library();
  lo.devices = &playback_fixture::unitsLibrary();
  lo.slotOf = [](TrackId) { return 0u; };
  auto low = lower(*s, lo);
  REQUIRE_MESSAGE(low.ok(), (low.ok() ? std::string() : low.error().message));
  engine::ProjectCompileOptions co;
  co.sampleRate = kRate;
  co.maxBlockFrames = kBlock;
  engine::ProjectCompiler compiler(co);
  auto build = compiler.build(low->graph);
  REQUIRE_MESSAGE(build.ok(), (build.ok() ? std::string() : build.error().message));
  std::vector<std::string> out;
  for (uint32_t u = 0; u < compiler.numUnits(); ++u) {
    const graph::TypedPatch& tp = *compiler.unit(u).typed;
    const graph::Patch& p = tp.patch;
    auto self = [&](graph::NodeIndex n) {
      const graph::Node& node = p.node(n);
      std::string t = std::to_string(static_cast<int>(node.kind)) + ":" + p.nodeName(n);
      if (node.kind == graph::NodeKind::Atom && graph::atomSignature(node.atom).has(graph::atom_flags::kStateful)) t += "#" + std::to_string(tp.stateKey[n]);
      if (node.kind == graph::NodeKind::Atom) t += "=" + std::string(graph::atomSignature(node.atom).name);
      if (node.kind == graph::NodeKind::Const) t += "=" + std::to_string(p.constant(n).value());
      return t;
    };
    std::vector<std::string> lines;
    for (graph::NodeIndex n = 0; n < p.nodeCount(); ++n) {
      if (p.node(n).kind == graph::NodeKind::Param &&
          std::none_of(p.wires().begin(), p.wires().end(), [&](const graph::Wire& w) { return w.from.node == n; }))
        continue;
      std::string t = std::to_string(u) + " " + self(n) + " (";
      std::vector<std::string> in;
      for (const graph::Wire& w : p.wires())
        if (w.to.node == n) in.push_back(std::to_string(w.to.port) + "<" + self(w.from.node) + "." + std::to_string(w.from.port));
      std::sort(in.begin(), in.end());
      for (const std::string& i : in) t += i + " ";
      t += ")";
      for (uint32_t o = 0; o < p.node(n).numOutputs; ++o) {
        const graph::PortType& ty = tp.types[p.flatOutput(n, static_cast<uint16_t>(o))];
        t += " " + std::to_string(static_cast<int>(ty.rate)) + "/" + std::to_string(static_cast<int>(ty.poly)) + "/" + std::to_string(ty.width);
      }
      lines.push_back(std::move(t));
    }
    std::sort(lines.begin(), lines.end());
    out.insert(out.end(), lines.begin(), lines.end());
  }
  return out;
}
int atoms(const std::vector<std::string>& c, const std::string& name) {
  return static_cast<int>(std::count_if(c.begin(), c.end(), [&](const std::string& t) { return t.substr(0, t.find(" (")).ends_with("=" + name); }));
}

// A lane on value block `v`: `points` in its units.
void lane(DocumentStore& s, TrackId t, DeviceId v, const std::vector<std::pair<Ticks, double>>& points) {
  const dsp::Curve& c = *findDevice(*s.current(), v).device->curve(kValueParam);
  auto l = std::make_shared<AutomationLane>();
  l->id = s.ids().lane();
  l->param = ParamRef::device(v, kValueParam);
  l->paramName = std::string(kValueParam);
  for (const auto& [tick, units] : points)
    l->points.push_back(Breakpoint{tick, static_cast<float>(dsp::curvePosition(c, dsp::curveOutput(c, units), 0.0)), 0.0f, s.ids().breakpoint()});
  REQUIRE(s.dispatch(AddAutomationLane{t, l}).ok());
}
// The largest third difference (a high-pass of 18 dB / octave: a kink or a step passes whole, a 1 kHz sine at 0.0022 of its peak).
double roughest(const std::vector<float>& x, size_t from, size_t to) {
  double m = 0.0;
  for (size_t n = std::max<size_t>(from, 3); n < std::min(to, x.size()); ++n)
    m = std::max(m, std::fabs(static_cast<double>(x[n]) - 3.0 * x[n - 1] + 3.0 * x[n - 2] - static_cast<double>(x[n - 3])));
  return m;
}

// What a dynamic band of `gain` does to a tone whose level in the band is `level`.
double law(double level, double threshold, double gain, double ratio = kBandRatio) {
  return std::copysign(dsp::bandDynamicsActionDb(level, threshold, ratio, gain), gain);
}

}  // namespace

TEST_CASE("VS.11 off: a band switched on and off again compiles to what it was, node for node, and plays its bits") {
  for (const EqMode mode : {EqMode::Stereo, EqMode::LeftRight, EqMode::MidSide})
    for (const uint32_t type : {4u, 5u, 6u}) {
      CAPTURE(static_cast<int>(mode));
      CAPTURE(type);
      Rig r({{700.0, -6.0, -12.0}});
      const DeviceId first = r.add(4, 300.0, 1.0, 3.0), b = r.add(type, 800.0, 1.2, -9.0);
      (void)first;
      run(r.s.store, ops::setEqMode(r.doc(), r.s.store.ids(), r.eq, mode));
      const std::vector<std::string> was = compiled(r.s.store.current());
      const Rendered before = r.play(120);
      r.dynamic(b, true, -40.0);
      const std::vector<std::string> on = compiled(r.s.store.current());
      CHECK(atoms(on, "band_dynamics") == 1);
      CHECK(on != was);
      r.dynamic(b, false);
      const std::vector<std::string> off = compiled(r.s.store.current());
      CHECK(atoms(off, "band_dynamics") == 0);
      CHECK(off == was);
      if (off != was)
        for (size_t i = 0; i < std::max(off.size(), was.size()); ++i)
          if (i >= off.size() || i >= was.size() || off[i] != was[i]) {
            MESSAGE("was " << (i < was.size() ? was[i] : "-") << "\nnow " << (i < off.size() ? off[i] : "-"));
            break;
          }
      const Rendered after = r.play(120);
      CHECK(sameBits(before.L, after.L));
      CHECK(sameBits(before.R, after.R));
    }
}

TEST_CASE("VS.11 off: a type without a gain is static with the switch on, and compiles to nothing of it") {
  Rig r({{700.0, -6.0, -12.0}});
  const DeviceId b = r.add(4, 800.0, 1.2, -9.0);
  r.dynamic(b, true, -40.0);
  for (const uint32_t type : {0u, 1u, 2u, 3u, 7u}) {
    CAPTURE(type);
    run(r.s.store, ops::setBandType(r.doc(), b, type));
    CHECK_FALSE(r.band(b).isDynamic);
    CHECK(atoms(compiled(r.s.store.current()), "band_dynamics") == 0);
  }
  run(r.s.store, ops::setBandType(r.doc(), b, 6));
  CHECK(r.band(b).isDynamic);
  CHECK(atoms(compiled(r.s.store.current()), "band_dynamics") == 1);
}

TEST_CASE("VS.11 law: a steady tone is moved by what the law says (bell and shelves, cut and boost); the JIT plays the same bits") {
  struct Case {
    uint32_t type;
    double toneHz, bandHz, gain, threshold;
  };
  // What the band says of itself: the level its filter passes of the tone, the law, and 1 + share * (H - 1) with the full filter's
  // H at the tone (what the displays draw).
  auto says = [](const Case& k, double level) {
    const dsp::BandHears hears = dsp::bandHears(k.type);
    const double heard = level + 10.0 * std::log10(dsp::bandHearsPower(hears, k.toneHz, k.bandHz, 1.0, kRate));
    const double share = dsp::bandDynamicsShare(dsp::bandDynamicsActionDb(heard, k.threshold, kBandRatio, k.gain), k.gain);
    const dsp::SvfParams p = dsp::svfParamsFromInputs(static_cast<float>(k.bandHz), 1.0f, static_cast<float>(gainOf(k.gain)),
                                                      static_cast<float>(k.type), 1.0f, 0.0f, kRate);
    return db(std::abs(1.0 + share * (dsp::svfResponse(p, 2.0 * kPi * k.toneHz / kRate) - 1.0)));
  };
  double worst = 0.0;
  for (const Case& k : {Case{4, 1000.0, 1000.0, -12.0, -30.0}, Case{4, 1000.0, 1000.0, 9.0, -30.0}, Case{4, 60.0, 60.0, -18.0, -24.0},
                        Case{5, 60.0, 250.0, -12.0, -30.0}, Case{5, 60.0, 250.0, 8.0, -20.0}, Case{6, 9000.0, 2000.0, -12.0, -30.0},
                        Case{6, 9000.0, 2000.0, 6.0, -26.0}})
    for (const double level : {-44.0, -28.0, -22.0, -14.0, -3.0}) {
      CAPTURE(k.type);
      CAPTURE(k.gain);
      CAPTURE(level);
      Rig r({{k.toneHz, level, level}});
      const double dry = toneDb(r.play().L, k.toneHz);
      const DeviceId b = r.add(k.type, k.bandHz, 1.0, k.gain);
      r.dynamic(b, true, k.threshold);
      const Rendered x = r.play();
      double rest = 0.0;
      const double moved = toneDb(x.L, k.toneHz, 0.1, &rest) - dry;
      const double want = says(k, level);
      CHECK(std::fabs(moved - want) < 0.2);
      CHECK(std::fabs(want - law(level, k.threshold, k.gain)) < 0.5);  // (these tones are where the band acts in full)
      worst = std::max(worst, std::fabs(moved - want));
      CHECK(rest < -100.0);
      if (level == -14.0) {
        const Rendered j = r.play(400, true);
        CHECK(sameBits(x.L, j.L));
        CHECK(sameBits(x.R, j.R));
      }
    }
  MESSAGE("largest distance from what the band says of itself: " << worst << " dB");
}

TEST_CASE("VS.11 channels: Stereo moves both sides by the louder one; in L/R and M/S each chain hears its own signal") {
  constexpr double kHz = 1000.0, kT = -30.0, kG = -12.0;
  // Left −10 dB, right −40 dB.
  auto moved = [&](EqMode mode, bool chainB, double left, double right) {
    Rig r({{kHz, left, right}});
    const Rendered dry = r.play();
    const DeviceId a = r.add(4, kHz, 1.0, kG);
    r.dynamic(a, true, kT);
    run(r.s.store, ops::setEqMode(r.doc(), r.s.store.ids(), r.eq, mode));
    if (mode != EqMode::Stereo) {
      REQUIRE(r.info().bands[1].size() == 1);  // (the copy: dynamic too, with its own ears)
      CHECK(r.info().bands[1][0].isDynamic);
      if (!chainB) run(r.s.store, ops::removeBand(r.doc(), r.s.store.ids(), r.info().bands[1][0].group));
    }
    const Rendered x = r.play();
    return std::pair{toneDb(x.L, kHz) - toneDb(dry.L, kHz), toneDb(x.R, kHz) - toneDb(dry.R, kHz)};
  };
  const double loud = law(-10.0, kT, kG);
  {
    const auto [l, r] = moved(EqMode::Stereo, true, -10.0, -40.0);
    CHECK(std::fabs(l - loud) < 0.25);
    CHECK(std::fabs(r - loud) < 0.25);
  }
  {
    const auto [l, r] = moved(EqMode::LeftRight, true, -10.0, -40.0);
    CHECK(std::fabs(l - loud) < 0.25);
    CHECK(std::fabs(r) < 0.01);  // (under its threshold)
  }
  {
    // M/S, the same on both sides: all of it is mid.
    const auto [l, r] = moved(EqMode::MidSide, true, -10.0, -10.0);
    CHECK(std::fabs(l - loud) < 0.25);
    CHECK(std::fabs(r - loud) < 0.25);
  }
  {
    // One side alone: mid and side at −16 dB each, chain A (mid) alone is moved: L = M + S, R = M − S.
    const auto [l, r] = moved(EqMode::MidSide, false, -10.0, -60.0);
    const double m = gainOf(law(20.0 * std::log10((gainOf(-10.0) + gainOf(-60.0)) / 2.0), kT, kG));
    const double mid = (gainOf(-10.0) + gainOf(-60.0)) / 2.0, side = (gainOf(-10.0) - gainOf(-60.0)) / 2.0;
    CHECK(std::fabs(l - (db(m * mid + side) + 10.0)) < 0.25);
    CHECK(r > 20.0);  // (what was in the middle only is on the right as well now)
  }
}

TEST_CASE("VS.11 the input: a band hears what comes into the EQ, whatever the bands before it do") {
  constexpr double kHz = 1000.0;
  Rig r({{kHz, -20.0, -20.0}});
  const double dry = toneDb(r.play().L, kHz);
  r.add(4, 990.0, 1.0, -24.0);  // before it in the series: 24 dB less
  const DeviceId b = r.add(4, kHz, 1.0, -12.0);
  const double one = toneDb(r.play().L, kHz) - dry;  // both static
  r.dynamic(b, true, -30.0);
  const double moved = toneDb(r.play().L, kHz) - dry;
  CHECK(std::fabs((moved - (one + 12.0)) - law(-20.0, -30.0, -12.0)) < 0.25);
}

TEST_CASE("VS.11 sidechain: another track's signal moves the band; without the cable its own does again") {
  constexpr double kHz = 1000.0;
  Rig r({{kHz, -50.0, -50.0}});
  const double dry = toneDb(r.play().L, kHz);
  const DeviceId b = r.add(4, kHz, 1.0, -12.0);
  r.dynamic(b, true, -30.0);
  CHECK(std::fabs(toneDb(r.play().L, kHz) - dry) < 0.01);  // (its own sound is under Threshold)
  // Another track: the same tone, loud, not heard itself.
  DocumentStore& st = r.s.store;
  const TrackId other = run(st, ops::createTrack(r.doc(), st.ids(), TrackKind::Audio, {}, "Kick")).tracks.at(0);
  IdSource ids;
  Circuit c(ids);
  c.out(tones(c, {{kHz, -10.0, -24.0}}), "out");
  const DeviceId kick = run(st, ops::pasteBlocks(r.doc(), st.ids(), other, c.set)).devices.at(0);
  Wire w;
  w.id = st.ids().wire();
  w.from = kick;
  w.port = std::string(kMainPort);
  w.to = r.band(b).sidechain;
  w.param = std::string(kMainPort);
  w.law = WireLaw::Raw;
  REQUIRE(st.dispatch(AddWire{w}).ok());
  CHECK(std::fabs(toneDb(r.play().L, kHz) - dry - law(-10.0, -30.0, -12.0)) < 0.25);  // (its louder side)
  REQUIRE(st.dispatch(RemoveWire{w.id}).ok());
  CHECK(std::fabs(toneDb(r.play().L, kHz) - dry) < 0.01);
}

TEST_CASE("VS.11 lanes: Threshold, Gain, Frequency and Q move what the band does, smoothly; at a Gain of 0 dB it is its input") {
  constexpr double kHz = 1000.0, kLevel = -10.0;
  const auto seconds = [](double s) { return static_cast<Ticks>(std::llround(s * 2.0 * kPpq)); };  // (120 BPM)
  Rig plain({{kHz, kLevel, kLevel}});
  const Rendered dry = plain.play(1500);
  // Threshold from 0 dB down to -40 dB between 0.5 s and 1.5 s: the cut deepens to its 9 dB.
  Rig r({{kHz, kLevel, kLevel}});
  const DeviceId b = r.add(4, kHz, 1.0, -9.0);
  r.dynamic(b, true, -30.0);
  lane(r.s.store, r.s.track, r.band(b).threshold, {{0, 0.0}, {seconds(0.5), 0.0}, {seconds(1.5), -40.0}});
  const Rendered x = r.play(1500);
  auto at = [&](const Rendered& y, double s) {  // the gain around `s`
    const auto n = static_cast<std::ptrdiff_t>(s * kRate);
    const std::vector<float> a(y.L.begin(), y.L.begin() + n), d(dry.L.begin(), dry.L.begin() + n);
    return toneDb(a, kHz, 0.02) - toneDb(d, kHz, 0.02);
  };
  CHECK(std::fabs(at(x, 0.5)) < 0.05);
  CHECK(std::fabs(at(x, 1.0) - law(kLevel, -20.0 + 0.8, -9.0)) < 0.2);  // (the last 20 ms before it, and Attack behind the lane)
  CHECK(std::fabs(at(x, 1.9) + 9.0) < 0.1);
  const double steady = roughest(dry.L, 9600, dry.L.size());
  CHECK(roughest(x.L, 9600, x.L.size()) < 1.05 * steady);
  // Gain: no more than it, and at 0 dB nothing at all, bit for bit.
  Rig g({{kHz, kLevel, kLevel}});
  const DeviceId c = g.add(4, kHz, 1.0, 0.0);
  g.dynamic(c, true, -60.0);
  lane(g.s.store, g.s.track, g.band(c).gain, {{0, 0.0}, {seconds(0.5), 0.0}, {seconds(1.0), -12.0}, {seconds(1.5), 0.0}});
  const Rendered y = g.play(1500);
  Rig none({{kHz, kLevel, kLevel}});
  const DeviceId z = none.add(4, kHz, 1.0, 0.0);
  none.dynamic(z, true, -60.0);
  const Rendered idle = none.play(1500);
  CHECK(sameBits(idle.L, dry.L));
  CHECK(maxDiff(std::vector<float>(y.L.begin(), y.L.begin() + 23000), std::vector<float>(dry.L.begin(), dry.L.begin() + 23000)) == 0.0);
  CHECK(at(y, 1.0) < -11.0);
  CHECK(std::fabs(at(y, 1.9)) < 0.01);
  CHECK(roughest(y.L, 9600, y.L.size()) < 1.05 * steady);
  // Frequency away from the tone: the band lets go of it (what it hears moves with it).
  Rig f({{kHz, kLevel, kLevel}});
  const DeviceId d = f.add(4, kHz, 4.0, -12.0);
  f.dynamic(d, true, -30.0);
  lane(f.s.store, f.s.track, f.band(d).frequency, {{0, kHz}, {seconds(0.5), kHz}, {seconds(1.0), 8000.0}});
  lane(f.s.store, f.s.track, f.band(d).q, {{0, 4.0}, {seconds(1.5), 1.0}});
  const Rendered w = f.play(1500);
  CHECK(std::fabs(at(w, 0.5) + 12.0) < 0.1);
  CHECK(std::fabs(at(w, 1.45)) < 0.1);
}

TEST_CASE("VS.11 times: Attack and Release start at 0 ms; at 0, and with lanes through 0, a steady tone is moved by the same law") {
  constexpr double kHz = 1000.0, kLevel = -10.0;
  Rig r({{kHz, kLevel, kLevel}});
  const double dry = toneDb(r.play().L, kHz);
  const DeviceId b = r.add(4, kHz, 1.0, -12.0);
  r.dynamic(b, true, -30.0);
  for (const DeviceId v : {r.band(b).attack, r.band(b).release}) {
    CHECK(dsp::evalCurve(*findDevice(r.doc(), v).device->curve(kValueParam), 0.0) == 0.0);
    set(r.s.store, v, 0.0);
    CHECK(valueBlockUnits(*findDevice(r.doc(), v).device) == 0.0);
  }
  const Rendered x = r.play(), j = r.play(400, true);
  CHECK(std::fabs(toneDb(x.L, kHz) - dry - law(kLevel, -30.0, -12.0)) < 0.25);
  CHECK(maxDiff(x.L, j.L) <= 1e-5);
  for (const DeviceId v : {r.band(b).attack, r.band(b).release})
    lane(r.s.store, r.s.track, v, {{0, 0.1}, {kPpq / 2, 0.0}, {kPpq / 2 + kPpq / 4, 0.0}, {kPpq, 0.05}});
  const Rendered m = r.play();
  CHECK(std::all_of(m.L.begin(), m.L.end(), [](float s) { return std::isfinite(s) && std::fabs(s) < 1.0f; }));
  CHECK(std::fabs(toneDb(m.L, kHz) - dry - law(kLevel, -30.0, -12.0)) < 0.25);
}

TEST_CASE("VS.11 time: no latency, with and without oversampling; the oversampled band follows the same law") {
  constexpr double kHz = 1000.0;
  for (const uint32_t os : {0u, 1u, 2u}) {
    CAPTURE(os);
    auto rig = [&](bool dynamic) {
      Rig r({{kHz, -10.0, -10.0}});
      const DeviceId b = r.add(4, kHz, 1.0, -12.0);
      if (dynamic) r.dynamic(b, true, -30.0);
      if (os != 0) REQUIRE(r.s.store.dispatch(SetDeviceSetting{r.eq, std::string(kGroupOversample), static_cast<double>(os)}).ok());
      Player p(r.s.store.current());
      Rendered out;
      p.run(400, out.L, out.R);
      REQUIRE(p.link->lastError().empty());
      return std::pair{p.link->outputLatency(), toneDb(out.L, kHz)};
    };
    const auto [still, full] = rig(false);
    const auto [moving, moved] = rig(true);
    CHECK(still == moving);
    CHECK(std::fabs(moved - full - (law(-10.0, -30.0, -12.0) + 12.0)) < 0.25);
  }
}

TEST_CASE("VS.11 switching: Dynamic on and off, and Threshold set, while a tone plays: no click") {
  constexpr double kHz = 1000.0;
  Rig r({{kHz, -10.0, -10.0}});
  const DeviceId b = r.add(4, kHz, 1.0, -12.0);
  Player p(r.s.store.current());
  std::vector<float> L, R;
  auto change = [&](bool on, double threshold) {
    const Snapshot before = r.s.store.current();
    run(r.s.store, ops::setBandDynamic(r.doc(), r.s.store.ids(), b, on, threshold));
    p.link->onDocumentChange(StoreEvent{StoreEventKind::Dispatch, before, r.s.store.current(), r.s.store.lastChanges()});
    p.link->flush();
  };
  p.run(400, L, R);
  // The tone as it comes in, without the band. A switch fades the new circuit in (as any structural edit), and the follower starts
  // at once: both bend the tone's envelope, which no step is. A step of d would add 3 d: 1e-4 (-70 dB below this tone) is seen.
  const double dry = gainOf(-10.0) * std::pow(2.0 * kPi * kHz / kRate, 3.0);
  for (const auto& [on, threshold] : {std::pair{true, -14.0}, {true, -40.0}, {false, -40.0}, {true, -40.0}, {false, -20.0}}) {
    CAPTURE(on);
    CAPTURE(threshold);
    const size_t from = L.size();
    change(on, threshold);
    p.run(300, L, R);
    CHECK(p.link->lastError().empty());
    CHECK(roughest(L, from, L.size()) < dry);
    CHECK(roughest(L, L.size() - 4800, L.size()) == doctest::Approx(gainOf(toneDb(L, kHz) + 10.0) * dry).epsilon(0.02));  // settled: a clean tone
  }
}

namespace {

// A tone of 1 kHz of its own level on each of three mono lanes → an EQ with one bell there → lane `lane` of it. `lane` none: the
// EQ alone on `level`, as a mono signal.
struct MonoLanes {
  Song s;
  DeviceId eq, band;
  WireId in;
  explicit MonoLanes(const std::vector<double>& levels, std::optional<uint32_t> lane = {}) {
    IdSource ids;
    Circuit c(ids);
    StockModuleOptions o;
    o.inGroup = c.group;
    BlockSet m = eqBlocks(ids, o);
    const DeviceId g = m.devices.front()->id;
    c.take(std::move(m));
    const auto mono = [&](double level) {
      const DeviceId ph = c.atom("phasor"), osc = c.atom("sine"), x = c.atom("mul");
      c.wire(c.konst(1000.0), kValueOutput, ph, "hz");
      c.wire(ph, "out", osc, "phase");
      c.wire(osc, "out", x, "a");
      c.wire(c.konst(gainOf(level)), kValueOutput, x, "b");
      return x;
    };
    WireId was;
    if (lane) {
      const LaneModuleRoles p = c.lanes(LaneModule::Pack, static_cast<uint32_t>(levels.size()));
      for (size_t i = 0; i < levels.size(); ++i) c.wire(mono(levels[i]), "out", p.lane[i], kMainPort);
      was = c.wire(p.group, kMainPort, g, kMainPort);
      c.out(c.lanes(LaneModule::Unpack, static_cast<uint32_t>(levels.size()), g, kMainPort).lane[*lane], "out");
    } else {
      was = c.wire(mono(levels.at(0)), "out", g, kMainPort);
      c.out(g, kMainPort);
    }
    s.place(c.set);
    eq = s.idOf(g), in = s.idOf(was);
    const EqInfo made = *eqInfo(doc(), eq);
    for (const BandInfo& b : made.bands[0]) run(s.store, ops::removeBand(doc(), s.store.ids(), b.group));
    band = run(s.store, ops::addBand(doc(), s.store.ids(), eq, 0, 4, 1000.0, -12.0)).devices.at(0);
  }
  const Project& doc() const { return *s.store.current(); }
  void dynamic(bool on) { run(s.store, ops::setBandDynamic(doc(), s.store.ids(), band, on, -30.0)); }
  Rendered play(bool jit = false) {
    Rendered r = render(s, 400, {in}, jit);
    CAPTURE(r.error);
    REQUIRE(r.error.empty());
    REQUIRE(r.cut[0].empty());
    return r;
  }
};

}  // namespace

TEST_CASE("VS.11 mono lanes: each is an EQ of its own, moved by its own level") {
  const std::vector<double> levels{-10.0, -50.0, -22.0};
  for (uint32_t lane = 0; lane < 3; ++lane) {
    CAPTURE(lane);
    MonoLanes x(levels, lane), alone({levels[lane]});
    const double cut = toneDb(x.play().L, 1000.0);  // (a static bell: 12 dB)
    x.dynamic(true), alone.dynamic(true);
    CHECK(findDevice(x.doc(), x.eq).device->setting(kStereoInputSetting)->value == kPairOrMonoLanes);
    const Rendered a = x.play(), b = alone.play(), j = x.play(true);
    CHECK(std::fabs(toneDb(a.L, 1000.0) - cut - (law(levels[lane], -30.0, -12.0) + 12.0)) < 0.25);
    CHECK(peak(b.L) > 1e-3);
    CHECK(maxDiff(a.L, b.L) <= 1e-6 * peak(b.L));
    CHECK(maxDiff(a.R, b.R) <= 1e-6 * peak(b.R));
    CHECK(sameBits(a.L, j.L));
    x.dynamic(false);
    CHECK(std::fabs(toneDb(x.play().L, 1000.0) - cut) < 0.01);
  }
}

TEST_CASE("VS.11 mono lanes: a sidechain moves them all; one of lanes each its own; L/R takes them merged (BR25.A)") {
  const std::vector<double> levels{-50.0, -50.0, -50.0}, others{-10.0, -40.0, -22.0};
  for (const bool wide : {false, true})
    for (uint32_t lane = 0; lane < 3; ++lane) {
      CAPTURE(wide);
      CAPTURE(lane);
      MonoLanes x(levels, lane);
      const double cut = toneDb(x.play().L, 1000.0);
      x.dynamic(true);
      DocumentStore& st = x.s.store;
      const TrackId other = run(st, ops::createTrack(x.doc(), st.ids(), TrackKind::Audio, {}, "Kick")).tracks.at(0);
      IdSource ids;
      Circuit c(ids);
      if (wide) {
        const LaneModuleRoles p = c.lanes(LaneModule::Pack, 3);
        for (size_t i = 0; i < 3; ++i) {
          const DeviceId t = c.atom("channel");
          c.wire(tones(c, {{1000.0, others[i], others[i]}}), "out", t, "x");
          c.wire(t, "out", p.lane[i], kMainPort);
        }
        c.out(p.group, kMainPort);
      } else {
        c.out(tones(c, {{1000.0, -10.0, -10.0}}), "out");  // (a stereo cable is laid over the lanes, as any that meets them: lanes.h "fanned")
      }
      const DeviceId kick = run(st, ops::pasteBlocks(x.doc(), st.ids(), other, c.set)).devices.at(0);
      Wire w;
      w.id = st.ids().wire();
      w.from = kick;
      w.port = std::string(kMainPort);
      w.to = bandInfo(x.doc(), x.band)->sidechain;
      w.param = std::string(kMainPort);
      w.law = WireLaw::Raw;
      REQUIRE(st.dispatch(AddWire{w}).ok());
      CHECK(std::fabs(toneDb(x.play().L, 1000.0) - cut - (law(wide ? others[lane] : -10.0, -30.0, -12.0) + 12.0)) < 0.25);
    }
  MonoLanes x(levels, 0u);
  x.dynamic(true);
  run(x.s.store, ops::setEqMode(x.doc(), x.s.store.ids(), x.eq, EqMode::LeftRight));
  CHECK(render(x.s, 4, {x.in}).cut[0].empty());
  CHECK(peak(x.play().L) > 1e-3);
  run(x.s.store, ops::setEqMode(x.doc(), x.s.store.ids(), x.eq, EqMode::Stereo));
  CHECK(peak(x.play().L) > 1e-3);
}

TEST_CASE("VS.11 a sidechain of another number of lanes than the EQ has: its first two are left and right, the EQ plays as wide as it is") {
  const auto listen = [](Song& s, DeviceId band, const std::vector<double>& levels) {
    DocumentStore& st = s.store;
    const TrackId other = run(st, ops::createTrack(*st.current(), st.ids(), TrackKind::Audio, {}, "Kick")).tracks.at(0);
    IdSource ids;
    Circuit c(ids);
    const LaneModuleRoles p = c.lanes(LaneModule::Pack, static_cast<uint32_t>(levels.size()));
    for (size_t i = 0; i < levels.size(); ++i) {
      const DeviceId t = c.atom("channel");
      c.wire(tones(c, {{1000.0, levels[i], levels[i]}}), "out", t, "x");
      c.wire(t, "out", p.lane[i], kMainPort);
    }
    c.out(p.group, kMainPort);
    Wire w;
    w.from = run(st, ops::pasteBlocks(*st.current(), st.ids(), other, c.set)).devices.at(0);
    w.id = st.ids().wire();
    w.port = w.param = std::string(kMainPort);
    w.to = bandInfo(*st.current(), band)->sidechain;
    w.law = WireLaw::Raw;
    REQUIRE(st.dispatch(AddWire{w}).ok());
  };
  Rig pair({{1000.0, -50.0, -50.0}});
  const double dry = toneDb(pair.play().L, 1000.0);
  const DeviceId b = pair.add(4, 1000.0, 1.0, -12.0);
  pair.dynamic(b, true, -30.0);
  listen(pair.s, b, {-50.0, -10.0, -50.0});
  CHECK(std::fabs(toneDb(pair.play().L, 1000.0) - dry - law(-10.0, -30.0, -12.0)) < 0.25);
  for (const size_t own : {size_t{2}, size_t{3}, size_t{5}}) {
    CAPTURE(own);
    MonoLanes x(std::vector<double>(own, -50.0), 0u);
    const double cut = toneDb(x.play().L, 1000.0);
    x.dynamic(true);
    listen(x.s, x.band, own == 3 ? std::vector<double>{-10.0, -50.0, -50.0, -50.0, -50.0} : std::vector<double>{-10.0, -50.0, -50.0});
    CHECK(std::fabs(toneDb(x.play().L, 1000.0) - cut - (law(-10.0, -30.0, -12.0) + 12.0)) < 0.25);
  }
}

TEST_CASE("VS.11 alone: a band on a track without an EQ hears its own input; it declares how it reads it while it is dynamic") {
  constexpr double kHz = 1000.0;
  Song s;
  IdSource ids;
  Circuit c(ids);
  EqBandOptions o;
  o.inGroup = c.group;
  o.freqHz = kHz;
  o.gainDb = -12.0;
  BlockSet m = eqBandBlocks(ids, o);
  const DeviceId was = m.devices.front()->id;
  c.take(std::move(m));
  c.wire(tones(c, {{kHz, -10.0, -30.0}}), "out", was, kMainPort);
  c.out(was, kMainPort);
  s.place(c.set);
  const DeviceId b = s.idOf(was);
  const double full = toneDb(render(s, 400).L, kHz);
  run(s.store, ops::setBandDynamic(*s.store.current(), s.store.ids(), b, true, -30.0));
  CHECK(findDevice(*s.store.current(), b).device->setting(kStereoInputSetting) != nullptr);
  const Rendered x = render(s, 400);
  REQUIRE(x.error.empty());
  CHECK(std::fabs(toneDb(x.L, kHz) - full - (law(-10.0, -30.0, -12.0) + 12.0)) < 0.25);
  run(s.store, ops::setBandDynamic(*s.store.current(), s.store.ids(), b, false));
  CHECK(findDevice(*s.store.current(), b).device->setting(kStereoInputSetting) == nullptr);
}
