// FD.4 (docs/plans/FD.md "FD.4"; pq/document/modules.h "the Matrix", edit_ops.h "FD.4"):
//   blocks      the Matrix of every N and stage count: the chain In → Mix 1 [→ Delays k → Mix k + 1] → Guard → Out of
//               child groups, the atoms of a Mix stage (2·N·log2 N for the butterflies) and of a Delays stage (one
//               whole-sample delay line, 2 N constants), its settings and face; pasted, everything lowers
//   times       matrixStageTime (BR.AC): Smear / d per lane, d the first N of 1, 2, 3, 5, 7 … (a permutation per stage);
//               the longest = Smear at every N
//   reference   matrixMixReference: the identity at Mix 0, a Hadamard matrix (± 1 / √N, orthogonal) at Mix 1, orthogonal
//               in between
//   shape       setLaneCount / setMatrixStages: one undo step each (save / load round trip), the stage groups, the
//               controls and a module cabled in between two stages stay; stages are spliced in and out at the end; a
//               broken chain or the same shape again rebuilds the whole inside; refusals
//   width       a cable that is not N lanes wide is bound at the Matrix's own input (laneWidths)
//   soft clip   the Math op's reference: the identity inside ±1 exactly, C1 at ±1, below 2 everywhere
#include <bit>
#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <map>
#include <set>
#include <string>
#include <vector>

#include "../support/blocks.h"
#include "pq/document/commands.h"
#include "pq/document/devices.h"
#include "pq/document/edit_devices.h"
#include "pq/document/edit_lanes.h"
#include "pq/document/edit_tracks.h"
#include "pq/document/modules.h"
#include "pq/document/modules_eq.h"
#include "pq/document/modules_lanes.h"
#include "pq/document/modules_math.h"
#include "pq/document/lanes.h"
#include "pq/document/lower.h"
#include "pq/document/model.h"
#include "pq/document/panel.h"
#include "pq/document/serialize.h"
#include "pq/document/store.h"

using namespace pq::doc;

namespace {

// VC.1: the one wire that is not lowered in a circuit holding a VCA — its DC block's normal while DC in is off (the
// block is switched off: modules.h "DC IN").
bool vcaDcOff(const Project& p, const WireState& s) {
  const Wire* w = findWire(p, s.id);
  const Device* from = w != nullptr && w->normal ? findDevice(p, w->from).device : nullptr;
  return s.status == WireStatus::Inactive && from != nullptr && !from->active && from->name == kVcaDcName;
}

const DeviceLibrary& library() {
  static std::unique_ptr<DeviceLibrary> lib = [] {
    auto r = loadDeviceLibrary(std::string(PQ_TEST_DATA_DIR) + "/../stdlib");
    REQUIRE_MESSAGE(r.ok(), (r.ok() ? std::string() : r.error().message));
    return std::move(*r);
  }();
  return *lib;
}

uint32_t log2of(uint32_t n) {
  uint32_t k = 0;
  while ((1u << k) < n) ++k;
  return k;
}

struct Doc {
  DocumentStore store;
  TrackId track;
  Doc() { track = edit(ops::createTrack(doc(), store.ids(), TrackKind::Audio, {}, "A")).tracks.at(0); }
  const Project& doc() const { return *store.current(); }
  ops::Edit edit(const pq::Result<ops::Edit>& e) {
    REQUIRE_MESSAGE(e.ok(), (e.ok() ? std::string() : e.error().message));
    const pq::Status st = store.dispatch(e->command);
    REQUIRE_MESSAGE(st.ok(), (st.ok() ? std::string() : st.error().message));
    return *e;
  }
  // `e` as one undo step: undo gives back the project before, redo the one after, which saves and loads as itself.
  ops::Edit step(const pq::Result<ops::Edit>& e) {
    REQUIRE_MESSAGE(e.ok(), (e.ok() ? std::string() : e.error().message));
    const Snapshot before = store.current();
    const size_t cursor = store.history().cursor();
    const pq::Status st = store.dispatch(e->command);
    REQUIRE_MESSAGE(st.ok(), (st.ok() ? std::string() : st.error().message));
    CHECK(store.history().cursor() == cursor + 1);
    const Snapshot after = store.current();
    REQUIRE(store.undo());
    CHECK(*store.current() == *before);
    REQUIRE(store.redo());
    CHECK(*store.current() == *after);
    pq::Result<std::string> text = serializeProject(doc());
    REQUIRE_MESSAGE(text.ok(), (text.ok() ? std::string() : text.error().message));
    pq::Result<LoadedProject> back = parseProject(*text);
    REQUIRE_MESSAGE(back.ok(), (back.ok() ? std::string() : back.error().message));
    CHECK(*back->project == doc());
    return *e;
  }
  const Device& dev(DeviceId d) const { return *findDevice(doc(), d).device; }
  bool has(DeviceId d) const { return findDevice(doc(), d).device != nullptr; }
  DeviceId matrix(uint32_t lanes, uint32_t stages) {
    IdSource local;
    MatrixOptions o;
    o.lanes = lanes;
    o.stages = stages;
    return edit(ops::pasteBlocks(doc(), store.ids(), track, matrixBlocks(local, o))).devices.at(0);
  }
  DeviceId module(std::string_view key) { return test_blocks::addModule(store, track, key, ops::kOffPath); }
  DeviceId atom(std::string_view name) {
    return edit(ops::addDevice(doc(), store.ids(), track, std::string(kAtomDevicePrefix) + std::string(name), DeviceKind::AudioEffect,
                               ops::kOffPath))
        .devices.at(0);
  }
  WireId wire(DeviceId from, std::string_view port, DeviceId to, std::string_view param) {
    Wire w;
    w.id = store.ids().wire();
    w.from = from;
    w.port = std::string(port);
    w.to = to;
    w.param = std::string(param);
    const pq::Status st = store.dispatch(AddWire{w});
    REQUIRE_MESSAGE(st.ok(), (st.ok() ? std::string() : st.error().message));
    return w.id;
  }
  // The wires from (`from`, `port`) into (`to`, `param`).
  uint32_t cables(DeviceId from, std::string_view port, DeviceId to, std::string_view param) const {
    uint32_t n = 0;
    for (const Wire& w : wiresOf(doc()))
      if (!w.fromNoteSource() && !w.toMixer() && w.from == from && w.port == port && w.to == to && w.param == param) ++n;
    return n;
  }
  uint32_t link(DeviceId from, DeviceId to) const { return cables(from, kMainPort, to, kMainPort); }
  MatrixInfo info(DeviceId g) const {
    const std::optional<MatrixInfo> m = matrixInfo(doc(), g);
    REQUIRE(m.has_value());
    return *m;
  }
  // The chain In → Mix 1 → Delays 1 → … → Mix S → Guard → Out, each link exactly one cable.
  void checkChain(DeviceId g) const {
    const MatrixInfo m = info(g);
    REQUIRE(m.complete);
    REQUIRE(m.roles.mixStage.size() == m.stages);
    REQUIRE(m.roles.delayStage.size() == m.stages - 1);
    CHECK(cables(g, kGroupInPort, m.roles.mixStage[0], kMainPort) == 1);
    for (uint32_t s = 1; s < m.stages; ++s) {
      CHECK(link(m.roles.mixStage[s - 1], m.roles.delayStage[s - 1]) == 1);
      CHECK(link(m.roles.delayStage[s - 1], m.roles.mixStage[s]) == 1);
    }
    CHECK(link(m.roles.mixStage.back(), m.roles.guardGroup) == 1);
    CHECK(cables(m.roles.guardGroup, kMainPort, g, kGroupOutPort) == 1);
  }
  std::map<std::string, uint32_t> atomsIn(DeviceId group) const {
    std::map<std::string, uint32_t> out;
    for (const Device* d : groupMembers(findDevice(doc(), group).track->devices, group))
      if (isAtomDevice(*d)) ++out[std::string(atomDeviceName(*d))];
    return out;
  }
  void allLowered() const {
    for (const WireState& s : wireStates(doc(), library())) CHECK((s.status == WireStatus::Lowered || vcaDcOff(doc(), s)));
    LowerOptions lo;
    lo.library = &library().library();
    lo.devices = &library();
    lo.clipSlotOf = [](TrackId) { return 0u; };
    auto low = lower(doc(), lo);
    REQUIRE_MESSAGE(low.ok(), (low.ok() ? std::string() : low.error().message));
  }
};

using Counts = std::map<std::string, uint32_t>;

}  // namespace

TEST_CASE("matrix: the catalogue entry; the chain, the atoms, the settings and the face of every N and stage count") {
  const ModuleInfo* m = findModule("matrix");
  REQUIRE(m != nullptr);
  CHECK(m->kind == ModuleKind::Matrix);
  CHECK(m->name == "Matrix");
  CHECK_FALSE(m->instrument);
  auto counts = [](Counts c) {  // (an N of 1 has no pack)
    std::erase_if(c, [](const auto& x) { return x.second == 0; });
    return c;
  };
  for (uint32_t n = 1; n <= kMaxLaneCount; ++n)  // BR22.E: every N
    for (uint32_t stages = 1; stages <= kMaxMatrixStages; ++stages) {
      CAPTURE(n);
      CAPTURE(stages);
      Doc d;
      const DeviceId g = d.matrix(n, stages);
      const MatrixInfo mi = d.info(g);
      CHECK(mi.lanes == n);
      CHECK(mi.stages == stages);
      d.checkChain(g);
      CHECK(matrixRole(d.dev(mi.roles.mix)) == MatrixRole::Mix);
      CHECK(valueBlockUnits(d.dev(mi.roles.mix)) == doctest::Approx(1.0));
      CHECK(valueBlockUnits(d.dev(mi.roles.smear)) == doctest::Approx(kMatrixDefaultSmearSeconds).epsilon(1e-6));
      CHECK(valueBlockUnits(d.dev(mi.roles.guard)) == 1.0);  // on
      // A Mix stage: N channels, the butterflies (two mul and two muladd per pair; a power of two: N / 2 · log2 N pairs), the rotation
      // (mul, sin, neg, muladd, max, sqrt), N − 1 packs.
      const uint32_t fly = 2 * matrixButterflies(n).count;
      if (std::has_single_bit(n)) CHECK(fly == n * log2of(n));
      for (uint32_t s = 0; s < stages; ++s) {
        CHECK(d.dev(mi.roles.mixStage[s]).name == "Mix " + std::to_string(s + 1));
        CHECK(d.atomsIn(mi.roles.mixStage[s]) ==
              counts({{"channel", n}, {"mul", fly + 1}, {"muladd", fly + 1}, {"sin", 1}, {"neg", 1}, {"max", 1}, {"sqrt", 1}, {"pack", n - 1}}));
      }
      // A Delays stage: one whole-sample delay line on the lane cable, its time the N constants × the span.
      for (uint32_t s = 0; s + 1 < stages; ++s) {
        CAPTURE(s);
        CHECK(d.dev(mi.roles.delayStage[s]).name == "Delays " + std::to_string(s + 1));
        CHECK(d.atomsIn(mi.roles.delayStage[s]) == (s == 0 ? counts({{"delay_whole", 1}, {"muladd", 1}, {"div", 1}, {"sr", 1}, {"pack", 2 * (n - 1)}})
                                                           : counts({{"delay_whole", 1}, {"muladd", 1}, {"mul", 1}, {"div", 1}, {"sr", 1}, {"pack", 2 * (n - 1)}})));
        std::set<double> times;
        const Device* line = nullptr;
        for (const Device* x : groupMembers(findDevice(d.doc(), g).track->devices, mi.roles.delayStage[s])) {
          if (isAtomDevice(*x) && atomDeviceName(*x) == "delay_whole") line = x;
          if (!isValueDevice(*x)) continue;
          const pq::dsp::Curve* c = x->curve(kValueParam);
          REQUIRE(c != nullptr);
          CHECK(c->min == c->max);  // a constant: a literal in the lowering
          times.insert(c->min);
        }
        std::set<double> want;
        std::set<uint32_t> cells;
        for (uint32_t i = 0; i < n; ++i) {
          want.insert(matrixStageTime(n, s + 1, i));
          // FD.6: the lane's cell + 1, in samples (a permutation: the rounded times are distinct at every Smear).
          const uint32_t cell = matrixStageCell(n, s + 1, i);
          CHECK(matrixStageTime(n, s + 1, i) == 1.0 / kMatrixDivisors[n - 1 - cell]);  // BR.AC: Smear / d
          cells.insert(cell);
          want.insert(static_cast<double>(cell + 1));
        }
        CHECK(cells.size() == n);
        if (s > 0) want.insert(static_cast<double>(1u << s));  // the span's factor
        CHECK(times == want);
        REQUIRE(line != nullptr);
        REQUIRE(line->setting("max") != nullptr);
        CHECK(line->setting("max")->value == doctest::Approx(kMatrixSmearMaxSeconds * (1u << s) + kMatrixStageSlackSeconds));
      }
      // The Guard: the soft clip's six atoms behind a mux on its switch.
      CHECK(d.atomsIn(mi.roles.guardGroup) == Counts{{"clip", 1}, {"sub", 1}, {"abs", 1}, {"add", 2}, {"div", 1}, {"mux", 1}});
      // The face.
      const Device& gd = d.dev(g);
      REQUIRE(gd.hasPanel());
      CHECK(gd.panel->width == 176.0f);
      CHECK(bindingsProblem(findTrackPtr(d.doc(), d.track)->devices, g, *gd.panel) == "");
      std::map<std::string, const PanelElement*> kinds;
      for (const PanelElement& e : gd.panel->elements) kinds[e.kind + ":" + std::to_string(e.id)] = &e;
      REQUIRE(kinds.count("lanecount:" + std::to_string(kLaneChipElement)) == 1);
      REQUIRE(kinds.count("stagecount:" + std::to_string(kMatrixStagesElement)) == 1);
      CHECK(*kinds["lanecount:3"]->binding(0) == settingBinding(g, std::string(kLaneCountSetting)));
      CHECK(*kinds["stagecount:7"]->binding(0) == settingBinding(g, std::string(kMatrixStagesSetting)));
      REQUIRE(kinds.count("knob:4") == 1);
      REQUIRE(kinds.count("knob:5") == 1);
      REQUIRE(kinds.count("toggle:8") == 1);
      CHECK(kinds["knob:4"]->binding(0)->device == mi.roles.mix);
      CHECK(kinds["knob:5"]->binding(0)->device == mi.roles.smear);
      CHECK(kinds["toggle:8"]->binding(0)->device == mi.roles.guard);
      REQUIRE(kinds["knob:5"]->when.has_value());  // Smear: only while there is a Delays stage
      CHECK(kinds["knob:5"]->when->element == kMatrixStagesElement);
      d.allLowered();
    }
  // Spawned from the catalogue: 8 lanes, one stage. Any other group is not a Matrix.
  Doc d;
  const DeviceId g = d.module("matrix");
  CHECK(d.info(g).lanes == kDefaultLaneCount);
  CHECK(d.info(g).stages == 1);
  CHECK(d.info(g).complete);
  CHECK_FALSE(matrixInfo(d.doc(), d.module("vca")).has_value());
  CHECK_FALSE(matrixInfo(d.doc(), d.module("lanes")).has_value());
  CHECK_FALSE(laneModuleInfo(d.doc(), g).has_value());
}

TEST_CASE("matrix: the stage times (BR.AC) — prime divisions of Smear: each lane Smear / one of the first N of 1, 2, 3, "
          "5 …, a different permutation per stage, rising with the cell; at every N the longest is Smear") {
  for (uint32_t n = 1; n <= kMaxLaneCount; ++n) {
    std::vector<std::vector<uint32_t>> perms;
    for (uint32_t stage = 1; stage < kMaxMatrixStages; ++stage) {
      CAPTURE(n);
      CAPTURE(stage);
      std::vector<uint32_t> cellOf;
      std::set<double> values;
      for (uint32_t i = 0; i < n; ++i) {
        const double t = matrixStageTime(n, stage, i);
        CHECK(t > 0.0);
        CHECK(t <= 1.0);
        const double p = 1.0 / t;  // a divisor, exactly (to rounding)
        CHECK(std::fabs(p - std::round(p)) < 1e-12);
        const uint32_t cell = matrixStageCell(n, stage, i);
        CHECK(static_cast<uint32_t>(std::lround(p)) == kMatrixDivisors[n - 1 - cell]);
        cellOf.push_back(cell);
        values.insert(t);
        CHECK(matrixStageTime(n, stage, i) == t);  // a fixed hash: the same in every project
      }
      CHECK(values.size() == n);  // the first N divisors, each once
      CHECK(*values.begin() == doctest::Approx(1.0 / kMatrixDivisors[n - 1]));
      CHECK(*values.rbegin() == 1.0);  // the longest delay is Smear itself
      perms.push_back(cellOf);
    }
    if (n >= 4) {
      CHECK(perms[0] != perms[1]);
      CHECK(perms[1] != perms[2]);
      CHECK(perms[0] != perms[2]);
    }
  }
  // Smear 50 ms: the delays are 50, 25, 16.67, 10, 7.14 … ms — the first N of them for N lanes, the longest 50 ms.
  for (uint32_t n = 1; n <= kMaxLaneCount; ++n) {
    CAPTURE(n);
    std::set<double> ms;
    for (uint32_t i = 0; i < n; ++i) ms.insert(50.0 * matrixStageTime(n, 1, i));
    std::set<double> want;
    for (uint32_t i = 0; i < n; ++i) want.insert(50.0 / kMatrixDivisors[i]);
    REQUIRE(ms.size() == n);
    auto a = ms.begin();
    for (auto b = want.begin(); b != want.end(); ++a, ++b) CHECK(*a == doctest::Approx(*b));
    CHECK(*ms.rbegin() == doctest::Approx(50.0));
    // Cell order: the times rise with the cell (as its (cell + 1)-sample term does: distinct whole-sample times).
    for (uint32_t i = 0; i < n; ++i)
      for (uint32_t j = 0; j < n; ++j)
        if (matrixStageCell(n, 1, i) < matrixStageCell(n, 1, j)) CHECK(matrixStageTime(n, 1, i) < matrixStageTime(n, 1, j));
  }
  CHECK(matrixStageTime(17, 1, 0) == 1.0);   // not a lane count
  CHECK(matrixStageTime(8, 1, 8) == 1.0);   // not a lane
}

TEST_CASE("matrix: the Mix reference is the identity at 0, at 1 a Hadamard matrix (N a power of two), orthogonal in between") {
  for (uint32_t n = 1; n <= kMaxLaneCount; ++n) {
    CAPTURE(n);
    const std::vector<double> id = matrixMixReference(n, 0.0);
    for (uint32_t i = 0; i < n; ++i)
      for (uint32_t j = 0; j < n; ++j) CHECK(id[i * n + j] == (i == j ? 1.0 : 0.0));
    const std::vector<double> h = matrixMixReference(n, 1.0);
    if (std::has_single_bit(n))
      for (const double v : h) CHECK(std::fabs(v) == doctest::Approx(1.0 / std::sqrt(static_cast<double>(n))).epsilon(1e-12));
    for (const double mix : {0.1, 0.3, 0.5, 0.77, 1.0, 1.6, -0.4}) {
      CAPTURE(mix);
      const std::vector<double> m = matrixMixReference(n, mix);
      for (uint32_t i = 0; i < n; ++i)
        for (uint32_t j = 0; j < n; ++j) {
          double dot = 0.0;
          for (uint32_t c = 0; c < n; ++c) dot += m[i * n + c] * m[j * n + c];
          CHECK(dot == doctest::Approx(i == j ? 1.0 : 0.0).epsilon(1e-12));
        }
    }
  }
}

// BR.T: a STEREO pair through Lanes (L on the even lanes, R on the odd ones) → Mix → Merge (the even lanes summed
// into L, the odd ones into R), on the reference. S1[ear][in]: Stages 1 → Merge relative to Lanes → Merge. P2[ear][in]:
// the energy that reaches an ear through Mix → Delays (every lane its own time) → Mix → Merge, Σ_k (E·M)[ear][k]² ·
// (M·F)[k][in]².
namespace {
struct StereoThrough {
  double s1[2][2] = {}, p2[2][2] = {};
  uint32_t emptyL = 0, emptyR = 0, emptyMid = 0, emptySide = 0, bothEars = 0;
};
StereoThrough stereoThrough(uint32_t n, double mix) {
  const std::vector<double> m = matrixMixReference(n, mix);
  StereoThrough t;
  std::vector<double> mf(static_cast<size_t>(n) * 2, 0.0), em(static_cast<size_t>(n) * 2, 0.0);  // [lane · 2 + in / ear]
  for (uint32_t i = 0; i < n; ++i)
    for (uint32_t j = 0; j < n; ++j) {
      mf[i * 2 + (j & 1u)] += m[i * n + j];
      em[j * 2 + (i & 1u)] += m[i * n + j];
    }
  for (uint32_t k = 0; k < n; ++k) {
    const double l = mf[k * 2], r = mf[k * 2 + 1];
    t.emptyL += std::fabs(l) < 1e-9, t.emptyR += std::fabs(r) < 1e-9;
    t.emptyMid += std::fabs(l + r) < 1e-9, t.emptySide += std::fabs(l - r) < 1e-9;
    t.bothEars += std::fabs(em[k * 2]) > 1e-9 && std::fabs(em[k * 2 + 1]) > 1e-9;
    for (uint32_t ear = 0; ear < 2; ++ear)
      for (uint32_t in = 0; in < 2; ++in) t.p2[ear][in] += em[k * 2 + ear] * em[k * 2 + ear] * mf[k * 2 + in] * mf[k * 2 + in] / (n * 0.5);
  }
  for (uint32_t i = 0; i < n; ++i)
    for (uint32_t j = 0; j < n; ++j) t.s1[i & 1u][j & 1u] += m[i * n + j] / (n * 0.5);
  return t;
}
}  // namespace

TEST_CASE("matrix: a stereo pair through the Mix stays the right way round, mid and side both pass, at 4, 8 and 16 lanes") {
  for (const uint32_t n : {4u, 8u, 16u}) {
    CAPTURE(n);
    // Mix 1 → Merge: the stereo pair itself, times 1 (4 lanes), 1 / √2 (8) and 1 / 2 (16).
    const StereoThrough one = stereoThrough(n, 1.0);
    const double level = n == 4 ? 1.0 : n == 8 ? std::sqrt(0.5) : 0.5;
    CHECK(one.s1[0][0] == doctest::Approx(level).epsilon(1e-12));
    CHECK(one.s1[1][1] == doctest::Approx(level).epsilon(1e-12));
    CHECK(std::fabs(one.s1[0][1]) < 1e-12);
    CHECK(std::fabs(one.s1[1][0]) < 1e-12);
    // What the next Delays stage gets: no empty lane for a mono signal or a side signal at 4 and 16 lanes; at 8 lanes
    // those fill half of the lanes and a signal on one side fills all of them (modules.h: the trade-off kept at 8).
    if (n != 8) {
      CHECK(one.emptyMid == 0);
      CHECK(one.emptySide == 0);
    } else {
      CHECK(one.emptyL == 0);
      CHECK(one.emptyR == 0);
      CHECK(one.bothEars == 8);
    }
    if (n == 16) CHECK(one.bothEars == 8);
    for (const double mix : {0.3, 0.55, 0.8, 1.0}) {
      CAPTURE(mix);
      const StereoThrough t = stereoThrough(n, mix);
      // Stages 1: L stays L and R stays R, the same level on both; mid and side both pass.
      CHECK(t.s1[0][0] > 0.45);
      CHECK(t.s1[0][0] == doctest::Approx(t.s1[1][1]).epsilon(1e-12));
      CHECK(std::fabs(t.s1[0][1]) < 0.6 * t.s1[0][0]);
      CHECK(std::fabs(t.s1[1][0]) < 0.6 * t.s1[1][1]);
      CHECK(std::fabs(t.s1[0][0] + t.s1[0][1]) > 0.45);  // mid
      CHECK(std::fabs(t.s1[0][0] - t.s1[0][1]) > 0.4);   // side
      // Stages 2: an input's energy is not swapped to the other ear.
      CHECK(t.p2[0][0] >= t.p2[1][0] - 1e-12);
      CHECK(t.p2[1][1] >= t.p2[0][1] - 1e-12);
      if (n == 4) {
        // 4 lanes: the pair passes a Mix stage unchanged at every Mix (modules.h: the trade-off), no lane empty for a
        // mono or a side signal.
        CHECK(t.s1[0][0] == doctest::Approx(1.0).epsilon(1e-12));
        CHECK(std::fabs(t.s1[0][1]) < 1e-12);
        CHECK(t.emptyMid + t.emptySide == 0);
      } else if (mix < 1.0) {
        CHECK(t.emptyL + t.emptyR + t.emptyMid + t.emptySide == 0);
        CHECK(t.bothEars == n);
      }
    }
  }
}

// BR22.E: the same for every other N, its middle lane (lanes.h laneEar) from and to both ears. Measured on the
// reference; a mid and a side signal must sound on both ears after one Mix and after Mix → Delays → Mix, and a signal
// on one side must come out of one Mix louder on that side, but for 3 lanes (one rotation of L and R between two
// quarter turns: a side signal is quiet on one ear there, never silent).
TEST_CASE("matrix (BR22.E): at every N that is no power of two both ears sound for mid and side, and L stays left") {
  for (uint32_t n = 3; n <= kMaxLaneCount; ++n) {
    if (std::has_single_bit(n)) continue;
    CAPTURE(n);
    const MatrixButterflies f = matrixButterflies(n);
    CHECK(f.count == 2 * (n - std::bit_floor(n)) + matrixButterflies(std::bit_floor(n)).count);
    for (const double mix : {0.3, 0.55, 0.8, 1.0}) {
      CAPTURE(mix);
      const std::vector<double> m = matrixMixReference(n, mix);
      const double gain = laneMergeGain(n), half = std::sqrt(0.5);
      auto fan = [&](uint32_t lane, double l, double r) {
        const LaneEar e = laneEar(n, lane);
        return e == LaneEar::Left ? l : e == LaneEar::Right ? r : 0.5 * (l + r);
      };
      auto to = [&](uint32_t lane, uint32_t ear) {
        const LaneEar e = laneEar(n, lane);
        return e == LaneEar::Both ? gain * half : static_cast<uint32_t>(e) == ear ? gain : 0.0;
      };
      auto energy = [&](double l, double r, uint32_t stages, uint32_t ear) {
        std::vector<double> x(n, 0.0), back(n, 0.0);
        double sum = 0.0;
        for (uint32_t i = 0; i < n; ++i)
          for (uint32_t j = 0; j < n; ++j) x[i] += m[i * n + j] * fan(j, l, r), back[j] += to(i, ear) * m[i * n + j];
        for (uint32_t i = 0; i < n; ++i) sum += stages == 1 ? to(i, ear) * x[i] : 0.0;
        if (stages == 1) return sum * sum;
        for (uint32_t i = 0; i < n; ++i) sum += back[i] * back[i] * x[i] * x[i];
        return sum;
      };
      for (const uint32_t stages : {1u, 2u})
        for (const uint32_t ear : {0u, 1u}) {
          CAPTURE(stages);
          CAPTURE(ear);
          CHECK(energy(half, half, stages, ear) > (stages == 1 ? 0.05 : 0.1));
          CHECK(energy(half, -half, stages, ear) > (stages == 1 ? 0.05 : 0.1));
        }
      if (n > 3) {
        CHECK(energy(1.0, 0.0, 1, 0) > 2.0 * energy(1.0, 0.0, 1, 1));
        CHECK(energy(0.0, 1.0, 1, 1) > 2.0 * energy(0.0, 1.0, 1, 0));
      }
    }
  }
}

TEST_CASE("matrix: setLaneCount and setMatrixStages keep the stage groups, the controls and what is cabled between the stages") {
  Doc d;
  const DeviceId g = d.matrix(8, 2);
  const MatrixInfo m0 = d.info(g);
  // The cables on its own In and Out, automation targets and a module between Delays 1 and Mix 2.
  const DeviceId src = d.module("vca"), sink = d.module("vca");
  const WireId in = d.wire(src, kMainPort, g, kMainPort), out = d.wire(g, kMainPort, sink, kMainPort);
  const DeviceId lfo = d.module("lfo");
  const WireId mod = d.wire(lfo, kMainPort, m0.roles.mix, kValueParam);
  const DeviceId between = d.module("vca");
  REQUIRE(d.store.dispatch(SetDeviceGroup{between, g}).ok());
  for (const Wire& w : std::vector<Wire>(wiresOf(d.doc()).begin(), wiresOf(d.doc()).end()))
    if (w.from == m0.roles.delayStage[0] && w.to == m0.roles.mixStage[1]) REQUIRE(d.store.dispatch(RemoveWire{w.id}).ok());
  const WireId a = d.wire(m0.roles.delayStage[0], kMainPort, between, kMainPort);
  const WireId b = d.wire(between, kMainPort, m0.roles.mixStage[1], kMainPort);
  auto hasWire = [&](WireId id) {
    for (const Wire& w : wiresOf(d.doc()))
      if (w.id == id) return true;
    return false;
  };
  auto keptAll = [&] {
    CHECK(hasWire(in));
    CHECK(hasWire(out));
    CHECK(hasWire(mod));
    CHECK(hasWire(a));
    CHECK(hasWire(b));
    CHECK(d.has(between));
    const MatrixInfo m = d.info(g);
    CHECK(m.roles.mix == m0.roles.mix);
    CHECK(m.roles.smear == m0.roles.smear);
    CHECK(m.roles.guardGroup == m0.roles.guardGroup);
    CHECK(m.roles.guard == m0.roles.guard);
    CHECK(m.roles.mixStage[0] == m0.roles.mixStage[0]);
    CHECK(m.roles.mixStage[1] == m0.roles.mixStage[1]);
    CHECK(m.roles.delayStage[0] == m0.roles.delayStage[0]);
    CHECK(m.complete);
  };

  // N: the insides of the stage groups are rebuilt, nothing else moves.
  d.step(ops::setLaneCount(d.doc(), d.store.ids(), g, 16));
  CHECK(d.info(g).lanes == 16);
  CHECK(d.info(g).stages == 2);
  keptAll();
  CHECK(d.atomsIn(m0.roles.mixStage[0])["channel"] == 16);
  CHECK(d.atomsIn(m0.roles.mixStage[1])["muladd"] == 16 * 4 + 1);
  CHECK(d.atomsIn(m0.roles.delayStage[0])["pack"] == 30);  // FD.6: the fractions and the cells, 15 packs each
  CHECK(d.dev(g).setting(kLaneCountSetting)->value == 16.0);
  d.allLowered();

  // More stages: spliced in after the last Mix; the cable into the Guard now leaves the new last Mix.
  d.step(ops::setMatrixStages(d.doc(), d.store.ids(), g, 4));
  keptAll();
  {
    const MatrixInfo m = d.info(g);
    REQUIRE(m.stages == 4);
    CHECK(d.link(m.roles.mixStage[1], m.roles.delayStage[1]) == 1);
    CHECK(d.link(m.roles.delayStage[1], m.roles.mixStage[2]) == 1);
    CHECK(d.link(m.roles.mixStage[2], m.roles.delayStage[2]) == 1);
    CHECK(d.link(m.roles.delayStage[2], m.roles.mixStage[3]) == 1);
    CHECK(d.link(m.roles.mixStage[3], m.roles.guardGroup) == 1);
    CHECK(d.link(m.roles.mixStage[1], m.roles.guardGroup) == 0);
    CHECK(d.atomsIn(m.roles.mixStage[3])["channel"] == 16);
    CHECK(d.dev(m.roles.delayStage[2]).name == "Delays 3");
    d.allLowered();
  }

  // A module between the last Mix and the Guard, then fewer stages: what fed the first removed Delays (Mix 2) is cabled
  // to what the removed last Mix fed (that module).
  const DeviceId tail = d.module("vca");
  REQUIRE(d.store.dispatch(SetDeviceGroup{tail, g}).ok());
  {
    const MatrixInfo m = d.info(g);
    for (const Wire& w : std::vector<Wire>(wiresOf(d.doc()).begin(), wiresOf(d.doc()).end()))
      if (w.from == m.roles.mixStage[3] && w.to == m.roles.guardGroup) REQUIRE(d.store.dispatch(RemoveWire{w.id}).ok());
    d.wire(m.roles.mixStage[3], kMainPort, tail, kMainPort);
    d.wire(tail, kMainPort, m.roles.guardGroup, kMainPort);
    const std::vector<DeviceId> goneGroups = {m.roles.delayStage[1], m.roles.mixStage[2], m.roles.delayStage[2], m.roles.mixStage[3]};
    d.step(ops::setMatrixStages(d.doc(), d.store.ids(), g, 2));
    for (const DeviceId x : goneGroups) CHECK_FALSE(d.has(x));
  }
  keptAll();
  CHECK(d.info(g).stages == 2);
  CHECK(d.has(tail));
  CHECK(d.link(m0.roles.mixStage[1], tail) == 1);
  CHECK(d.link(tail, m0.roles.guardGroup) == 1);
  d.allLowered();

  // Down to one stage: Delays 1 and Mix 2 go; the module that sat between them stays, uncabled there.
  d.step(ops::setMatrixStages(d.doc(), d.store.ids(), g, 1));
  CHECK(d.info(g).stages == 1);
  CHECK(d.info(g).complete);
  CHECK(d.has(between));
  CHECK(d.has(tail));
  CHECK_FALSE(d.has(m0.roles.mixStage[1]));
  CHECK(d.link(m0.roles.mixStage[0], tail) == 1);  // Mix 1 → (what Mix 2 fed)
  d.allLowered();

  // The same shape again: the whole inside rebuilt (the modules put inside are gone; undo restores them), the controls
  // and the Matrix's own cables kept.
  d.step(ops::setMatrixStages(d.doc(), d.store.ids(), g, 1));
  CHECK_FALSE(d.has(between));
  CHECK_FALSE(d.has(tail));
  CHECK(d.info(g).roles.mix == m0.roles.mix);
  CHECK(d.info(g).roles.smear == m0.roles.smear);
  CHECK(hasWire(in));
  CHECK(hasWire(out));
  CHECK(hasWire(mod));
  d.checkChain(g);
  CHECK(bindingsProblem(findTrackPtr(d.doc(), d.track)->devices, g, *d.dev(g).panel) == "");
  d.allLowered();

  // The Guard switched off stays off through a stage change; a broken chain (a stage group deleted): the next shape
  // change rebuilds everything, the switch as it was.
  REQUIRE(d.store.dispatch(SetDeviceParam{d.info(g).roles.guard, std::string(kValueParam), 0.0}).ok());
  d.step(ops::setMatrixStages(d.doc(), d.store.ids(), g, 3));
  CHECK(valueBlockUnits(d.dev(d.info(g).roles.guard)) == 0.0);
  d.checkChain(g);
  REQUIRE(d.store.dispatch(RemoveDevice{d.info(g).roles.mixStage[1]}).ok());
  CHECK_FALSE(d.info(g).complete);
  d.step(ops::setLaneCount(d.doc(), d.store.ids(), g, 4));
  CHECK(d.info(g).complete);
  CHECK(d.info(g).lanes == 4);
  CHECK(d.info(g).stages == 3);
  CHECK(valueBlockUnits(d.dev(d.info(g).roles.guard)) == 0.0);
  d.checkChain(g);
  CHECK(bindingsProblem(findTrackPtr(d.doc(), d.track)->devices, g, *d.dev(g).panel) == "");
  d.allLowered();

  // Refusals.
  CHECK_FALSE(ops::setMatrixStages(d.doc(), d.store.ids(), g, 0).ok());
  CHECK_FALSE(ops::setMatrixStages(d.doc(), d.store.ids(), g, 5).ok());
  CHECK_FALSE(ops::setLaneCount(d.doc(), d.store.ids(), g, 0).ok());
  CHECK_FALSE(ops::setLaneCount(d.doc(), d.store.ids(), g, 17).ok());
  CHECK_FALSE(ops::setMatrixStages(d.doc(), d.store.ids(), src, 2).ok());  // a VCA
}

TEST_CASE("matrix: a cable that is not N lanes wide is bound at the Matrix's own input") {
  Doc d;
  const DeviceId g = d.matrix(8, 2);
  auto lanesInto = [&](uint32_t n) {
    IdSource local;
    LaneModuleOptions o;
    o.lanes = n;
    const DeviceId fan = d.edit(ops::pasteBlocks(d.doc(), d.store.ids(), d.track, laneModuleBlocks(local, LaneModule::Lanes, o))).devices.at(0);
    return std::pair(fan, d.wire(fan, kMainPort, g, kMainPort));
  };
  const auto [fan8, w8] = lanesInto(8);
  {
    const LaneWidths lw = laneWidths(d.doc());
    CHECK(lw.of(w8) == 8);
    CHECK(lw.boundOf(g) == 0);  // 8 lanes into 8: nothing to refuse
    CHECK(lw.boundOf(d.info(g).roles.mixStage[0]) == 0);
  }
  REQUIRE(d.store.dispatch(RemoveWire{w8}).ok());
  const auto [fan4, w4] = lanesInto(4);
  {
    const LaneWidths lw = laneWidths(d.doc());
    CHECK(lw.of(w4) == 4);
    CHECK(lw.boundOf(g) == 8);  // 4 lanes into a Matrix of 8
  }
  // Set to the cable's N it is fine again.
  d.edit(ops::setLaneCount(d.doc(), d.store.ids(), g, 4));
  CHECK(laneWidths(d.doc()).boundOf(g) == 0);
  (void)fan8;
  (void)fan4;
}

TEST_CASE("matrix: the soft clip reference — the identity inside ±1 exactly, slope 1 at ±1, monotonic, below 2") {
  const std::optional<MathExpr> softclip = parseMathExpr("softclip(A)");
  REQUIRE(softclip.has_value());
  auto soft = [&](double x) {
    std::array<double, kMathLetters> v{};
    v[0] = x;
    return mathExprReference(*softclip, v, 0.0);
  };
  for (int i = -1000; i <= 1000; ++i) {
    const double x = i / 1000.0;
    CHECK(soft(x) == x);
  }
  CHECK(soft(1.0 + 1e-6) == doctest::Approx(1.0 + 1e-6).epsilon(1e-9));  // C1: slope 1 at the knee
  CHECK((soft(1.001) - 1.0) / 0.001 == doctest::Approx(1.0).epsilon(2e-3));
  double last = -kSoftClipBound;
  for (double x = -1.0e6; x <= 1.0e6; x = x < -4.0 || x >= 4.0 ? (x < 0 ? x / 2.0 : x * 2.0) : x + 1.0 / 64.0) {
    const double y = soft(x);
    CHECK(std::fabs(y) < kSoftClipBound);
    CHECK(y >= last);
    CHECK(y == -soft(-x));  // odd
    last = y;
  }
  CHECK(soft(2.0) == 1.5);   // 1 + 1 / (1 + 1)
  CHECK(soft(-4.0) == -1.75);
  CHECK_FALSE(softclip->gate);
  CHECK(softclip->variables == 1u);  // reads A only
  CHECK(mathExprCompile(*softclip).atomCount() == 6);
}

TEST_CASE("BR22.I matrix: Smear is a ranged value block (its lanes' delay lines are sized by it), Mix is not") {
  Doc d;
  const MatrixInfo mi = d.info(d.matrix(8, 2));
  CHECK(rangedValueBlock(d.dev(mi.roles.smear)));
  CHECK_FALSE(rangedValueBlock(d.dev(mi.roles.mix)));
  CHECK_FALSE(rangedValueBlock(d.dev(mi.roles.guard)));
}
