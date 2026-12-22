// FD.2 (docs/plans/FD.md "FD.2"): the lane modules in the views.
//   - REAL DISPATCH in the shell's project patch view (window → overlay → widget): Tab on empty canvas, the name typed,
//     Enter places Lanes, Merge, Unpack and Pack (each one undo step, a closed group drawn as its panel, 8 lanes); a click
//     on a cell of the N chip runs ops::setLaneCount (one undo step; undo restores N; Unpack's face grows a row of jacks
//     at 16); a cable dragged from an Unpack lane jack onto a Pack lane jack wires those two lanes; a cable dragged from
//     Lanes' output onto Merge's input is a LANE CABLE: its edge and its scene wire carry the lane count (the canvas
//     draws the ribbon and the badge from it), the lane wire between the jacks does not.
//   - GOLDENS: lanes-face-lanes / -merge / -unpack / -pack (8 lanes) and lanes-face-unpack16, and lanes-cable (the patch
//     view: Lanes → Delay Tap → Merge → VCA as free blocks, the lane cables as ribbons with their "8", the merged cable
//     plain).
#include <doctest/doctest.h>

#include "lanes_face_fixture.h"
#include "pq/document/modules_lanes.h"

using namespace pq;
using namespace pq::ui;
using namespace pq::views;
using namespace pq::views::project_patch;
using namespace lanes_face_fixture;

namespace {

// The faces' geometry (modules.cpp laneModulePanel).
constexpr float kPitch = 17.0f, kRow = 24.0f;
Vec2 laneJack(uint32_t i) { return {8.0f + kPitch * (static_cast<float>(i % 8) + 0.5f), 36.0f + kRow * static_cast<float>(i / 8)}; }
Vec2 smallChip(int part) { return pq::views::test::laneStepperPart(10.0f, 25.0f, 100.0f, part); }  // Lanes, Merge: − 0, the count 1, + 2
Vec2 unpackChip(int part) { return pq::views::test::laneStepperPart(152.0f - 8.0f - 76.0f, 5.0f, 76.0f, part); }

// One lane module's face alone.
Image faceImage(doc::LaneModule kind, uint32_t lanes) {
  doc::IdSource local;
  doc::LaneModuleOptions o;
  o.lanes = lanes;
  return panelImage(doc::laneModuleBlocks(local, kind, o));
}

doc::LaneModuleInfo info(const Ui& u, doc::DeviceId g) {
  const std::optional<doc::LaneModuleInfo> m = doc::laneModuleInfo(*u.ctx.doc(), g);
  REQUIRE(m.has_value());
  return *m;
}

}  // namespace

TEST_CASE("lanes: Tab, the name, Enter places Lanes / Merge / Unpack / Pack; the N chip, the jacks and a lane cable — "
          "real dispatch") {
  Ui u;
  const doc::DeviceId fan = u.place(u.spot(0, 0), "lanes", "Lanes");
  const doc::DeviceId merge = u.place(u.spot(1, 0), "merge", "Merge");
  const doc::DeviceId unpack = u.place(u.spot(0, 1), "unpack", "Unpack");
  const doc::DeviceId pack = u.place(u.spot(1, 1), "lane_pack", "Pack");
  const std::pair<doc::DeviceId, doc::LaneModule> placed[] = {
      {fan, doc::LaneModule::Lanes}, {merge, doc::LaneModule::Merge}, {unpack, doc::LaneModule::Unpack}, {pack, doc::LaneModule::Pack}};
  for (const auto& [g, kind] : placed) {
    CAPTURE(doc::laneModuleName(kind));
    const doc::LaneModuleInfo li = info(u, g);
    CHECK(li.kind == kind);
    CHECK(li.lanes == doc::kDefaultLaneCount);
    CHECK_FALSE(u.view().groupOpen(g));  // closed: drawn as its panel
    CHECK(u.node(g).groupPanel);
  }
  CHECK(circuit::recentNodes().front() == "module:lane_pack");

  // The N chip: − — one undo step, 7 lanes, the inside rebuilt; undo restores 8. The count lists every N; the N it has
  // does nothing.
  size_t h0 = u.history();
  u.d.click(u.at(fan, smallChip(0)));
  u.d.step();
  CHECK(info(u, fan).lanes == 7);
  CHECK(u.history() == h0 + 1);
  REQUIRE(u.ctx.undo());
  u.d.step();
  CHECK(info(u, fan).lanes == 8);
  u.d.click(u.at(fan, smallChip(1)));
  pq::views::test::clickMenuItem(u.d, u.shell->overlay(), "4 lanes");
  u.d.step();
  CHECK(info(u, fan).lanes == 4);
  CHECK(u.history() == h0 + 1);
  CHECK(info(u, fan).roles.inner.size() == 2 + 2);  // L, R and two packs
  u.d.click(u.at(fan, smallChip(1)));
  pq::views::test::clickMenuItem(u.d, u.shell->overlay(), "4 lanes");
  u.d.step();
  CHECK(u.history() == h0 + 1);
  REQUIRE(u.ctx.undo());
  u.d.step();
  CHECK(info(u, fan).lanes == 8);
  // Both ends: 1 lane, where − does nothing, and 16, where + does nothing.
  for (const uint32_t end : {1u, 16u}) {
    CAPTURE(end);
    u.d.click(u.at(fan, smallChip(1)));
    pq::views::test::clickMenuItem(u.d, u.shell->overlay(), end == 1 ? "1 lane" : "16 lanes");
    u.d.step();
    CHECK(info(u, fan).lanes == end);
    u.d.click(u.at(fan, smallChip(end == 1 ? 0 : 2)));
    u.d.step();
    CHECK(info(u, fan).lanes == end);
    CHECK(u.history() == h0 + 1);
    REQUIRE(u.ctx.undo());
    u.d.step();
  }
  // Unpack to 16: a second row of jacks, the face a row taller.
  const float tall = u.node(unpack).h;
  h0 = u.history();
  u.d.click(u.at(unpack, unpackChip(1)));
  pq::views::test::clickMenuItem(u.d, u.shell->overlay(), "16 lanes");
  u.d.step();
  u.view().sync();
  u.d.step();
  CHECK(info(u, unpack).lanes == 16);
  CHECK(info(u, unpack).roles.lane.size() == 16);
  CHECK(u.history() == h0 + 1);
  CHECK(u.node(unpack).h > tall + 20.0f * u.node(unpack).scale);
  {
    const Node& n = u.node(unpack);
    uint32_t jacks = 0;
    for (const Port& p : n.outputs) jacks += p.jack ? 1u : 0u;
    CHECK(jacks == 16);
  }

  // A cable from Unpack's lane 4 jack onto Pack's lane 1 jack: those two lane blocks wired, one undo step.
  const doc::LaneModuleInfo ui = info(u, unpack), pi = info(u, pack);
  h0 = u.history();
  REQUIRE(u.view().canvas().pinAt(u.at(unpack, laneJack(3))).valid());
  CHECK_FALSE(u.view().canvas().pinAt(u.at(unpack, laneJack(3))).input);
  REQUIRE(u.view().canvas().pinAt(u.at(pack, laneJack(0))).valid());
  CHECK(u.view().canvas().pinAt(u.at(pack, laneJack(0))).input);
  u.d.drag(u.at(unpack, laneJack(3)), u.at(pack, laneJack(0)), 8);
  u.d.step();
  const doc::Wire* lane = u.wireFromTo(ui.roles.lane[3], pi.roles.lane[0]);
  REQUIRE(lane != nullptr);
  CHECK(u.history() == h0 + 1);
  const doc::WireId laneWire = lane->id;

  // A cable from Lanes' output onto Merge's input: a lane cable of 8.
  bool docked = false;
  const std::optional<Vec2> from = u.view().outputPoint(fan, "y", &docked);
  REQUIRE(from);
  REQUIRE(docked);
  const Node& mn = u.node(merge);
  REQUIRE(mn.mainIn >= 0);
  const Vec2 to = u.view().canvas().toDevice(u.view().canvas().portWorld(u.pp().nodeOf(merge), static_cast<uint32_t>(mn.mainIn), true));
  h0 = u.history();
  u.d.drag(*from, to, 8);
  u.d.step();
  const doc::Wire* cable = u.wireFromTo(fan, merge);
  REQUIRE(cable != nullptr);
  CHECK(u.history() == h0 + 1);
  u.view().sync();
  u.d.step();
  CHECK(doc::laneWidths(*u.ctx.doc()).of(cable->id) == 8);
  CHECK(u.edgeLanes(cable->id) == 8);
  CHECK(u.sceneLanes(cable->id) == 8);
  CHECK(u.edgeLanes(laneWire) == 0);  // one lane: an ordinary cable
  CHECK(u.sceneLanes(laneWire) == 0);
  // Lanes stepped to 9: the cable follows.
  u.d.click(u.at(fan, smallChip(2)));
  u.d.step();
  u.view().sync();
  u.d.step();
  CHECK(u.edgeLanes(cable->id) == 9);
  CHECK(u.sceneLanes(cable->id) == 9);
}

TEST_CASE("render: the lane modules' faces match their goldens") {
  checkImage("lanes-face-lanes", faceImage(doc::LaneModule::Lanes, 8));
  checkImage("lanes-face-merge", faceImage(doc::LaneModule::Merge, 8));
  checkImage("lanes-face-unpack", faceImage(doc::LaneModule::Unpack, 8));
  checkImage("lanes-face-pack", faceImage(doc::LaneModule::Pack, 8));
  checkImage("lanes-face-unpack16", faceImage(doc::LaneModule::Unpack, 16));
}

TEST_CASE("render: lanes-cable — lane cables are ribbons with their lane count, the merged cable is plain") {
  Ui u;
  // Free blocks a cable's length apart (placed as the node menu places them), cabled Lanes → Delay Tap → Merge → VCA.
  const doc::DeviceId fan = u.place(u.spot(0, 0), "lanes", "Lanes");
  const doc::DeviceId tap = u.place(u.spot(1, 0), "delay tap", "Delay Tap");
  const doc::DeviceId merge = u.place(u.spot(2, 0), "merge", "Merge");
  const doc::DeviceId vca = u.place(u.spot(3, 0), "vca", "VCA");
  auto cable = [&](doc::DeviceId from, doc::DeviceId to) {
    doc::Wire w;
    w.id = u.ctx.store().ids().wire();
    w.from = from;
    w.to = to;
    REQUIRE(u.ctx.store().dispatch(doc::AddWire{w}).ok());
    return w.id;
  };
  const doc::WireId a = cable(fan, tap), b = cable(tap, merge), c = cable(merge, vca);
  u.view().sync();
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
  CHECK(u.edgeLanes(a) == 8);
  CHECK(u.edgeLanes(b) == 8);
  CHECK(u.edgeLanes(c) == 0);  // merged: an ordinary cable
  const double t0 = u.d.now();
  while (u.d.now() - t0 < 5.0 && (u.view().canvas().cablesMoving() || u.d.tree().needsFrame())) u.d.advance(1.0 / 144.0);
  REQUIRE(u.d.enableGpu().ok());
  u.d.advance(0.05);
  auto img = u.d.render();
  REQUIRE_MESSAGE(img.ok(), (img.ok() ? "" : img.error().message));
  checkImage("lanes-cable", *img);
}
