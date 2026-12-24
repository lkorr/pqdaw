// FD.10 / FD.11 (docs/plans/FD.md "FD.11"; project_patch_view.h "LANE TABS"; ViewContext::laneTab): LANE TABS by real
// window events (the test driver's pointer and key events through the tree to the project patch canvas), at three zoom
// levels:
//   - a click on a lane tab shows that lane's page (view state: no undo step; again: it stays), the All tab, Esc or a
//     press on empty canvas the master page; a click on another tab moves the page; a page flip animates only while
//     it runs
//   - a double-click switches the lane on / off (one undo step each) and leaves the tab as it was before it
//   - with a lane selected a drag on the VCA's dial edits only that lane (its offset from All: one undo step; All and
//     the other lanes unchanged; the face shows the lane); on All a drag edits All and every lane moves with it (the
//     offsets stay); the face shows All, the knob the lanes that differ as ticks (PanelTarget::laneTicks)
//   - the tab's menu: Reset Lane, Copy Lane to All, Reset All Lanes (one undo step each; disabled without offsets); the
//     All tab's: Reset All Lanes
//   - every host's panel target (makeDocPanelTarget: the Device view, panel windows, faces) shows the selected lane of
//     the module or of a module holding the panel's group, and resets that lane's offset
//   - goldens lane-tabs-lane (lane 6's page: lane 2 off, lanes 2, 4 and 6 with their own values) and lane-tabs-all (the
//     master page of the same module)
//   - FD.12 the SPREAD COLUMN: Spread toggles the tool (view state; Esc or Spread again: off), with it a drag on the dial
//     sets the range around All (up: wider, down: narrower; one undo step each; All untouched), Ctrl-drag moves only the
//     end nearest the pointer, Random / Scatter / Even set the last control's shape (one step), Re-roll (Random only)
//     the next seed, Clear the last control's spread, Shift-Clear every control's; the knob's ticks (every lane, an off
//     lane hollow, the lane page's own shown) and band (faint on a lane page); goldens lane-spread-all / -lane
//   - LV.1 lane values on every value control: a Delay Tap's tempo slider draws its lanes' ticks (8 for an Even spread on
//     8 lanes, none between them: two shots compared), the spread tool's drag along its groove sets lo / hi (Ctrl: one
//     end); on an EQ's strip slider and number box the same drag sets their range, three zooms; goldens
//     lane-values-delay / lane-values-slider
#include <doctest/doctest.h>

#include <cmath>
#include <numbers>

#include "lanes_face_fixture.h"
#include "pq/document/commands.h"
#include "pq/document/lanes.h"
#include "pq/ui/overlay.h"
#include "pq/views/device_chain/device_chain.h"
#include "pq/views/panel/group_panel_face.h"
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
void cable(Ui& u, doc::DeviceId from, doc::DeviceId to) {
  doc::Wire w;
  w.id = u.ctx.store().ids().wire();
  w.from = from;
  w.to = to;
  REQUIRE(u.ctx.store().dispatch(doc::AddWire{w}).ok());
}
Vec2 tabAt(const Ui& u, doc::DeviceId g, uint32_t lane) {
  Rect r{};
  REQUIRE(u.view().canvas().laneTabRect(u.pp().nodeOf(g), lane, r));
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
// FD.11: lane `lane`'s knob position (All + its offset, clamped).
double posOf(const Ui& u, doc::DeviceId block, uint32_t lane) {
  const doc::Device& d = *doc::findDevice(*u.ctx.doc(), block).device;
  return doc::lanePosition(d, lane, allOf(u, block), 8);
}
Vec2 allTab(const Ui& u, doc::DeviceId g) { return tabAt(u, g, ProjectCanvas::kAllTab); }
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

TEST_CASE("lane tabs: a click shows a lane's page, All / Esc / empty canvas the master page, double-click is on / off, a drag edits only the lane, on All every lane, the menu — three zooms; real dispatch") {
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
    // A click selects lane 4's tab: view state, no undo step, the mask untouched; the page flips in (frames only while
    // the flip runs).
    size_t h0 = u.history();
    u.d.click(tabAt(u, r.vca, 3));
    settle(u);
    CHECK(tabOf(u, r.vca) == 3u);
    CHECK(u.history() == h0);
    CHECK(offOf(u, r.vca) == 0);
    CHECK(u.view().canvas().pageFlipping());
    u.d.advance(0.25);
    u.d.step();
    CHECK_FALSE(u.view().canvas().pageFlipping());
    // Again: the page stays. The All tab: the master page.
    u.d.click(tabAt(u, r.vca, 3));
    settle(u);
    CHECK(tabOf(u, r.vca) == 3u);
    u.d.click(allTab(u, r.vca));
    settle(u);
    CHECK_FALSE(u.ctx.laneTab().has_value());
    // A double-click on All: still the master page, no mask change.
    u.d.doubleClick(allTab(u, r.vca));
    settle(u);
    CHECK_FALSE(u.ctx.laneTab().has_value());
    CHECK(offOf(u, r.vca) == 0);
    CHECK(u.history() == h0);
    // Another tab moves it; Esc: All.
    u.d.click(tabAt(u, r.vca, 0));
    settle(u);
    CHECK(tabOf(u, r.vca) == 0u);
    u.d.click(tabAt(u, r.vca, 7));
    settle(u);
    CHECK(tabOf(u, r.vca) == 7u);
    u.d.press("Escape");
    settle(u);
    CHECK_FALSE(u.ctx.laneTab().has_value());
    // A press on empty canvas: All.
    u.d.click(tabAt(u, r.vca, 5));
    settle(u);
    CHECK(tabOf(u, r.vca) == 5u);
    u.d.click(r.empty());
    settle(u);
    CHECK_FALSE(u.ctx.laneTab().has_value());

    // A double-click: lane 3 off (one undo step), the tab as before (none); again: on.
    h0 = u.history();
    u.d.doubleClick(tabAt(u, r.vca, 2));
    settle(u);
    CHECK(offOf(u, r.vca) == 0b100u);
    CHECK(u.node(r.vca).lanesOff == 0b100u);
    CHECK(u.history() == h0 + 1);
    CHECK_FALSE(u.ctx.laneTab().has_value());
    // With lane 6 selected, a double-click on lane 3 switches it on and keeps lane 6's tab.
    u.d.click(tabAt(u, r.vca, 5));
    settle(u);
    u.d.doubleClick(tabAt(u, r.vca, 2));
    settle(u);
    CHECK(offOf(u, r.vca) == 0);
    CHECK(u.history() == h0 + 2);
    CHECK(tabOf(u, r.vca) == 5u);
    // A double-click on the selected tab itself: on / off, and still selected.
    u.d.doubleClick(tabAt(u, r.vca, 5));
    settle(u);
    CHECK(offOf(u, r.vca) == 0b100000u);
    CHECK(tabOf(u, r.vca) == 5u);
    REQUIRE(u.ctx.undo());
    settle(u);
    CHECK(offOf(u, r.vca) == 0);

    // A drag on the dial with lane 6 selected: lane 6's offset from All (one undo step), All untouched.
    const double all = allOf(u, r.value);
    h0 = u.history();
    u.d.drag(r.knob(), r.knobBy(-60.0f), 8);
    settle(u);
    CHECK(u.history() == h0 + 1);
    REQUIRE(laneOf(u, r.value, 5) != nullptr);
    const double lane6 = posOf(u, r.value, 5);
    CHECK(lane6 > all + 0.01);
    CHECK(laneOf(u, r.value, 5)->value == doctest::Approx(lane6 - all));  // stored: the offset
    CHECK(allOf(u, r.value) == all);
    CHECK(doc::laneOffsetMask(*doc::findDevice(*u.ctx.doc(), r.value).device) == 0b100000u);
    CHECK(u.node(r.vca).laneOffsets == 0b100000u);  // the tab's mark
    // A second drag moves the same offset (one more step); the face shows the lane.
    u.d.drag(r.knob(), r.knobBy(20.0f), 6);
    settle(u);
    CHECK(u.history() == h0 + 2);
    CHECK(posOf(u, r.value, 5) < lane6);
    CHECK(allOf(u, r.value) == all);
    const doc::Binding knob = doc::controlBinding(r.value, std::string(doc::kValueParam));
    {
      const std::unique_ptr<panel::PanelTarget> t = panel::makeDocPanelTarget(u.ctx, r.vca, {});
      CHECK(t->laneShown() == 5u);
      CHECK(t->position(knob) == posOf(u, r.value, 5));
      panel::PanelTarget::LaneTick ticks[16];
      CHECK(t->laneTicks(knob, ticks, 16) == 0);  // (a lane's page: no ticks)
    }
    // Back on All (Esc): a drag edits All, and every lane moves with it — lane 6 keeps its offset, so its position
    // moves by as much as All's.
    u.d.press("Escape");
    settle(u);
    const double kept = laneOf(u, r.value, 5)->value;
    const double lane6Before = posOf(u, r.value, 5);
    u.d.drag(r.knob(), r.knobBy(-30.0f), 6);
    settle(u);
    const double moved = allOf(u, r.value) - all;
    CHECK(moved > 0.01);
    CHECK(laneOf(u, r.value, 5)->value == kept);
    CHECK(posOf(u, r.value, 5) == doctest::Approx(std::min(1.0, lane6Before + moved)));
    {
      const std::unique_ptr<panel::PanelTarget> t = panel::makeDocPanelTarget(u.ctx, r.vca, {});
      CHECK_FALSE(t->laneShown().has_value());
      CHECK(t->position(knob) == allOf(u, r.value));
      // The master page's knob: lane 6 as a tick where it is.
      panel::PanelTarget::LaneTick ticks[16];
      REQUIRE(t->laneTicks(knob, ticks, 16) == 1);
      CHECK(ticks[0].position == doctest::Approx(posOf(u, r.value, 5)));
    }

    // The menu (a right-click on a tab): lane 2 gets an offset too, then Reset Lane on lane 6, Copy Lane to All
    // from lane 2, Reset All Lanes — one undo step each.
    REQUIRE(u.ctx.store().dispatch(doc::ops::setLaneParam(*u.ctx.doc(), r.value, 1, 0.9)->command).ok());
    settle(u);
    CHECK(u.node(r.vca).laneOffsets == 0b100010u);
    h0 = u.history();
    u.d.click(tabAt(u, r.vca, 5), mod::kNone, PointerButton::Right);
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
    u.d.click(tabAt(u, r.vca, 5), mod::kNone, PointerButton::Right);
    u.d.step();
    m = openMenu(u);
    REQUIRE(m != nullptr);
    CHECK_FALSE(itemOf(*m, "Reset Lane")->enabled);
    choose(u, *m, "Copy Lane to All");  // lane 6 follows All: every lane is All, the overrides go
    settle(u);
    CHECK(u.history() == h0 + 2);
    CHECK(doc::laneOffsetMask(*doc::findDevice(*u.ctx.doc(), r.value).device) == 0);
    REQUIRE(u.ctx.undo());
    settle(u);
    u.d.click(tabAt(u, r.vca, 1), mod::kNone, PointerButton::Right);
    u.d.step();
    m = openMenu(u);
    REQUIRE(m != nullptr);
    choose(u, *m, "Copy Lane to All");  // lane 2's 0.9 is All now
    settle(u);
    CHECK(allOf(u, r.value) == doctest::Approx(0.9));
    CHECK(doc::laneOffsetMask(*doc::findDevice(*u.ctx.doc(), r.value).device) == 0);
    REQUIRE(u.ctx.undo());
    settle(u);
    u.d.click(tabAt(u, r.vca, 1), mod::kNone, PointerButton::Right);
    u.d.step();
    m = openMenu(u);
    REQUIRE(m != nullptr);
    choose(u, *m, "Reset All Lanes");
    settle(u);
    CHECK(doc::laneOffsetMask(*doc::findDevice(*u.ctx.doc(), r.value).device) == 0);
    CHECK(u.node(r.vca).laneOffsets == 0);
    u.d.click(tabAt(u, r.vca, 1), mod::kNone, PointerButton::Right);
    u.d.step();
    m = openMenu(u);
    REQUIRE(m != nullptr);
    CHECK_FALSE(itemOf(*m, "Copy Lane to All")->enabled);
    CHECK_FALSE(itemOf(*m, "Reset All Lanes")->enabled);
    u.d.press("Escape");
    settle(u);
    // The All tab's menu: Reset All Lanes only (one undo step).
    REQUIRE(u.ctx.store().dispatch(doc::ops::setLaneParam(*u.ctx.doc(), r.value, 6, 0.1)->command).ok());
    settle(u);
    h0 = u.history();
    u.d.click(allTab(u, r.vca), mod::kNone, PointerButton::Right);
    u.d.step();
    m = openMenu(u);
    REQUIRE(m != nullptr);
    CHECK(itemOf(*m, "Reset Lane") == nullptr);
    CHECK(itemOf(*m, "Copy Lane to All") == nullptr);
    REQUIRE(itemOf(*m, "Reset All Lanes") != nullptr);
    CHECK(itemOf(*m, "Reset All Lanes")->enabled);
    choose(u, *m, "Reset All Lanes");
    settle(u);
    CHECK(u.history() == h0 + 1);
    CHECK(u.node(r.vca).laneOffsets == 0);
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
  CHECK(laneOf(u, r.value, 4)->value == 0.2 - all);  // stored: the offset
  const uint64_t rev = group->revision();
  u.ctx.setLaneTab(ViewContext::LaneTab{r.vca, 4});
  CHECK(group->revision() != rev);  // the faces repaint
  CHECK(group->laneShown() == 4u);
  CHECK(block->laneShown() == 4u);  // the knob inside the module
  CHECK(group->position(knob) == doctest::Approx(0.2));
  CHECK(block->position(knob) == doctest::Approx(0.2));
  // A lane without an offset shows All.
  u.ctx.setLaneTab(ViewContext::LaneTab{r.vca, 2});
  CHECK(group->position(knob) == all);
  // Another module's tab: not this one's.
  u.ctx.setLaneTab(ViewContext::LaneTab{r.fan, 4});
  CHECK_FALSE(group->laneShown().has_value());
  CHECK(group->position(knob) == all);
  // An edit through the target on lane 5 makes lane 5's offset; its reset removes it (one step each).
  u.ctx.setLaneTab(ViewContext::LaneTab{r.vca, 4});
  const size_t h0 = u.history();
  group->setOnce(knob, 0.35, "Knob");
  CHECK(u.history() == h0 + 1);
  CHECK(posOf(u, r.value, 4) == doctest::Approx(0.35));
  CHECK(group->position(knob) == doctest::Approx(0.35));
  CHECK(allOf(u, r.value) == all);
  group->reset(knob);
  CHECK(u.history() == h0 + 2);
  CHECK(laneOf(u, r.value, 4) == nullptr);
  CHECK(allOf(u, r.value) == all);
  // The module deleted: the tab goes with it.
  REQUIRE(u.ctx.store().dispatch(doc::RemoveDevice{r.vca}).ok());
  CHECK_FALSE(u.ctx.laneTab().has_value());
}

namespace {
// A VCA on 8 lanes: lane 2 off, lanes 2, 4 and 6 with their own values; `tab`: the lane shown (none: the master page).
void renderTabs(std::optional<uint32_t> tab, const char* golden) {
  Rig r;
  Ui& u = r.u;
  REQUIRE(u.ctx.store().dispatch(doc::ops::setLaneMask(*u.ctx.doc(), r.vca, 0b10u)->command).ok());
  for (const uint32_t lane : {1u, 3u, 5u})
    REQUIRE(u.ctx.store().dispatch(doc::ops::setLaneParam(*u.ctx.doc(), r.value, lane, 0.25 + 0.1 * lane)->command).ok());
  u.ctx.setLaneTab(tab ? std::optional<ViewContext::LaneTab>(ViewContext::LaneTab{r.vca, *tab}) : std::nullopt);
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
  CHECK(u.node(r.vca).laneOffsets == 0b101010u);
  const double t0 = u.d.now();
  while (u.d.now() - t0 < 5.0 && (u.view().canvas().cablesMoving() || u.d.tree().needsFrame())) u.d.advance(1.0 / 144.0);
  CHECK_FALSE(u.view().canvas().pageFlipping());
  REQUIRE(u.d.enableGpu().ok());
  u.d.advance(0.05);
  auto img = u.d.render();
  REQUIRE_MESSAGE(img.ok(), (img.ok() ? "" : img.error().message));
  checkImage(golden, *img);
}
}  // namespace

TEST_CASE("render: lane-tabs-lane — a VCA on 8 lanes: lane 2 off, lanes 2, 4 and 6 with their own values, lane 6's page") {
  renderTabs(5u, "lane-tabs-lane");
}

TEST_CASE("render: lane-tabs-all — the same VCA on its master page (All): the knob shows the lanes that differ as ticks") {
  renderTabs(std::nullopt, "lane-tabs-all");
}

// ---- FD.12: the spread column and a spread knob (project_patch_view.h "SPREAD COLUMN"; ViewContext::laneSpreadTool) ---

namespace {
using SB = ProjectCanvas::SpreadButton;
// SW-A-06: the column shows for the module the pointer came onto (its page): the pointer goes there first, as a hand
// would on its way to the column.
void hover(Ui& u, doc::DeviceId g) {
  Rect page{};
  REQUIRE(u.view().canvas().lanePageRect(u.pp().nodeOf(g), page));
  u.d.move({(page.x0 + page.x1) * 0.5f, page.y1 - 4.0f});
  u.d.step();
}
bool hasCell(Ui& u, doc::DeviceId g, SB b) {
  hover(u, g);
  Rect r{};
  return u.view().canvas().spreadButtonRect(u.pp().nodeOf(g), b, r);
}
Vec2 cellAt(Ui& u, doc::DeviceId g, SB b) {
  hover(u, g);
  Rect r{};
  REQUIRE(u.view().canvas().spreadButtonRect(u.pp().nodeOf(g), b, r));
  return {(r.x0 + r.x1) * 0.5f, (r.y0 + r.y1) * 0.5f};
}
doc::LaneSpread spreadOf(const Ui& u, doc::DeviceId block) { return doc::laneSpread(*doc::findDevice(*u.ctx.doc(), block).device); }
bool toolOn(const Ui& u, doc::DeviceId g) { return u.ctx.spreadToolOn(g); }
// A point of the dial's track at knob position `p` (rich_elements.cpp Dial: centre (60, 61), position 0 at 6 o'clock,
// clockwise all the way round), radius 25 of the 120-unit panel (inside the knob).
Vec2 dialAt(const Rig& r, double p) {
  const float a = static_cast<float>((90.0 + 360.0 * p) * std::numbers::pi / 180.0);
  return r.u.at(r.vca, {60.0f + 25.0f * std::cos(a), 61.0f + 25.0f * std::sin(a)});
}
}  // namespace

TEST_CASE("spread column: Spread toggles the tool (Esc / again: off), a knob drag sets the range not the value, Ctrl-drag one end, the shapes, Re-roll, Clear — three zooms; real dispatch") {
  Rig r;
  Ui& u = r.u;
  REQUIRE(u.node(r.vca).maskLanes == 8);
  const doc::Binding knob = doc::controlBinding(r.value, std::string(doc::kValueParam));
  for (const double zoom : {0.75, 1.0, 3.0}) {
    CAPTURE(zoom);
    r.zoom(zoom);
    REQUIRE(u.ctx.store().dispatch(doc::ops::setDeviceParam(*u.ctx.doc(), r.value, std::string(doc::kValueParam), 0.5)->command).ok());
    settle(u);
    // The column: Spread, the three shapes, Clear; Re-roll only while the shape is Random. Never smaller than the tabs.
    for (const SB b : {SB::Tool, SB::Even, SB::Random, SB::Scatter, SB::Clear}) CHECK(hasCell(u, r.vca, b));
    CHECK_FALSE(hasCell(u, r.vca, SB::Reroll));
    {
      Rect cell{}, tab{};
      hover(u, r.vca);
      REQUIRE(u.view().canvas().spreadButtonRect(u.pp().nodeOf(r.vca), SB::Tool, cell));
      REQUIRE(u.view().canvas().laneTabRect(u.pp().nodeOf(r.vca), 0, tab));
      CHECK(cell.x1 - cell.x0 == doctest::Approx(tab.y1 - tab.y0));  // (BR.N: the tabs' height; their width fits the page)
      CHECK(cell.x1 - cell.x0 == doctest::Approx(std::round(22.0 * zoom)));  // FD.13: scales with the module
    }
    // Spread on: view state (no undo step); the panel target sees the tool.
    size_t h0 = u.history();
    u.d.click(cellAt(u, r.vca, SB::Tool));
    settle(u);
    CHECK(toolOn(u, r.vca));
    CHECK(u.history() == h0);
    {
      const std::unique_ptr<panel::PanelTarget> t = panel::makeDocPanelTarget(u.ctx, r.vca, {});
      CHECK(t->spreadTool(knob));
    }
    // A drag up on the dial: the range widens around All (one undo step); All is untouched.
    u.d.drag(r.knob(), r.knobBy(-40.0f), 8);
    settle(u);
    CHECK(u.history() == h0 + 1);
    doc::LaneSpread sp = spreadOf(u, r.value);
    REQUIRE(sp.on);
    CHECK(sp.hi > 0.02);
    CHECK(sp.lo == doctest::Approx(-sp.hi));
    CHECK(allOf(u, r.value) == 0.5);
    CHECK(u.ctx.laneSpreadTool()->last == r.value);
    // Every lane on the knob: 8 ticks from All + lo to All + hi (Even), the band between them.
    {
      const std::unique_ptr<panel::PanelTarget> t = panel::makeDocPanelTarget(u.ctx, r.vca, {});
      panel::PanelTarget::LaneTick ticks[16];
      REQUIRE(t->laneTicks(knob, ticks, 16) == 8);
      CHECK(ticks[0].position == doctest::Approx(0.5 + sp.lo));
      CHECK(ticks[7].position == doctest::Approx(0.5 + sp.hi));
      const std::optional<panel::PanelTarget::SpreadBand> band = t->spreadBand(knob);
      REQUIRE(band.has_value());
      CHECK(band->lo == doctest::Approx(0.5 + sp.lo));
      CHECK_FALSE(band->lanePage);
      CHECK(t->position(knob) == 0.5);  // the knob shows All
    }
    // A drag down: narrower (one more step).
    const double w = sp.hi;
    u.d.drag(r.knob(), r.knobBy(15.0f), 6);
    settle(u);
    CHECK(u.history() == h0 + 2);
    sp = spreadOf(u, r.value);
    CHECK(sp.hi < w);
    CHECK(sp.hi > 0.0);
    CHECK(sp.lo == doctest::Approx(-sp.hi));
    // Ctrl-drag from near the high end: only it moves; from near the low end: only that one.
    const double lo0 = sp.lo, hi0 = sp.hi;
    u.d.drag(dialAt(r, 0.5 + hi0 + 0.05), {dialAt(r, 0.5 + hi0 + 0.05).x, dialAt(r, 0.5 + hi0 + 0.05).y - 20.0f}, 6, mod::kCtrl);
    settle(u);
    CHECK(u.history() == h0 + 3);
    sp = spreadOf(u, r.value);
    CHECK(sp.lo == doctest::Approx(lo0));
    CHECK(sp.hi > hi0 + 0.01);
    const double hi1 = sp.hi;
    u.d.drag(dialAt(r, 0.5 + lo0 - 0.05), {dialAt(r, 0.5 + lo0 - 0.05).x, dialAt(r, 0.5 + lo0 - 0.05).y + 20.0f}, 6, mod::kCtrl);
    settle(u);
    CHECK(u.history() == h0 + 4);
    sp = spreadOf(u, r.value);
    CHECK(sp.hi == doctest::Approx(hi1));
    CHECK(sp.lo < lo0 - 0.01);
    CHECK(allOf(u, r.value) == 0.5);

    // The shapes: Random (one step: the last control's spread takes it), its Re-roll cell, a re-roll (the next seed:
    // one step), Scatter, Even.
    h0 = u.history();
    u.d.click(cellAt(u, r.vca, SB::Random));
    settle(u);
    CHECK(u.history() == h0 + 1);
    CHECK(spreadOf(u, r.value).shape == doc::SpreadShape::Random);
    CHECK(u.ctx.laneSpreadTool()->shape == doc::SpreadShape::Random);
    REQUIRE(hasCell(u, r.vca, SB::Reroll));
    const uint32_t seed = spreadOf(u, r.value).seed;
    u.d.click(cellAt(u, r.vca, SB::Reroll));
    settle(u);
    CHECK(u.history() == h0 + 2);
    CHECK(spreadOf(u, r.value).seed == doc::spreadNextSeed(seed));
    u.d.click(cellAt(u, r.vca, SB::Scatter));
    settle(u);
    CHECK(u.history() == h0 + 3);
    CHECK(spreadOf(u, r.value).shape == doc::SpreadShape::Scatter);
    CHECK_FALSE(hasCell(u, r.vca, SB::Reroll));
    u.d.click(cellAt(u, r.vca, SB::Even));
    settle(u);
    CHECK(u.history() == h0 + 4);
    CHECK(spreadOf(u, r.value).shape == doc::SpreadShape::Even);
    // Even again: nothing.
    u.d.click(cellAt(u, r.vca, SB::Even));
    settle(u);
    CHECK(u.history() == h0 + 4);

    // Esc leaves the tool (and nothing else): a drag on the dial edits All again.
    u.d.press("Escape");
    settle(u);
    CHECK_FALSE(toolOn(u, r.vca));
    const doc::LaneSpread kept = spreadOf(u, r.value);
    u.d.drag(r.knob(), r.knobBy(-20.0f), 6);
    settle(u);
    CHECK(allOf(u, r.value) > 0.5);
    CHECK(spreadOf(u, r.value).lo == kept.lo);
    CHECK(spreadOf(u, r.value).hi == kept.hi);
    // Spread twice: on, off.
    u.d.click(cellAt(u, r.vca, SB::Tool));
    settle(u);
    CHECK(toolOn(u, r.vca));
    u.d.click(cellAt(u, r.vca, SB::Tool));
    settle(u);
    CHECK_FALSE(toolOn(u, r.vca));

    // Clear: the last control's spread (one step); Shift-Clear: every control of the module.
    h0 = u.history();
    u.d.click(cellAt(u, r.vca, SB::Clear));
    settle(u);
    CHECK(u.history() == h0 + 1);
    CHECK_FALSE(spreadOf(u, r.value).on);
    REQUIRE(u.ctx.undo());
    settle(u);
    CHECK(spreadOf(u, r.value).on);
    u.d.click(cellAt(u, r.vca, SB::Clear), mod::kShift);
    settle(u);
    CHECK(u.history() == h0 + 1);
    CHECK_FALSE(spreadOf(u, r.value).on);
    // Nothing left: Clear does nothing.
    u.d.click(cellAt(u, r.vca, SB::Clear));
    settle(u);
    CHECK(u.history() == h0 + 1);
    u.ctx.setLaneSpreadTool(std::nullopt);
    settle(u);
  }
}

TEST_CASE("spread inverts (SL.4): a drag back through zero width and past it reverses the lanes (lo > hi, ticks reversed, one undo step); a Ctrl drag takes its end past the other — three zooms; real dispatch") {
  Rig r;
  Ui& u = r.u;
  const doc::Binding knob = doc::controlBinding(r.value, std::string(doc::kValueParam));
  auto ticksOf = [&](panel::PanelTarget::LaneTick (&out)[16]) {
    const std::unique_ptr<panel::PanelTarget> t = panel::makeDocPanelTarget(u.ctx, r.vca, {});
    return t->laneTicks(knob, out, 16);
  };
  for (const double zoom : {0.75, 1.0, 3.0}) {
    CAPTURE(zoom);
    r.zoom(zoom);
    REQUIRE(u.ctx.store().dispatch(doc::ops::setDeviceParam(*u.ctx.doc(), r.value, std::string(doc::kValueParam), 0.5)->command).ok());
    settle(u);
    if (!toolOn(u, r.vca)) u.d.click(cellAt(u, r.vca, SB::Tool));
    settle(u);
    REQUIRE(toolOn(u, r.vca));
    // Out: a normal range around All.
    const size_t h0 = u.history();
    u.d.drag(r.knob(), r.knobBy(-30.0f), 8);
    settle(u);
    REQUIRE(u.history() == h0 + 1);
    doc::LaneSpread sp = spreadOf(u, r.value);
    const double w = sp.hi;
    REQUIRE(w > 0.02);
    CHECK(sp.lo == doctest::Approx(-w));
    // Back in, through zero width, as far again past it (one drag): the ends cross — lo = +w, hi = −w — one step.
    u.d.drag(r.knob(), r.knobBy(60.0f), 12);
    settle(u);
    CHECK(u.history() == h0 + 2);
    sp = spreadOf(u, r.value);
    CHECK(sp.lo > sp.hi);
    CHECK(sp.lo == doctest::Approx(w).epsilon(0.05));
    CHECK(sp.hi == doctest::Approx(-w).epsilon(0.05));
    CHECK(allOf(u, r.value) == 0.5);
    // The lanes in reversed order: lane 0 at All + lo (the top), lane 7 at All + hi, descending; the band's ends so.
    {
      panel::PanelTarget::LaneTick ticks[16];
      REQUIRE(ticksOf(ticks) == 8);
      CHECK(ticks[0].position == doctest::Approx(0.5 + sp.lo));
      CHECK(ticks[7].position == doctest::Approx(0.5 + sp.hi));
      for (int i = 0; i < 7; ++i) CHECK(ticks[i].position > ticks[i + 1].position);
      const std::unique_ptr<panel::PanelTarget> t = panel::makeDocPanelTarget(u.ctx, r.vca, {});
      const std::optional<panel::PanelTarget::SpreadBand> band = t->spreadBand(knob);
      REQUIRE(band.has_value());
      CHECK(band->lo > band->hi);
      for (uint32_t i = 0; i < 8; ++i)
        CHECK(doc::lanePosition(*doc::findDevice(*u.ctx.doc(), r.value).device, i, 0.5, 8) == doctest::Approx(ticks[i].position));
    }
    // Undo: the range before the drag (one step).
    REQUIRE(u.ctx.undo());
    settle(u);
    sp = spreadOf(u, r.value);
    CHECK(sp.lo == doctest::Approx(-w));
    CHECK(sp.hi == doctest::Approx(w));
    // Ctrl from near the high end, down three times as far as it is wide: it passes the low end (lo stays): reversed.
    const Vec2 at = dialAt(r, 0.5 + w + 0.05);
    u.d.drag(at, {at.x, at.y + 90.0f}, 12, mod::kCtrl);
    settle(u);
    CHECK(u.history() == h0 + 2);
    sp = spreadOf(u, r.value);
    CHECK(sp.lo == doctest::Approx(-w));
    CHECK(sp.hi < sp.lo - 0.02);
    {
      panel::PanelTarget::LaneTick ticks[16];
      REQUIRE(ticksOf(ticks) == 8);
      CHECK(ticks[0].position > ticks[7].position);
    }
    // And the low end (now the upper one) down past the high one: in order again. All at 0.8 first (a param write, its
    // own step) so that the knob's usual press point (position 0.75) is nearest the low end at 0.8 + lo.
    REQUIRE(u.ctx.store().dispatch(doc::ops::setDeviceParam(*u.ctx.doc(), r.value, std::string(doc::kValueParam), 0.8)->command).ok());
    settle(u);
    REQUIRE(std::abs(0.75 - (0.8 + sp.lo)) < std::abs(0.75 - (0.8 + sp.hi)));
    const Vec2 lo = r.knob();
    const double hi1 = sp.hi;
    u.d.drag(lo, {lo.x, lo.y + 90.0f}, 12, mod::kCtrl);
    settle(u);
    CHECK(u.history() == h0 + 4);
    sp = spreadOf(u, r.value);
    CHECK(sp.hi == doctest::Approx(hi1));
    CHECK(sp.lo < sp.hi - 0.02);
    (void)u.ctx.store().dispatch(doc::ops::clearLaneSpread(*u.ctx.doc(), r.vca, r.value)->command);
    settle(u);
  }
  u.ctx.setLaneSpreadTool(std::nullopt);
  settle(u);
}

TEST_CASE("spread column (audit ux-5): Shift pressed or let go during a range drag moves no end; Ctrl on a range of no width keeps the end it chose — real dispatch") {
  Rig r;
  Ui& u = r.u;
  r.zoom(1.0);
  REQUIRE(u.ctx.store().dispatch(doc::ops::setDeviceParam(*u.ctx.doc(), r.value, std::string(doc::kValueParam), 0.5)->command).ok());
  settle(u);
  u.d.click(cellAt(u, r.vca, SB::Tool));
  settle(u);
  REQUIRE(toolOn(u, r.vca));
  const size_t h0 = u.history();
  u.d.move(r.knob());
  SUBCASE("both ends") {
    u.d.down(r.knob());
    u.d.move(r.knobBy(-20.0f));
    const doc::LaneSpread a = spreadOf(u, r.value);
    REQUIRE(a.hi > 0.02);
    u.d.move(r.knobBy(-20.0f), mod::kShift);  // the pointer rests
    CHECK(spreadOf(u, r.value).hi == doctest::Approx(a.hi).epsilon(1e-6));  // it went back by nine tenths
    CHECK(spreadOf(u, r.value).lo == doctest::Approx(a.lo).epsilon(1e-6));
    u.d.move(r.knobBy(-40.0f), mod::kShift);  // as far again: a tenth
    const doc::LaneSpread b = spreadOf(u, r.value);
    CHECK(b.hi == doctest::Approx(1.1 * a.hi).epsilon(1e-3));
    CHECK(b.lo == doctest::Approx(1.1 * a.lo).epsilon(1e-3));
    u.d.move(r.knobBy(-40.0f));
    CHECK(spreadOf(u, r.value).hi == doctest::Approx(b.hi).epsilon(1e-6));
    CHECK(spreadOf(u, r.value).lo == doctest::Approx(b.lo).epsilon(1e-6));
    u.d.up(r.knobBy(-40.0f));
    settle(u);
    CHECK(u.history() == h0 + 1);
  }
  SUBCASE("Ctrl, from no width") {
    REQUIRE_FALSE(spreadOf(u, r.value).on);
    u.d.down(r.knob(), PointerButton::Left, mod::kCtrl);
    u.d.move(r.knobBy(-20.0f), mod::kCtrl);  // up: the high end
    const double hi = spreadOf(u, r.value).hi;
    REQUIRE(hi > 0.02);
    CHECK(spreadOf(u, r.value).lo == 0.0);
    u.d.move(r.knobBy(-20.0f), mod::kCtrl | mod::kShift);
    CHECK(spreadOf(u, r.value).hi == doctest::Approx(hi).epsilon(1e-6));
    u.d.move(r.knobBy(0.0f), mod::kCtrl | mod::kShift);  // back down: still the high end
    CHECK(spreadOf(u, r.value).hi == doctest::Approx(0.9 * hi).epsilon(1e-3));
    CHECK(spreadOf(u, r.value).lo == 0.0);
    u.d.up(r.knobBy(0.0f), PointerButton::Left, mod::kCtrl | mod::kShift);
    settle(u);
    CHECK(u.history() == h0 + 1);
  }
  u.ctx.setLaneSpreadTool(std::nullopt);
  settle(u);
}

TEST_CASE("spread knob: on a lane page the band is faint and that lane's tick is the shown one; an off lane is a hollow tick; a page edit is the lane's offset on top of the spread") {
  Rig r;
  Ui& u = r.u;
  const doc::Binding knob = doc::controlBinding(r.value, std::string(doc::kValueParam));
  REQUIRE(u.ctx.store().dispatch(doc::ops::setDeviceParam(*u.ctx.doc(), r.value, std::string(doc::kValueParam), 0.5)->command).ok());
  doc::ops::LaneSpreadChange c;
  c.lo = -0.2;
  c.hi = 0.2;
  REQUIRE(u.ctx.store().dispatch(doc::ops::setLaneSpread(*u.ctx.doc(), r.value, c)->command).ok());
  REQUIRE(u.ctx.store().dispatch(doc::ops::setLaneMask(*u.ctx.doc(), r.vca, 0b100u)->command).ok());
  const std::unique_ptr<panel::PanelTarget> t = panel::makeDocPanelTarget(u.ctx, r.vca, {});
  panel::PanelTarget::LaneTick ticks[16];
  REQUIRE(t->laneTicks(knob, ticks, 16) == 8);
  CHECK(ticks[2].off);
  CHECK_FALSE(ticks[3].off);
  for (const auto& k : ticks) CHECK_FALSE(k.shown);
  u.ctx.setLaneTab(ViewContext::LaneTab{r.vca, 5});
  REQUIRE(t->laneTicks(knob, ticks, 16) == 8);
  CHECK(ticks[5].shown);
  CHECK_FALSE(ticks[4].shown);
  REQUIRE(t->spreadBand(knob).has_value());
  CHECK(t->spreadBand(knob)->lanePage);
  // The page shows lane 6's position (All + its spread share); an edit there is its offset on top.
  CHECK(t->position(knob) == doctest::Approx(0.5 - 0.2 + 0.4 * 5.0 / 7.0));
  t->setOnce(knob, 0.9, "Knob");
  CHECK(posOf(u, r.value, 5) == doctest::Approx(0.9));
  CHECK(laneOf(u, r.value, 5)->value == doctest::Approx(0.9 - 0.5 - (-0.2 + 0.4 * 5.0 / 7.0)));
  CHECK(posOf(u, r.value, 4) == doctest::Approx(0.5 - 0.2 + 0.4 * 4.0 / 7.0));
  // The spread tool is the module's: another module's tool is not this panel's.
  u.ctx.setLaneSpreadTool(ViewContext::LaneSpreadTool{r.fan, true, {}, doc::SpreadShape::Even, 1});
  CHECK_FALSE(t->spreadTool(knob));
  u.ctx.setLaneSpreadTool(ViewContext::LaneSpreadTool{r.vca, true, {}, doc::SpreadShape::Even, 1});
  CHECK(t->spreadTool(knob));
  // The module deleted: the tool goes with it.
  REQUIRE(u.ctx.store().dispatch(doc::RemoveDevice{r.vca}).ok());
  CHECK_FALSE(u.ctx.laneSpreadTool().has_value());
}

namespace {
// A VCA on 8 lanes with a Random spread on its dial (lane 3 off), the spread tool on; `tab`: the lane shown.
void renderSpread(std::optional<uint32_t> tab, const char* golden) {
  Rig r;
  Ui& u = r.u;
  REQUIRE(u.ctx.store().dispatch(doc::ops::setDeviceParam(*u.ctx.doc(), r.value, std::string(doc::kValueParam), 0.45)->command).ok());
  REQUIRE(u.ctx.store().dispatch(doc::ops::setLaneMask(*u.ctx.doc(), r.vca, 0b100u)->command).ok());
  doc::ops::LaneSpreadChange c;
  c.lo = -0.15;
  c.hi = 0.25;
  c.shape = doc::SpreadShape::Random;
  c.seed = 3;
  REQUIRE(u.ctx.store().dispatch(doc::ops::setLaneSpread(*u.ctx.doc(), r.value, c)->command).ok());
  u.ctx.setLaneSpreadTool(ViewContext::LaneSpreadTool{r.vca, true, r.value, doc::SpreadShape::Random, 3});
  u.ctx.setLaneTab(tab ? std::optional<ViewContext::LaneTab>(ViewContext::LaneTab{r.vca, *tab}) : std::nullopt);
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
  const double t0 = u.d.now();
  while (u.d.now() - t0 < 5.0 && (u.view().canvas().cablesMoving() || u.d.tree().needsFrame())) u.d.advance(1.0 / 144.0);
  REQUIRE(u.d.enableGpu().ok());
  u.d.advance(0.05);
  auto img = u.d.render();
  REQUIRE_MESSAGE(img.ok(), (img.ok() ? "" : img.error().message));
  checkImage(golden, *img);
}
}  // namespace

TEST_CASE("render: lane-spread-all — a VCA on 8 lanes with a Random spread (lane 3 off): the column (Spread lit, Random, Re-roll), the band and the lanes' ticks on All") {
  renderSpread(std::nullopt, "lane-spread-all");
}

TEST_CASE("render: lane-spread-lane — the same on lane 6's page: the band faint, lane 6's tick the shown one") {
  renderSpread(5u, "lane-spread-lane");
}

// ---- SW.5 (docs/reviews/SW-A.md SW-A-05, -06, -07, -24): the tabs and the column, real dispatch ---------------------

TEST_CASE("lane tabs (SW-A-05): a lane tab goes when the cable narrows below its lane (then a knob drag edits All); a lane the cable keeps stays") {
  Rig r;
  Ui& u = r.u;
  r.zoom(1.0);
  REQUIRE(u.ctx.store().dispatch(doc::ops::setDeviceParam(*u.ctx.doc(), r.value, std::string(doc::kValueParam), 0.5)->command).ok());
  settle(u);
  auto lanes = [&](uint32_t n) {
    auto e = doc::ops::setLaneCount(*u.ctx.doc(), u.ctx.store().ids(), r.fan, n);
    REQUIRE_MESSAGE(e.ok(), (e.ok() ? std::string() : e.error().message));
    REQUIRE(u.ctx.store().dispatch(e->command).ok());
    settle(u);
  };
  // Lane 3 on 8 lanes, then 4: lane 3 stays.
  u.d.click(tabAt(u, r.vca, 2));
  settle(u);
  REQUIRE(tabOf(u, r.vca) == 2u);
  lanes(4);
  REQUIRE(u.node(r.vca).maskLanes == 4);
  CHECK(tabOf(u, r.vca) == 2u);
  // Lane 6 of 8, then 4: the tab goes (All); a knob drag edits All, no lane offset is written.
  lanes(8);
  u.d.click(tabAt(u, r.vca, 5));
  settle(u);
  REQUIRE(tabOf(u, r.vca) == 5u);
  lanes(4);
  REQUIRE(u.node(r.vca).maskLanes == 4);
  CHECK_FALSE(u.ctx.laneTab().has_value());
  u.d.drag(r.knob(), r.knobBy(-30.0f), 6);
  settle(u);
  CHECK(allOf(u, r.value) > 0.5);
  for (uint32_t lane = 0; lane < doc::kMaxLaneTabs; ++lane) CHECK(laneOf(u, r.value, lane) == nullptr);
  // The module off its lane cable altogether (the cable into it removed): its tab goes too.
  lanes(8);
  u.d.click(tabAt(u, r.vca, 1));
  settle(u);
  REQUIRE(tabOf(u, r.vca) == 1u);
  const doc::Wire* in = u.wireFromTo(r.fan, r.vca);
  REQUIRE(in != nullptr);
  REQUIRE(u.ctx.store().dispatch(doc::RemoveWire{in->id}).ok());
  settle(u);
  CHECK_FALSE(u.ctx.laneTab().has_value());
}

TEST_CASE("lane tabs (SW-A-06): a block drawn over a tab takes the press (and shows its cursor); the tab elsewhere still works; the Spread column shows for the module the pointer is on, never over what it would cover otherwise") {
  Rig r;
  Ui& u = r.u;
  r.zoom(1.0);
  // A second VCA placed just above the first, its bottom edge over the first one's tab strip (the tabs are no block:
  // nothing makes room for them).
  const graph::Point2 above{u.node(r.vca).x + 30.0f, u.node(r.vca).y - 18.0f - u.node(r.vca).h};
  const doc::DeviceId over = u.place(above, "vca", "VCA");
  settle(u);
  // A tab whose top the block covers: a point there, and one on its visible lower part (FD.13: of what is drawn of it,
  // laneTabShownRect — the cards cover its foot).
  const uint32_t vcaNode = u.pp().nodeOf(r.vca), overNode = u.pp().nodeOf(over);
  std::optional<Vec2> covered, clear;
  for (uint32_t lane = 0; lane < 8 && !covered; ++lane) {
    Rect t{};
    REQUIRE(u.view().canvas().laneTabShownRect(vcaNode, lane, t));
    const Vec2 top{(t.x0 + t.x1) * 0.5f, t.y0 + 1.0f}, low{(t.x0 + t.x1) * 0.5f, t.y1 - 1.0f};
    if (u.view().canvas().nodeAt(top) == overNode && u.view().canvas().nodeAt(low) == kNone) covered = top, clear = low;
  }
  REQUIRE_MESSAGE(covered.has_value(), "the block placed covers no tab's top");
  REQUIRE(clear.has_value());
  CHECK_FALSE(u.view().canvas().laneTabAt(*covered).valid());
  CHECK(u.view().canvas().laneTabAt(*clear).valid());
  u.d.move(*clear);
  u.d.step();
  CHECK(u.view().canvas().cursorAt(*clear) == Cursor::Arrow);  // a tab's (not the block's move cursor)
  u.d.click(*covered);
  settle(u);
  CHECK_FALSE(u.ctx.laneTab().has_value());
  CHECK(u.view().canvas().nodeSelected(u.view().scene().sceneNode[u.pp().nodeOf(over)]));
  u.d.click(*clear);
  settle(u);
  CHECK(tabOf(u, r.vca).has_value());
  u.ctx.setLaneTab(std::nullopt);
  u.view().canvas().clearSelection();
  settle(u);

  // The column: not shown while the pointer is elsewhere (a press where it would be is not the tool's); on the module's
  // page it shows, and stays while the pointer goes over to it; it goes when the pointer leaves both.
  const uint32_t vn = u.pp().nodeOf(r.vca);
  Rect page{}, tab{};
  REQUIRE(u.view().canvas().lanePageRect(vn, page));
  REQUIRE(u.view().canvas().laneTabRect(vn, 0, tab));
  const float cell = tab.x1 - tab.x0;
  const Vec2 toolSpot{page.x0 - cell * 0.5f - 1.0f, page.y0 + cell * 0.5f};
  u.d.move(r.empty());
  u.d.step();
  CHECK_FALSE(u.view().canvas().spreadColumnShown(vn));
  CHECK_FALSE(u.view().canvas().spreadButtonAt(toolSpot).valid());
  u.d.move(toolSpot);  // straight onto its place: still not shown (what is under it stays reachable)
  u.d.step();
  CHECK_FALSE(u.view().canvas().spreadColumnShown(vn));
  u.d.click(toolSpot);
  settle(u);
  CHECK_FALSE(toolOn(u, r.vca));
  u.d.move(r.empty());
  u.d.step();
  u.d.move({(page.x0 + page.x1) * 0.5f, page.y1 - 4.0f});  // onto the page: shown
  u.d.step();
  CHECK(u.view().canvas().spreadColumnShown(vn));
  u.d.click(toolSpot);  // over to the column: still shown, its Spread cell
  settle(u);
  CHECK(toolOn(u, r.vca));
  u.d.move(r.empty());
  u.d.step();
  CHECK(u.view().canvas().spreadColumnShown(vn));  // (the tool is on: shown wherever the pointer is)
  u.ctx.setLaneSpreadTool(std::nullopt);
  settle(u);
  CHECK_FALSE(u.view().canvas().spreadColumnShown(vn));
  // Selected: shown.
  u.d.click(u.at(r.vca, {60.0f, 6.0f}));
  settle(u);
  u.d.move(r.empty());
  u.d.step();
  CHECK(u.view().canvas().spreadColumnShown(vn));
}

TEST_CASE("lane tabs (SW-A-24): an Alt-drag pan on empty canvas keeps the lane page; a plain press there goes back to All") {
  Rig r;
  Ui& u = r.u;
  r.zoom(1.0);
  u.d.click(tabAt(u, r.vca, 4));
  settle(u);
  REQUIRE(tabOf(u, r.vca) == 4u);
  const circuit::CircuitCanvas::View v0 = u.view().canvas().view();
  u.d.drag(r.empty(), {r.empty().x + 60.0f, r.empty().y + 30.0f}, 6, mod::kAlt);
  settle(u);
  CHECK(u.view().canvas().view().x != v0.x);  // panned
  CHECK(tabOf(u, r.vca) == 4u);
  u.d.click(r.empty());
  settle(u);
  CHECK_FALSE(u.ctx.laneTab().has_value());
}

TEST_CASE("lane tabs (SW-A-07): in the Device view's free rack (an embedded patch canvas) a tab click shows the lane's page and a Spread click turns the tool on") {
  Rig r;
  Ui& u = r.u;
  u.view().setShown(false, false);
  u.ctx.setSelectedTrack(u.track);
  u.ctx.setDetailVisible(true);
  u.ctx.setDetailMode(DetailMode::Device);
  u.d.tree().layoutNow();
  u.d.step();
  DeviceChainView* chain = findDeviceChain(*u.shell);
  REQUIRE(chain != nullptr);
  chain->setFreeRackOpen(true);
  u.d.tree().layoutNow();
  u.d.step();
  ProjectPatchView* rack = chain->freeRackView();
  REQUIRE(rack != nullptr);
  REQUIRE(rack->shown());
  REQUIRE(rack->embedded());
  rack->sync();
  u.d.tree().layoutNow();
  u.d.step();
  const uint32_t n = rack->patch().nodeOf(r.vca);
  REQUIRE(n != kNone);
  REQUIRE(rack->patch().nodes[n].maskLanes == 8);
  Rect t{};
  REQUIRE(rack->canvas().laneTabRect(n, 2, t));
  REQUIRE(rack->canvas().rect().contains(Vec2{(t.x0 + t.x1) * 0.5f, (t.y0 + t.y1) * 0.5f}));
  u.d.click({(t.x0 + t.x1) * 0.5f, (t.y0 + t.y1) * 0.5f});
  u.d.step();
  CHECK(tabOf(u, r.vca) == 2u);
  // The page is shown: so is the column; its Spread cell.
  Rect cell{};
  REQUIRE(rack->canvas().spreadButtonRect(n, SB::Tool, cell));
  u.d.click({(cell.x0 + cell.x1) * 0.5f, (cell.y0 + cell.y1) * 0.5f});
  u.d.step();
  CHECK(toolOn(u, r.vca));
}

// ---- LV.1: lane values on every value control (elements_internal.h ValueElement::Track; FD.12's knob form on linear
// controls): the tempo slider (a Delay Tap's Time), a slider and a number box (an EQ's strip), through real dispatch ---

namespace {
// Lanes → `query`'s module → Merge on 8 lanes (the Merge at column `mergeCol` of the module's row: clear of its face).
struct LaneRig {
  Ui u;
  doc::DeviceId fan, mod, merge;
  LaneRig(std::string_view query, std::string_view name, uint32_t mergeCol) {
    // Row 1 lies on the band under the track's, on its one cable: a block placed there would go into it (CD.1). The rig's
    // blocks are to be loose, so the cable is out while they are placed.
    std::vector<doc::Wire> out;
    for (const doc::Wire& w : doc::wiresOf(*u.ctx.doc()))
      if (w.toMixer() && w.mixer != u.track) out.push_back(w);
    REQUIRE(out.size() == 1);
    REQUIRE(u.ctx.store().dispatch(doc::RemoveWire{out.front().id}).ok());
    settle(u);
    fan = u.place(u.spot(0, 0), "lanes", "Lanes");
    mod = placeNamed(u.spot(1, 1), query, name);
    merge = u.place(u.spot(mergeCol, 1), "merge", "Merge");
    REQUIRE(u.ctx.store().dispatch(doc::AddWire{out.front()}).ok());
    cable(u, fan, mod);
    cable(u, mod, merge);
    settle(u);
    REQUIRE(u.node(mod).maskLanes == 8);
  }
  // Tab at `w`, `query` typed, Down to the entry `name` ("eq" first highlights the primitive), Enter.
  doc::DeviceId placeNamed(graph::Point2 w, std::string_view query, std::string_view name) {
    const size_t h0 = u.history();
    u.d.move(u.view().canvas().toDevice(w));
    REQUIRE(u.d.press("Tab") == KeyResult::Widget);
    u.d.step();
    REQUIRE(u.menu() != nullptr);
    u.d.type(query);
    for (int k = 0; k < 12 && u.menu()->highlightedEntry() != nullptr && u.menu()->highlightedEntry()->name != name; ++k) {
      u.d.press("Down");
      u.d.step();
    }
    REQUIRE(u.menu()->highlightedEntry() != nullptr);
    REQUIRE(u.menu()->highlightedEntry()->name == name);
    u.d.press("Return");
    u.d.step();
    u.view().sync();
    REQUIRE(u.history() == h0 + 1);
    u.d.tree().layoutNow();
    u.d.step();
    return u.newest();
  }
  // Zoom `z`, the module's face point `focus` (its panel's units) at device (500, 400).
  void zoom(double z, Vec2 focus = {0.0f, 0.0f}) {
    const Node& n = u.node(mod);
    circuit::CircuitCanvas::View v;
    v.zoom = z;
    v.x = n.x + focus.x * n.scale - 500.0 / z;
    v.y = n.y + focus.y * n.scale - 400.0 / z;
    u.view().canvas().setView(v);
    settle(u);
  }
  void set(doc::DeviceId block, double v) {
    REQUIRE(u.ctx.store().dispatch(doc::ops::setDeviceParam(*u.ctx.doc(), block, std::string(doc::kValueParam), v)->command).ok());
  }
  void spread(doc::DeviceId block, double lo, double hi, doc::SpreadShape shape = doc::SpreadShape::Even, uint32_t seed = 1) {
    doc::ops::LaneSpreadChange c;
    c.lo = lo;
    c.hi = hi;
    c.shape = shape;
    c.seed = seed;
    REQUIRE(u.ctx.store().dispatch(doc::ops::setLaneSpread(*u.ctx.doc(), block, c)->command).ok());
  }
  void tool(bool on) {
    u.ctx.setLaneSpreadTool(on ? std::optional<ViewContext::LaneSpreadTool>(ViewContext::LaneSpreadTool{mod, true, {}, doc::SpreadShape::Even, 1})
                               : std::nullopt);
  }
  Image shot() {
    settle(u);
    const double t0 = u.d.now();
    while (u.d.now() - t0 < 5.0 && (u.view().canvas().cablesMoving() || u.d.tree().needsFrame())) u.d.advance(1.0 / 144.0);
    u.d.advance(0.05);
    auto img = u.d.render();
    REQUIRE_MESSAGE(img.ok(), (img.ok() ? "" : img.error().message));
    return std::move(*img);
  }
};
// Whether two shots differ at device point `p` (any channel by more than 40 within a pixel of it).
bool differs(const Image& a, const Image& b, Vec2 p) {
  for (int dy = -1; dy <= 1; ++dy)
    for (int dx = -1; dx <= 1; ++dx) {
      const auto x = static_cast<uint32_t>(std::lround(p.x) + dx), y = static_cast<uint32_t>(std::lround(p.y) + dy);
      if (x >= a.width || y >= a.height) continue;
      const uint8_t* pa = a.pixel(x, y);
      const uint8_t* pb = b.pixel(x, y);
      for (int c = 0; c < 3; ++c)
        if (std::abs(static_cast<int>(pa[c]) - static_cast<int>(pb[c])) > 40) return true;
    }
  return false;
}
// The Delay Tap's tempo slider (tempo_slider.cpp: the groove 10 … w − 10, its centre 26 down the 168 × 64 panel).
constexpr float kTapX0 = 10.0f, kTapX1 = 158.0f, kTapY = 26.0f;
Vec2 tapAt(const LaneRig& r, double pos, float dy = 0.0f) {
  return r.u.at(r.mod, {kTapX0 + (kTapX1 - kTapX0) * static_cast<float>(pos), kTapY + dy});
}
// The EQ strip's first element of kind `kind` bound to a control (the first slider: Band 1's Gain, vertical; the first
// number box: Band 1's Frequency): its rect in the EQ's panel and its block.
struct StripControl {
  Rect r;
  doc::DeviceId block;
};
StripControl stripControl(const Ui& u, doc::DeviceId eq, std::string_view kind) {
  const doc::Panel* p = doc::findDevice(*u.ctx.doc(), eq).device->panel.get();
  REQUIRE(p != nullptr);
  for (const doc::PanelElement& e : p->elements)
    if (e.kind == kind && !e.bindings.empty() && e.bindings[0].kind == doc::BindingKind::Control)
      return {{e.x, e.y, e.x + e.w, e.y + e.h}, e.bindings[0].device};
  FAIL("no " << std::string(kind) << " in the EQ's panel");
  return {};
}
}  // namespace

TEST_CASE("lane values (LV.1): a Delay Tap on 8 lanes with an Even spread on Time draws 8 ticks on its tempo slider (none between them); the spread tool's drag along the groove sets lo / hi (Ctrl: the end nearest the pointer) — real dispatch") {
  LaneRig r("delay tap", "Delay Tap", 3);
  Ui& u = r.u;
  const doc::DeviceId time = test_blocks::member(*u.ctx.doc(), r.mod, "Time");
  REQUIRE(time.valid());
  const doc::Binding tb = doc::controlBinding(time, std::string(doc::kValueParam));
  r.set(time, 0.5);
  r.zoom(3.0, {84.0f, 26.0f});
  REQUIRE(u.d.enableGpu().ok());
  const Image plain = r.shot();
  r.spread(time, -0.2, 0.2);
  const Image spread = r.shot();
  {
    const std::unique_ptr<panel::PanelTarget> t = panel::makeDocPanelTarget(u.ctx, r.mod, {});
    panel::PanelTarget::LaneTick ticks[16];
    REQUIRE(t->laneTicks(tb, ticks, 16) == 8);
  }
  // Each lane's tick crosses the groove (sampled just under it, above the range's bar): 8 places differ, the places
  // half way between them (All's included: the handle is drawn alike in both) do not.
  uint32_t hits = 0, between = 0;
  for (uint32_t i = 0; i < 8; ++i) {
    const double p = 0.5 - 0.2 + 0.4 * i / 7.0;
    hits += differs(plain, spread, tapAt(r, p, 3.0f)) ? 1u : 0u;
    if (i < 7) between += differs(plain, spread, tapAt(r, p + 0.2 / 7.0, 3.0f)) ? 1u : 0u;
  }
  CHECK(hits == 8);
  CHECK(between == 0);

  // The spread tool: a drag right along the groove widens the range around All (one undo step; All untouched), left
  // narrows it; Ctrl from near the high end moves only that end.
  r.tool(true);
  settle(u);
  const size_t h0 = u.history();
  u.d.drag(tapAt(r, 0.5), {tapAt(r, 0.5).x + 60.0f, tapAt(r, 0.5).y}, 8);
  settle(u);
  CHECK(u.history() == h0 + 1);
  doc::LaneSpread sp = spreadOf(u, time);
  CHECK(sp.hi > 0.2 + 0.05);
  CHECK(sp.lo == doctest::Approx(-sp.hi));
  CHECK(allOf(u, time) == 0.5);
  const double w = sp.hi;
  u.d.drag(tapAt(r, 0.5), {tapAt(r, 0.5).x - 30.0f, tapAt(r, 0.5).y}, 6);
  settle(u);
  CHECK(u.history() == h0 + 2);
  sp = spreadOf(u, time);
  CHECK(sp.hi < w - 0.02);
  CHECK(sp.lo == doctest::Approx(-sp.hi));
  const double lo0 = sp.lo, hi0 = sp.hi;
  u.d.drag(tapAt(r, 0.5 + hi0), {tapAt(r, 0.5 + hi0).x + 40.0f, tapAt(r, 0.5 + hi0).y}, 6, mod::kCtrl);
  settle(u);
  CHECK(u.history() == h0 + 3);
  sp = spreadOf(u, time);
  CHECK(sp.lo == doctest::Approx(lo0));
  CHECK(sp.hi > hi0 + 0.02);
  CHECK(allOf(u, time) == 0.5);
  // Tool off: the same drag moves the time again.
  r.tool(false);
  settle(u);
  u.d.drag(tapAt(r, 0.5), {tapAt(r, 0.5).x + 30.0f, tapAt(r, 0.5).y}, 6);
  settle(u);
  CHECK(allOf(u, time) > 0.5);
  CHECK(spreadOf(u, time).hi == doctest::Approx(sp.hi));
}

TEST_CASE("lane values (LV.1): an EQ on 8 lanes — the spread tool's drag on a strip slider sets its lo / hi (up: wider, Ctrl: one end), on a number box too (up: wider) — real dispatch, three zooms") {
  LaneRig r("eq", "EQ", 6);
  Ui& u = r.u;
  const StripControl gain = stripControl(u, r.mod, "slider");
  const StripControl freq = stripControl(u, r.mod, "number");
  for (const double zoom : {0.75, 1.0, 3.0}) {
    CAPTURE(zoom);
    r.zoom(zoom, {gain.r.x0, gain.r.y0});
    if (spreadOf(u, gain.block).on || spreadOf(u, freq.block).on)
      REQUIRE(u.ctx.store().dispatch(doc::ops::clearLaneSpread(*u.ctx.doc(), r.mod)->command).ok());
    r.set(gain.block, 0.5);
    r.tool(true);
    settle(u);
    // The slider (vertical, its groove 13 in from each end: position 0 at its foot): a drag up from the handle widens
    // the range around All.
    const float cx = (gain.r.x0 + gain.r.x1) * 0.5f, y0 = gain.r.y0 + 13.0f, y1 = gain.r.y1 - 13.0f;
    auto at = [&](double p) { return u.at(r.mod, {cx, y1 - (y1 - y0) * static_cast<float>(p)}); };
    const size_t h0 = u.history();
    u.d.drag(at(0.5), {at(0.5).x, at(0.5).y - 6.0f * static_cast<float>(zoom)}, 6);
    settle(u);
    CHECK(u.history() == h0 + 1);
    doc::LaneSpread sp = spreadOf(u, gain.block);
    REQUIRE(sp.on);
    CHECK(sp.hi > 0.05);
    CHECK(sp.hi < 0.4);
    CHECK(sp.lo == doctest::Approx(-sp.hi));
    CHECK(allOf(u, gain.block) == 0.5);
    {
      const std::unique_ptr<panel::PanelTarget> t = panel::makeDocPanelTarget(u.ctx, r.mod, {});
      panel::PanelTarget::LaneTick ticks[16];
      CHECK(t->laneTicks(doc::controlBinding(gain.block, std::string(doc::kValueParam)), ticks, 16) == 8);
    }
    // Ctrl from near the low end, down: only lo moves (further down).
    const double lo0 = sp.lo, hi0 = sp.hi;
    u.d.drag(at(0.5 + lo0), {at(0.5 + lo0).x, at(0.5 + lo0).y + 5.0f * static_cast<float>(zoom)}, 6, mod::kCtrl);
    settle(u);
    CHECK(u.history() == h0 + 2);
    sp = spreadOf(u, gain.block);
    CHECK(sp.hi == doctest::Approx(hi0));
    CHECK(sp.lo < lo0 - 0.02);
    CHECK(allOf(u, gain.block) == 0.5);
    // The number box (Band 1's Frequency): a drag up sets its range, not its value.
    const double f0 = allOf(u, freq.block);
    const Vec2 nb = u.at(r.mod, {(freq.r.x0 + freq.r.x1) * 0.5f, (freq.r.y0 + freq.r.y1) * 0.5f});
    u.d.drag(nb, {nb.x, nb.y - 40.0f}, 6);
    settle(u);
    CHECK(u.history() == h0 + 3);
    const doc::LaneSpread fs = spreadOf(u, freq.block);
    REQUIRE(fs.on);
    CHECK(fs.hi > 0.02);
    CHECK(fs.lo == doctest::Approx(-fs.hi));
    CHECK(allOf(u, freq.block) == f0);
    r.tool(false);
    settle(u);
  }
}

namespace {
void renderLaneRig(LaneRig& r, const char* golden, double zoom, Vec2 focus) {
  Ui& u = r.u;
  r.zoom(zoom, focus);
  REQUIRE(u.d.enableGpu().ok());
  checkImage(golden, r.shot());
}
}  // namespace

TEST_CASE("render: lane-values-delay — a Delay Tap on 8 lanes (lane 3 off), an Even spread on Time, the spread tool on: ticks across the tempo slider, the range under it, the tool's outline") {
  LaneRig r("delay tap", "Delay Tap", 3);
  const doc::DeviceId time = test_blocks::member(*r.u.ctx.doc(), r.mod, "Time");
  r.set(time, 0.45);
  r.spread(time, -0.15, 0.25);
  REQUIRE(r.u.ctx.store().dispatch(doc::ops::setLaneMask(*r.u.ctx.doc(), r.mod, 0b100u)->command).ok());
  r.tool(true);
  renderLaneRig(r, "lane-values-delay", 3.0, {84.0f, 32.0f});
}

TEST_CASE("render: lane-values-slider — an EQ on 8 lanes, Band 1's Gain (a strip slider) and Frequency (a number box) with Random spreads: ticks and the range on the slider, the number's strip, the node's lane ticks on the response") {
  LaneRig r("eq", "EQ", 6);
  const StripControl gain = stripControl(r.u, r.mod, "slider");
  const StripControl freq = stripControl(r.u, r.mod, "number");
  r.set(gain.block, 0.6);
  r.spread(gain.block, -0.2, 0.15, doc::SpreadShape::Random, 3);
  r.spread(freq.block, -0.1, 0.1, doc::SpreadShape::Random, 5);
  renderLaneRig(r, "lane-values-slider", 1.75, {gain.r.x0 - 60.0f, gain.r.y0});
}

// BR17.J (ticket 2026-12-17_23-31-59: "no idea what this range is"): a number box with a spread shows the range its
// lanes span, in units, while the pointer is on it (the hover info says it too).
TEST_CASE("render: lane-values-number-range — an EQ on 8 lanes, Band 1's Frequency (a number box) with an Even spread, "
          "hovered: the range in units in the box") {
  LaneRig r("eq", "EQ", 6);
  const StripControl freq = stripControl(r.u, r.mod, "number");
  r.spread(freq.block, -0.15, 0.15);
  r.zoom(1.75, {freq.r.x0 - 60.0f, freq.r.y0});
  r.u.d.move(r.u.at(r.mod, {(freq.r.x0 + freq.r.x1) * 0.5f, (freq.r.y0 + freq.r.y1) * 0.5f}));
  settle(r.u);
  const ui::InfoText info = ui::infoFor(r.u.d.tree().hovered());
  CHECK(std::string(info.body).find("Spread ") != std::string::npos);
  REQUIRE(r.u.d.enableGpu().ok());
  checkImage("lane-values-number-range", r.shot());
}

TEST_CASE("BR20.B (ticket 2026-12-20_13-16-44): a lane cable onto a Phase Accumulator's Frequency knob gives the module "
          "the lane UI (tabs on its controls); a lane tab click shows that lane's page") {
  Ui u;
  const doc::DeviceId sp = u.place(u.spot(0, 0), "spread", "Spread");
  const doc::DeviceId pa = u.place(u.spot(1, 0), "phase accumulator", "Phase Accumulator");
  const doc::DeviceId freq = test_blocks::member(*u.ctx.doc(), pa, "Frequency");
  REQUIRE(freq.valid());
  {
    doc::Wire w;
    w.id = u.ctx.store().ids().wire();
    w.from = sp;
    w.to = freq;
    w.param = std::string(doc::kValueParam);
    REQUIRE(u.ctx.store().dispatch(doc::AddWire{w}).ok());
  }
  settle(u);
  CHECK(u.node(pa).maskLanes == 8);
  Rect r{};
  REQUIRE(u.view().canvas().laneTabRect(u.pp().nodeOf(pa), 3, r));
  u.d.click(tabAt(u, pa, 3));
  settle(u);
  CHECK(tabOf(u, pa) == 3u);
}

// BR22.E (bug report 2026-12-21 23-13-22: "trying to apply spread for unison … difficult to apply a subtle amount").
TEST_CASE("arc zoom (BR22.E): a spread on the Phase Accumulator's Pitch at ±1 semitone: 30 px of drag are 20 cents each way — real dispatch") {
  Ui u;
  const doc::DeviceId sp = u.place(u.spot(0, 0), "spread", "Spread");
  const doc::DeviceId pa = u.place(u.spot(1, 0), "phase accumulator", "Phase Accumulator");
  const doc::DeviceId freq = test_blocks::member(*u.ctx.doc(), pa, "Frequency"), pitch = test_blocks::member(*u.ctx.doc(), pa, doc::kPaPitch);
  REQUIRE(pitch.valid());
  {
    doc::Wire w;
    w.id = u.ctx.store().ids().wire();
    w.from = sp;
    w.to = freq;
    w.param = std::string(doc::kValueParam);
    REQUIRE(u.ctx.store().dispatch(doc::AddWire{w}).ok());
  }
  settle(u);
  u.ctx.setLaneSpreadTool(ViewContext::LaneSpreadTool{pa, true, {}, doc::SpreadShape::Even, 1});
  for (int k = 0; k < 2; ++k) {  // ±96 → ±12 → ±1
    u.d.click(u.at(pa, {108.0f, 103.0f}));
    settle(u);
    u.d.advance(0.6);
  }
  const size_t h0 = u.history();
  const Vec2 p = u.at(pa, {60.0f + 39.0f * std::cos(0.45f), 64.0f + 39.0f * std::sin(0.45f)});
  u.d.drag(p, {p.x, p.y - 30.0f}, 6);
  settle(u);
  CHECK(u.history() == h0 + 1);
  const doc::LaneSpread s = spreadOf(u, pitch);
  REQUIRE(s.on);
  CHECK(s.hi * 4800.0 == doctest::Approx(20.0).epsilon(1e-3));  // (the curve's middle: 4800 cents per whole travel)
  CHECK(s.lo * 4800.0 == doctest::Approx(-20.0).epsilon(1e-3));
}
