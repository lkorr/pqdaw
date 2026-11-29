// FD.9 (user report 2026-11-28: "a feedback loop with a delay into the matrix seems to do nothing when N is set to
// anything besides 2"): the loop impulse → [Lanes] → (+) → Delay Tap → Matrix → VCA g → back, built through the document
// and played through the link, every block inside RtScope.
//   - every N with everything on the cable at that N, every stage count, the stages set before or after the loop is
//     patched: the repeats are there and the energy per round trip falls by g² (Σ = first pass / (1 − g²), whole-sample
//     lane times; with a Spread's fractional times the Tap's cubic read loses a little more); the sub-blocked schedule,
//     the per-sample one and the JIT give the same bits
//   - N is the cable's (pq/document/lanes.h laneCableModules, ops::setLaneCount): a click on ANY module's N sets every
//     module on that lane cable — around the loop and through the blocks in between — in one undo step, and the loop
//     plays at every N; a second lane cable that only shares a mono modulator is left alone
//   - what the user hit: a Matrix whose N is not the cable's (a plain stereo cable into a Matrix of 8; 8 lanes into a
//     Matrix of 4) is REFUSED — its input cable is cut with a reason that says what to do, only the dry signal plays —
//     and giving the cable one N (the chip) brings the loop back
#include <doctest/doctest.h>

#include <cstring>
#include <optional>

#include "lanes_fixture.h"

using namespace pq;
using namespace pq::doc;
using namespace lanes_fixture;

namespace {

constexpr double kGain = 0.7;
constexpr size_t kFrames = 24000;

enum class Times : uint8_t { Knob, Pack, Spread };

// impulse · 0.25 → [Lanes fanN] → (+) → Delay Tap → Matrix matrixN (Guard on) → VCA 0.7 → back into the sum.
// fanN 0: no Lanes (a stereo cable; the Tap's output is the case's). Else the case's output is the Tap's lanes squared
// and merged: L + R = Σ lanes² · 1 / √(fanN / 2).
// Times: the Tap's knob at 10 ms; a Pack of whole-sample times 480 + 24 · lane (10 … 17.5 ms); a Spread (Scatter,
// 10 … 18 ms, fractional).
void build(Circuit& c, uint32_t fanN, uint32_t matrixN, Times times, uint32_t stages, uint32_t spreadN = 0) {
  const DeviceId quiet = c.atom("mul");
  c.wire(c.impulse(), "out", quiet, "a");
  c.wire(c.konst(0.25), kValueOutput, quiet, "b");
  const DeviceId imp = c.stereo(quiet, 1.0);
  DeviceId src = imp;
  std::string_view port = "out";
  if (fanN != 0) {
    src = c.lanes(LaneModule::Lanes, fanN, imp).group;
    port = kMainPort;
  }
  const DeviceId sum = c.atom("add");
  c.wire(src, port, sum, "a");
  DelayTapOptions to;
  to.inGroup = c.group;
  to.time = dsp::curvePosition(delayTimeCurve(), times == Times::Knob ? 0.010 : 0.0, 0.0);
  to.glide = 1;
  DelayTapRoles tap;
  c.take(delayTapBlocks(c.ids, to, &tap));
  c.wire(sum, "out", tap.group, kMainPort);
  if (times == Times::Pack) {
    std::vector<double> seconds;
    for (uint32_t i = 0; i < fanN; ++i) seconds.push_back((480.0 + 24.0 * i) / kRate);
    c.wire(c.laneValues(seconds), kMainPort, tap.time, kValueParam, WireLaw::Units);
  } else if (times == Times::Spread) {
    SpreadOptions so;
    so.inGroup = c.group;
    so.lanes = spreadN != 0 ? spreadN : fanN;
    so.shape = SpreadShape::Scatter;
    so.seed = 3;
    so.minCurve = so.maxCurve = dsp::curvePreset(dsp::CurvePreset::Linear, 0.0, 0.1);
    so.min = 0.010;
    so.max = 0.018;
    SpreadRoles spread;
    c.take(spreadBlocks(c.ids, so, &spread));
    c.wire(spread.group, "y", tap.time, kValueParam, WireLaw::Units);
  }
  MatrixOptions mo;
  mo.inGroup = c.group;
  mo.lanes = matrixN;
  mo.stages = stages;
  MatrixRoles matrix;
  c.take(matrixBlocks(c.ids, mo, &matrix));
  c.wire(tap.group, kMainPort, matrix.group, kMainPort);
  VcaOptions vo;
  vo.inGroup = c.group;
  vo.value = dsp::curvePosition(vcaCurve(), kGain, 0.7);
  VcaRoles vca;
  c.take(vcaBlocks(c.ids, vo, &vca));
  c.wire(matrix.group, kMainPort, vca.group, kMainPort);
  c.wire(vca.group, kMainPort, sum, "b");
  if (fanN != 0) {
    const DeviceId sq = c.atom("mul");
    c.wire(tap.group, kMainPort, sq, "a");
    c.wire(tap.group, kMainPort, sq, "b");
    c.out(c.lanes(LaneModule::Merge, fanN, sq, "out").group, kMainPort);
  } else
    c.out(tap.group, kMainPort);
}

// The placed modules that have an N, found by what they are (a paste gives fresh ids).
struct Placed {
  DeviceId matrix, fan, merge, spread, pack;
  std::vector<DeviceId> all;  // sorted
};
Placed placedOf(const Project& p) {
  Placed r;
  forEachDevice(p, [&](const Device& d, const Track&) {
    if (matrixInfo(p, d.id)) r.matrix = d.id;
    else if (spreadInfo(p, d.id)) r.spread = d.id;
    else if (const auto li = laneModuleInfo(p, d.id)) (li->kind == LaneModule::Lanes ? r.fan : li->kind == LaneModule::Merge ? r.merge : r.pack) = d.id;
    else return;
    r.all.push_back(d.id);
  });
  std::sort(r.all.begin(), r.all.end());
  return r;
}
uint32_t countOf(const Project& p, DeviceId d) {
  const Device* dev = findDevice(p, d).device;
  REQUIRE(dev != nullptr);
  const DeviceValue* v = dev->setting(kLaneCountSetting);
  return v != nullptr ? static_cast<uint32_t>(v->value) : 0u;
}

struct Out {
  std::vector<float> L, R;
  std::vector<std::string> cut;  // the reason of every cut cable
};
Out play(Song& s, bool jit = false, bool perSample = false, size_t frames = kFrames) {
  app::LinkConfig cfg;
  cfg.compileThread = false;
  cfg.sleepAfterMs = 0.0f;
  cfg.jit = jit;
  cfg.idleUnits = false;
  cfg.sampleRate = kRate;
  cfg.maxLoopSubBlock = perSample ? 1u : 0u;
  auto l = app::ProjectLink::create(cfg, s.store.current());
  REQUIRE_MESSAGE(l.ok(), (l.ok() ? std::string() : l.error().message));
  std::unique_ptr<app::ProjectLink> link = std::move(*l);
  link->play(0);
  if (jit) REQUIRE(link->waitForJit());
  Out out;
  std::vector<float> lb(kBlock), rb(kBlock);
  for (size_t t = 0; t < frames; t += kBlock) {
    float* ch[2] = {lb.data(), rb.data()};
    {
      RtScope rt;
      DenormalGuard dg;
      link->engine().process(engine::AudioBlock{nullptr, 0, ch, 2, kBlock, static_cast<int64_t>(t)});
    }
    out.L.insert(out.L.end(), lb.begin(), lb.end());
    out.R.insert(out.R.end(), rb.begin(), rb.end());
  }
  CHECK(link->lastError().empty());
  for (const Wire& w : wiresOf(*s.store.current()))
    if (const std::string m = link->wireError(w.id); !m.empty()) out.cut.push_back(m);
  return out;
}
bool sameBits(const Out& a, const Out& b) {
  return a.L.size() == b.L.size() && std::memcmp(a.L.data(), b.L.data(), a.L.size() * sizeof(float)) == 0 &&
         std::memcmp(a.R.data(), b.R.data(), a.R.size() * sizeof(float)) == 0;
}

const Base& impulseAt() {
  static const Base b = base();
  return b;
}
// The lanes' energy in [from, to): the merged squares (lanes) or L² + R² (a stereo case).
double energy(const Out& o, bool lanes, size_t from, size_t to) {
  double e = 0.0;
  for (size_t i = from; i < std::min(to, o.L.size()); ++i)
    e += lanes ? static_cast<double>(o.L[i]) + o.R[i] : static_cast<double>(o.L[i]) * o.L[i] + static_cast<double>(o.R[i]) * o.R[i];
  return e;
}
// Everything the loop gives / its first pass through the Tap (every time is 10 … 18 ms: the first pass is over 912
// samples after the impulse, the second starts at 960). A loop that decays by g² per round trip: 1 / (1 − g²).
double loopRatio(const Out& o, bool lanes) {
  const size_t first = impulseAt().index + 912;
  const double head = energy(o, lanes, 0, first);
  REQUIRE(head > 1e-4);
  return energy(o, lanes, 0, SIZE_MAX) / head;
}
constexpr double kExact = 1.0 / (1.0 - kGain * kGain);

void edit(Song& s, ops::EditResult e) {
  REQUIRE_MESSAGE(e.ok(), (e.ok() ? std::string() : e.error().message));
  REQUIRE(s.store.dispatch(e->command).ok());
}

}  // namespace

TEST_CASE("matrix loop: every N and stage count with the cable at one N — repeats falling by g² per round trip") {
  for (const uint32_t n : {2u, 4u, 8u, 16u})
    for (const uint32_t stages : {1u, 2u, 3u, 4u}) {
      CAPTURE(n);
      CAPTURE(stages);
      {
        Song s;
        IdSource ids;
        Circuit c(ids);
        build(c, n, n, Times::Pack, stages);
        s.place(c.set);
        const Out o = play(s);
        CHECK(o.cut.empty());
        CHECK(loopRatio(o, true) == doctest::Approx(kExact).epsilon(0.002));
      }
      if (stages == 1 || stages == 4) {  // a Spread's times: fractional (the Tap's cubic read takes some highs per pass)
        Song s;
        IdSource ids;
        Circuit c(ids);
        build(c, n, n, Times::Spread, stages);
        s.place(c.set);
        const Out o = play(s);
        CHECK(o.cut.empty());
        const double r = loopRatio(o, true);
        CHECK(r > 1.3);
        CHECK(r < kExact * 1.002);
      }
    }
}

TEST_CASE("matrix loop: the stages changed after the loop is patched; sub-blocked, per sample and JIT give the same bits") {
  for (const uint32_t n : {4u, 8u})
    for (const uint32_t stages : {1u, 3u}) {
      CAPTURE(n);
      CAPTURE(stages);
      Song s;
      IdSource ids;
      Circuit c(ids);
      build(c, n, n, Times::Pack, stages == 1 ? 3 : 1);  // patched at another stage count, then the chip
      s.place(c.set);
      edit(s, ops::setMatrixStages(*s.store.current(), s.store.ids(), placedOf(*s.store.current()).matrix, stages));
      const Out ref = play(s, false, true);
      CHECK(ref.cut.empty());
      CHECK(loopRatio(ref, true) == doctest::Approx(kExact).epsilon(0.002));
      CHECK(sameBits(ref, play(s, false, false)));
      CHECK(sameBits(ref, play(s, true, false)));
      CHECK(sameBits(ref, play(s, true, true)));
    }
}

TEST_CASE("lane count: N is the cable's — a click on any module's N sets every module on that lane cable, one undo step") {
  Song s;
  IdSource ids;
  Circuit c(ids);
  build(c, 8, 8, Times::Spread, 2);
  // A second lane cable in the same group that shares only a mono modulator with the loop's: Pack 4 → mul → Merge 4.
  const DeviceId lfo = c.atom("phasor");
  c.wire(c.konst(3.0), kValueOutput, lfo, "hz");
  const DeviceId other = c.laneValues({0.1, 0.2, 0.3, 0.4});
  const DeviceId scaled = c.atom("mul");
  c.wire(other, kMainPort, scaled, "a");
  c.wire(lfo, "out", scaled, "b");
  (void)c.lanes(LaneModule::Merge, 4, scaled, "out");
  s.place(c.set);
  // The LFO also reaches the loop's cable (into the Matrix's Mix): a mono signal joins a lane cable, it is not one.
  {
    const Project& p = *s.store.current();
    DeviceId placedLfo, mix;
    forEachDevice(p, [&](const Device& d, const Track&) {
      if (isAtomDevice(d) && atomDeviceName(d) == "phasor" && d.name == "phasor") {
        bool feedsMul = false;
        for (const Wire& w : wiresOf(p))
          if (w.from == d.id && w.param == "b") feedsMul = true;
        if (feedsMul) placedLfo = d.id;
      }
    });
    const std::optional<MatrixInfo> mi = matrixInfo(p, placedOf(p).matrix);
    REQUIRE(mi.has_value());
    mix = mi->roles.mix;
    REQUIRE(placedLfo.valid());
    Wire w;
    w.id = s.store.ids().wire();
    w.from = placedLfo;
    w.port = "out";
    w.to = mix;
    w.param = std::string(kValueParam);
    w.law = WireLaw::Units;
    w.amount = 1.0;
    edit(s, ops::connect(p, s.store.ids(), w));
  }
  // The loop's cable: Lanes, the Spread (through the Tap's Time), the Matrix, the Merge behind the squarer. Not the
  // other cable's Pack and Merge.
  std::vector<DeviceId> loopModules, otherModules;
  {
    const Project& p = *s.store.current();
    forEachDevice(p, [&](const Device& d, const Track&) {
      if (!laneModuleInfo(p, d.id) && !matrixInfo(p, d.id) && !spreadInfo(p, d.id)) return;
      (countOf(p, d.id) == 4 ? otherModules : loopModules).push_back(d.id);
    });
    std::sort(loopModules.begin(), loopModules.end());
    std::sort(otherModules.begin(), otherModules.end());
    REQUIRE(loopModules.size() == 4);
    REQUIRE(otherModules.size() == 2);
    for (const DeviceId d : loopModules) CHECK(laneCableModules(p, d) == loopModules);
    for (const DeviceId d : otherModules) CHECK(laneCableModules(p, d) == otherModules);
    CHECK(laneCableModules(p, s.group).empty());  // (not a module with an N)
  }
  const uint32_t counts[] = {4, 16, 2, 8};
  uint32_t before = 8;
  for (size_t k = 0; k < loopModules.size(); ++k) {
    const uint32_t n = counts[k];
    CAPTURE(n);
    edit(s, ops::setLaneCount(*s.store.current(), s.store.ids(), loopModules[k], n));  // each module's chip in turn
    for (const DeviceId d : loopModules) CHECK(countOf(*s.store.current(), d) == n);
    for (const DeviceId d : otherModules) CHECK(countOf(*s.store.current(), d) == 4);
    const Out o = play(s);
    CHECK(o.cut.empty());
    const double r = loopRatio(o, true);
    CHECK(r > 1.3);
    CHECK(r < kExact * 1.002);
    // One undo step: the whole cable back at the N before.
    REQUIRE(s.store.undo());
    for (const DeviceId d : loopModules) CHECK(countOf(*s.store.current(), d) == before);
    REQUIRE(s.store.redo());
    for (const DeviceId d : loopModules) CHECK(countOf(*s.store.current(), d) == n);
    before = n;
  }
}

TEST_CASE("matrix loop: a Matrix whose N is not its cable's is refused where the user sees it, and one N for the cable heals it") {
  // What the user had: a plain stereo cable through a Delay Tap into a Matrix (8 lanes as placed) and back.
  for (const uint32_t n : {4u, 8u, 16u}) {
    CAPTURE(n);
    Song s;
    IdSource ids;
    Circuit c(ids);
    build(c, 0, n, Times::Knob, 1);
    s.place(c.set);
    const DeviceId matrix = placedOf(*s.store.current()).matrix;
    const Out o = play(s);
    // Only the dry pass: the impulse once through the Tap, nothing after it.
    CHECK(loopRatio(o, false) == doctest::Approx(1.0).epsilon(1e-9));
    const std::string want = "A stereo signal into a module set to " + std::to_string(n) + " lanes: add a Lanes module before it and a Merge after it (its menu: Wrap in Lanes / Merge), or set its lane count to 2";
    CHECK(std::find(o.cut.begin(), o.cut.end(), want) != o.cut.end());
    // The explicit way out (ops::wrapInLanes: the module's menu): a Lanes on the stereo cable into the loop, a Merge on
    // the cable out to the mixer — the loop runs at N lanes; undone, the document is what it was.
    {
      const LaneCableEdges edges = laneCableEdges(*s.store.current(), matrix);
      CHECK(edges.in.size() == 1);
      CHECK(edges.out.size() == 1);
      edit(s, ops::wrapInLanes(*s.store.current(), s.store.ids(), matrix));
      const Placed at = placedOf(*s.store.current());
      REQUIRE(at.fan.valid());
      REQUIRE(at.merge.valid());
      CHECK(countOf(*s.store.current(), at.fan) == n);
      CHECK(countOf(*s.store.current(), at.merge) == n);
      CHECK(laneCableModules(*s.store.current(), matrix) == at.all);
      const Out wrapped = play(s);
      CHECK(wrapped.cut.empty());
      CHECK(loopRatio(wrapped, false) > 1.1);  // (the merged lanes, not their energies: the repeats are there)
      CHECK_FALSE(ops::wrapInLanes(*s.store.current(), s.store.ids(), matrix).ok());  // nothing left to wrap
      REQUIRE(s.store.undo());
      CHECK_FALSE(placedOf(*s.store.current()).fan.valid());
    }
    // No lane cable: the chip sets the Matrix alone, and at 2 the stereo loop runs.
    CHECK(laneCableModules(*s.store.current(), matrix) == std::vector<DeviceId>{matrix});
    edit(s, ops::setLaneCount(*s.store.current(), s.store.ids(), matrix, 2));
    const Out healed = play(s);
    CHECK(healed.cut.empty());
    CHECK(loopRatio(healed, false) == doctest::Approx(kExact).epsilon(0.002));
  }
  // A document that still holds two counts on one cable (built so; the chips can no longer make it): 8 lanes into a
  // Matrix of 4 is cut, and any chip on the cable gives it one N again.
  {
    Song s;
    IdSource ids;
    Circuit c(ids);
    build(c, 8, 4, Times::Spread, 2, 16);
    s.place(c.set);
    const Placed at = placedOf(*s.store.current());
    const Out o = play(s);
    CHECK(std::find(o.cut.begin(), o.cut.end(), "8 lanes into a module set to 4 lanes: set its lane count to 8") != o.cut.end());
    CHECK(laneCableModules(*s.store.current(), at.fan) == at.all);
    edit(s, ops::setLaneCount(*s.store.current(), s.store.ids(), at.fan, 8));  // the lit cell of Lanes' own chip
    for (const DeviceId d : at.all) CHECK(countOf(*s.store.current(), d) == 8);
    const Out healed = play(s);
    CHECK(healed.cut.empty());
    CHECK(loopRatio(healed, true) > 1.3);
  }
}
