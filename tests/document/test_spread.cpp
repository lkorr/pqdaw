// FD.3 (docs/plans/FD.md "FD.3"; pq/document/modules.h "Spread", edit_ops.h "FD.3", lanes.h laneWidthAhead, lower.h
// "Ranged value blocks"):
//   module     the catalogue entry, the blocks of every N and shape (constants, packs, ONE lerp), its settings and face,
//              spreadInfo; spawned through module:spread at 8 lanes, Even
//   shapes     Even is i / (N − 1); Random is its seed's values (the same again, another seed's differ, a lane keeps its
//              value when N changes); Scatter is stratified and clear of every small-integer ratio at the typical
//              Max / Min ratios
//   setSpread  shape, seed and N: one undo step each that round-trips save / load, keeps Min, Max and every cable;
//              setLaneCount on a Spread is setSpread; refusals
//   N          a cable from a Spread onto a control of a module on a lane cable sets the Spread to that cable's N in
//              the same undo step; nothing to tell by (a stereo path, nothing wired): N stays
//   ranged     Min and Max lower as root params declared with their curves' ranges while undriven; a curve edit of one
//              recompiles, a knob move does not; driven, the root param is the knob position again
//   schedule   a feedback loop Lanes → delay ← Spread (floors 10 ms) runs in sub-blocks of the floor; with a floor of 0
//              per sample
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
#include "pq/document/edit_panels.h"
#include "pq/document/edit_tracks.h"
#include "pq/document/modules.h"
#include "pq/document/modules_eq.h"
#include "pq/document/modules_lanes.h"
#include "pq/document/lanes.h"
#include "pq/document/lower.h"
#include "pq/document/model.h"
#include "pq/document/panel.h"
#include "pq/document/serialize.h"
#include "pq/document/store.h"
#include "pq/engine/project_compile.h"
#include "pq/graph/schedule.h"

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
  DeviceId paste(const BlockSet& set) { return edit(ops::pasteBlocks(doc(), store.ids(), track, set)).devices.at(0); }
  DeviceId spread(const SpreadOptions& o = {}) {
    IdSource local;
    return paste(spreadBlocks(local, o));
  }
  DeviceId lanes(LaneModule kind, uint32_t n) {
    IdSource local;
    LaneModuleOptions o;
    o.lanes = n;
    return paste(laneModuleBlocks(local, kind, o));
  }
  DeviceId module(std::string_view key, uint32_t slot = ops::kOffPath) { return test_blocks::addModule(store, track, key, slot); }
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
  SpreadInfo info(DeviceId g) const {
    const std::optional<SpreadInfo> m = spreadInfo(doc(), g);
    REQUIRE(m.has_value());
    return *m;
  }
  LoweredProject lowered() const {
    LowerOptions lo;
    lo.library = &library().library();
    lo.devices = &library();
    lo.slotOf = [](TrackId) { return 0u; };
    lo.clipSlotOf = [](TrackId) { return 0u; };
    auto low = lower(doc(), lo);
    REQUIRE_MESSAGE(low.ok(), (low.ok() ? std::string() : low.error().message));
    return std::move(*low);
  }
};

std::multiset<std::string> atomsOf(const BlockSet& set) {
  std::multiset<std::string> a;
  for (const DevicePtr& d : set.devices)
    if (isAtomDevice(*d)) a.insert(std::string(atomDeviceName(*d)));
  return a;
}

// The constants a Spread group of `p` holds, in lane order: followed back from its lerp's `t` through the packs.
std::vector<float> lanesOf(const Project& p, DeviceId group) {
  const std::optional<SpreadInfo> info = spreadInfo(p, group);
  REQUIRE(info.has_value());
  std::vector<float> out;
  auto source = [&](DeviceId to, std::string_view param) -> const Wire* {
    for (const Wire& w : wiresOf(p))
      if (!w.toMixer() && w.to == to && w.param == param) return &w;
    return nullptr;
  };
  auto walk = [&](auto&& self, DeviceId d) -> void {
    const Device& dv = *findDevice(p, d).device;
    if (isValueDevice(dv)) {
      const pq::dsp::Curve* c = dv.curve(kValueParam);
      REQUIRE(c != nullptr);
      CHECK(c->min == c->max);  // a constant: a literal of the patch
      out.push_back(static_cast<float>(c->min));
      return;
    }
    REQUIRE(atomDeviceName(dv) == "pack");
    for (const char* in : {"in0", "in1"}) {
      const Wire* w = source(d, in);
      REQUIRE(w != nullptr);
      self(self, w->from);
    }
  };
  const Wire* t = source(info->roles.lerp, "t");
  REQUIRE(t != nullptr);
  walk(walk, t->from);
  return out;
}

// The root param named `name` of the lowered project (its declaration), or null.
const pq::graph::ParamDecl* rootParam(const LoweredProject& low, const std::string& name) {
  for (const auto& lp : low.patches)
    for (pq::graph::NodeIndex n = 0; n < lp->patch.nodeCount(); ++n)
      if (lp->patch.node(n).kind == pq::graph::NodeKind::Param && lp->patch.nodeName(n) == name) return &lp->patch.paramDecl(n);
  return nullptr;
}
std::string valueParamName(DeviceId d) { return "d" + std::to_string(d.value) + "__" + std::string(kValueParam); }

// The loop sub-blocks of every unit of the project as compiled (`asked`: per loop, the delay lines that bound it while
// it runs, FD.1b; `runtimeBounds` false: on compile-time bounds only, FD.1's schedule).
std::vector<uint32_t> loopSubs(const Doc& d, std::vector<uint32_t>* asked = nullptr, bool runtimeBounds = true) {
  const LoweredProject low = d.lowered();
  pq::engine::ProjectCompileOptions co;
  co.sampleRate = 48000.0;
  co.maxBlockFrames = 1024;
  co.runtimeLoopBounds = runtimeBounds;
  pq::engine::ProjectCompiler compiler(co);
  auto build = compiler.build(low.graph);
  REQUIRE_MESSAGE(build.ok(), (build.ok() ? std::string() : build.error().message));
  std::vector<uint32_t> subs;
  for (uint32_t u = 0; u < compiler.numUnits(); ++u)
    for (const pq::graph::Region& r : compiler.unit(u).schedule->regions)
      if (r.kind == pq::graph::RegionKind::Loop) {
        subs.push_back(r.subBlock);
        if (asked) asked->push_back(r.numBounds);
      }
  return subs;
}

}  // namespace

TEST_CASE("FD.3 Spread: the catalogue entry, the blocks of every N and shape, settings, face, spreadInfo") {
  const ModuleInfo* m = findModule("spread");
  REQUIRE(m != nullptr);
  CHECK(m->kind == ModuleKind::Spread);
  CHECK(m->name == "Spread");
  CHECK(findModule("Spread") == m);
  CHECK_FALSE(m->instrument);
  {  // spawned through the catalogue key: 8 lanes, Even, Min 0, Max 1
    Doc d;
    const DeviceId g = d.module("spread");
    const SpreadInfo si = d.info(g);
    CHECK(si.lanes == kDefaultLaneCount);
    CHECK(si.shape == SpreadShape::Even);
    CHECK(d.dev(g).name == "Spread");
    CHECK(valueBlockUnits(d.dev(si.roles.min)) == 0.0);
    CHECK(valueBlockUnits(d.dev(si.roles.max)) == 1.0);
    CHECK(rangedValueBlock(d.dev(si.roles.min)));
    CHECK(rangedValueBlock(d.dev(si.roles.max)));
    for (const WireState& s : wireStates(d.doc(), library())) CHECK(s.status == WireStatus::Lowered);
    (void)d.lowered();
    CHECK_FALSE(laneModuleInfo(d.doc(), g).has_value());  // not a lane module
    CHECK_FALSE(spreadInfo(d.doc(), d.module("vca")).has_value());
    CHECK_FALSE(spreadInfo(d.doc(), d.lanes(LaneModule::Lanes, 8)).has_value());
  }
  for (const SpreadShape shape : {SpreadShape::Even, SpreadShape::Random, SpreadShape::Scatter})
    for (uint32_t n = 1; n <= kMaxLaneCount; ++n) {
      CAPTURE(spreadShapeName(shape));
      CAPTURE(n);
      IdSource ids;
      SpreadOptions o;
      o.lanes = n;
      o.shape = shape;
      o.seed = 7;
      SpreadRoles r;
      const BlockSet set = spreadBlocks(ids, o, &r);
      const Device& g = *set.devices.front();
      REQUIRE(isGroupDevice(g));
      CHECK(g.id == r.group);
      CHECK(g.settings.size() == 3);
      REQUIRE(g.setting(kLaneCountSetting) != nullptr);
      CHECK(g.setting(kLaneCountSetting)->value == n);
      REQUIRE(g.setting(kSpreadShapeSetting) != nullptr);
      CHECK(g.setting(kSpreadShapeSetting)->value == static_cast<double>(shape));
      REQUIRE(g.setting(kSpreadSeedSetting) != nullptr);
      CHECK(g.setting(kSpreadSeedSetting)->value == 7.0);
      // One lerp computes; the packs are aliases, the t_i constants.
      std::multiset<std::string> want;
      for (uint32_t i = 0; i + 1 < n; ++i) want.insert("pack");
      want.insert("lerp");
      CHECK(atomsOf(set) == want);
      // The face: the N chip, the line on Min, Max and the shape, the shape cells.
      REQUIRE(g.hasPanel());
      CHECK(g.panel->width == 168.0f);
      const PanelElement *chip = nullptr, *line = nullptr, *cells = nullptr;
      for (const PanelElement& e : g.panel->elements) {
        if (e.kind == "lanecount") chip = &e;
        if (e.kind == "spread") line = &e;
        if (e.kind == "spreadshape") cells = &e;
      }
      REQUIRE(chip != nullptr);
      REQUIRE(line != nullptr);
      REQUIRE(cells != nullptr);
      CHECK(chip->id == kLaneChipElement);
      CHECK(*chip->binding(0) == settingBinding(r.group, std::string(kLaneCountSetting)));
      CHECK(line->id == kSpreadLineElement);
      REQUIRE(line->bindings.size() == 3);
      CHECK(*line->binding(0) == controlBinding(r.min, std::string(kValueParam)));
      CHECK(*line->binding(1) == controlBinding(r.max, std::string(kValueParam)));
      CHECK(*line->binding(2) == settingBinding(r.group, std::string(kSpreadShapeSetting)));
      CHECK(cells->id == kSpreadShapeElement);
      CHECK(*cells->binding(0) == settingBinding(r.group, std::string(kSpreadShapeSetting)));
      // Pasted: the checks accept it, spreadInfo finds its parts, its constants are the shape's in lane order.
      Doc d;
      const DeviceId pasted = d.paste(set);
      const SpreadInfo si = d.info(pasted);
      CHECK(si.lanes == n);
      CHECK(si.shape == shape);
      CHECK(si.seed == 7);
      CHECK(si.roles.lerp.valid());
      CHECK(si.roles.inner.size() == set.devices.size() - 3);  // all but the group, Min and Max
      CHECK(lanesOf(d.doc(), pasted) == spreadFractions(shape, n, 7));
      for (const WireState& s : wireStates(d.doc(), library())) CHECK(s.status == WireStatus::Lowered);
      (void)d.lowered();
    }
}

TEST_CASE("FD.3 Spread shapes: Even, Random by its seed, Scatter's strata and its ratio rule") {
  CHECK(spreadFractions(SpreadShape::Even, 17, 0).empty());  // not a lane count
  for (uint32_t n = 1; n <= kMaxLaneCount; ++n) {
    CAPTURE(n);
    // Even: i / (N − 1), lane 0 on Min, the last on Max; one lane alone in the middle.
    const std::vector<float> even = spreadFractions(SpreadShape::Even, n, 0);
    REQUIRE(even.size() == n);
    for (uint32_t i = 0; i < n; ++i) CHECK(even[i] == (n == 1 ? 0.5f : static_cast<float>(static_cast<double>(i) / (n - 1))));
    CHECK(even.front() == (n == 1 ? 0.5f : 0.0f));
    CHECK(even.back() == (n == 1 ? 0.5f : 1.0f));
    CHECK(spreadFractions(SpreadShape::Even, n, 99) == even);  // the seed is Random's alone

    // Random: in [0, 1), the same for the same seed, another set for another seed; a lane keeps its value when N grows.
    const std::vector<float> a = spreadFractions(SpreadShape::Random, n, 5);
    REQUIRE(a.size() == n);
    for (const float t : a) {
      CHECK(t >= 0.0f);
      CHECK(t < 1.0f);
    }
    CHECK(spreadFractions(SpreadShape::Random, n, 5) == a);
    CHECK(spreadFractions(SpreadShape::Random, n, spreadNextSeed(5)) != a);
    const std::vector<float> wide = spreadFractions(SpreadShape::Random, 16, 5);
    CHECK(std::equal(a.begin(), a.end(), wide.begin()));

    // Scatter: lane i in the middle 80 % of the i-th of N parts (so ascending, ≥ 0.2 / N apart, inside (0, 1)) …
    const std::vector<float> s = spreadFractions(SpreadShape::Scatter, n, 0);
    REQUIRE(s.size() == n);
    for (uint32_t i = 0; i < n; ++i) {
      CAPTURE(i);
      CHECK(s[i] >= (i + 0.1 - 1e-6) / n);
      CHECK(s[i] <= (i + 0.9 + 1e-6) / n);
    }
    CHECK(spreadFractions(SpreadShape::Scatter, n, 123) == s);
    // … and at every typical Max / Min (and Min = 0) no two lanes' values within kScatterTolerance of p : q, p, q ≤ 8.
    std::vector<double> ratios(std::begin(kScatterRatios), std::end(kScatterRatios));
    ratios.push_back(0.0);  // Min = 0: the values are the t_i
    double closest = 1.0;
    for (const double rho : ratios)
      for (uint32_t i = 0; i < n; ++i)
        for (uint32_t j = i + 1; j < n; ++j) {
          const double vi = rho == 0.0 ? s[i] : 1.0 + (rho - 1.0) * s[i], vj = rho == 0.0 ? s[j] : 1.0 + (rho - 1.0) * s[j];
          const double r = vj / vi;  // ascending: > 1
          REQUIRE(r > 1.0);
          for (uint32_t q = 1; q <= kScatterMaxInt; ++q)
            for (uint32_t p = q + 1; p <= kScatterMaxInt; ++p) {
              const double f = static_cast<double>(p) / q, off = std::fabs(r - f) / f;
              closest = std::min(closest, off);
              if (off < kScatterTolerance) FAIL_CHECK("N " << n << " Max/Min " << rho << ": lanes " << i << ", " << j << " are " << p << ":" << q);
            }
        }
    MESSAGE("Scatter N " << n << ": the closest pair is " << closest * 100.0 << " % off a ratio");
    CHECK(closest >= kScatterTolerance);
  }
  // Even is what Scatter avoids: lanes 1 and 2 of 8 at Min = 0 are exactly 2 : 1.
  const std::vector<float> even = spreadFractions(SpreadShape::Even, 8, 0);
  CHECK(even[2] / even[1] == doctest::Approx(2.0).epsilon(1e-6));
  CHECK(spreadNextSeed(kSpreadMaxSeed) == 0);
}

TEST_CASE("FD.3 setSpread: shape, seed and N are one undo step each; Min, Max and every cable stay; refusals") {
  Doc d;
  const DeviceId sp = d.spread(), src = d.module("vca"), sink = d.module("vca");
  const SpreadInfo s0 = d.info(sp);
  const WireId intoMin = d.wire(src, kMainPort, s0.roles.min, kValueParam);
  const WireId out = d.wire(sp, kMainPort, test_blocks::member(d.doc(), sink, std::string(kVcaValueName)), kValueParam);
  auto has = [&](WireId w) { return findWire(d.doc(), w) != nullptr; };
  auto kept = [&](const SpreadInfo& s) {
    CHECK(s.roles.min == s0.roles.min);
    CHECK(s.roles.max == s0.roles.max);
    CHECK(has(intoMin));
    CHECK(has(out));
    CHECK(d.dev(sp).panel == findDevice(d.doc(), sp).device->panel);
  };
  // The shape.
  ops::SpreadChange c;
  c.shape = SpreadShape::Scatter;
  const ops::Edit e = d.step(ops::setSpread(d.doc(), d.store.ids(), sp, c));
  CHECK(d.store.lastChanges().structural());
  CHECK(e.devices.size() == 8 + 7 + 1);  // eight constants, seven packs, the lerp
  SpreadInfo s1 = d.info(sp);
  CHECK(s1.shape == SpreadShape::Scatter);
  CHECK(s1.lanes == 8);
  kept(s1);
  for (const DeviceId old : s0.roles.inner) CHECK(findDevice(d.doc(), old).device == nullptr);
  CHECK(lanesOf(d.doc(), sp) == spreadFractions(SpreadShape::Scatter, 8, s0.seed));
  // The seed (Random).
  c = {};
  c.shape = SpreadShape::Random;
  c.seed = 41;
  (void)d.step(ops::setSpread(d.doc(), d.store.ids(), sp, c));
  CHECK(d.info(sp).seed == 41);
  CHECK(lanesOf(d.doc(), sp) == spreadFractions(SpreadShape::Random, 8, 41));
  c = {};
  c.seed = spreadNextSeed(41);
  (void)d.step(ops::setSpread(d.doc(), d.store.ids(), sp, c));
  CHECK(d.info(sp).seed == 42);
  CHECK(lanesOf(d.doc(), sp) == spreadFractions(SpreadShape::Random, 8, 42));
  kept(d.info(sp));
  // N, through the op and through the lane modules' (the N chip's).
  c = {};
  c.lanes = 16;
  (void)d.step(ops::setSpread(d.doc(), d.store.ids(), sp, c));
  CHECK(d.info(sp).lanes == 16);
  CHECK(lanesOf(d.doc(), sp) == spreadFractions(SpreadShape::Random, 16, 42));
  CHECK(laneWidths(d.doc()).of(out) == 16);
  (void)d.step(ops::setLaneCount(d.doc(), d.store.ids(), sp, 4));
  CHECK(d.info(sp).lanes == 4);
  CHECK(d.info(sp).shape == SpreadShape::Random);
  CHECK(lanesOf(d.doc(), sp).size() == 4);
  CHECK(laneWidths(d.doc()).of(out) == 4);
  kept(d.info(sp));
  // Nothing to change: the inside rebuilt as it is (still one step).
  (void)d.step(ops::setSpread(d.doc(), d.store.ids(), sp, {}));
  CHECK(lanesOf(d.doc(), sp) == spreadFractions(SpreadShape::Random, 4, 42));
  // Refusals.
  c = {};
  c.lanes = 17;
  CHECK_FALSE(ops::setSpread(d.doc(), d.store.ids(), sp, c).ok());
  c = {};
  c.seed = kSpreadMaxSeed + 1;
  CHECK_FALSE(ops::setSpread(d.doc(), d.store.ids(), sp, c).ok());
  CHECK_FALSE(ops::setSpread(d.doc(), d.store.ids(), src, {}).ok());
  CHECK_FALSE(ops::setLaneCount(d.doc(), d.store.ids(), sp, 32).ok());
}

TEST_CASE("FD.3 N on connect: a Spread cabled onto a control of a module on a lane cable takes that cable's N") {
  Doc d;
  // Lanes 4 → Delay Tap → Merge 4 on the path.
  IdSource local;
  LaneModuleOptions lo;
  lo.lanes = 4;
  const DeviceId fan = d.paste(laneModuleBlocks(local, LaneModule::Lanes, lo));
  d.edit(ops::insertOnPath(d.doc(), d.store.ids(), fan, 0));
  const DeviceId tap = d.module("delay_tap", 1);
  const DeviceId merge = d.paste(laneModuleBlocks(local, LaneModule::Merge, lo));
  d.edit(ops::insertOnPath(d.doc(), d.store.ids(), merge, 2));
  const DeviceId time = test_blocks::member(d.doc(), tap, "Time");
  REQUIRE(time.valid());
  CHECK(laneWidthAhead(d.doc(), time, kValueParam) == 4);  // Time → the lerp → the delay line on the 4-lane cable
  CHECK(laneWidthAhead(d.doc(), tap, kMainPort) == 4);     // the Tap's own input already carries it
  CHECK(laneWidthAhead(d.doc(), merge, kMainPort) == 4);
  const DeviceId sp = d.spread();
  REQUIRE(d.info(sp).lanes == 8);
  const ops::Edit e = d.step(ops::connectWire(d.doc(), d.store.ids(), sp, std::string(kMainPort), time, std::string(kValueParam)));
  REQUIRE(e.wires.size() == 1);
  CHECK(d.info(sp).lanes == 4);
  CHECK(lanesOf(d.doc(), sp) == spreadFractions(SpreadShape::Even, 4, d.info(sp).seed));
  CHECK(laneWidths(d.doc()).of(e.wires.front()) == 4);
  for (const WireState& s : wireStates(d.doc(), library())) CHECK(s.status == WireStatus::Lowered);
  (void)d.lowered();
  // One step: undo takes the cable out and gives the Spread its 8 lanes back (step() compared the project).
  REQUIRE(d.store.undo());
  CHECK(d.info(sp).lanes == 8);
  CHECK(findWire(d.doc(), e.wires.front()) == nullptr);
  REQUIRE(d.store.redo());
  // Already that N: the cable alone.
  const DeviceId sp4 = d.spread([] {
    SpreadOptions o;
    o.lanes = 4;
    return o;
  }());
  const DeviceId glide = test_blocks::member(d.doc(), tap, "Glide");
  const ops::Edit same = d.step(ops::connectWire(d.doc(), d.store.ids(), sp4, std::string(kMainPort), glide, std::string(kValueParam)));
  CHECK(same.batch().commands.size() == 1);
  // Nothing to tell by: a module on a stereo path, a module nothing is wired to — N stays as set.
  const DeviceId vca = d.module("vca", 3);
  const DeviceId gain = test_blocks::member(d.doc(), vca, std::string(kVcaValueName));
  CHECK(laneWidthAhead(d.doc(), gain, kValueParam) == 0);
  const DeviceId sp2 = d.spread();
  (void)d.step(ops::connectWire(d.doc(), d.store.ids(), sp2, std::string(kMainPort), gain, std::string(kValueParam)));
  CHECK(d.info(sp2).lanes == 8);
  const DeviceId lfo = d.module("lfo");
  const DeviceId phase = test_blocks::member(d.doc(), lfo, "Phase");
  CHECK(laneWidthAhead(d.doc(), phase, kValueParam) == 0);
  const DeviceId sp3 = d.spread();
  const ops::Edit free = d.step(ops::connectWire(d.doc(), d.store.ids(), sp3, std::string(kMainPort), phase, std::string(kValueParam)));
  CHECK(d.info(sp3).lanes == 8);
  CHECK(free.batch().commands.size() == 1);
  // … and the LFO is then 8 wide: what it feeds would meet 8 lanes.
  CHECK(laneWidths(d.doc()).of(free.wires.front()) == 8);
}

TEST_CASE("FD.3 ranged value blocks: Min and Max lower with their curves' ranges while undriven; a curve edit recompiles") {
  Doc d;
  SpreadOptions o;
  o.minCurve = pq::dsp::curvePreset(pq::dsp::CurvePreset::Linear, 0.01, 0.5);
  o.maxCurve = pq::dsp::curvePreset(pq::dsp::CurvePreset::Linear, 0.02, 2.0);
  o.min = 0.03;
  o.max = 0.25;
  const DeviceId sp = d.spread(o);
  const SpreadInfo si = d.info(sp);
  const DeviceId sink = d.module("vca", 0);
  d.wire(sp, kMainPort, test_blocks::member(d.doc(), sink, std::string(kVcaValueName)), kValueParam);
  const DeviceId plain = d.module("vca", 1);  // (its Value: an undriven block without the setting)
  {
    const LoweredProject low = d.lowered();
    const pq::graph::ParamDecl* mn = rootParam(low, valueParamName(si.roles.min));
    const pq::graph::ParamDecl* mx = rootParam(low, valueParamName(si.roles.max));
    REQUIRE(mn != nullptr);
    REQUIRE(mx != nullptr);
    CHECK(mn->hasRange);
    CHECK(mn->rangeMin.value() == 0.01);
    CHECK(mn->rangeMax.value() == 0.5);
    CHECK(mx->hasRange);
    CHECK(mx->rangeMin.value() == 0.02);
    CHECK(mx->rangeMax.value() == 2.0);
    // The runtime params are written by those names, in units.
    uint32_t found = 0;
    for (const LoweredParam& p : low.params) {
      if (p.name == valueParamName(si.roles.min)) {
        CHECK(p.value == doctest::Approx(0.03));
        ++found;
      }
      if (p.name == valueParamName(si.roles.max)) {
        CHECK(p.value == doctest::Approx(0.25));
        ++found;
      }
    }
    CHECK(found == 2);
    // A value block without the setting (the VCA's) has no root param: its callee's own, unranged.
    CHECK(rootParam(low, valueParamName(test_blocks::member(d.doc(), plain, std::string(kVcaValueName)))) == nullptr);
  }
  // A knob move is a param write; an edit of the curve recompiles (the declared range is the curve's).
  // SW-B-06: the root param's default is its range's low end, not the knob's value, so the move leaves every patch as
  // it was (a later structural edit elsewhere recompiles nothing of this track).
  auto hashes = [&] {
    std::vector<uint64_t> h;
    for (const auto& lp : d.lowered().patches) h.push_back(lp->hash);
    return h;
  };
  CHECK(rootParam(d.lowered(), valueParamName(si.roles.min))->defaultValue.value() == 0.01);
  const std::vector<uint64_t> before = hashes();
  d.edit(ops::setDeviceParam(d.doc(), si.roles.min, std::string(kValueParam), 0.5));
  CHECK_FALSE(d.store.lastChanges().structural());
  CHECK(hashes() == before);
  pq::dsp::Curve wider = *d.dev(si.roles.min).curve(kValueParam);
  wider.max = 1.0;
  REQUIRE(d.store.dispatch(SetParamCurve{si.roles.min, std::string(kValueParam), wider, false}).ok());
  CHECK(d.store.lastChanges().structural());
  CHECK(rootParam(d.lowered(), valueParamName(si.roles.min))->rangeMax.value() == 1.0);
  // … where any other value block's curve edit inside its class is not.
  const DeviceId gain = test_blocks::member(d.doc(), plain, std::string(kVcaValueName));
  pq::dsp::Curve g = *d.dev(gain).curve(kValueParam);
  g.max = g.max * 0.5;
  REQUIRE(d.store.dispatch(SetParamCurve{gain, std::string(kValueParam), g, false}).ok());
  CHECK_FALSE(d.store.lastChanges().structural());
  // Driven (a cable into Min): the root param is the knob position again, 0 … 1, its curve an atom.
  const DeviceId src = d.module("vca");
  d.wire(src, kMainPort, si.roles.min, kValueParam);
  {
    const LoweredProject low = d.lowered();
    const pq::graph::ParamDecl* mn = rootParam(low, valueParamName(si.roles.min));
    REQUIRE(mn != nullptr);
    CHECK(mn->rangeMin.value() == 0.0);
    CHECK(mn->rangeMax.value() == 1.0);
    CHECK(rootParam(low, valueParamName(si.roles.max))->rangeMin.value() == 0.02);
  }
}

TEST_CASE("FD.3 schedule: a delay loop on a lane cable with Spread times runs in sub-blocks of the Spread's floor") {
  // Lanes 8 → (+) → delay(time ← Spread) → Merge 8, the delay's output × 0.5 back into the sum.
  auto build = [](double floorSeconds, std::vector<uint32_t>& subs, std::vector<uint32_t>* asked = nullptr, bool runtimeBounds = true) {
    Doc d;
    IdSource local;
    LaneModuleOptions lo;
    const DeviceId fan = d.paste(laneModuleBlocks(local, LaneModule::Lanes, lo));
    d.edit(ops::insertOnPath(d.doc(), d.store.ids(), fan, 0));
    const DeviceId merge = d.paste(laneModuleBlocks(local, LaneModule::Merge, lo));
    d.edit(ops::insertOnPath(d.doc(), d.store.ids(), merge, 1));
    // Take the Lanes → Merge link out and put the loop between them.
    for (const Wire& w : std::vector<Wire>(wiresOf(d.doc()).begin(), wiresOf(d.doc()).end()))
      if (!w.toMixer() && w.from == fan && w.to == merge) REQUIRE(d.store.dispatch(RemoveWire{w.id}).ok());
    const DeviceId sum = d.atom("add"), delay = d.atom("delay");
    REQUIRE(d.store.dispatch(SetDeviceSetting{delay, "max", 1.0}).ok());
    IdSource k;
    VcaOptions vo;  // × 0.5 (the module a user patches into a loop)
    vo.value = pq::dsp::curvePosition(vcaCurve(), 0.5, 0.5);
    const DeviceId vca = d.paste(vcaBlocks(k, vo));
    d.wire(fan, kMainPort, sum, "a");
    d.wire(sum, "out", delay, "x");
    d.wire(delay, "out", merge, kMainPort);
    d.wire(delay, "out", vca, kMainPort);
    d.wire(vca, kMainPort, sum, "b");
    SpreadOptions so;
    so.shape = SpreadShape::Scatter;
    so.minCurve = pq::dsp::curvePreset(pq::dsp::CurvePreset::Linear, floorSeconds, 0.5);
    so.maxCurve = pq::dsp::curvePreset(pq::dsp::CurvePreset::Linear, floorSeconds, 0.5);
    so.min = 0.02;
    so.max = 0.1;
    const DeviceId sp = d.spread(so);
    const ops::Edit e = d.edit(ops::connectWire(d.doc(), d.store.ids(), sp, std::string(kMainPort), delay, "time"));
    CHECK(laneWidths(d.doc()).of(e.wires.front()) == 8);
    for (const WireState& s : wireStates(d.doc(), library())) {
      CAPTURE(s.id.value);
      CHECK((s.status == WireStatus::Lowered || s.status == WireStatus::Delayed || vcaDcOff(d.doc(), s)));
    }
    if (asked) asked->clear();
    subs = loopSubs(d, asked, runtimeBounds);
  };
  std::vector<uint32_t> subs, asked;
  build(0.01, subs, &asked);
  // Every lane's time is lerp(Min, Max, t_i), t_i a constant in [0, 1]: at least the smaller floor, 10 ms = 480 frames,
  // less lerp's rounding allowance (0.5 s · 2^-20 = 0.023 frames): a linear read's newest tap is frame 479. A
  // compile-time bound: nothing is asked while it runs.
  REQUIRE(subs.size() == 1);
  CHECK(subs.front() == 479);
  CHECK(asked == std::vector<uint32_t>{0});
  // With a floor of 0 (the default curves: Min may be 0) there is no compile-time bound: per sample on those alone
  // (FD.1's schedule) …
  build(0.0, subs, &asked, false);
  REQUIRE(subs.size() == 1);
  CHECK(subs.front() == 1);
  CHECK(asked == std::vector<uint32_t>{0});
  // … and (FD.1b) a loop that asks its 8 delay lines for their tap age while it runs, with no compile-time cap.
  build(0.0, subs, &asked);
  REQUIRE(subs.size() == 1);
  CHECK(subs.front() == (1u << 20));
  CHECK(asked == std::vector<uint32_t>{8});
}
