// FD.5 (docs/plans/FD.md "FD.5"; project_patch_view.h "LANE DOTS"): the lane dots of a module on a lane cable, driven by
// real window events (the test driver's pointer events through the tree to the project patch canvas):
//   - a module on a lane cable shows one dot per lane (Node::maskLanes); a module on a stereo cable, and the lane
//     modules whose input or output is stereo, show none
//   - a click on a dot switches that lane off / on: one undo step, the document's mask (doc::laneMaskOff)
//   - a press-drag paints the pressed dot's new state over the dots it crosses: ONE undo step
//   - Ctrl+click solos a lane (again: every lane); a double-click turns every lane on (the setting is gone)
//   - the dots stay on the opened module; a 16-lane cable has two rows
//   - golden lane-mask-dots: Lanes → Delay Tap (lanes 5, 6 and 8 off) → Merge
#include <doctest/doctest.h>

#include "lanes_face_fixture.h"
#include "pq/document/commands.h"

using namespace lanes_face_fixture;

namespace {

Vec2 dot(const Ui& u, doc::DeviceId g, uint32_t lane) {
  Rect r{};
  REQUIRE(u.view().canvas().laneDotRect(u.pp().nodeOf(g), lane, r));
  return {(r.x0 + r.x1) * 0.5f - 1.0f, (r.y0 + r.y1) * 0.5f - 1.0f};
}
uint32_t offOf(const Ui& u, doc::DeviceId g) { return doc::laneMaskOff(*doc::findDevice(*u.ctx.doc(), g).device); }

// Lanes → Delay Tap → Merge, free blocks a cable's length apart, cabled.
struct Rig {
  Ui u;
  doc::DeviceId fan, tap, merge;
  Rig() {
    fan = u.place(u.spot(0, 0), "lanes", "Lanes");
    tap = u.place(u.spot(1, 0), "delay tap", "Delay Tap");
    merge = u.place(u.spot(2, 0), "merge", "Merge");
    cable(fan, tap);
    cable(tap, merge);
    settle();
  }
  void cable(doc::DeviceId from, doc::DeviceId to) {
    doc::Wire w;
    w.id = u.ctx.store().ids().wire();
    w.from = from;
    w.to = to;
    REQUIRE(u.ctx.store().dispatch(doc::AddWire{w}).ok());
  }
  void settle() {
    u.d.step();
    u.view().sync();
    u.d.tree().layoutNow();
    u.d.step();
  }
};

}  // namespace

TEST_CASE("lane mask: the dots of a module on a lane cable — click, drag-paint, Ctrl+click solo, double-click reset; real dispatch") {
  Rig r;
  Ui& u = r.u;
  // Who has dots.
  CHECK(u.node(r.tap).maskLanes == 8);
  CHECK(u.node(r.tap).lanesOff == 0);
  CHECK(u.node(r.fan).maskLanes == 0);    // stereo in
  CHECK(u.node(r.merge).maskLanes == 0);  // stereo out
  Rect none{};
  CHECK_FALSE(u.view().canvas().laneDotRect(u.pp().nodeOf(r.fan), 0, none));
  CHECK_FALSE(u.view().canvas().laneDotRect(u.pp().nodeOf(r.tap), 8, none));
  // The strip is over the block's top-left corner, outside it: the block's rect is what it was without lanes.
  {
    const Node& n = u.node(r.tap);
    const Vec2 topLeft = u.view().canvas().toDevice({n.x, n.y});
    for (uint32_t i = 0; i < 8; ++i) {
      Rect c{};
      REQUIRE(u.view().canvas().laneDotRect(u.pp().nodeOf(r.tap), i, c));
      CHECK(c.y1 <= topLeft.y);
      CHECK(c.x0 >= topLeft.x);
      const ProjectCanvas::LaneDotHit h = u.view().canvas().laneDotAt({(c.x0 + c.x1) * 0.5f, (c.y0 + c.y1) * 0.5f});
      CHECK(h.node == u.pp().nodeOf(r.tap));
      CHECK(h.lane == i);
    }
  }

  // A click: lane 3 off; again: on (no setting left).
  size_t h0 = u.history();
  u.d.click(dot(u, r.tap, 2));
  r.settle();
  CHECK(offOf(u, r.tap) == 0b100u);
  CHECK(u.node(r.tap).lanesOff == 0b100u);
  CHECK(u.history() == h0 + 1);
  CHECK(u.view().canvas().drag() == ProjectCanvas::Drag::None);
  u.d.click(dot(u, r.tap, 2));
  r.settle();
  CHECK(offOf(u, r.tap) == 0);
  CHECK(doc::findDevice(*u.ctx.doc(), r.tap).device->setting(doc::kLaneMaskSetting) == nullptr);
  CHECK(u.history() == h0 + 2);

  // A press-drag from lane 2 to lane 6 paints them off: one undo step.
  h0 = u.history();
  u.d.drag(dot(u, r.tap, 1), dot(u, r.tap, 5), 16);
  r.settle();
  CHECK(offOf(u, r.tap) == 0b111110u);
  CHECK(u.history() == h0 + 1);
  // From an off dot the drag paints on: lanes 4, 3, 2 back.
  u.d.drag(dot(u, r.tap, 3), dot(u, r.tap, 1), 12);
  r.settle();
  CHECK(offOf(u, r.tap) == 0b110000u);
  CHECK(u.history() == h0 + 2);
  REQUIRE(u.ctx.undo());
  r.settle();
  CHECK(offOf(u, r.tap) == 0b111110u);
  CHECK(u.node(r.tap).lanesOff == 0b111110u);
  REQUIRE(u.ctx.undo());
  r.settle();
  CHECK(offOf(u, r.tap) == 0);
  CHECK(u.history() == h0);

  // Ctrl+click: only lane 7; on it again: every lane.
  u.d.click(dot(u, r.tap, 6), mod::kCtrl);
  r.settle();
  CHECK(offOf(u, r.tap) == (0xFFu & ~0b1000000u));
  CHECK(u.history() == h0 + 1);
  u.d.click(dot(u, r.tap, 6), mod::kCtrl);
  r.settle();
  CHECK(offOf(u, r.tap) == 0);
  CHECK(u.history() == h0 + 2);

  // A double-click turns every lane on.
  u.d.drag(dot(u, r.tap, 0), dot(u, r.tap, 3), 12);
  r.settle();
  CHECK(offOf(u, r.tap) == 0b1111u);
  u.d.doubleClick(dot(u, r.tap, 6));
  r.settle();
  CHECK(offOf(u, r.tap) == 0);
  CHECK(u.view().canvas().drag() == ProjectCanvas::Drag::None);

  // The opened module keeps its dots, and they work.
  u.view().setGroupOpen(r.tap, true);
  r.settle();
  CHECK(u.node(r.tap).groupOpen);
  CHECK(u.node(r.tap).maskLanes == 8);
  h0 = u.history();
  u.d.click(dot(u, r.tap, 4));
  r.settle();
  CHECK(offOf(u, r.tap) == 0b10000u);
  CHECK(u.history() == h0 + 1);
  u.view().setGroupOpen(r.tap, false);
  r.settle();

  // 16 lanes: two rows of eight; the mask keeps its lanes, the new ones are on.
  const uint32_t before = offOf(u, r.tap);
  REQUIRE(u.ctx.store().dispatch(doc::ops::setLaneCount(*u.ctx.doc(), u.ctx.store().ids(), r.fan, 16)->command).ok());
  REQUIRE(u.ctx.store().dispatch(doc::ops::setLaneCount(*u.ctx.doc(), u.ctx.store().ids(), r.merge, 16)->command).ok());
  r.settle();
  CHECK(u.node(r.tap).maskLanes == 16);
  CHECK(u.node(r.tap).lanesOff == before);
  Rect first{}, ninth{};
  REQUIRE(u.view().canvas().laneDotRect(u.pp().nodeOf(r.tap), 0, first));
  REQUIRE(u.view().canvas().laneDotRect(u.pp().nodeOf(r.tap), 8, ninth));
  CHECK(ninth.x0 == first.x0);
  CHECK(ninth.y1 <= first.y0);
  u.d.click(dot(u, r.tap, 12));
  r.settle();
  CHECK(offOf(u, r.tap) == (before | (1u << 12)));
}

TEST_CASE("render: lane-mask-dots — a Delay Tap on an 8-lane cable with lanes 5, 6 and 8 off") {
  Rig r;
  Ui& u = r.u;
  REQUIRE(u.ctx.store().dispatch(doc::ops::setLaneMask(*u.ctx.doc(), r.tap, 0b10110000u)->command).ok());
  r.settle();
  {
    const Node& n = u.node(r.fan);
    circuit::CircuitCanvas::View v;
    v.zoom = 1.25;
    v.x = n.x - 60.0;
    v.y = n.y - 160.0;
    u.view().canvas().setView(v);
    u.d.tree().layoutNow();
    u.d.step();
  }
  CHECK(u.node(r.tap).lanesOff == 0b10110000u);
  const double t0 = u.d.now();
  while (u.d.now() - t0 < 5.0 && (u.view().canvas().cablesMoving() || u.d.tree().needsFrame())) u.d.advance(1.0 / 144.0);
  REQUIRE(u.d.enableGpu().ok());
  u.d.advance(0.05);
  auto img = u.d.render();
  REQUIRE_MESSAGE(img.ok(), (img.ok() ? "" : img.error().message));
  checkImage("lane-mask-dots", *img);
}
