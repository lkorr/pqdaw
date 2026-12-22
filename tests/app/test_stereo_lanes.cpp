// SL.1 (docs/plans/SL.md "SL.1"): STEREO LANES through the link (the interpreter, every block inside RtScope; one case
// also through the JIT):
//   - Lanes (stereo, N = 4) → Matrix → Merge with noise on the left only: the right output is silent (exactly), the
//     left one sounds at Stages 1 … 4 (Stages 2 at Mix 1 is the case plain butterflies would cancel: Q?-SL.1-a)
//   - the energy on the lane cable after the Matrix is the energy before it (± 0.1 dB), Stages 1 … 4, Mix 1 and 0.3
//   - a stereo Matrix IS the mono Matrix of N lanes on each ear: lane k's left equals lane k of a mono Matrix fed the
//     lefts, its right one fed the rights, bit for bit, through 3 stages — the same mix and the same delay for L and R
//   - Pack → Unpack with stereo jacks is the identity; a mono cable into a stereo jack fills both channels
//   - a lane value, a lane mask bit, a live spread and the Spread module on lane k act on channels 2k and 2k + 1, and
//     on no other lane
//   - Lanes → Merge on stereo lanes: left and right apart, × √N
//   - the JIT renders the Matrix case to the interpreter's bits
//   - 8 mono lanes into a stereo Matrix of 4 (the same 8 channels) are cut with the kind's reason and the rest plays;
//     setLaneStereo for the cable heals it
//   - a Compressor on mono lanes says to switch the lanes to Stereo; on stereo lanes it plays (SL.3: once per lane,
//     tests/app/test_stereo_lane_modules.cpp)
#include <doctest/doctest.h>

#include <cmath>
#include <cstring>
#include <functional>

#include "lanes_fixture.h"
#include "pq/document/edit_lanes.h"
#include "pq/document/modules.h"
#include "pq/document/modules_dynamics.h"
#include "pq/document/modules_lanes.h"

using namespace pq;
using namespace pq::doc;
using namespace lanes_fixture;

namespace {

constexpr size_t kStart = 4096;  // where a burst peaks

void setting(Circuit& c, DeviceId id, const char* name, double v) {
  for (DevicePtr& d : c.set.devices)
    if (d->id == id) {
      auto n = std::make_shared<Device>(*d);
      n->settings.push_back(DeviceValue{name, v});
      std::sort(n->settings.begin(), n->settings.end(), [](const DeviceValue& a, const DeviceValue& b) { return a.name < b.name; });
      d = std::move(n);
    }
}
DeviceId op2(Circuit& c, const char* name, DeviceId a, DeviceId b, std::string_view portA = "out", std::string_view portB = "out") {
  const DeviceId o = c.atom(name);
  c.wire(a, portA, o, "a");
  c.wire(b, portB, o, "b");
  return o;
}
// A triangle window of `half` samples either side of kStart (tests/app/test_matrix.cpp: the phase is n / 2^26 exactly).
DeviceId window(Circuit& c, double half) {
  const DeviceId ph = c.atom("phasor");
  c.wire(c.konst(64.0 * 48000.0 / 4294967296.0), kValueOutput, ph, "hz");
  const DeviceId off = op2(c, "sub", ph, c.konst(static_cast<double>(kStart) / 67108864.0), "out", kValueOutput);
  const DeviceId mag = c.atom("abs");
  c.wire(off, "out", mag, "x");
  const DeviceId scaled = op2(c, "mul", mag, c.konst(67108864.0 / half), "out", kValueOutput);
  const DeviceId lim = op2(c, "min", scaled, c.konst(1.0), "out", kValueOutput);
  return op2(c, "sub", c.konst(1.0), lim, kValueOutput, "out");
}
// A noise burst (its own seed) under `win`.
DeviceId burst(Circuit& c, DeviceId win, uint32_t seed) {
  const DeviceId n = c.atom("noise");
  setting(c, n, "seed", static_cast<double>(seed));
  return op2(c, "mul", n, win);
}
DeviceId pair(Circuit& c, DeviceId l, DeviceId r, std::string_view portL = "out", std::string_view portR = "out") {
  const DeviceId p = c.atom("pack");
  c.wire(l, portL, p, "in0");
  c.wire(r, portR, p, "in1");
  return p;
}
DeviceId channel(Circuit& c, DeviceId from, std::string_view port, uint32_t index) {
  const DeviceId ch = c.atom("channel");
  if (index != 0) setting(c, ch, "index", static_cast<double>(index));
  c.wire(from, port, ch, "x");
  return ch;
}
LaneModuleRoles lanes(Circuit& c, LaneModule kind, uint32_t n, bool stereo, DeviceId in = {}, std::string_view port = "out") {
  LaneModuleOptions o;
  o.inGroup = c.group;
  o.lanes = n;
  o.stereo = stereo;
  LaneModuleRoles r;
  c.take(laneModuleBlocks(c.ids, kind, o, &r));
  if (in.valid()) c.wire(in, port, r.group, kMainPort);
  return r;
}
MatrixRoles matrix(Circuit& c, uint32_t n, bool stereo, uint32_t stages, double mix, DeviceId in, std::string_view port = kMainPort) {
  MatrixOptions o;
  o.inGroup = c.group;
  o.lanes = n;
  o.stereo = stereo;
  o.stages = stages;
  o.mix = mix;
  o.guard = false;
  MatrixRoles r;
  c.take(matrixBlocks(c.ids, o, &r));
  if (in.valid()) c.wire(in, port, r.group, kMainPort);
  return r;
}
// A Pack of N stereo lanes, lane i the pair `sources[i]` (a block whose "out" is stereo).
DeviceId packStereo(Circuit& c, const std::vector<DeviceId>& sources) {
  const LaneModuleRoles p = lanes(c, LaneModule::Pack, static_cast<uint32_t>(sources.size()), true);
  for (size_t i = 0; i < sources.size(); ++i) c.wire(sources[i], "out", p.lane[i], kMainPort);
  return p.group;
}
// Lane `k` (a stereo pair) of the stereo-lane cable (`from`, `port`) of `n` lanes as the case's output.
void takeLane(Circuit& c, DeviceId from, std::string_view port, uint32_t n, uint32_t k) {
  const LaneModuleRoles u = lanes(c, LaneModule::Unpack, n, true, from, port);
  c.out(u.lane[k], "out");
}
// A VCA on (`in`, `port`) with a linear 0 … 1 gain at knob position `all`.
VcaRoles vca(Circuit& c, DeviceId in, std::string_view port, double all) {
  VcaOptions o;
  o.inGroup = c.group;
  o.value = all;
  o.curve = dsp::curvePreset(dsp::CurvePreset::Linear, 0.0, 1.0);
  VcaRoles r;
  c.take(vcaBlocks(c.ids, o, &r));
  c.wire(in, port, r.group, kMainPort);
  return r;
}
// Params added to a block of the set before it is placed.
void addParams(Circuit& c, DeviceId block, const std::vector<std::pair<std::string, double>>& params) {
  for (DevicePtr& d : c.set.devices) {
    if (d->id != block) continue;
    auto n = std::make_shared<Device>(*d);
    for (const auto& [name, v] : params) n->params.push_back(DeviceValue{name, v});
    std::sort(n->params.begin(), n->params.end(), [](const DeviceValue& a, const DeviceValue& b) { return a.name < b.name; });
    d = std::move(n);
    return;
  }
  FAIL("no such block in the set");
}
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

double energy(const std::vector<float>& x) {
  double e = 0.0;
  for (const float v : x) e += static_cast<double>(v) * v;
  return e;
}
bool sameBits(const std::vector<float>& a, const std::vector<float>& b) {
  return a.size() == b.size() && std::memcmp(a.data(), b.data(), a.size() * sizeof(float)) == 0;
}

// The constants the lane-value cases run on: lane i's pair is (i + 1, −(i + 1) / 4).
constexpr uint32_t kN = 4;
double leftOf(uint32_t i) { return 1.0 + i; }
double rightOf(uint32_t i) { return -(1.0 + i) / 4.0; }
DeviceId constants(Circuit& c) {
  std::vector<DeviceId> src;
  for (uint32_t i = 0; i < kN; ++i) {
    const DeviceId p = c.atom("pack");
    c.wire(c.konst(leftOf(i)), kValueOutput, p, "in0");
    c.wire(c.konst(rightOf(i)), kValueOutput, p, "in1");
    src.push_back(p);
  }
  return packStereo(c, src);
}
// The settled (L, R) of every lane of what `build` makes of the constants (a render per lane); `placed`: edits once
// the case is in the song.
struct LaneValues {
  double l[kN], r[kN];
};
using Build = std::function<std::pair<DeviceId, std::string>(Circuit&, DeviceId source)>;
using Placed = std::function<void(Song&, const Circuit&)>;
LaneValues settled(const Build& build, const Placed& placed = {}) {
  const Base b0 = base();
  LaneValues v{};
  for (uint32_t k = 0; k < kN; ++k) {
    Song s;
    IdSource ids;
    Circuit c(ids);
    const auto [last, port] = build(c, constants(c));
    takeLane(c, last, port, kN, k);
    s.place(c.set);
    if (placed) placed(s, c);
    const Rendered r = render(s, 60);
    CAPTURE(r.error);
    REQUIRE(r.error.empty());
    v.l[k] = r.L.back() / b0.gain;
    v.r[k] = r.R.back() / b0.gain;
  }
  return v;
}

}  // namespace

TEST_CASE("stereo lanes: Lanes -> Matrix -> Merge with noise on the left only — the right is silent, the left sounds, Stages 1 … 4") {
  for (const double mix : {1.0, 0.55})
    for (uint32_t stages = 1; stages <= 4; ++stages) {
      CAPTURE(mix);
      CAPTURE(stages);
      Song s;
      IdSource ids;
      Circuit c(ids);
      const DeviceId left = burst(c, window(c, 256.0), 7);
      const DeviceId in = pair(c, left, c.konst(0.0), "out", kValueOutput);
      const LaneModuleRoles fan = lanes(c, LaneModule::Lanes, 4, true, in);
      const MatrixRoles m = matrix(c, 4, true, stages, mix, fan.group);
      const LaneModuleRoles merge = lanes(c, LaneModule::Merge, 4, true, m.group, kMainPort);
      c.out(merge.group, kMainPort);
      s.place(c.set);
      const Rendered r = render(s, 160);
      CAPTURE(r.error);
      REQUIRE(r.error.empty());
      CHECK(peak(r.R) <= 1.0e-6);  // −120 dB
      CHECK(peak(r.R) == 0.0);     // (left never mixes into right: exactly nothing)
      // The reference: the burst alone on the left. What comes back has at least a quarter of its energy (the Matrix
      // keeps the lanes' energy; Merge sums the four lanes of an ear) — never the silence of a cancelled sum.
      Song ref;
      IdSource rids;
      Circuit rc(rids);
      const DeviceId rl = burst(rc, window(rc, 256.0), 7);
      rc.out(pair(rc, rl, rc.konst(0.0), "out", kValueOutput), "out");
      ref.place(rc.set);
      const Rendered dry = render(ref, 160);
      REQUIRE(dry.error.empty());
      REQUIRE(energy(dry.L) > 1.0);
      CHECK(energy(r.L) > 0.25 * energy(dry.L));
    }
}

// Q?-SL.1-a, measured: the same chain with PLAIN rotations (every butterfly of lanes (i, i + span) turned the same way,
// Mix 1: a' = (a − b) / √2, b' = (a + b) / √2, per ear) around per-lane delays is SILENT after the Merge — which is why
// the stereo Matrix runs the mono-lane pattern on each ear instead (the case above: it sounds).
TEST_CASE("stereo lanes: plain rotations instead — Lanes -> Mix -> per-lane delays -> Mix -> Merge at Mix 1 cancels to silence") {
  constexpr uint32_t n = 4;
  auto plainMix = [&](Circuit& c, DeviceId from, std::string_view port) {
    std::vector<DeviceId> x;
    for (uint32_t i = 0; i < 2 * n; ++i) x.push_back(channel(c, from, port, i));
    const DeviceId k = c.konst(std::sqrt(0.5));
    for (uint32_t span = 1; span < n; span *= 2)
      for (uint32_t i = 0; i < n; ++i) {
        if ((i & span) != 0) continue;
        for (uint32_t ear = 0; ear < 2; ++ear) {
          const uint32_t a = 2 * i + ear, b = 2 * (i + span) + ear;
          const DeviceId lo = op2(c, "mul", op2(c, "sub", x[a], x[b]), k, "out", kValueOutput);
          const DeviceId hi = op2(c, "mul", op2(c, "add", x[a], x[b]), k, "out", kValueOutput);
          x[a] = lo, x[b] = hi;
        }
      }
    std::vector<DeviceId> level = x;
    while (level.size() > 1) {
      std::vector<DeviceId> next;
      for (size_t i = 0; i + 1 < level.size(); i += 2) next.push_back(pair(c, level[i], level[i + 1]));
      level = std::move(next);
    }
    return level.front();
  };
  auto play = [&](bool second) {
    Song s;
    IdSource ids;
    Circuit c(ids);
    const DeviceId left = burst(c, window(c, 256.0), 7);
    const LaneModuleRoles fan = lanes(c, LaneModule::Lanes, n, true, pair(c, left, c.konst(0.0), "out", kValueOutput));
    const DeviceId m1 = plainMix(c, fan.group, kMainPort);
    // A lane's delay on both of its channels: 1, 3, 4 and 2 ms.
    const LaneModuleRoles tp = lanes(c, LaneModule::Pack, n, true);
    const double ms[n] = {1.0, 3.0, 4.0, 2.0};
    for (uint32_t i = 0; i < n; ++i) c.wire(c.konst(ms[i] / 1000.0), kValueOutput, tp.lane[i], kMainPort);
    const DeviceId times = tp.group;
    const DeviceId delay = c.atom("delay_whole");
    setting(c, delay, "max", 0.05);
    c.wire(m1, "out", delay, "x");
    c.wire(times, kMainPort, delay, "time");
    const DeviceId last = second ? plainMix(c, delay, "out") : delay;
    const LaneModuleRoles merge = lanes(c, LaneModule::Merge, n, true, last, "out");
    c.out(merge.group, kMainPort);
    s.place(c.set);
    std::vector<WireId> all;
    for (const Wire& w : wiresOf(*s.store.current())) all.push_back(w.id);
    const Rendered r = render(s, 160, all);
    CAPTURE(r.error);
    REQUIRE(r.error.empty());
    for (const std::string& why : r.cut) CHECK_MESSAGE(why.empty(), why);  // (no cable of the hand-built chain is cut)
    return r;
  };
  // The control: one Mix and the delays sound (everything is on the last lane, delayed 2 ms).
  const Rendered one = play(false);
  CHECK(peak(one.L) > 0.1);
  const Rendered r = play(true);
  MESSAGE("plain rotations at Mix 1: Mix -> delays -> Merge peak L " << peak(one.L) << "; Mix -> delays -> Mix -> Merge peak L "
                                                                    << peak(r.L) << ", peak R " << peak(r.R));
  CHECK(peak(r.L) < 1.0e-5 * peak(one.L));  // below −100 dB of the one-stage chain
  CHECK(peak(r.R) == 0.0);
}

TEST_CASE("stereo lanes: the energy on the lane cable after the Matrix is the energy before it, Stages 1 … 4") {
  for (const double mix : {1.0, 0.3})
    for (uint32_t stages = 1; stages <= 4; ++stages) {
      CAPTURE(mix);
      CAPTURE(stages);
      Song s;
      IdSource ids;
      Circuit c(ids);
      const DeviceId win = window(c, 256.0);
      std::vector<DeviceId> src;
      for (uint32_t i = 0; i < 4; ++i) src.push_back(pair(c, burst(c, win, 11 + 2 * i), burst(c, win, 12 + 2 * i)));
      const DeviceId in = packStereo(c, src);
      const MatrixRoles m = matrix(c, 4, true, stages, mix, in);
      // Σ over the channels of x²: the cable squared, merged (every channel × the same gain), L + R.
      auto power = [&](DeviceId from, std::string_view port) {
        const DeviceId sq = c.atom("mul");
        c.wire(from, port, sq, "a");
        c.wire(from, port, sq, "b");
        const LaneModuleRoles merge = lanes(c, LaneModule::Merge, 4, true, sq, "out");
        return op2(c, "add", channel(c, merge.group, kMainPort, 0), channel(c, merge.group, kMainPort, 1));
      };
      c.out(pair(c, power(in, kMainPort), power(m.group, kMainPort)), "out");
      s.place(c.set);
      const Rendered r = render(s, 200);
      CAPTURE(r.error);
      REQUIRE(r.error.empty());
      double before = 0.0, after = 0.0;
      for (const float v : r.L) before += v;
      for (const float v : r.R) after += v;
      REQUIRE(before > 1.0);
      CHECK(std::fabs(10.0 * std::log10(after / before)) < 0.1);
      CHECK(r.R.back() == 0.0f);  // (the whole response is in the render)
    }
}

TEST_CASE("stereo lanes: a stereo Matrix is the mono Matrix of N lanes on each ear, bit for bit — the same mix, the same delays") {
  for (const uint32_t n : {2u, 4u, 8u})
    for (const uint32_t ear : {0u, 1u})
      for (const uint32_t k : {0u, n - 1}) {
        CAPTURE(n);
        CAPTURE(ear);
        CAPTURE(k);
        Song s;
        IdSource ids;
        Circuit c(ids);
        const DeviceId win = window(c, 128.0);
        std::vector<DeviceId> l, r, both;
        for (uint32_t i = 0; i < n; ++i) {
          l.push_back(burst(c, win, 21 + 2 * i));
          r.push_back(burst(c, win, 22 + 2 * i));
          both.push_back(pair(c, l.back(), r.back()));
        }
        // The stereo Matrix on the pairs …
        const MatrixRoles st = matrix(c, n, true, 3, 0.7, packStereo(c, both));
        const LaneModuleRoles us = lanes(c, LaneModule::Unpack, n, true, st.group, kMainPort);
        // … and a mono Matrix of n lanes on this ear's signals alone.
        const LaneModuleRoles pm = lanes(c, LaneModule::Pack, n, false);
        for (uint32_t i = 0; i < n; ++i) c.wire((ear == 0 ? l : r)[i], "out", pm.lane[i], "x");
        const MatrixRoles mono = matrix(c, n, false, 3, 0.7, pm.group);
        const LaneModuleRoles um = lanes(c, LaneModule::Unpack, n, false, mono.group, kMainPort);
        c.out(pair(c, channel(c, us.lane[k], "out", ear), um.lane[k]), "out");
        s.place(c.set);
        const Rendered out = render(s, 160);
        CAPTURE(out.error);
        REQUIRE(out.error.empty());
        REQUIRE(energy(out.R) > 1.0e-3);
        CHECK(sameBits(out.L, out.R));
      }
}

TEST_CASE("stereo lanes: Pack -> Unpack with stereo jacks is the identity; a mono cable into a stereo jack fills both channels") {
  const Base b0 = base();
  for (uint32_t k = 0; k < kN; ++k) {
    CAPTURE(k);
    const LaneValues v = settled([](Circuit&, DeviceId src) { return std::pair{src, std::string(kMainPort)}; });
    CHECK(v.l[k] == doctest::Approx(leftOf(k)).epsilon(1e-6));
    CHECK(v.r[k] == doctest::Approx(rightOf(k)).epsilon(1e-6));
  }
  Song s;
  IdSource ids;
  Circuit c(ids);
  const LaneModuleRoles p = lanes(c, LaneModule::Pack, 2, true);
  c.wire(c.konst(0.5), kValueOutput, p.lane[0], kMainPort);   // a mono signal
  c.wire(c.konst(0.25), kValueOutput, p.lane[1], kMainPort);
  takeLane(c, p.group, kMainPort, 2, 0);
  s.place(c.set);
  const Rendered r = render(s, 60);
  REQUIRE(r.error.empty());
  CHECK(r.L.back() / b0.gain == doctest::Approx(0.5).epsilon(1e-6));
  CHECK(r.R.back() / b0.gain == doctest::Approx(0.5).epsilon(1e-6));
}

TEST_CASE("stereo lanes: a lane value, a mask bit, a live spread and the Spread module on lane k act on channels 2k and 2k + 1") {
  SUBCASE("a lane value: lane 2 at 0.25, the others at All = 0.5") {
    const LaneValues v = settled([](Circuit& c, DeviceId src) {
      const VcaRoles g = vca(c, src, kMainPort, 0.5);
      addParams(c, g.value, {{laneParamName(kValueParam, 2), 0.25 - 0.5}});
      return std::pair{g.group, std::string(kMainPort)};
    });
    for (uint32_t k = 0; k < kN; ++k) {
      CAPTURE(k);
      const double gain = k == 2 ? 0.25 : 0.5;
      CHECK(v.l[k] == doctest::Approx(leftOf(k) * gain).epsilon(1e-5));
      CHECK(v.r[k] == doctest::Approx(rightOf(k) * gain).epsilon(1e-5));
    }
  }
  SUBCASE("a mask: lane 1 off — both of its channels pass, the others are processed") {
    VcaRoles made;
    const LaneValues v = settled(
        [&](Circuit& c, DeviceId src) {
          made = vca(c, src, kMainPort, 0.5);
          return std::pair{made.group, std::string(kMainPort)};
        },
        [&](Song& s, const Circuit& c) {
          auto e = ops::setLaneMask(*s.store.current(), pastedOf(s, c, made.group), 0b0010u);
          REQUIRE(e.ok());
          REQUIRE(s.store.dispatch(e->command).ok());
        });
    for (uint32_t k = 0; k < kN; ++k) {
      CAPTURE(k);
      const double gain = k == 1 ? 1.0 : 0.5;
      CHECK(v.l[k] == doctest::Approx(leftOf(k) * gain).epsilon(1e-5));
      CHECK(v.r[k] == doctest::Approx(rightOf(k) * gain).epsilon(1e-5));
    }
  }
  SUBCASE("a live spread: Even from −0.3 to +0.3 around All = 0.5 — lane i at 0.2 + 0.2 · i") {
    const LaneValues v = settled([](Circuit& c, DeviceId src) {
      const VcaRoles g = vca(c, src, kMainPort, 0.5);
      addParams(c, g.value, {{laneSpreadParamName(kValueParam, LaneSpreadPart::Lo), -0.3},
                             {laneSpreadParamName(kValueParam, LaneSpreadPart::Hi), 0.3}});
      return std::pair{g.group, std::string(kMainPort)};
    });
    for (uint32_t k = 0; k < kN; ++k) {
      CAPTURE(k);
      const double gain = 0.5 - 0.3 + 0.6 * spreadFraction(SpreadShape::Even, kN, 0, k);
      CHECK(v.l[k] == doctest::Approx(leftOf(k) * gain).epsilon(1e-5));
      CHECK(v.r[k] == doctest::Approx(rightOf(k) * gain).epsilon(1e-5));
    }
  }
  SUBCASE("the Spread module (stereo, Scatter 0 … 1) times the lanes") {
    const LaneValues v = settled([](Circuit& c, DeviceId src) {
      SpreadOptions o;
      o.inGroup = c.group;
      o.lanes = kN;
      o.stereo = true;
      o.shape = SpreadShape::Scatter;
      SpreadRoles sr;
      c.take(spreadBlocks(c.ids, o, &sr));
      const DeviceId m = c.atom("mul");
      c.wire(src, kMainPort, m, "a");
      c.wire(sr.group, kMainPort, m, "b");
      return std::pair{m, std::string("out")};
    });
    for (uint32_t k = 0; k < kN; ++k) {
      CAPTURE(k);
      const double t = spreadFraction(SpreadShape::Scatter, kN, 0, k);
      CHECK(v.l[k] == doctest::Approx(leftOf(k) * t).epsilon(1e-5));
      CHECK(v.r[k] == doctest::Approx(rightOf(k) * t).epsilon(1e-5));
    }
  }
}

TEST_CASE("stereo lanes: Lanes -> Merge keeps left and right apart, x sqrt(N)") {
  const Base b0 = base();
  for (const uint32_t n : {2u, 4u, 8u}) {
    CAPTURE(n);
    Song s;
    IdSource ids;
    Circuit c(ids);
    const LaneModuleRoles fan = lanes(c, LaneModule::Lanes, n, true, c.stereo(c.impulse(), -0.5));
    const LaneModuleRoles merge = lanes(c, LaneModule::Merge, n, true, fan.group, kMainPort);
    c.out(merge.group, kMainPort);
    s.place(c.set);
    const Rendered r = render(s, 70);
    REQUIRE(r.error.empty());
    const double g = std::sqrt(static_cast<double>(n)) * b0.gain;
    CHECK(r.L[b0.index] == doctest::Approx(g).epsilon(1e-5));
    CHECK(r.R[b0.index] == doctest::Approx(-0.5 * g).epsilon(1e-5));
  }
}

TEST_CASE("stereo lanes: the JIT renders Lanes -> Matrix (3 stages) -> a masked VCA with a lane value -> Merge to the interpreter's bits") {
  auto play = [](bool jit) {
    Song s;
    IdSource ids;
    Circuit c(ids);
    const DeviceId win = window(c, 256.0);
    const LaneModuleRoles fan = lanes(c, LaneModule::Lanes, 4, true, pair(c, burst(c, win, 3), burst(c, win, 4)));
    const MatrixRoles m = matrix(c, 4, true, 3, 0.8, fan.group);
    const VcaRoles g = vca(c, m.group, kMainPort, 0.6);
    addParams(c, g.value, {{laneParamName(kValueParam, 1), -0.2}, {laneParamName(kValueParam, 3), 0.3}});
    const LaneModuleRoles merge = lanes(c, LaneModule::Merge, 4, true, g.group, kMainPort);
    c.out(merge.group, kMainPort);
    s.place(c.set);
    auto e = ops::setLaneMask(*s.store.current(), pastedOf(s, c, g.group), 0b0100u);
    REQUIRE(e.ok());
    REQUIRE(s.store.dispatch(e->command).ok());
    app::LinkConfig cfg;
    cfg.compileThread = false;
    cfg.sleepAfterMs = 0.0f;
    cfg.jit = jit;
    cfg.idleUnits = false;
    cfg.sampleRate = kRate;
    auto l = app::ProjectLink::create(cfg, s.store.current());
    REQUIRE_MESSAGE(l.ok(), (l.ok() ? std::string() : l.error().message));
    std::unique_ptr<app::ProjectLink> link = std::move(*l);
    link->play(0);
    if (jit) REQUIRE(link->waitForJit());
    Rendered out;
    std::vector<float> lb(kBlock), rb(kBlock);
    for (int64_t t = 0; t < 160 * kBlock; t += kBlock) {
      float* ch[2] = {lb.data(), rb.data()};
      {
        RtScope rt;
        DenormalGuard dg;
        link->engine().process(engine::AudioBlock{nullptr, 0, ch, 2, kBlock, t});
      }
      out.L.insert(out.L.end(), lb.begin(), lb.end());
      out.R.insert(out.R.end(), rb.begin(), rb.end());
    }
    CHECK(link->lastError().empty());
    return out;
  };
  const Rendered ref = play(false), jit = play(true);
  REQUIRE(energy(ref.L) > 1.0);
  REQUIRE(energy(ref.R) > 1.0);
  CHECK(sameBits(ref.L, jit.L));
  CHECK(sameBits(ref.R, jit.R));
}

TEST_CASE("stereo lanes: mono lanes into a stereo Matrix of the same width are cut with the kind's reason; one kind for the cable heals it") {
  Song s;
  IdSource ids;
  Circuit c(ids);
  const LaneModuleRoles fan = lanes(c, LaneModule::Lanes, 8, false, c.stereo(c.impulse(), 0.5));
  const MatrixRoles m = matrix(c, 4, true, 1, 0.0, {});
  const WireId in = c.wire(fan.group, kMainPort, m.group, kMainPort);
  const LaneModuleRoles merge = lanes(c, LaneModule::Merge, 4, true, m.group, kMainPort);
  c.out(merge.group, kMainPort);
  s.place(c.set);
  {
    const Rendered r = render(s, 70, {s.idOf(in)});
    CAPTURE(r.error);
    CHECK(r.error.empty());
    CHECK(r.cut[0] == std::string(kLaneKindRefusal));
    CHECK(peak(r.L) == 0.0);  // (the cable is out: nothing reaches the Matrix)
  }
  auto e = ops::setLaneStereo(*s.store.current(), s.store.ids(), pastedOf(s, c, m.group), true);
  REQUIRE_MESSAGE(e.ok(), (e.ok() ? std::string() : e.error().message));
  REQUIRE(s.store.dispatch(e->command).ok());
  const Rendered r = render(s, 70, {s.idOf(in)});
  CAPTURE(r.error);
  CHECK(r.error.empty());
  CHECK(r.cut[0].empty());
  const Base b0 = base();
  CHECK(r.L[b0.index] == doctest::Approx(2.0 * b0.gain).epsilon(1e-5));  // 4 stereo lanes, Mix 0: × √4
  CHECK(r.R[b0.index] == doctest::Approx(1.0 * b0.gain).epsilon(1e-5));
}

// SL.3: this was "on stereo lanes it is refused plainly" until the module ran per lane; the advice on mono lanes is now true.
TEST_CASE("stereo lanes: a Compressor on mono lanes says to switch the lanes to Stereo; on stereo lanes it plays") {
  for (const bool stereo : {false, true}) {
    CAPTURE(stereo);
    Song s;
    IdSource ids;
    Circuit c(ids);
    const LaneModuleRoles fan = lanes(c, LaneModule::Lanes, stereo ? 4 : 8, stereo, c.impulse());
    StockModuleOptions o;
    o.inGroup = c.group;
    BlockSet comp = compressorBlocks(ids, o);
    const DeviceId g = comp.devices.front()->id;
    c.take(std::move(comp));
    const WireId in = c.wire(fan.group, kMainPort, g, kMainPort);
    c.out(g, kMainPort);
    s.place(c.set);
    const Rendered r = render(s, 70, {s.idOf(in)});
    CAPTURE(r.error);
    CHECK(r.error.empty());
    CHECK(r.cut[0] == (stereo ? "" : "8 mono lanes into a stereo input: switch the lanes to Stereo, or merge them first"));
  }
}
