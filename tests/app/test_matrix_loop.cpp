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
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "lanes_fixture.h"
#include "../support/blocks.h"
#include "pq/document/edit_devices.h"
#include "pq/document/edit_lanes.h"
#include "pq/document/modules.h"
#include "pq/document/modules_effects.h"
#include "pq/document/modules_imager.h"
#include "pq/document/modules_lanes.h"

using namespace pq;
using namespace pq::doc;
using namespace lanes_fixture;

namespace {

constexpr double kGain = 0.7;
constexpr size_t kFrames = 24000;

enum class Times : uint8_t { Knob, Pack, Spread };

// impulse · 0.25 → [Lanes fanN] → (+) → Delay Tap → Matrix matrixN (Guard on) → VCA 0.7 → back into the sum.
// fanN 0: no Lanes (a stereo cable into the sum: BR.Z2 fans it out to the loop's lanes). The case's output is the Tap's
// lanes squared and merged: L + R = Σ lanes² · 1 / √(N / 2).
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
    c.addAfter(c.laneValues(seconds), kMainPort, tap.time);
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
    c.addAfter(spread.group, "y", tap.time);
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
  // BR.Z2: without a Lanes the stereo source is FANNED OUT where it joins the Matrix's lanes: the loop carries matrixN
  // lanes either way.
  const uint32_t outN = fanN != 0 ? fanN : matrixN;
  const DeviceId sq = c.atom("mul");
  c.wire(tap.group, kMainPort, sq, "a");
  c.wire(tap.group, kMainPort, sq, "b");
  c.out(c.lanes(LaneModule::Merge, outN, sq, "out").group, kMainPort);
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
        // BR.AC: the Matrix's longest delay is Smear at every N (default 8 ms; × 2 per stage), so at 3 or 4 stages a round
        // trip is up to 17.5 + 56 ms: twice the render for the tail to fall below the check's 0.2 %.
        const Out o = play(s, false, false, stages > 2 ? 2 * kFrames : kFrames);
        CHECK(o.cut.empty());
        CHECK(loopRatio(o, true) == doctest::Approx(kExact).epsilon(0.002));
      }
      if (stages == 1 || stages == 4) {  // a Spread's times: fractional (the Tap's cubic read takes some highs per pass)
        Song s;
        IdSource ids;
        Circuit c(ids);
        build(c, n, n, Times::Spread, stages);
        s.place(c.set);
        const Out o = play(s, false, false, stages > 2 ? 2 * kFrames : kFrames);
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
    edit(s, ops::connectWire(p, s.store.ids(), placedLfo, "out", mix, std::string(kValueParam)));  // a Raw cable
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

// BR.Z2 (user 2026-12-07, ticket 2026-12-07_07-32-17: "it should just auto convert … depending on the topology"): this
// case asserted FD.9's decision — a plain stereo cable into a loop with a Matrix of N lanes was REFUSED ("A stereo
// signal into a module set to N lanes: add a Lanes module before it …") and ops::wrapInLanes was the way out. The
// requirement changed: the stereo cable is fanned out to the N lanes exactly as a Lanes module would do it, so the loop
// plays, bit for bit what the same loop with an explicit Lanes plays. What is still refused is below (two lane counts).
TEST_CASE("matrix loop: a plain stereo cable into a Matrix loop of N lanes fans out like Lanes (BR.Z2); two lane counts on one cable are still refused, and one N heals it") {
  // What the user had (FD.9's report): a plain stereo cable through a Delay Tap into a Matrix (8 lanes as placed) and back.
  for (const uint32_t n : {4u, 8u, 16u}) {
    CAPTURE(n);
    Song s;
    IdSource ids;
    Circuit c(ids);
    build(c, 0, n, Times::Knob, 1);
    s.place(c.set);
    const DeviceId matrix = placedOf(*s.store.current()).matrix;
    const Out o = play(s);
    CHECK(o.cut.empty());
    // The loop runs: repeats falling by g² per round trip (whole-sample times: exactly).
    CHECK(loopRatio(o, true) == doctest::Approx(kExact).epsilon(0.002));
    // The stereo cable where it joins the lanes (the sum's input) is the fanned one, to n channels; it stays a plain cable.
    {
      const LaneWidths lw = laneWidths(*s.store.current());
      CHECK(lw.bound.empty());
      REQUIRE(lw.fanned.size() == 1);
      CHECK(lw.fanned[0].second == n);
      CHECK(lw.of(lw.fanned[0].first) == 0);
    }
    // == the same loop with a Lanes module on that cable, bit for bit; the per-sample schedule and the JIT agree.
    {
      Song e;
      IdSource eids;
      Circuit ec(eids);
      build(ec, n, n, Times::Knob, 1);
      e.place(ec.set);
      const Out lanes = play(e);
      CHECK(lanes.cut.empty());
      CHECK(sameBits(o, lanes));
    }
    CHECK(sameBits(o, play(s, false, true)));
    CHECK(sameBits(o, play(s, true)));
    // The chip still sets the cable's N: at 2 the loop is a plain stereo loop (nothing to fan).
    edit(s, ops::setLaneCount(*s.store.current(), s.store.ids(), matrix, 2));
    const Out stereo = play(s);
    CHECK(stereo.cut.empty());
    CHECK(laneWidths(*s.store.current()).fanned.empty());
    CHECK(loopRatio(stereo, true) == doctest::Approx(kExact).epsilon(0.002));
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

// ---- BR.Z (bug 2026-12-07_07-32-17) --------------------------------------------------------------------------------
// "if I add a Merge in the middle of a path with a matrix split cable, later matrix split cables become invalid …
// deleting and recreating the cable fixes it". The user's loop: a mono source → Matrix (8) → Delay Tap → [Merge] → VCA →
// back into the Matrix. What is refused is DERIVED from the circuit at every edit — the same in a link that lived
// through the edits as in one made fresh on the document. (Before: a cable edit did not retry the cuts of its tracks, so
// the cut on the Matrix's own inside outlived the cable that caused it, and the redrawn cable "worked" — the Matrix
// played nothing.)
#include "pq/views/view_context.h"

namespace {

struct MergeLoop {
  Song s;
  WireId back;  // VCA → Matrix
  MergeLoop() {
    IdSource ids;
    Circuit c(ids);
    const DeviceId quiet = c.atom("mul");  // a MONO source (it joins the lanes: broadcast)
    c.wire(c.impulse(), "out", quiet, "a");
    c.wire(c.konst(0.25), kValueOutput, quiet, "b");
    MatrixOptions mo;
    mo.inGroup = c.group;
    mo.lanes = 8;
    mo.stages = 2;
    MatrixRoles m;
    c.take(matrixBlocks(c.ids, mo, &m));
    c.wire(quiet, "out", m.group, kMainPort);
    const DelayTapRoles t = c.delayTap(m.group, kMainPort, 0.010);
    const LaneModuleRoles mg = c.lanes(LaneModule::Merge, 8, t.group, kMainPort);
    VcaOptions vo;
    vo.inGroup = c.group;
    vo.value = dsp::curvePosition(vcaCurve(), kGain, 0.7);
    VcaRoles v;
    c.take(vcaBlocks(c.ids, vo, &v));
    c.wire(mg.group, kMainPort, v.group, kMainPort);
    const WireId b = c.wire(v.group, kMainPort, m.group, kMainPort);
    c.out(c.lanes(LaneModule::Merge, 8, m.group, kMainPort).group, kMainPort);
    s.place(c.set);
    back = s.idOf(b);
  }
};

std::unique_ptr<app::ProjectLink> linkOn(const Snapshot& doc) {
  app::LinkConfig cfg;
  cfg.compileThread = false;
  cfg.sleepAfterMs = 0.0f;
  cfg.jit = false;
  cfg.idleUnits = false;
  cfg.sampleRate = kRate;
  auto l = app::ProjectLink::create(cfg, doc);
  REQUIRE_MESSAGE(l.ok(), (l.ok() ? std::string() : l.error().message));
  return std::move(*l);
}
// The cut cables as the user sees them: "from.port > to.param: reason", sorted (ids left out: a redrawn cable is new).
std::vector<std::string> cutsOf(app::ProjectLink& link, const Project& p) {
  link.flush();
  CHECK(link.lastError().empty());
  std::vector<std::string> out;
  for (const Wire& w : wiresOf(p))
    if (const std::string m = link.wireError(w.id); !m.empty())
      out.push_back(std::to_string(w.from.value) + "." + w.port + " > " + std::to_string(w.to.value) + "." + w.param + ": " + m);
  std::sort(out.begin(), out.end());
  return out;
}

}  // namespace

TEST_CASE("BR.Z / BR.Z2: a Merge put into / taken out of a Matrix loop — the stereo cable after it fans out to the Matrix's lanes; "
          "what is cut follows the circuit at every edit (live link == fresh link), lane shapes re-derived") {
  MergeLoop m;
  std::unique_ptr<app::ProjectLink> link = linkOn(m.s.store.current());
  views::ViewContext ctx(*link);
  ctx.store().reset(m.s.store.current());
  link->attach(ctx);
  struct Detach {
    app::ProjectLink& l;
    ~Detach() { l.detach(); }
  } detach{*link};
  auto live = [&] { return cutsOf(*link, *ctx.doc()); };
  auto fresh = [&] { return cutsOf(*linkOn(ctx.doc()), *ctx.doc()); };
  auto same = [&](const char* when) {
    INFO(std::string(when));
    const std::vector<std::string> a = live(), b = fresh();
    CHECK(a == b);
    return a;
  };
  auto run = [&](ops::EditResult e) {
    REQUIRE_MESSAGE(e.ok(), (e.ok() ? std::string() : e.error().message));
    REQUIRE(ctx.store().dispatch(e->command).ok());
  };
  auto shape = [&](WireId w) { return laneWidths(*ctx.doc()).shapeOf(w); };
  // The cable back into the Matrix and the two round the Merge, by their ends (a redrawn cable has a new id).
  const Wire back = *findWire(*ctx.doc(), m.back);
  Wire intoMerge, outOfMerge;
  for (const Wire& w : wiresOf(*ctx.doc()))  // (Merge → VCA: the lane module wired into the VCA's main input)
    if (w.to == back.from && w.param == kMainPort && w.port == kMainPort && laneModuleInfo(*ctx.doc(), w.from)) outOfMerge = w;
  for (const Wire& w : wiresOf(*ctx.doc()))
    if (outOfMerge.id.valid() && w.to == outOfMerge.from && w.param == kMainPort) intoMerge = w;
  REQUIRE(intoMerge.id.valid());
  REQUIRE(outOfMerge.id.valid());
  const DeviceId matrix = back.to;
  REQUIRE(matrixInfo(*ctx.doc(), matrix).has_value());
  auto backNow = [&] {  // the cable VCA → Matrix as it is now
    for (const Wire& w : wiresOf(*ctx.doc()))
      if (w.from == back.from && w.to == back.to && w.port == back.port && w.param == back.param) return w.id;
    return WireId{};
  };

  // As built (the ticket's shot): the Merge in the loop — what comes back into the Matrix is a stereo signal. BR.Z2: it
  // is fanned out to the Matrix's 8 lanes (before: refused, FD.9); the cable is a plain one, nothing is cut.
  const std::vector<std::string> merged = same("as built");
  CHECK(merged.empty());
  CHECK_FALSE(shape(m.back).valid());  // a plain cable after the Merge
  CHECK(laneWidths(*ctx.doc()).fanOf(m.back) == 8);
  CHECK(laneWidths(*ctx.doc()).bound.empty());

  // The Merge taken out (the user's circuit before: Delay Tap → VCA): the loop is one lane cable of 8, nothing refused.
  const WireId round[2] = {intoMerge.id, outOfMerge.id};
  run(ops::deleteWires(*ctx.doc(), round));
  run(ops::connectWire(*ctx.doc(), ctx.store().ids(), intoMerge.from, intoMerge.port, outOfMerge.to, outOfMerge.param));
  CHECK(same("Merge taken out").empty());
  CHECK(shape(m.back) == LaneShape{8, false});
  // … the lane-count chip on that loop: every cable of it at the new N in the same edit.
  run(ops::setLaneCount(*ctx.doc(), ctx.store().ids(), matrix, 4));
  CHECK(same("4 lanes").empty());
  CHECK(shape(m.back) == LaneShape{4, false});
  REQUIRE(ctx.store().undo());
  CHECK(same("8 lanes again").empty());
  CHECK(shape(m.back) == LaneShape{8, false});

  // The Merge comes in (the user's edit: the undo of taking it out): the cable after it is a plain one in the same
  // edit, and refused exactly as in the document loaded fresh.
  REQUIRE(ctx.store().undo());
  REQUIRE(ctx.store().undo());
  CHECK(same("Merge put in") == merged);
  CHECK_FALSE(shape(m.back).valid());
  CHECK(laneWidths(*ctx.doc()).fanOf(m.back) == 8);

  // "Deleting and recreating the cable": the same cable in the same circuit either way.
  const WireId one[1] = {m.back};
  run(ops::deleteWires(*ctx.doc(), one));
  CHECK(same("cable deleted").empty());
  run(ops::connectWire(*ctx.doc(), ctx.store().ids(), back.from, back.port, back.to, back.param));
  REQUIRE(backNow().valid());
  CHECK(backNow() != m.back);
  CHECK(same("cable drawn again") == merged);
  CHECK(laneWidths(*ctx.doc()).fanOf(backNow()) == 8);
  REQUIRE(ctx.store().undo());
  CHECK(same("redraw undone").empty());
  REQUIRE(ctx.store().undo());
  CHECK(same("delete undone") == merged);

  // The Tap's 8 lanes cabled straight to the case's Out too: a lane cable into the mixer, merged there (BR25.A: it was cut);
  // the cable deleted, everything is as before.
  run(ops::connectWire(*ctx.doc(), ctx.store().ids(), intoMerge.from, intoMerge.port, m.s.group, std::string(kGroupOutPort)));
  const std::vector<std::string> wide = same("8 lanes to the mixer");
  CHECK(wide.empty());
  WireId extra;
  for (const Wire& w : wiresOf(*ctx.doc()))
    if (w.from == intoMerge.from && w.to == m.s.group && w.param == kGroupOutPort) extra = w.id;
  REQUIRE(extra.valid());
  const WireId gone[1] = {extra};
  run(ops::deleteWires(*ctx.doc(), gone));
  CHECK(same("that cable deleted").empty());

}

// ---- BR.Z2: the ticket's project as filed (tests/app/fixtures/brz2_merge_loop: bug 2026-12-07_07-32-17) ---------------
#include <filesystem>

#include "pq/document/serialize.h"

namespace {

struct TicketOut {
  std::vector<float> L, R;
  std::vector<std::pair<uint32_t, std::string>> cut;  // (wire id, reason)
};
TicketOut playTicket(const Snapshot& doc, bool jit) {
  app::LinkConfig cfg;
  cfg.compileThread = false;
  cfg.sleepAfterMs = 0.0f;
  cfg.jit = jit;
  cfg.idleUnits = false;
  cfg.sampleRate = kRate;
  auto l = app::ProjectLink::create(cfg, doc);
  REQUIRE_MESSAGE(l.ok(), (l.ok() ? std::string() : l.error().message));
  std::unique_ptr<app::ProjectLink> link = std::move(*l);
  link->play(0);
  if (jit) REQUIRE(link->waitForJit());
  TicketOut out;
  std::vector<float> lb(kBlock), rb(kBlock);
  for (size_t t = 0; t < 48000; t += kBlock) {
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
  for (const Wire& w : wiresOf(*doc))
    if (const std::string m = link->wireError(w.id); !m.empty()) out.cut.emplace_back(w.id.value, m);
  return out;
}
bool sameBitsOf(const TicketOut& a, const TicketOut& b) {
  return a.L.size() == b.L.size() && std::memcmp(a.L.data(), b.L.data(), a.L.size() * sizeof(float)) == 0 &&
         std::memcmp(a.R.data(), b.R.data(), a.R.size() * sizeof(float)) == 0;
}
double energyOf(const TicketOut& o, size_t from = 0) {
  double e = 0.0;
  for (size_t i = from; i < o.L.size(); ++i) e += static_cast<double>(o.L[i]) * o.L[i] + static_cast<double>(o.R[i]) * o.R[i];
  return e;
}

// CP.8 (the project of 2026-12-24_00-01-36, its return "A Return"): Matrix → Merge → Compressor on the path, the loop
// Matrix → VCA → Delay Tap → Stereo Imager → Matrix beside it; the Compressor's Sidechain fed from another track and from
// the loop's lanes.
struct LoopReturn {
  DocumentStore store;
  TrackId ret;
  std::vector<DeviceId> top;  // Matrix, Merge, Compressor, VCA, Delay Tap, Stereo Imager
  explicit LoopReturn(bool stereoLanes) {
    store.setDeviceLibrary(&playback_fixture::unitsLibrary());
    const TrackId key = edit(ops::createTrack(*store.current(), store.ids(), TrackKind::Audio, {}, "Key")).tracks.at(0);
    ret = edit(ops::createTrack(*store.current(), store.ids(), TrackKind::Return, {}, "Return")).tracks.at(0);
    const DeviceId tap = test_blocks::addModule(store, key, "utility", 0);
    MatrixOptions mo;
    mo.lanes = stereoLanes ? 3 : 8;
    mo.stereo = stereoLanes;
    mo.stages = 3;
    LaneModuleOptions lo;
    lo.lanes = mo.lanes;
    lo.stereo = stereoLanes;
    IdSource a, b, c;
    const DeviceId matrix = paste(matrixBlocks(a, mo)), merge = paste(laneModuleBlocks(b, LaneModule::Merge, lo));
    edit(ops::insertOnPath(*store.current(), store.ids(), matrix, 0));
    edit(ops::insertOnPath(*store.current(), store.ids(), merge, 1));
    const DeviceId comp = test_blocks::addModule(store, ret, "compressor", 2);
    const DeviceId vca = test_blocks::addModule(store, ret, "vca", ops::kOffPath), delay = test_blocks::addModule(store, ret, "delay_tap", ops::kOffPath);
    const DeviceId imager = paste(stereoImagerBlocks(c));
    cable(matrix, vca);
    cable(vca, delay);
    cable(delay, imager);
    cable(imager, matrix);
    DeviceId on, sidechain;
    for (const Device* d : groupMembers(findTrackPtr(*store.current(), ret)->devices, comp))
      if (d->name == "Sidechain") (isValueDevice(*d) ? on : sidechain) = d->id;
    REQUIRE(on.valid());
    REQUIRE(sidechain.valid());
    REQUIRE(store.dispatch(SetDeviceParam{on, std::string(kValueParam), 1.0}).ok());
    cable(tap, sidechain);
    cable(delay, sidechain);
    top = {matrix, merge, comp, vca, delay, imager};
  }
  ops::Edit edit(const ops::EditResult& e) {
    REQUIRE_MESSAGE(e.ok(), (e.ok() ? std::string() : e.error().message));
    REQUIRE(store.dispatch(e->command).ok());
    return *e;
  }
  DeviceId paste(const BlockSet& set) { return edit(ops::pasteBlocks(*store.current(), store.ids(), ret, set)).devices.at(0); }
  void cable(DeviceId from, DeviceId to) {
    edit(ops::connectWire(*store.current(), store.ids(), from, std::string(kMainPort), to, std::string(kMainPort)));
  }
  // The project with `off` switched off: does it compile, and what is cut?
  std::vector<std::string> without(const std::vector<DeviceId>& off) {
    for (const DeviceId d : off) REQUIRE(store.dispatch(SetDeviceActive{d, false}).ok());
    const std::unique_ptr<app::ProjectLink> link = linkOn(store.current());  // (REQUIREs that it compiles)
    std::vector<std::string> cut = cutsOf(*link, *store.current());          // (CHECKs that there is no error)
    for (const DeviceId d : off) REQUIRE(store.dispatch(SetDeviceActive{d, true}).ok());
    return cut;
  }
  std::string names(const std::vector<DeviceId>& off) {
    std::string s;
    for (const DeviceId d : off) s += (s.empty() ? "" : " + ") + findDevice(*store.current(), d).device->name;
    return s;
  }
};

}  // namespace

TEST_CASE("CP.8: a return with a Matrix loop, a Merge and a keyed Compressor compiles with nothing cut, whichever of its devices is "
          "switched off; the Matrix and the VCA together") {
  LoopReturn r(true);
  CHECK(r.without({}) == std::vector<std::string>{});
  for (const DeviceId d : r.top) {
    CAPTURE(r.names({d}));
    CHECK(r.without({d}) == std::vector<std::string>{});
  }
  CHECK(r.without({r.top[0], r.top[3]}) == std::vector<std::string>{});
}

TEST_CASE("CP.8: … every set of its devices, mono lanes too, and one block of each kind inside them" * doctest::test_suite("slow")) {
  for (const bool stereoLanes : {false, true}) {
    LoopReturn r(stereoLanes);
    CAPTURE(stereoLanes);
    for (uint32_t set = 0; set < (1u << r.top.size()); ++set) {
      std::vector<DeviceId> off;
      for (size_t i = 0; i < r.top.size(); ++i)
        if ((set >> i & 1u) != 0) off.push_back(r.top[i]);
      if (!stereoLanes && off.size() > 2) continue;
      CAPTURE(r.names(off));
      CHECK(r.without(off) == std::vector<std::string>{});
    }
    std::vector<DeviceId> inside;
    std::set<std::pair<DeviceId, std::string>> seen;  // (a module's lanes are built alike: one of each kind per group)
    for (const DevicePtr& d : findTrackPtr(*r.store.current(), r.ret)->devices)
      if (stereoLanes && d->group.valid() && seen.emplace(d->group, d->patch).second) inside.push_back(d->id);
    for (const DeviceId d : inside) {
      CAPTURE(d.value);
      CAPTURE(r.names({d}));
      (void)r.without({d});  // (it compiles; one lane's `pack` off is fewer lanes: a cable of that module may be refused)
    }
  }
}

// The project as the user filed it (a note added: it has no clip): mono Basic Synth → Matrix (8 lanes) → Delay Tap →
// Merge → VCA 0.70 → back into the Matrix; the Matrix also → Stereo Imager → the mixer. Before BR.Z2 the cable VCA →
// Matrix (wire 780) was cut ("A stereo signal into a module set to 8 lanes …") and the feedback silent.
TEST_CASE("BR.Z2: the ticket's project — the Merge → VCA → Matrix cable is valid, fanned to the Matrix's 8 lanes and audible; "
          "interpreter == JIT; the Merge taken out and put back (undo)") {
  LoadOptions lo;
  auto r = loadProject((std::filesystem::path(PQ_TEST_DATA_DIR) / "app" / "fixtures" / "brz2_merge_loop").string(), lo);
  REQUIRE_MESSAGE(r.ok(), (r.ok() ? std::string() : r.error().message));
  DocumentStore store(r->project);
  store.setDeviceLibrary(&playback_fixture::unitsLibrary());
  const TrackId track{4};
  const WireId back{780};
  const DeviceId merge{842}, matrix{110}, vca{773};
  REQUIRE(store.dispatch(AddClip{track, playback_fixture::clip(store.ids(), 0, kPpq, {playback_fixture::note(store.ids(), 0, kPpq / 4, 0)}, "n")}).ok());
  {
    const Wire* w = findWire(*store.current(), back);
    REQUIRE(w != nullptr);
    REQUIRE(w->from == vca);
    REQUIRE(w->to == matrix);
  }
  // The document: a plain cable, fanned out to 8; nothing bound.
  {
    const LaneWidths lw = laneWidths(*store.current());
    CHECK(lw.fanOf(back) == 8);
    CHECK_FALSE(lw.shapeOf(back).valid());
    CHECK(lw.bound.empty());
  }
  // Played: nothing cut, and the feedback is heard — the tail after the note (from 0.5 s) holds the repeats.
  const TicketOut with = playTicket(store.current(), false);
  CHECK(with.cut.empty());
  CHECK(energyOf(with) > 1.0);
  CHECK(sameBitsOf(with, playTicket(store.current(), true)));  // the JIT
  {
    const WireId one[1] = {back};
    auto e = ops::deleteWires(*store.current(), one);
    REQUIRE(e.ok());
    REQUIRE(store.dispatch(e->command).ok());
    const TicketOut without = playTicket(store.current(), false);
    CHECK(without.cut.empty());
    CHECK(energyOf(with, 24000) > 1e-3);
    CHECK(energyOf(with, 24000) > 4.0 * energyOf(without, 24000));
    REQUIRE(store.undo());
  }
  // The Merge taken out: the loop is one lane cable of 8 again (nothing to fan); undo: fanned again. Nothing cut either way.
  {
    const DeviceId gone[1] = {merge};
    auto e = ops::dissolveDevices(*store.current(), store.ids(), &playback_fixture::unitsLibrary(), gone);
    REQUIRE_MESSAGE(e.ok(), (e.ok() ? std::string() : e.error().message));
    REQUIRE(store.dispatch(e->command).ok());
    const LaneWidths lw = laneWidths(*store.current());
    CHECK(lw.fanOf(back) == 0);
    CHECK(lw.shapeOf(back) == LaneShape{8, false});
    const TicketOut loop = playTicket(store.current(), false);
    CHECK(loop.cut.empty());
    CHECK(energyOf(loop, 24000) > 1e-3);
    REQUIRE(store.undo());
    CHECK(laneWidths(*store.current()).fanOf(back) == 8);
    CHECK(sameBitsOf(with, playTicket(store.current(), false)));
  }
}
