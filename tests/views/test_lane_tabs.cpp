// FD.10 (docs/plans/FD.md "FD.10"; project_patch_view.h "LANE DOTS"; ViewContext::laneTab): LANE TABS by real window
// events (the test driver's pointer and key events through the tree to the project patch canvas), at three zoom levels:
//   - a click on a dot selects that lane's tab (view state: no undo step), a click on it again, Esc, or a press on empty
//     canvas goes back to All; a click on another dot moves the tab
//   - a double-click switches the lane on / off (one undo step each) and leaves the tab as it was before it
//   - with a lane selected a drag on the VCA's dial edits only that lane (an override: one undo step; All and the other
//     lanes unchanged; the face shows the lane); back on All the face shows All again
//   - the dot's menu: Reset Lane, Copy Lane to All, Reset All Lanes (one undo step each; disabled without overrides)
//   - every host's panel target (makeDocPanelTarget: the Device view, panel windows, faces) shows the selected lane of
//     the module or of a module holding the panel's group, and resets that lane's override
//   - golden lane-tabs-dots: the three states at a glance (off, selected, has overrides)
#include <doctest/doctest.h>

#include "lanes_face_fixture.h"
#include "pq/document/commands.h"
#include "pq/document/lanes.h"
#include "pq/ui/overlay.h"
#include "pq/views/panel/group_panel_face.h"

using namespace lanes_face_fixture;

namespace {

void settle(Ui& u) {
  u.d.step();
  u.view().sync();
  u.d.tree().layoutNow();
  u.d.step();
}
void cable(Ui& u, doc::DeviceId from, doc::DeviceId to) {
  doc::Wire w;
  w.id = u.ctx.store().ids().wire();
  w.from = from;
  w.to = to;
  REQUIRE(u.ctx.store().dispatch(doc::AddWire{w}).ok());
}
Vec2 dot(const Ui& u, doc::DeviceId g, uint32_t lane) {
  Rect r{};
  REQUIRE(u.view().canvas().laneDotRect(u.pp().nodeOf(g), lane, r));
  return {(r.x0 + r.x1) * 0.5f, (r.y0 + r.y1) * 0.5f};
}
uint32_t offOf(const Ui& u, doc::DeviceId g) { return doc::laneMaskOff(*doc::findDevice(*u.ctx.doc(), g).device); }
std::optional<uint32_t> tabOf(const Ui& u, doc::DeviceId g) {
  const std::optional<ViewContext::LaneTab> t = u.ctx.laneTab();
  if (!t || t->module != g) return std::nullopt;
  return t->lane;
}
const doc::DeviceValue* laneOf(const Ui& u, doc::DeviceId block, uint32_t lane) {
  return doc::findDevice(*u.ctx.doc(), block).device->param(doc::laneParamName(doc::kValueParam, lane));
}
double allOf(const Ui& u, doc::DeviceId block) {
  const doc::DeviceValue* v = doc::findDevice(*u.ctx.doc(), block).device->param(doc::kValueParam);
  return v != nullptr ? v->value : -1.0;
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

// Lanes → VCA → Merge, free blocks a cable's length apart, cabled; the VCA's value block.
struct Rig {
  Ui u;
  doc::DeviceId fan, vca, merge, value;
  Rig() {
    fan = u.place(u.spot(0, 0), "lanes", "Lanes");
    vca = u.place(u.spot(1, 0), "vca", "VCA");
    merge = u.place(u.spot(2, 0), "merge", "Merge");
    cable(u, fan, vca);
    cable(u, vca, merge);
    settle(u);
    value = test_blocks::member(*u.ctx.doc(), vca, doc::kVcaValueName);
    REQUIRE(value.valid());
  }
  void zoom(double z) {
    const Node& n = u.node(vca);
    circuit::CircuitCanvas::View v;
    v.zoom = z;
    v.x = n.x - 80.0 / z;
    v.y = n.y - 200.0 / z;
    u.view().canvas().setView(v);
    settle(u);
  }
  // The dial's knob on the canvas face (rich_elements.cpp Dial: centre (60, 61) of the 120-unit panel).
  Vec2 knob() const { return u.at(vca, {85.0f, 61.0f}); }
  Vec2 knobBy(float dy) const {
    const Vec2 k = knob();
    return {k.x, k.y + dy};
  }
  Vec2 empty() const {  // 40 px under the block's bottom-left corner (on screen at every zoom here)
    const Node& n = u.node(vca);
    const Vec2 c = u.view().canvas().toDevice({n.x, n.y + n.h});
    return {c.x + 10.0f, c.y + 40.0f};
  }
};

}  // namespace

TEST_CASE("lane tabs: click selects a lane, again / Esc / empty canvas is All, double-click is on / off, a drag edits only the lane, the menu — three zooms; real dispatch") {
  Rig r;
  Ui& u = r.u;
  REQUIRE(u.node(r.vca).maskLanes == 8);
  for (const double zoom : {0.75, 1.0, 3.0}) {
    CAPTURE(zoom);
    r.zoom(zoom);
    REQUIRE(u.node(r.vca).maskLanes == 8);
    // All half way (the drags below have room both ways).
    REQUIRE(u.ctx.store().dispatch(doc::ops::setDeviceParam(*u.ctx.doc(), r.value, std::string(doc::kValueParam), 0.5)->command).ok());
    settle(u);
    // A click selects lane 4's tab: view state, no undo step, the mask untouched.
    size_t h0 = u.history();
    u.d.click(dot(u, r.vca, 3));
    settle(u);
    CHECK(tabOf(u, r.vca) == 3u);
    CHECK(u.history() == h0);
    CHECK(offOf(u, r.vca) == 0);
    // Again: All.
    u.d.click(dot(u, r.vca, 3));
    settle(u);
    CHECK_FALSE(u.ctx.laneTab().has_value());
    // Another dot moves it; Esc: All.
    u.d.click(dot(u, r.vca, 0));
    settle(u);
    CHECK(tabOf(u, r.vca) == 0u);
    u.d.click(dot(u, r.vca, 7));
    settle(u);
    CHECK(tabOf(u, r.vca) == 7u);
    u.d.press("Escape");
    settle(u);
    CHECK_FALSE(u.ctx.laneTab().has_value());
    // A press on empty canvas: All.
    u.d.click(dot(u, r.vca, 5));
    settle(u);
    CHECK(tabOf(u, r.vca) == 5u);
    u.d.click(r.empty());
    settle(u);
    CHECK_FALSE(u.ctx.laneTab().has_value());

    // A double-click: lane 3 off (one undo step), the tab as before (none); again: on.
    h0 = u.history();
    u.d.doubleClick(dot(u, r.vca, 2));
    settle(u);
    CHECK(offOf(u, r.vca) == 0b100u);
    CHECK(u.node(r.vca).lanesOff == 0b100u);
    CHECK(u.history() == h0 + 1);
    CHECK_FALSE(u.ctx.laneTab().has_value());
    // With lane 6 selected, a double-click on lane 3 switches it on and keeps lane 6's tab.
    u.d.click(dot(u, r.vca, 5));
    settle(u);
    u.d.doubleClick(dot(u, r.vca, 2));
    settle(u);
    CHECK(offOf(u, r.vca) == 0);
    CHECK(u.history() == h0 + 2);
    CHECK(tabOf(u, r.vca) == 5u);
    // A double-click on the selected dot itself: on / off, and still selected.
    u.d.doubleClick(dot(u, r.vca, 5));
    settle(u);
    CHECK(offOf(u, r.vca) == 0b100000u);
    CHECK(tabOf(u, r.vca) == 5u);
    REQUIRE(u.ctx.undo());
    settle(u);
    CHECK(offOf(u, r.vca) == 0);

    // A drag on the dial with lane 6 selected: lane 6's override (one undo step), All untouched.
    const double all = allOf(u, r.value);
    h0 = u.history();
    u.d.drag(r.knob(), r.knobBy(-60.0f), 8);
    settle(u);
    CHECK(u.history() == h0 + 1);
    REQUIRE(laneOf(u, r.value, 5) != nullptr);
    const double lane6 = laneOf(u, r.value, 5)->value;
    CHECK(lane6 > all + 0.01);
    CHECK(allOf(u, r.value) == all);
    CHECK(doc::laneOverrideMask(*doc::findDevice(*u.ctx.doc(), r.value).device) == 0b100000u);
    CHECK(u.node(r.vca).laneOverrides == 0b100000u);  // the dot's mark
    // A second drag moves the same override (one more step); the face shows the lane.
    u.d.drag(r.knob(), r.knobBy(20.0f), 6);
    settle(u);
    CHECK(u.history() == h0 + 2);
    CHECK(laneOf(u, r.value, 5)->value < lane6);
    CHECK(allOf(u, r.value) == all);
    {
      const std::unique_ptr<panel::PanelTarget> t = panel::makeDocPanelTarget(u.ctx, r.vca, {});
      CHECK(t->laneShown() == 5u);
      CHECK(t->position(doc::controlBinding(r.value, std::string(doc::kValueParam))) == laneOf(u, r.value, 5)->value);
    }
    // Back on All (Esc): a drag edits All; lane 6 keeps its override.
    u.d.press("Escape");
    settle(u);
    const double kept = laneOf(u, r.value, 5)->value;
    u.d.drag(r.knob(), r.knobBy(-30.0f), 6);
    settle(u);
    CHECK(allOf(u, r.value) != all);
    CHECK(laneOf(u, r.value, 5)->value == kept);
    {
      const std::unique_ptr<panel::PanelTarget> t = panel::makeDocPanelTarget(u.ctx, r.vca, {});
      CHECK_FALSE(t->laneShown().has_value());
      CHECK(t->position(doc::controlBinding(r.value, std::string(doc::kValueParam))) == allOf(u, r.value));
    }

    // The menu (a right-click on a dot): lane 2 gets an override too, then Reset Lane on lane 6, Copy Lane to All
    // from lane 2, Reset All Lanes — one undo step each.
    REQUIRE(u.ctx.store().dispatch(doc::ops::setLaneParam(*u.ctx.doc(), r.value, 1, 0.9)->command).ok());
    settle(u);
    CHECK(u.node(r.vca).laneOverrides == 0b100010u);
    h0 = u.history();
    u.d.click(dot(u, r.vca, 5), mod::kNone, PointerButton::Right);
    u.d.step();
    Menu* m = openMenu(u);
    REQUIRE(m != nullptr);
    REQUIRE(itemOf(*m, "Reset Lane") != nullptr);
    CHECK(itemOf(*m, "Reset Lane")->enabled);
    CHECK(itemOf(*m, "Copy Lane to All")->enabled);
    CHECK(itemOf(*m, "Reset All Lanes")->enabled);
    choose(u, *m, "Reset Lane");
    settle(u);
    CHECK(u.history() == h0 + 1);
    CHECK(laneOf(u, r.value, 5) == nullptr);
    CHECK(laneOf(u, r.value, 1) != nullptr);
    // Lane 6 has none now: its Reset Lane is off, the others on.
    u.d.click(dot(u, r.vca, 5), mod::kNone, PointerButton::Right);
    u.d.step();
    m = openMenu(u);
    REQUIRE(m != nullptr);
    CHECK_FALSE(itemOf(*m, "Reset Lane")->enabled);
    choose(u, *m, "Copy Lane to All");  // lane 6 follows All: every lane is All, the overrides go
    settle(u);
    CHECK(u.history() == h0 + 2);
    CHECK(doc::laneOverrideMask(*doc::findDevice(*u.ctx.doc(), r.value).device) == 0);
    REQUIRE(u.ctx.undo());
    settle(u);
    u.d.click(dot(u, r.vca, 1), mod::kNone, PointerButton::Right);
    u.d.step();
    m = openMenu(u);
    REQUIRE(m != nullptr);
    choose(u, *m, "Copy Lane to All");  // lane 2's 0.9 is All now
    settle(u);
    CHECK(allOf(u, r.value) == 0.9);
    CHECK(doc::laneOverrideMask(*doc::findDevice(*u.ctx.doc(), r.value).device) == 0);
    REQUIRE(u.ctx.undo());
    settle(u);
    u.d.click(dot(u, r.vca, 1), mod::kNone, PointerButton::Right);
    u.d.step();
    m = openMenu(u);
    REQUIRE(m != nullptr);
    choose(u, *m, "Reset All Lanes");
    settle(u);
    CHECK(doc::laneOverrideMask(*doc::findDevice(*u.ctx.doc(), r.value).device) == 0);
    CHECK(u.node(r.vca).laneOverrides == 0);
    u.d.click(dot(u, r.vca, 1), mod::kNone, PointerButton::Right);
    u.d.step();
    m = openMenu(u);
    REQUIRE(m != nullptr);
    CHECK_FALSE(itemOf(*m, "Copy Lane to All")->enabled);
    CHECK_FALSE(itemOf(*m, "Reset All Lanes")->enabled);
    u.d.press("Escape");
    settle(u);
    u.ctx.setLaneTab(std::nullopt);
  }
}

TEST_CASE("lane tabs: every host's panel target follows the module's lane — a value block inside it, a reset of the lane, a deleted module") {
  Rig r;
  Ui& u = r.u;
  const doc::Binding knob = doc::controlBinding(r.value, std::string(doc::kValueParam));
  const std::unique_ptr<panel::PanelTarget> group = panel::makeDocPanelTarget(u.ctx, r.vca, {});
  const std::unique_ptr<panel::PanelTarget> block = panel::makeDocPanelTarget(u.ctx, r.value, {});  // a value block's own knob
  REQUIRE(u.ctx.store().dispatch(doc::ops::setLaneParam(*u.ctx.doc(), r.value, 4, 0.2)->command).ok());
  const double all = allOf(u, r.value);
  CHECK(group->position(knob) == all);
  const uint64_t rev = group->revision();
  u.ctx.setLaneTab(ViewContext::LaneTab{r.vca, 4});
  CHECK(group->revision() != rev);  // the faces repaint
  CHECK(group->laneShown() == 4u);
  CHECK(block->laneShown() == 4u);  // the knob inside the module
  CHECK(group->position(knob) == 0.2);
  CHECK(block->position(knob) == 0.2);
  // A lane without an override shows All.
  u.ctx.setLaneTab(ViewContext::LaneTab{r.vca, 2});
  CHECK(group->position(knob) == all);
  // Another module's tab: not this one's.
  u.ctx.setLaneTab(ViewContext::LaneTab{r.fan, 4});
  CHECK_FALSE(group->laneShown().has_value());
  CHECK(group->position(knob) == all);
  // An edit through the target on lane 5 makes lane 5's override; its reset removes it (one step each).
  u.ctx.setLaneTab(ViewContext::LaneTab{r.vca, 4});
  const size_t h0 = u.history();
  group->setOnce(knob, 0.35, "Knob");
  CHECK(u.history() == h0 + 1);
  CHECK(laneOf(u, r.value, 4)->value == 0.35);
  CHECK(allOf(u, r.value) == all);
  group->reset(knob);
  CHECK(u.history() == h0 + 2);
  CHECK(laneOf(u, r.value, 4) == nullptr);
  CHECK(allOf(u, r.value) == all);
  // The module deleted: the tab goes with it.
  REQUIRE(u.ctx.store().dispatch(doc::RemoveDevice{r.vca}).ok());
  CHECK_FALSE(u.ctx.laneTab().has_value());
}

TEST_CASE("render: lane-tabs-dots — a VCA on 8 lanes: lane 2 off, lanes 2, 4 and 6 with their own values, lane 6 selected") {
  Rig r;
  Ui& u = r.u;
  REQUIRE(u.ctx.store().dispatch(doc::ops::setLaneMask(*u.ctx.doc(), r.vca, 0b10u)->command).ok());
  for (const uint32_t lane : {1u, 3u, 5u})
    REQUIRE(u.ctx.store().dispatch(doc::ops::setLaneParam(*u.ctx.doc(), r.value, lane, 0.25 + 0.1 * lane)->command).ok());
  u.ctx.setLaneTab(ViewContext::LaneTab{r.vca, 5});
  settle(u);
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
  CHECK(u.node(r.vca).laneOverrides == 0b101010u);
  const double t0 = u.d.now();
  while (u.d.now() - t0 < 5.0 && (u.view().canvas().cablesMoving() || u.d.tree().needsFrame())) u.d.advance(1.0 / 144.0);
  REQUIRE(u.d.enableGpu().ok());
  u.d.advance(0.05);
  auto img = u.d.render();
  REQUIRE_MESSAGE(img.ok(), (img.ok() ? "" : img.error().message));
  checkImage("lane-tabs-dots", *img);
}
