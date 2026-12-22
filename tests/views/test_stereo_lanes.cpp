// SL.2 (docs/plans/SL.md "SL.2"; pq/document/lanes.h "STEREO LANES"): the views count STEREO LANES — a lane is a lane,
// whether it is one channel or a left / right pair. By real window events (the test driver's pointer and key events
// through the tree to the project patch canvas and its faces) unless said otherwise:
//   - the Stereo | Mono cells of the Matrix, of Lanes and of Merge switch the whole lane cable (one undo step; N kept;
//     16 mono lanes become 8 stereo lanes); the block menu's "Stereo Lanes" does the same on every lane module (a Pack:
//     no room for the cells on its face)
//   - the N chip of a stereo-lane cable ends at 8: + does nothing there; its info says "… stereo"
//   - the tabs strip of a module on N stereo lanes has N tabs (no tab N), the cable's badge data says N stereo lanes
//     (Edge / WireStyle::lanesStereo), the selected lane tab stays through the switch while its lane exists (it goes back
//     to All when the cable narrows below it: SW-A-05)
//   - tab k edits lane k: the offset is lane k's (value__lk), and in the LOWERED patch the control's per-channel values
//     are a pack of 2N whose inputs 2k and 2k + 1 are one signal (no audio rendered); a double-click on tab k switches
//     lane k off (bit k of the mask); a spread draws N ticks
//   - a response display on lane k's page draws channel 2k (PanelTarget::laneChannelShown), and the evaluated response
//     of a module with an offset on lane 1 differs on channels 2 and 3 only
//   - a stereo source cabled into a stereo Pack jack ends on that lane's group (both channels read: its `channel` 0 and 1
//     blocks from its In), nothing refused by the lowering
//   - golden stereo-lanes-rack: Lanes → Matrix → Merge, 4 stereo lanes, lane 2 off, lane 3's page, the routing view open.
#include <doctest/doctest.h>

#include <cmath>
#include <set>

#include "lanes_face_fixture.h"
#include "pq/document/commands.h"
#include "pq/document/lanes.h"
#include "pq/document/lower.h"
#include "pq/graph/atoms.h"
#include "pq/ui/overlay.h"
#include "pq/views/panel/group_responses.h"
#include "pq/document/edit_devices.h"
#include "pq/document/edit_lanes.h"
#include "pq/document/edit_panels.h"
#include "pq/document/modules.h"
#include "pq/document/modules_lanes.h"

using namespace lanes_face_fixture;

namespace {

void settle(Ui& u) {
  u.d.step();
  u.view().sync();
  u.d.tree().layoutNow();
  u.d.step();
}
doc::WireId cable(Ui& u, doc::DeviceId from, doc::DeviceId to) {
  doc::Wire w;
  w.id = u.ctx.store().ids().wire();
  w.from = from;
  w.to = to;
  REQUIRE(u.ctx.store().dispatch(doc::AddWire{w}).ok());
  return w.id;
}
const doc::Device& dev(const Ui& u, doc::DeviceId g) {
  const doc::Device* d = doc::findDevice(*u.ctx.doc(), g).device;
  REQUIRE(d != nullptr);
  return *d;
}
uint32_t countOf(const Ui& u, doc::DeviceId g) {
  const doc::DeviceValue* v = dev(u, g).setting(doc::kLaneCountSetting);
  return v != nullptr ? static_cast<uint32_t>(v->value) : 0u;
}
bool stereoOf(const Ui& u, doc::DeviceId g) { return doc::laneStereoOf(dev(u, g)); }
bool hasTab(const Ui& u, doc::DeviceId g, uint32_t lane) {
  Rect r{};
  return u.view().canvas().laneTabRect(u.pp().nodeOf(g), lane, r);
}
Vec2 tabAt(const Ui& u, doc::DeviceId g, uint32_t lane) {
  Rect r{};
  REQUIRE(u.view().canvas().laneTabRect(u.pp().nodeOf(g), lane, r));
  return {(r.x0 + r.x1) * 0.5f, (r.y0 + r.y1) * 0.5f};
}
std::optional<uint32_t> tabOf(const Ui& u, doc::DeviceId g) {
  const std::optional<ViewContext::LaneTab> t = u.ctx.laneTab();
  if (!t || t->module != g) return std::nullopt;
  return t->lane;
}
Menu* openMenu(const Ui& u) {
  for (size_t i = u.shell->overlay().childCount(); i-- > 0;)
    if (auto* m = dynamic_cast<Menu*>(&u.shell->overlay().child(i))) return m;
  return nullptr;
}
const MenuItem* itemOf(const Menu& m, std::string_view label) {
  for (const MenuItem& it : m.items())
    if (it.label == label) return &it;
  return nullptr;
}
void choose(Ui& u, Menu& m, std::string_view label) {
  for (int32_t i = 0; i < static_cast<int32_t>(m.items().size()); ++i)
    if (m.items()[static_cast<size_t>(i)].label == label) {
      m.choose(i);
      u.d.step();
      return;
    }
  FAIL("no menu item " << std::string(label));
}
Menu* blockMenu(Ui& u, doc::DeviceId g) {
  u.d.click(u.at(g, {4.0f, 4.0f}), mod::kNone, PointerButton::Right);
  u.d.step();
  Menu* m = openMenu(u);
  REQUIRE(m != nullptr);
  return m;
}
// The faces' cells (modules.cpp laneModulePanel, matrixPanel): the N chip's parts (− 0, the count 1, + 2); the two kind
// cells of a "lanestereo" at x, `w` wide.
Vec2 kindCell(float x, float w, bool stereo) {
  const float cell = (w - 2.0f) / 2.0f;
  return {x + (stereo ? 0.5f * cell : cell + 2.0f + 0.5f * cell), 12.0f};
}
Vec2 smallChip(int part) { return pq::views::test::laneStepperPart(10.0f, 25.0f, 100.0f, part); }  // Lanes, Merge
Vec2 smallKind(bool stereo) { return kindCell(52.0f, 58.0f, stereo); }
Vec2 matrixChip(int part) { return pq::views::test::laneStepperPart(46.0f, 5.0f, 58.0f, part); }
Vec2 matrixKind(bool stereo) { return kindCell(108.0f, 60.0f, stereo); }
Vec2 laneJack(uint32_t i) { return {8.0f + 17.0f * (static_cast<float>(i % 8) + 0.5f), 36.0f + 24.0f * static_cast<float>(i / 8)}; }

const Edge& edgeOf(const Ui& u, doc::WireId w) {
  for (const Edge& e : u.pp().edges)
    if (e.wire == w) return e;
  FAIL("no edge for the wire");
  return u.pp().edges.front();
}
circuit::WireStyle sceneStyle(const Ui& u, doc::WireId w) {
  const ProjectScene& ps = u.view().scene();
  for (uint32_t k = 0; k < ps.modelEdge.size(); ++k)
    if (ps.modelEdge[k] != kNone && ps.modelEdge[k] < u.pp().edges.size() && u.pp().edges[ps.modelEdge[k]].wire == w)
      return ps.scene->wires[k].style;
  FAIL("no scene wire for the wire");
  return {};
}
doc::LoweredProject lowered(const Ui& u) {
  doc::LowerOptions lo;
  lo.library = &devLib().library();
  lo.devices = &devLib();
  lo.clipSlotOf = [](doc::TrackId) { return 0u; };
  auto low = doc::lower(*u.ctx.doc(), lo);
  REQUIRE_MESSAGE(low.ok(), (low.ok() ? std::string() : low.error().message));
  return std::move(*low);
}
// The sources (node, port) of the inputs of the lowering's `pack` atoms of `inputs` inputs in the track patches, by input
// port — the per-channel values of a control with lanes (lower.h "Lane tabs").
std::vector<std::vector<std::pair<uint32_t, uint32_t>>> packsOf(const doc::LoweredProject& low, uint32_t inputs) {
  std::vector<std::vector<std::pair<uint32_t, uint32_t>>> out;
  for (const auto& lp : low.patches)
    for (graph::NodeIndex n = 0; n < lp->patch.nodeCount(); ++n) {
      if (lp->patch.node(n).kind != graph::NodeKind::Atom || graph::atomSignature(lp->patch.node(n).atom).name != "pack") continue;
      std::vector<std::pair<uint32_t, uint32_t>> from(inputs, {graph::kNone, 0u});
      uint32_t wired = 0;
      for (graph::WireIndex x = 0; x < lp->patch.wireCount(); ++x) {
        const graph::Wire& w = lp->patch.wire(x);
        if (w.to.node != n) continue;
        ++wired;
        if (w.to.port < inputs) from[w.to.port] = {static_cast<uint32_t>(w.from.node), static_cast<uint32_t>(w.from.port)};
      }
      if (wired == inputs) out.push_back(std::move(from));
    }
  return out;
}
std::set<std::string> laneParams(const doc::LoweredProject& low) {
  std::set<std::string> names;
  for (const doc::LoweredParam& p : low.params)
    if (const size_t at = p.name.find("__value__"); at != std::string::npos) names.insert(p.name.substr(at + 9));
  return names;
}

// Lanes → VCA → Matrix → Merge, free blocks a cable's length apart, cabled; the VCA's value block.
struct Rig {
  Ui u;
  doc::DeviceId fan, vca, matrix, merge, value;
  doc::WireId toVca, toMatrix, toMerge;
  Rig() {
    fan = u.place(u.spot(0, 0), "lanes", "Lanes");
    vca = u.place(u.spot(1, 0), "vca", "VCA");
    matrix = u.place(u.spot(2, 0), "matrix", "Matrix");
    merge = u.place(u.spot(3, 0), "merge", "Merge");
    toVca = cable(u, fan, vca);
    toMatrix = cable(u, vca, matrix);
    toMerge = cable(u, matrix, merge);
    settle(u);
    value = test_blocks::member(*u.ctx.doc(), vca, doc::kVcaValueName);
    REQUIRE(value.valid());
  }
  bool all(uint32_t n, bool stereo) const {
    for (const doc::DeviceId g : {fan, matrix, merge})
      if (countOf(u, g) != n || stereoOf(u, g) != stereo) return false;
    return true;
  }
  // The dial's knob on the canvas face (rich_elements.cpp Dial: centre (60, 61) of the 120-unit panel).
  Vec2 knob() const { return u.at(vca, {85.0f, 61.0f}); }
};

}  // namespace

namespace {
// BR22.E: the N chip's list (a click on its count) → `n` lanes.
void pickLanes(Ui& u, doc::DeviceId g, Vec2 chip, uint32_t n) {
  u.d.click(u.at(g, chip));
  pq::views::test::clickMenuItem(u.d, u.shell->overlay(), std::to_string(n) + (n == 1 ? " lane" : " lanes"));
  settle(u);
}
}  // namespace

TEST_CASE("stereo lanes: the Stereo | Mono cells of the Matrix, Lanes and Merge switch the whole cable in one undo step; the N "
          "chip ends at 8; tabs, the cable and the selected tab count lanes — real dispatch") {
  Rig r;
  Ui& u = r.u;
  REQUIRE(r.all(8, false));
  // 4 lanes (Lanes' chip), lane 4's page of the VCA.
  pickLanes(u, r.fan, smallChip(1), 4);
  REQUIRE(r.all(4, false));
  REQUIRE(u.node(r.vca).maskLanes == 4);
  u.d.click(tabAt(u, r.vca, 3));
  settle(u);
  REQUIRE(tabOf(u, r.vca) == 3u);
  CHECK_FALSE(edgeOf(u, r.toVca).lanesStereo);

  // The Matrix's "Stereo": one undo step, every module of the cable, N stays 4 (8 channels).
  size_t h0 = u.history();
  u.d.click(u.at(r.matrix, matrixKind(true)));
  settle(u);
  CHECK(r.all(4, true));
  CHECK(u.history() == h0 + 1);
  {
    const doc::LaneWidths w = doc::laneWidths(*u.ctx.doc());
    CHECK(w.of(r.toVca) == 8);
    CHECK(w.shapeOf(r.toVca) == doc::LaneShape{4, true});
    CHECK(w.conflicts.empty());
  }
  // The views count lanes: 4 tabs (no fifth), the lane's page kept, the cable 4 stereo lanes.
  CHECK(u.node(r.vca).maskLanes == 4);
  CHECK(u.node(r.matrix).maskLanes == 4);
  CHECK(hasTab(u, r.vca, 3));
  CHECK_FALSE(hasTab(u, r.vca, 4));
  CHECK(tabOf(u, r.vca) == 3u);
  CHECK(u.ctx.laneShapeOn(r.vca) == doc::LaneShape{4, true});
  for (const doc::WireId w : {r.toVca, r.toMatrix, r.toMerge}) {
    CHECK(edgeOf(u, w).lanes == 4);
    CHECK(edgeOf(u, w).lanesStereo);
    CHECK(sceneStyle(u, w).lanes == 4);
    CHECK(sceneStyle(u, w).lanesStereo);
  }
  // The lit cell does nothing.
  u.d.click(u.at(r.matrix, matrixKind(true)));
  settle(u);
  CHECK(u.history() == h0 + 1);

  // The N chip on stereo lanes: 8 at most — the list ends there and + does nothing at 8, on any module.
  u.d.move(u.at(r.fan, smallChip(1)));
  u.d.step();
  CHECK(std::string(u.view().canvas().info().title) == "Lanes: 4 stereo");
  pickLanes(u, r.merge, smallChip(1), 8);
  CHECK(r.all(8, true));
  for (const doc::DeviceId g : {r.matrix, r.fan, r.merge}) {
    u.d.click(u.at(g, g == r.matrix ? matrixChip(2) : smallChip(2)));
    settle(u);
    CHECK(r.all(8, true));
    CHECK(u.history() == h0 + 2);
  }
  u.d.click(u.at(r.fan, smallChip(1)));
  u.d.step();
  {
    auto* m = dynamic_cast<Menu*>(u.shell->overlay().top());
    REQUIRE(m != nullptr);
    CHECK(m->items().size() == 8);
    (void)u.d.press("Escape");
    settle(u);
  }
  CHECK(u.history() == h0 + 2);
  CHECK(u.node(r.vca).maskLanes == 8);
  CHECK(tabOf(u, r.vca) == 3u);
  CHECK(doc::laneWidths(*u.ctx.doc()).of(r.toVca) == 16);

  // Lanes' "Mono" cell: 8 mono lanes, one step; the tab stays.
  u.d.click(u.at(r.fan, smallKind(false)));
  settle(u);
  CHECK(r.all(8, false));
  CHECK(u.history() == h0 + 3);
  CHECK(tabOf(u, r.vca) == 3u);
  CHECK_FALSE(edgeOf(u, r.toVca).lanesStereo);
  u.d.move(u.at(r.fan, smallChip(1)));
  u.d.step();
  CHECK(std::string(u.view().canvas().info().title) == "Lanes: 8");
  // 16 mono lanes, lane 13's page; Merge's "Stereo": 8 stereo lanes (16 channels), the page of a lane that is gone back
  // to All; one step, and undo restores the 16 mono lanes.
  pickLanes(u, r.fan, smallChip(1), 16);
  REQUIRE(r.all(16, false));
  u.d.click(tabAt(u, r.vca, 12));
  settle(u);
  REQUIRE(tabOf(u, r.vca) == 12u);
  h0 = u.history();
  u.d.click(u.at(r.merge, smallKind(true)));
  settle(u);
  CHECK(r.all(8, true));
  CHECK(u.history() == h0 + 1);
  CHECK(u.node(r.vca).maskLanes == 8);
  CHECK_FALSE(hasTab(u, r.vca, 8));
  CHECK_FALSE(u.ctx.laneTab().has_value());
  REQUIRE(u.ctx.undo());
  settle(u);
  CHECK(r.all(16, false));
  CHECK(u.node(r.vca).maskLanes == 16);
}

TEST_CASE("stereo lanes: tab k edits lane k — its offset, and both of its channels in the lowered patch; a double-click "
          "switches the lane off; a spread ticks N lanes — real dispatch") {
  Rig r;
  Ui& u = r.u;
  pickLanes(u, r.fan, smallChip(1), 4);
  u.d.click(u.at(r.matrix, matrixKind(true)));
  settle(u);
  REQUIRE(r.all(4, true));
  REQUIRE(u.node(r.vca).maskLanes == 4);
  REQUIRE(u.ctx.store().dispatch(doc::ops::setDeviceParam(*u.ctx.doc(), r.value, std::string(doc::kValueParam), 0.5)->command).ok());
  settle(u);
  const size_t packs0 = packsOf(lowered(u), 8).size();

  // Lane 3's page; a drag on the dial: lane 3's offset (one undo step), All and the other lanes untouched.
  u.d.click(tabAt(u, r.vca, 2));
  settle(u);
  REQUIRE(tabOf(u, r.vca) == 2u);
  size_t h0 = u.history();
  u.d.drag(r.knob(), {r.knob().x, r.knob().y - 60.0f}, 8);
  settle(u);
  CHECK(u.history() == h0 + 1);
  const doc::Device& v = dev(u, r.value);
  REQUIRE(v.param(doc::laneParamName(doc::kValueParam, 2)) != nullptr);
  CHECK(v.param(doc::laneParamName(doc::kValueParam, 2))->value > 0.01);
  CHECK(doc::laneOffsetMask(v) == 0b0100u);
  CHECK(v.param(doc::kValueParam)->value == 0.5);
  CHECK(u.node(r.vca).laneOffsets == 0b0100u);
  // Lowered (no audio): one lane param, lane 2's; the control's channel values are a pack of 8 (2 · N) whose inputs 4 and 5
  // — lane 2's left and right (doc::LaneShape::of) — are one signal, another than every other lane's.
  {
    const doc::LoweredProject low = lowered(u);
    CHECK(low.deviceErrors.empty());
    CHECK(laneParams(low) == std::set<std::string>{"l2"});
    const auto packs = packsOf(low, 8);
    REQUIRE(packs.size() == packs0 + 1);
    const doc::LaneShape shape = u.ctx.laneShapeOn(r.vca);
    REQUIRE(shape == doc::LaneShape{4, true});
    bool found = false;
    for (const auto& in : packs) {
      bool pairs = true, others = true;
      for (uint32_t lane = 0; lane < shape.lanes; ++lane) {
        const doc::LaneChannels ch = shape.of(lane);
        pairs = pairs && in[ch.first] == in[ch.first + 1];
        if (lane != 2) others = others && in[ch.first] != in[shape.of(2).first];
      }
      found = found || (pairs && others);
    }
    CHECK(found);
  }
  // The panel target of the lane's page: lane 2, drawn by channel 4 (a response display's channel).
  {
    const std::unique_ptr<panel::PanelTarget> t = panel::makeDocPanelTarget(u.ctx, r.vca, {});
    CHECK(t->laneShown() == 2u);
    CHECK(t->laneChannelShown() == 4u);
  }

  // A double-click on lane 2's tab: lane 2 off — bit 1 of the mask (the lane, not a channel); again: on.
  h0 = u.history();
  u.d.doubleClick(tabAt(u, r.vca, 1));
  settle(u);
  CHECK(doc::laneMaskOff(dev(u, r.vca)) == 0b0010u);
  CHECK(u.node(r.vca).lanesOff == 0b0010u);
  CHECK(u.history() == h0 + 1);
  CHECK(lowered(u).deviceErrors.empty());
  u.d.doubleClick(tabAt(u, r.vca, 1));
  settle(u);
  CHECK(doc::laneMaskOff(dev(u, r.vca)) == 0u);

  // A spread on the control: 4 ticks on its knob — one per lane — on the master page (the document op; the ticks are
  // what every value element draws).
  u.d.press("Escape");
  settle(u);
  REQUIRE_FALSE(u.ctx.laneTab().has_value());
  doc::ops::LaneSpreadChange c;
  c.lo = -0.2;
  c.hi = 0.2;
  REQUIRE(u.ctx.store().dispatch(doc::ops::setLaneSpread(*u.ctx.doc(), r.value, c)->command).ok());
  settle(u);
  {
    const std::unique_ptr<panel::PanelTarget> t = panel::makeDocPanelTarget(u.ctx, r.vca, {});
    CHECK_FALSE(t->laneChannelShown().has_value());
    panel::PanelTarget::LaneTick ticks[16];
    CHECK(t->laneTicks(doc::controlBinding(r.value, std::string(doc::kValueParam)), ticks, 16) == 4);
  }
}

TEST_CASE("stereo lanes: the response of a module with an offset on lane 1 differs on channels 2 and 3 — the pair a lane "
          "page's display draws — and nowhere else") {
  Rig r;
  Ui& u = r.u;
  REQUIRE(u.ctx.store().dispatch(doc::ops::setLaneCount(*u.ctx.doc(), u.ctx.store().ids(), r.fan, 4)->command).ok());
  REQUIRE(u.ctx.store().dispatch(doc::ops::setLaneStereo(*u.ctx.doc(), u.ctx.store().ids(), r.fan, true)->command).ok());
  REQUIRE(u.ctx.store().dispatch(doc::ops::setDeviceParam(*u.ctx.doc(), r.value, std::string(doc::kValueParam), 0.5)->command).ok());
  REQUIRE(u.ctx.store().dispatch(doc::ops::setLaneParam(*u.ctx.doc(), r.value, 1, 0.9)->command).ok());
  settle(u);
  REQUIRE(r.all(4, true));
  const double hz[] = {1000.0};
  const GroupResponses::Curve* c = u.ctx.groupResponses().curve(r.vca, hz, 77);
  REQUIRE(c != nullptr);
  REQUIRE(c->kind != graph::ResponseKind::Unavailable);
  REQUIRE(c->in == 8);
  REQUIRE(c->out == 8);
  const double all = std::abs(c->at(0, 0, 0)), lane1 = std::abs(c->at(0, 2, 2));
  CHECK(lane1 > all * 1.05);
  CHECK(std::abs(c->at(0, 3, 3)) == doctest::Approx(lane1));
  for (const uint16_t ch : {uint16_t{1}, uint16_t{4}, uint16_t{5}, uint16_t{6}, uint16_t{7}}) CHECK(std::abs(c->at(0, ch, ch)) == doctest::Approx(all));
  // Lane 1's page (a real click on its tab): the display's channel is 2 — lane 1's left —, not channel 1 (lane 0's
  // right, which plays All).
  u.d.click(tabAt(u, r.vca, 1));
  settle(u);
  const std::unique_ptr<panel::PanelTarget> t = panel::makeDocPanelTarget(u.ctx, r.vca, {});
  CHECK(t->laneShown() == 1u);
  CHECK(t->laneChannelShown() == 2u);
}

TEST_CASE("stereo lanes: the block menu's Stereo Lanes on a Pack (no cells on its face) switches its cable; a stereo source "
          "cabled into a stereo Pack jack ends on that lane's group, both channels read — real dispatch") {
  Ui u;
  const doc::DeviceId src = u.place(u.spot(0, 0), "vca", "VCA");
  const doc::DeviceId pack = u.place(u.spot(1, 0), "lane_pack", "Pack");
  const doc::DeviceId merge = u.place(u.spot(2, 0), "merge", "Merge");
  const doc::DeviceId tap = u.place(u.spot(1, 1), "delay tap", "Delay Tap");
  {  // the track's audio → the VCA (a stereo signal)
    auto a = doc::ops::insertOnPath(*u.ctx.doc(), u.ctx.store().ids(), src, 0);
    REQUIRE(a.ok());
    REQUIRE(u.ctx.store().dispatch(a->command).ok());
    for (const doc::Wire& w : std::vector<doc::Wire>(doc::wiresOf(*u.ctx.doc()).begin(), doc::wiresOf(*u.ctx.doc()).end()))
      if (w.toMixer() && w.from == src) REQUIRE(u.ctx.store().dispatch(doc::RemoveWire{w.id}).ok());
  }
  const doc::WireId out = cable(u, pack, merge);
  settle(u);
  // Its menu: "Stereo Lanes", unchecked; a module without an N has none.
  {
    Menu* m = blockMenu(u, tap);
    CHECK(itemOf(*m, "Stereo Lanes") == nullptr);
    u.d.press("Escape");
    u.d.step();
  }
  size_t h0 = u.history();
  {
    Menu* m = blockMenu(u, pack);
    REQUIRE(itemOf(*m, "Stereo Lanes") != nullptr);
    CHECK_FALSE(itemOf(*m, "Stereo Lanes")->checked);
    choose(u, *m, "Stereo Lanes");
    settle(u);
  }
  CHECK(u.history() == h0 + 1);
  CHECK(stereoOf(u, pack));
  CHECK(stereoOf(u, merge));  // the whole cable
  CHECK(countOf(u, pack) == 8);
  CHECK(doc::laneWidths(*u.ctx.doc()).shapeOf(out) == doc::LaneShape{8, true});
  CHECK(edgeOf(u, out).lanesStereo);
  {
    Menu* m = blockMenu(u, merge);
    REQUIRE(itemOf(*m, "Stereo Lanes") != nullptr);
    CHECK(itemOf(*m, "Stereo Lanes")->checked);
    u.d.press("Escape");
    u.d.step();
  }

  // The VCA's output dragged onto lane 2's jack of the Pack: a cable into that lane's group (its main input).
  const std::optional<doc::LaneModuleInfo> pi = doc::laneModuleInfo(*u.ctx.doc(), pack);
  REQUIRE(pi.has_value());
  REQUIRE(pi->stereo);
  REQUIRE(pi->roles.lane.size() == 8);
  const doc::DeviceId jack = pi->roles.lane[1];
  bool docked = false;
  const std::optional<Vec2> from = u.view().outputPoint(src, "y", &docked);
  REQUIRE(from);
  REQUIRE(u.view().canvas().pinAt(u.at(pack, laneJack(1))).valid());
  CHECK(u.view().canvas().pinAt(u.at(pack, laneJack(1))).input);
  h0 = u.history();
  u.d.drag(*from, u.at(pack, laneJack(1)), 8);
  settle(u);
  const doc::Wire* in = u.wireFromTo(src, jack);
  REQUIRE(in != nullptr);
  CHECK(u.history() == h0 + 1);
  CHECK((in->param.empty() || in->param == doc::kMainPort));
  const doc::WireId inId = in->id;
  // Both channels arrive: the lane's group reads its In by `channel` 0 and `channel` 1 (document), the cable is a plain
  // stereo cable into a stereo jack — bound nowhere, refused nowhere by the lowering.
  {
    std::set<uint32_t> read;
    const doc::Project& p = *u.ctx.doc();
    for (const doc::Wire& w : doc::wiresOf(p)) {
      if (w.from != jack || w.port != doc::kGroupInPort) continue;
      const doc::Device* d = doc::findDevice(p, w.to).device;
      REQUIRE(d != nullptr);
      if (doc::isAtomDevice(*d) && doc::atomDeviceName(*d) == "channel") {
        const doc::DeviceValue* ix = d->setting("index");
        read.insert(ix != nullptr ? static_cast<uint32_t>(ix->value) : 0u);
      }
    }
    CHECK(read == std::set<uint32_t>{0u, 1u});
    const doc::LaneWidths w = doc::laneWidths(p);
    CHECK(w.boundOf(jack) == 0);
    CHECK(w.boundOf(pack) == 0);
    CHECK(w.conflicts.empty());
    const doc::LoweredProject low = lowered(u);
    CHECK(low.deviceErrors.empty());
    bool seen = false;
    for (const doc::WireState& s : low.wires) {
      CHECK(s.status != doc::WireStatus::Refused);
      seen = seen || s.id == inId;
    }
    CHECK(seen);
  }
  // Back to Mono from the menu: the jack's cable is kept (made again on the mono jack's block), one step.
  h0 = u.history();
  {
    Menu* m = blockMenu(u, pack);
    choose(u, *m, "Stereo Lanes");
    settle(u);
  }
  CHECK(u.history() == h0 + 1);
  CHECK_FALSE(stereoOf(u, pack));
  CHECK_FALSE(stereoOf(u, merge));
  const std::optional<doc::LaneModuleInfo> mono = doc::laneModuleInfo(*u.ctx.doc(), pack);
  REQUIRE(mono.has_value());
  CHECK(u.wireFromTo(src, mono->roles.lane[1]) != nullptr);
}

namespace {
Image faceOf(doc::LaneModule kind, uint32_t lanes, bool stereo) {
  doc::IdSource local;
  doc::LaneModuleOptions o;
  o.lanes = lanes;
  o.stereo = stereo;
  return panelImage(doc::laneModuleBlocks(local, kind, o));
}
}  // namespace

TEST_CASE("render: lanes-face-lanes-stereo — the Lanes face on 4 stereo lanes: Stereo lit beside the name, the N chip") {
  checkImage("lanes-face-lanes-stereo", faceOf(doc::LaneModule::Lanes, 4, true));
}

TEST_CASE("render: stereo-lanes-rack — Lanes → Matrix → Merge on 4 stereo lanes: lane 2 off, lane 3's page, the routing view "
          "open (4 lanes), the cables' \"4 st\" badges") {
  Ui u;
  const doc::DeviceId fan = u.place(u.spot(0, 0), "lanes", "Lanes");
  // (two grid columns apart: cables long enough to carry their badges)
  const doc::DeviceId matrix = u.place(u.spot(2, 0), "matrix", "Matrix");
  const doc::DeviceId merge = u.place(u.spot(4, 0), "merge", "Merge");
  cable(u, fan, matrix);
  cable(u, matrix, merge);
  settle(u);
  REQUIRE(u.ctx.store().dispatch(doc::ops::setLaneCount(*u.ctx.doc(), u.ctx.store().ids(), matrix, 4)->command).ok());
  settle(u);
  u.d.click(u.at(matrix, matrixKind(true)));  // the Stereo cell
  settle(u);
  REQUIRE(stereoOf(u, fan));
  REQUIRE(stereoOf(u, merge));
  REQUIRE(u.node(matrix).maskLanes == 4);
  u.d.click(u.at(matrix, {144.0f, doc::kMatrixFaceH - 5.0f}));  // the routing chevron
  settle(u);
  REQUIRE(u.ctx.store().dispatch(doc::ops::setLaneMask(*u.ctx.doc(), matrix, 0b0010u)->command).ok());
  u.ctx.setLaneTab(ViewContext::LaneTab{matrix, 2});
  settle(u);
  {
    const Node& n = u.node(fan);
    circuit::CircuitCanvas::View v;
    v.zoom = 1.25;
    v.x = n.x - 60.0;
    v.y = n.y - 160.0;
    u.view().canvas().setView(v);
    u.d.tree().layoutNow();
    u.d.step();
  }
  u.d.move({5.0f, 5.0f});  // (off the blocks: no hover)
  u.d.step();
  const double t0 = u.d.now();
  while (u.d.now() - t0 < 5.0 && (u.view().canvas().cablesMoving() || u.d.tree().needsFrame())) u.d.advance(1.0 / 144.0);
  CHECK_FALSE(u.view().canvas().pageFlipping());
  REQUIRE(u.d.enableGpu().ok());
  u.d.advance(0.05);
  auto img = u.d.render();
  REQUIRE_MESSAGE(img.ok(), (img.ok() ? "" : img.error().message));
  checkImage("stereo-lanes-rack", *img);
}
