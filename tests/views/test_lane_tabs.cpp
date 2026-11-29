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
#include <doctest/doctest.h>

#include <cmath>
#include <numbers>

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
bool hasCell(const Ui& u, doc::DeviceId g, SB b) {
  Rect r{};
  return u.view().canvas().spreadButtonRect(u.pp().nodeOf(g), b, r);
}
Vec2 cellAt(const Ui& u, doc::DeviceId g, SB b) {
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
      REQUIRE(u.view().canvas().spreadButtonRect(u.pp().nodeOf(r.vca), SB::Tool, cell));
      REQUIRE(u.view().canvas().laneTabRect(u.pp().nodeOf(r.vca), 0, tab));
      CHECK(cell.x1 - cell.x0 == doctest::Approx(tab.x1 - tab.x0));
      CHECK(cell.x1 - cell.x0 >= 22.0f);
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
