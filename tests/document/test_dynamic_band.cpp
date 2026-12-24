// VS.11 (pq/document/modules_eq.h "DYNAMIC BAND"; edit_modules.h ops::setBandDynamic): a dynamic EQ band in the document:
//   switch     one undo step that round-trips; the blocks are built once, off only turns Dynamic, on again keeps the settings
//              and the lanes; a threshold comes with it; the refusals
//   cables     in an EQ every such band hears its chain's In (in the other chain too when a mode copies it), alone its own In;
//              a cable source replaces it and gives it back
//   lanes      the EQ, never a band in it, declares how it reads its input, and only while Mode or a band needs it
//   stages     a dynamic band has one: set with the switch in one step, more is refused with the reason, its block goes no
//              further; static again up to 64
//   panels     the strip's column of a dynamic band is two wide, a static one's as wide as before; the band's own panel grows
//              and shrinks back; a type without a gain takes both back
//   response   GroupResponse gives the band at its full Gain (what the display draws faintly)
//   mono lanes its detector's two picks give every lane of the cable: lowered as passes, not as silence
#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <complex>
#include <memory>
#include <numbers>
#include <string>
#include <vector>

#include "../support/blocks.h"
#include "pq/document/commands.h"
#include "pq/document/devices.h"
#include "pq/document/edit_devices.h"
#include "pq/document/edit_lanes.h"
#include "pq/document/edit_modules.h"
#include "pq/document/edit_tracks.h"
#include "pq/document/group_response.h"
#include "pq/document/lanes.h"
#include "pq/document/lower.h"
#include "pq/document/model.h"
#include "pq/document/modules_eq.h"
#include "pq/document/panel.h"
#include "pq/document/serialize.h"
#include "pq/document/store.h"
#include "pq/dsp/svf_design.h"

using namespace pq::doc;
namespace dsp = pq::dsp;

namespace {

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
  DeviceId eq;
  Doc() {
    track = step(ops::createTrack(doc(), store.ids(), TrackKind::Audio, {}, "A")).tracks.at(0);
    eq = test_blocks::addModule(store, track, "eq");
  }
  const Project& doc() const { return *store.current(); }
  // `e` dispatched as one undo step that undoes and redoes exactly; the project after saves and loads as itself.
  ops::Edit step(const pq::Result<ops::Edit>& e) {
    REQUIRE_MESSAGE(e.ok(), (e.ok() ? std::string() : e.error().message));
    REQUIRE_FALSE(e->empty());
    const Snapshot before = store.current();
    const size_t cursor = store.history().cursor();
    REQUIRE(store.dispatch(e->command).ok());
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
  EqInfo info() const { return *eqInfo(doc(), eq); }
  BandInfo band(DeviceId b) const {
    const std::optional<BandInfo> x = bandInfo(doc(), b);
    REQUIRE(x.has_value());
    return *x;
  }
  const Device& dev(DeviceId d) const { return *findDevice(doc(), d).device; }
  double units(DeviceId v) const { return valueBlockUnits(dev(v)); }
  double reads(DeviceId g) const { return dev(g).setting(kStereoInputSetting) != nullptr ? dev(g).setting(kStereoInputSetting)->value : 0.0; }
  DeviceId add(uint32_t type, double hz, double gain, uint32_t chain = 0) {
    return step(ops::addBand(doc(), store.ids(), eq, chain, type, hz, gain)).devices.at(0);
  }
  ops::Edit dynamic(DeviceId b, bool on, std::optional<double> threshold = {}) {
    return step(ops::setBandDynamic(doc(), store.ids(), b, on, threshold));
  }
  // The outputs that drive `to`'s main input now: the cables in place of the normal, or the normal alone.
  std::vector<std::pair<DeviceId, std::string>> into(DeviceId to) const {
    std::vector<std::pair<DeviceId, std::string>> out;
    for (const WireState& s : wireStates(doc(), library()))
      if (s.status != WireStatus::Inactive)
        for (const Wire& w : wiresOf(doc()))
          if (w.id == s.id && w.to == to && w.param == kMainPort) out.emplace_back(w.from, w.port);
    return out;
  }
  size_t blocks() const { return findTrackPtr(doc(), track)->devices.size(); }
};

const PanelElement* elementOn(const Panel& p, std::string_view kind, DeviceId d) {
  for (const PanelElement& e : p.elements)
    if (e.kind == kind && e.binding(0) != nullptr && e.binding(0)->device == d) return &e;
  return nullptr;
}

}  // namespace

TEST_CASE("VS.11 document: Dynamic is built once, off and on again keeps its settings and lanes, each one undo step") {
  Doc d;
  const DeviceId b = d.add(4, 500.0, -9.0);
  CHECK_FALSE(d.band(b).dynamic.valid());  // (a new band has none of it)
  const size_t before = d.blocks();
  const ops::Edit made = d.dynamic(b, true, -42.0);
  const BandInfo x = d.band(b);
  CHECK(x.isDynamic);
  CHECK(d.blocks() == before + made.devices.size());
  for (const DeviceId v : {x.dynamic, x.threshold, x.ratio, x.attack, x.release, x.listen, x.sidechain, x.dynamics}) {
    REQUIRE(v.valid());
    CHECK(d.dev(v).group == b);
  }
  CHECK(d.units(x.threshold) == doctest::Approx(-42.0));
  CHECK(d.units(x.ratio) == doctest::Approx(kBandRatio));
  CHECK(d.units(x.attack) == doctest::Approx(kBandAttackSeconds));
  CHECK(d.units(x.release) == doctest::Approx(kBandReleaseSeconds));
  CHECK(d.units(x.gain) == doctest::Approx(-9.0));
  // A lane on Threshold, as the brush paints one.
  auto l = std::make_shared<AutomationLane>();
  l->id = d.store.ids().lane();
  l->param = ParamRef::device(x.threshold, kValueParam);
  l->paramName = std::string(kValueParam);
  l->points = {Breakpoint{0, 0.5f, 0.0f, d.store.ids().breakpoint()}, Breakpoint{pq::kPpq, 0.2f, 0.0f, d.store.ids().breakpoint()}};
  REQUIRE(d.store.dispatch(AddAutomationLane{d.track, l}).ok());
  const size_t blocks = d.blocks(), wires = wiresOf(d.doc()).size();
  d.dynamic(b, false);
  CHECK_FALSE(d.band(b).isDynamic);
  CHECK(d.blocks() == blocks);
  CHECK(wiresOf(d.doc()).size() == wires);
  d.dynamic(b, true);
  CHECK(d.band(b).isDynamic);
  CHECK(d.band(b).threshold == x.threshold);
  CHECK(d.units(x.threshold) == doctest::Approx(-42.0));
  CHECK(d.blocks() == blocks);
  CHECK(findTrackPtr(d.doc(), d.track)->lanes.size() == 1);
  // Already so: nothing to do.
  const ops::EditResult again = ops::setBandDynamic(d.doc(), d.store.ids(), b, true);
  REQUIRE(again.ok());
  CHECK(again->empty());
}

TEST_CASE("VS.11 document: refused, with the reason: no gain, a rebuilt inside, not a band") {
  Doc d;
  const DeviceId cut = d.add(1, 80.0, 0.0);
  const ops::EditResult noGain = ops::setBandDynamic(d.doc(), d.store.ids(), cut, true);
  REQUIRE_FALSE(noGain.ok());
  CHECK(noGain.error().message == "Only a Bell, a Low Shelf or a High Shelf can be dynamic.");
  CHECK_FALSE(ops::setBandDynamic(d.doc(), d.store.ids(), d.eq, true).ok());
  const DeviceId b = d.add(4, 500.0, -9.0);
  CHECK_FALSE(ops::setBandDynamic(d.doc(), d.store.ids(), b, true, std::nan("")).ok());
  // Out driven by nothing any more.
  for (const Wire& w : wiresOf(d.doc()))
    if (w.to == b && w.param == kGroupOutPort) {
      REQUIRE(d.store.dispatch(RemoveWire{w.id}).ok());
      break;
    }
  const ops::EditResult broken = ops::setBandDynamic(d.doc(), d.store.ids(), b, true);
  REQUIRE_FALSE(broken.ok());
  CHECK(broken.error().message == "This band was rebuilt inside: it can't be made dynamic.");
}

TEST_CASE("VS.11 document: a band hears its chain's In, alone its own; a cable source takes its place and gives it back") {
  Doc d;
  using Ends = std::vector<std::pair<DeviceId, std::string>>;
  const DeviceId b = d.add(4, 500.0, -9.0);
  d.dynamic(b, true);
  const BandInfo x = d.band(b);
  CHECK(d.into(x.listen) == Ends{{d.info().chain[0], std::string(kGroupInPort)}});
  CHECK(d.into(x.sidechain) == Ends{{x.listen, std::string(kMainPort)}});
  // The mode's copy into chain B hears chain B.
  d.step(ops::setEqMode(d.doc(), d.store.ids(), d.eq, EqMode::MidSide));
  size_t copies = 0;
  const EqInfo copied = d.info();
  for (const BandInfo& c : copied.bands[1])
    if (c.isDynamic) {
      ++copies;
      CHECK(d.into(c.listen) == Ends{{d.info().chain[1], std::string(kGroupInPort)}});
      CHECK(d.into(c.sidechain) == Ends{{c.listen, std::string(kMainPort)}});
    }
  CHECK(copies == 1);
  // The picker's op.
  const TrackId kick = d.step(ops::createTrack(d.doc(), d.store.ids(), TrackKind::Audio, {}, "Kick")).tracks.at(0);
  const DeviceId other = test_blocks::addModule(d.store, kick, "eq_band");
  Wire source;
  source.from = other;
  source.port = std::string(kMainPort);
  d.step(ops::setCableSource(d.doc(), d.store.ids(), &library(), x.sidechain, std::string(kMainPort), source));
  CHECK(d.into(x.sidechain) == Ends{{other, std::string(kMainPort)}});
  d.step(ops::setCableSource(d.doc(), d.store.ids(), &library(), x.sidechain, std::string(kMainPort), {}));
  CHECK(d.into(x.sidechain) == Ends{{x.listen, std::string(kMainPort)}});
  // Alone on a track.
  d.dynamic(other, true);
  CHECK(d.into(d.band(other).listen) == Ends{{other, std::string(kGroupInPort)}});
}

TEST_CASE("VS.11 document: the EQ declares a stereo pair in L/R and M/S, a pair or mono lanes while a band is dynamic, a band in it never") {
  Doc d;
  const DeviceId b = d.add(4, 500.0, -9.0), c = d.add(5, 100.0, 4.0);
  CHECK(d.reads(d.eq) == 0.0);
  d.dynamic(b, true);
  CHECK(d.reads(d.eq) == kPairOrMonoLanes);
  CHECK(d.reads(b) == 0.0);
  d.dynamic(c, true);
  d.dynamic(b, false);
  CHECK(d.reads(d.eq) == kPairOrMonoLanes);
  d.step(ops::setBandType(d.doc(), c, 0));  // (a Low Pass is static)
  CHECK(d.reads(d.eq) == 0.0);
  d.step(ops::setBandType(d.doc(), c, 6));
  CHECK(d.reads(d.eq) == kPairOrMonoLanes);
  d.step(ops::setEqMode(d.doc(), d.store.ids(), d.eq, EqMode::LeftRight));
  CHECK(d.reads(d.eq) == 1.0);
  d.step(ops::setEqMode(d.doc(), d.store.ids(), d.eq, EqMode::Stereo));
  CHECK(d.reads(d.eq) == kPairOrMonoLanes);
  d.step(ops::removeBand(d.doc(), d.store.ids(), c));
  for (const std::vector<BandInfo>& chain : {d.info().bands[0], d.info().bands[1]})
    for (const BandInfo& x : chain)
      if (x.isDynamic) d.step(ops::removeBand(d.doc(), d.store.ids(), x.group));
  CHECK(d.reads(d.eq) == 0.0);
}

TEST_CASE("VS.11 document: a dynamic band has one stage, set in the same step; a static one up to 64") {
  Doc d;
  const DeviceId b = d.add(5, 200.0, -24.0), one = d.add(4, 900.0, 3.0);
  const DeviceId s = d.band(b).stages;
  const auto range = [&](DeviceId stages) {
    const dsp::Curve& c = *d.dev(stages).curve(kValueParam);
    return std::pair(dsp::evalCurveUnits(c, 0.0), dsp::evalCurveUnits(c, 1.0));
  };
  const std::pair held(1.0, 1.0), open(1.0, 64.0);
  d.step(ops::setBandStages(d.doc(), b, 8));
  // Two are too many already.
  for (const uint32_t was : {8u, 2u}) {
    CAPTURE(was);
    if (d.units(s) != was) d.step(ops::setBandStages(d.doc(), b, was));
    const size_t steps = d.store.history().cursor();
    d.dynamic(b, true);
    CHECK(d.store.history().cursor() == steps + 1);
    CHECK(d.units(s) == 1.0);
    CHECK(range(s) == held);
    REQUIRE(d.store.undo());  // (one step takes both back)
    CHECK_FALSE(d.band(b).isDynamic);
    CHECK(d.units(s) == was);
    CHECK(range(s) == open);
    REQUIRE(d.store.redo());
    CHECK(d.units(s) == 1.0);
    for (const uint32_t n : {2u, 3u, 64u}) {
      const ops::EditResult more = ops::setBandStages(d.doc(), b, n);
      REQUIRE_FALSE(more.ok());
      CHECK(more.error().message == kBandOneStage);
    }
    // Wherever its knob is put, it is one.
    for (const double at : {0.0, 0.5, 1.0}) CHECK(dsp::evalCurveUnits(*d.dev(s).curve(kValueParam), at) == 1.0);
    d.dynamic(b, false);
    CHECK(d.units(s) == 1.0);  // (as the ear had it last)
    CHECK(range(s) == open);
  }
  d.step(ops::setBandStages(d.doc(), b, 8));
  // A type without a gain is static, whatever its switch says; back at one with a gain the band is dynamic again.
  d.dynamic(b, true);
  d.step(ops::setBandType(d.doc(), b, 1));
  CHECK(range(s) == open);
  d.step(ops::setBandStages(d.doc(), b, 6));
  d.step(ops::setBandType(d.doc(), b, 6));
  CHECK(d.units(s) == 1.0);
  CHECK(range(s) == held);
  // A Bell too, which never plays more: one it may be made a shelf later.
  d.dynamic(one, true);
  CHECK(d.units(d.band(one).stages) == 1.0);
  CHECK(range(d.band(one).stages) == held);
}

TEST_CASE("VS.11 document: the Stages box of a dynamic band is one that is held, in the strip and on its own panel") {
  Doc d;
  const DeviceId b = d.add(5, 200.0, -6.0);
  const DeviceId s = d.band(b).stages;
  const auto boxes = [&](std::string_view kind) {
    size_t strip = 0, own = 0;
    for (const PanelElement& e : d.dev(d.eq).panel->elements) strip += e.kind == kind && e.binding(0) != nullptr && e.binding(0)->device == s;
    for (const PanelElement& e : d.dev(b).panel->elements) own += e.kind == kind && e.binding(0) != nullptr && e.binding(0)->device == s;
    return std::pair(strip, own);
  };
  using Counts = std::pair<size_t, size_t>;
  const Counts was = boxes("number");
  REQUIRE(was.first >= 1);
  REQUIRE(was.second == 1);
  CHECK(boxes("bandstages") == Counts(0, 0));
  const Panel own = *d.dev(b).panel;
  d.dynamic(b, true);
  CHECK(boxes("bandstages") == was);
  CHECK(boxes("number") == Counts(0, 0));
  d.dynamic(b, false);
  CHECK(boxes("number") == was);
  CHECK(*d.dev(b).panel == own);
}

TEST_CASE("VS.11 document: a static band's column is as before, a dynamic one is two wide; the own panel grows and shrinks back") {
  Doc d;
  const DeviceId a = d.add(4, 300.0, -9.0), b = d.add(4, 3000.0, 6.0);
  auto strip = [&] { return *d.dev(d.eq).panel; };
  auto plate = [&](DeviceId x) {
    const Panel now = strip();
    const PanelElement* e = elementOn(now, "shape", x);
    REQUIRE(e != nullptr);
    return *e;
  };
  const Panel was = strip(), own = *d.dev(a).panel;
  const float width = plate(a).w, next = plate(b).x;
  REQUIRE(elementOn(was, "banddynamic", a) != nullptr);
  REQUIRE(elementOn(own, "banddynamic", a) != nullptr);
  CHECK(elementOn(was, "number", d.band(a).q) != nullptr);
  d.dynamic(a, true);
  const BandInfo x = d.band(a);
  CHECK(plate(a).w > 1.8f * width);
  CHECK(plate(b).w == width);
  CHECK(plate(b).x > next);
  for (const DeviceId v : {x.threshold, x.ratio, x.attack, x.release}) {
    CHECK(elementOn(strip(), "number", v) != nullptr);
    CHECK(elementOn(*d.dev(a).panel, "knob", v) != nullptr);
  }
  CHECK(elementOn(strip(), "cablesource", x.sidechain) != nullptr);
  CHECK(elementOn(strip(), "bandgain", x.dynamics) != nullptr);
  // The strip's and the band's: one tap of the share, asked for while a panel shows it.
  const std::vector<PanelTap> taps = panelTaps(strip());
  CHECK(std::count_if(taps.begin(), taps.end(), [&](const PanelTap& t) { return t.device == x.dynamics && t.kind == ElementTap::Signal; }) == 1);
  CHECK(d.dev(a).panel->height > own.height);
  // Off, or a type without a gain: as it was.
  d.dynamic(a, false);
  auto same = [](const Panel& p, const Panel& q) {  // (but for the ids)
    if (p.width != q.width || p.height != q.height || p.elements.size() != q.elements.size()) return false;
    for (size_t i = 0; i < p.elements.size(); ++i) {
      const PanelElement &m = p.elements[i], &n = q.elements[i];
      if (m.kind != n.kind || m.x != n.x || m.y != n.y || m.w != n.w || m.h != n.h || m.bindings != n.bindings) return false;
    }
    return true;
  };
  CHECK(same(strip(), was));
  CHECK(same(*d.dev(a).panel, own));
  d.dynamic(a, true);
  d.step(ops::setBandType(d.doc(), a, 3));
  CHECK(plate(a).w == width);
  CHECK(d.dev(a).panel->height == own.height);
}

TEST_CASE("VS.11 document: the response a display asks for is the band at its full Gain") {
  Doc d;
  const EqInfo made = d.info();
  for (const BandInfo& b : made.bands[0]) d.step(ops::removeBand(d.doc(), d.store.ids(), b.group));
  const DeviceId b = d.add(4, 1000.0, -12.0);
  d.dynamic(b, true, -80.0);
  GroupResponse r;
  LowerOptions lo;
  lo.library = &library().library();
  lo.devices = &library();
  lo.clipSlotOf = [](TrackId) { return 0u; };
  const auto low = lower(d.doc(), lo);
  REQUIRE_MESSAGE(low.ok(), (low.ok() ? std::string() : low.error().message));
  REQUIRE(r.prepare(d.doc(), *low, library(), d.eq).ok());
  r.update(d.doc());
  const std::vector<double> hz = {100.0, 700.0, 1000.0, 5000.0};
  std::vector<std::complex<double>> h(hz.size() * r.inChannels() * r.outChannels());
  REQUIRE(r.evaluate(hz, 48000.0, h) == pq::graph::ResponseKind::Exact);
  const dsp::SvfParams p = dsp::svfParamsFromInputs(1000.0f, 0.70710678f, static_cast<float>(std::pow(10.0, -0.6)), 4.0f, 1.0f, 0.0f, 48000.0);
  for (size_t i = 0; i < hz.size(); ++i) {
    CAPTURE(hz[i]);
    const std::complex<double> want = dsp::svfResponse(p, 2.0 * std::numbers::pi * hz[i] / 48000.0);
    CHECK(std::abs(h[i * r.inChannels() * r.outChannels()] - want) < 1e-3);
  }
}

TEST_CASE("VS.11 document: on mono lanes the two picks of a band's detector pass every lane on") {
  Doc d;
  const EqInfo made = d.info();
  for (const BandInfo& b : made.bands[0]) d.step(ops::removeBand(d.doc(), d.store.ids(), b.group));
  const DeviceId b = d.add(4, 1000.0, -12.0);
  d.dynamic(b, true, -30.0);
  // The track's calls of the patch a switched-off block passes its input on with (lower.h "Free devices").
  auto passes = [&] {
    LowerOptions lo;
    lo.library = &library().library();
    lo.devices = &library();
    lo.clipSlotOf = [](TrackId) { return 0u; };
    const auto low = lower(d.doc(), lo);
    REQUIRE_MESSAGE(low.ok(), (low.ok() ? std::string() : low.error().message));
    size_t n = 0;
    for (const auto& lp : low->patches)
      for (pq::graph::NodeIndex i = 0; i < lp->patch.nodeCount(); ++i)
        n += lp->patch.node(i).kind == pq::graph::NodeKind::Subcircuit && lp->patch.subcircuit(i).patch == "pass__x__out" ? 1u : 0u;
    return n;
  };
  CHECK(laneWidths(d.doc()).whole.empty());  // (a stereo cable: left and right)
  CHECK(passes() == 0);
  const DeviceId fan = test_blocks::addModule(d.store, d.track, "lanes", 0);
  d.step(ops::setLaneCount(d.doc(), d.store.ids(), fan, 3));
  const std::vector<DeviceId> whole = laneWidths(d.doc()).whole;
  CHECK(whole.size() == 2);
  for (const DeviceId pick : whole) {
    CHECK(d.dev(pick).group == b);
    CHECK(d.dev(pick).active);
  }
  CHECK(passes() == 2);
}
