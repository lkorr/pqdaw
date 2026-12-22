// FD.3 (docs/plans/FD.md "FD.3"): the Spread module in the views.
//   - REAL DISPATCH in the shell's project patch view (window → overlay → widget): Tab on empty canvas, "spread", Enter
//     places it (one undo step, a closed group drawn as its panel: 8 lanes, Even); a drag of the Max handle and of the
//     Min handle along the line moves that control (one undo step each, the other untouched; the value follows during
//     the drag); a double-click on a handle resets it; a click on a shape cell runs ops::setSpread (one undo step; the
//     lit cell does nothing); Random shows the seed cell, a click on it is the next seed; a click on the N chip sets
//     the lane count; a cable dragged from the Spread's output onto the Time slider of a Delay Tap on a 4-lane cable
//     wires it and sets the Spread to 4 lanes in the same undo step.
//   - GOLDEN: spread-face (Random, seed 12, 8 lanes, Min 0.1, Max 0.8: the ticks between the handles, the readouts, the
//     shape cells with the seed).
#include <doctest/doctest.h>

#include "lanes_face_fixture.h"
#include "pq/document/edit_lanes.h"
#include "pq/document/modules_lanes.h"

using namespace pq;
using namespace pq::ui;
using namespace pq::views;
using namespace pq::views::project_patch;
using namespace lanes_face_fixture;

namespace {

// The face's geometry (modules.cpp spreadPanel; spread_element.cpp).
constexpr float kLineX0 = 8.0f + 5.0f, kLineLen = 152.0f - 10.0f, kLineY = 22.0f + 15.0f;
Vec2 handle(double position) { return {kLineX0 + kLineLen * static_cast<float>(position), kLineY}; }
Vec2 shapeCell(uint32_t k) {  // 0 … 2 the shapes, 3 the seed
  const float w = (152.0f - 6.0f) / 4.0f;
  return {8.0f + static_cast<float>(k) * (w + 2.0f) + 0.5f * w, 48.0f + 6.5f};
}
Vec2 chip(int part) { return pq::views::test::laneStepperPart(84.0f, 5.0f, 76.0f, part); }  // the N chip at (84, 5), 76 wide

doc::SpreadInfo info(const Ui& u, doc::DeviceId g) {
  const std::optional<doc::SpreadInfo> m = doc::spreadInfo(*u.ctx.doc(), g);
  REQUIRE(m.has_value());
  return *m;
}
double knob(const Ui& u, doc::DeviceId valueBlock) {
  const doc::Device* d = doc::findDevice(*u.ctx.doc(), valueBlock).device;
  REQUIRE(d != nullptr);
  const doc::DeviceValue* v = d->param(doc::kValueParam);
  REQUIRE(v != nullptr);
  return v->value;
}

}  // namespace

TEST_CASE("spread: Tab, the name, Enter places it; the Min / Max handles, the shape cells, the seed, the N chip and N on "
          "connect — real dispatch") {
  Ui u;
  const doc::DeviceId sp = u.place(u.spot(0, 0), "spread", "Spread");
  const doc::SpreadInfo s0 = info(u, sp);
  CHECK(s0.lanes == doc::kDefaultLaneCount);
  CHECK(s0.shape == doc::SpreadShape::Even);
  CHECK_FALSE(u.view().groupOpen(sp));  // closed: drawn as its panel
  CHECK(u.node(sp).groupPanel);
  CHECK(circuit::recentNodes().front() == "module:spread");
  REQUIRE(knob(u, s0.roles.min) == 0.0);
  REQUIRE(knob(u, s0.roles.max) == 1.0);
  const float scale = u.node(sp).scale;
  REQUIRE(scale > 0.0f);

  // The Max handle dragged 60 panel units left: 60 / 142 of the travel, one undo step; Min untouched.
  size_t h0 = u.history();
  {
    const Vec2 from = u.at(sp, handle(1.0)), to = u.at(sp, {handle(1.0).x - 60.0f, kLineY + 3.0f});
    u.d.move(from);
    REQUIRE(u.d.down(from));
    u.d.move({(from.x + to.x) * 0.5f, to.y});
    u.d.step();
    CHECK(knob(u, s0.roles.max) == doctest::Approx(1.0 - 30.0 / 142.0).epsilon(0.02));  // live, mid-drag
    u.d.move(to);
    u.d.up(to);
    u.d.step();
  }
  CHECK(knob(u, s0.roles.max) == doctest::Approx(1.0 - 60.0 / 142.0).epsilon(0.02));
  CHECK(knob(u, s0.roles.min) == 0.0);
  CHECK(u.history() == h0 + 1);
  const double maxNow = knob(u, s0.roles.max);
  // The Min handle 30 units right.
  h0 = u.history();
  u.d.drag(u.at(sp, handle(0.0)), u.at(sp, {handle(0.0).x + 30.0f, kLineY}), 6);
  u.d.step();
  CHECK(knob(u, s0.roles.min) == doctest::Approx(30.0 / 142.0).epsilon(0.02));
  CHECK(knob(u, s0.roles.max) == maxNow);
  CHECK(u.history() == h0 + 1);
  // Undo, undo: both back; redo both.
  REQUIRE(u.ctx.undo());
  REQUIRE(u.ctx.undo());
  u.d.step();
  CHECK(knob(u, s0.roles.min) == 0.0);
  CHECK(knob(u, s0.roles.max) == 1.0);
  REQUIRE(u.ctx.redo());
  REQUIRE(u.ctx.redo());
  u.d.step();
  // A double-click on the Min handle: its default.
  const double minNow = knob(u, s0.roles.min);
  REQUIRE(minNow > 0.1);
  u.d.doubleClick(u.at(sp, handle(minNow)));
  u.d.step();
  CHECK(knob(u, s0.roles.min) == 0.0);
  CHECK(knob(u, s0.roles.max) == maxNow);

  // The shape cells: Scatter — one undo step, the inside rebuilt; the lit cell does nothing; undo restores Even.
  h0 = u.history();
  u.d.click(u.at(sp, shapeCell(2)));
  u.d.step();
  CHECK(info(u, sp).shape == doc::SpreadShape::Scatter);
  CHECK(u.history() == h0 + 1);
  u.d.click(u.at(sp, shapeCell(2)));
  u.d.step();
  CHECK(u.history() == h0 + 1);
  u.d.click(u.at(sp, shapeCell(3)));  // (no seed cell unless Random)
  u.d.step();
  CHECK(u.history() == h0 + 1);
  REQUIRE(u.ctx.undo());
  u.d.step();
  CHECK(info(u, sp).shape == doc::SpreadShape::Even);
  // Random, then the seed cell: the next seed.
  u.d.click(u.at(sp, shapeCell(1)));
  u.d.step();
  CHECK(info(u, sp).shape == doc::SpreadShape::Random);
  const uint32_t seed = info(u, sp).seed;
  h0 = u.history();
  u.d.click(u.at(sp, shapeCell(3)));
  u.d.step();
  CHECK(info(u, sp).seed == doc::spreadNextSeed(seed));
  CHECK(info(u, sp).shape == doc::SpreadShape::Random);
  CHECK(u.history() == h0 + 1);
  // Min, Max and their knobs were kept through the rebuilds.
  CHECK(info(u, sp).roles.min == s0.roles.min);
  CHECK(info(u, sp).roles.max == s0.roles.max);
  CHECK(knob(u, s0.roles.max) == maxNow);

  // The N chip: + — 9 lanes; then 16 from its list.
  h0 = u.history();
  u.d.click(u.at(sp, chip(2)));
  u.d.step();
  CHECK(info(u, sp).lanes == 9);
  CHECK(u.history() == h0 + 1);
  h0 = u.history();
  u.d.click(u.at(sp, chip(1)));
  pq::views::test::clickMenuItem(u.d, u.shell->overlay(), "16 lanes");
  u.d.step();
  CHECK(info(u, sp).lanes == 16);
  CHECK(u.history() == h0 + 1);

  // N on connect: Lanes (4) → Delay Tap; the Spread's output dragged onto the Tap's Time slider.
  const doc::DeviceId fan = u.place(u.spot(0, 1), "lanes", "Lanes");
  const doc::DeviceId tap = u.place(u.spot(1, 1), "delay tap", "Delay Tap");
  {
    doc::DocumentStore& st = u.ctx.store();
    auto n4 = doc::ops::setLaneCount(*st.current(), st.ids(), fan, 4);
    REQUIRE(n4.ok());
    REQUIRE(st.dispatch(n4->command).ok());
    doc::Wire w;
    w.id = st.ids().wire();
    w.from = fan;
    w.to = tap;
    REQUIRE(st.dispatch(doc::AddWire{w}).ok());
  }
  u.view().sync();
  u.d.tree().layoutNow();
  u.d.step();
  const doc::DeviceId time = test_blocks::member(*u.ctx.doc(), tap, "Time");
  REQUIRE(time.valid());
  bool docked = false;
  const std::optional<Vec2> from = u.view().outputPoint(sp, "y", &docked);
  REQUIRE(from);
  h0 = u.history();
  u.d.drag(*from, u.at(tap, {84.0f, 30.0f}), 10);
  u.d.step();
  const doc::Wire* cable = u.wireFromTo(sp, time);
  REQUIRE(cable != nullptr);
  CHECK(u.history() == h0 + 1);
  CHECK(info(u, sp).lanes == 4);
  u.view().sync();
  u.d.step();
  CHECK(doc::laneWidths(*u.ctx.doc()).of(cable->id) == 4);
  REQUIRE(u.ctx.undo());  // one step: the cable and the lane count
  u.d.step();
  CHECK(u.wireFromTo(sp, time) == nullptr);
  CHECK(info(u, sp).lanes == 16);
}

TEST_CASE("render: the Spread's face matches its golden") {
  doc::IdSource local;
  doc::SpreadOptions o;
  o.shape = doc::SpreadShape::Random;
  o.seed = 12;
  o.min = 0.1;
  o.max = 0.8;
  checkImage("spread-face", panelImage(doc::spreadBlocks(local, o)));
}
