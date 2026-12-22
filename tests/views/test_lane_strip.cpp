// FD.13 (docs/plans/FD.md "FD.13"; project_patch_view.h "LANE TABS" / "SPREAD COLUMN"): the lane strip by real window
// events at three zooms —
//   - the tab cell, the page around the block and the Spread column scale with the module (node units × zoom: 22 px at
//     100 %), also mid-way through a wheel zoom; what is drawn of a tab is what a press hits (laneTabShownRect): its
//     centre hits it, just above it does not, the cards under it are the module's page (a press there grabs the module)
//   - a tab click shows the lane's page, All the master page, a double-click switches the lane off / on, Spread toggles
//     the tool
//   - an EQ (a group: the filter meta module) on an 8-lane cable is grabbed and moved by its body (the response plot
//     between its bands, which used to swallow the press) and its header; opened, by its capsule's title strip (where
//     its bands' tabs used to be hit, drawn under the capsule)
//   - the INFO LINE (the status bar's left end): hovering a lane tab, All, every Spread cell, a knob of the face, the page
//     and the toolbar names it with a one-line description; it goes when the pointer leaves
//   - goldens lane-strip-50 / -100 / -200 (a VCA on 8 lanes, lane 6's page, the Spread column shown) and lane-strip-info
//     (the info line naming a lane tab)
#include <doctest/doctest.h>

#include <cmath>

#include "lanes_face_fixture.h"
#include "pq/document/lanes.h"
#include "pq/ui/controls.h"
#include "pq/document/edit_lanes.h"
#include "pq/document/modules.h"

using namespace lanes_face_fixture;

namespace {

using SB = ProjectCanvas::SpreadButton;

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
// Zoom `z` with block `g`'s top-left 120 px right of and 200 px under the canvas's.
void zoomOn(Ui& u, doc::DeviceId g, double z) {
  const Node& n = u.node(g);
  circuit::CircuitCanvas::View v;
  v.zoom = z;
  v.x = n.x - 120.0 / z;
  v.y = n.y - 200.0 / z;
  u.view().canvas().setView(v);
  settle(u);
}
Vec2 mid(const Rect& r) { return {(r.x0 + r.x1) * 0.5f, (r.y0 + r.y1) * 0.5f}; }
std::optional<uint32_t> tabOf(const Ui& u, doc::DeviceId g) {
  const std::optional<ViewContext::LaneTab> t = u.ctx.laneTab();
  if (!t || t->module != g) return std::nullopt;
  return t->lane;
}
uint32_t offOf(const Ui& u, doc::DeviceId g) { return doc::laneMaskOff(*doc::findDevice(*u.ctx.doc(), g).device); }
std::string infoLine(Ui& u) {
  auto* l = dynamic_cast<Label*>(u.d.find("main/status-bar/message"));
  REQUIRE(l != nullptr);
  return l->text();
}

// Lanes → VCA → Merge on an 8-lane cable.
struct Rig {
  Ui u;
  doc::DeviceId fan, vca, merge;
  Rig() {
    fan = u.place(u.spot(0, 0), "lanes", "Lanes");
    vca = u.place(u.spot(1, 0), "vca", "VCA");
    merge = u.place(u.spot(2, 0), "merge", "Merge");
    cable(u, fan, vca);
    cable(u, vca, merge);
    settle(u);
    REQUIRE(u.node(vca).maskLanes == 8);
  }
  uint32_t node() const { return u.pp().nodeOf(vca); }
  Rect shown(uint32_t lane) const {
    Rect r{};
    REQUIRE(u.view().canvas().laneTabShownRect(node(), lane, r));
    return r;
  }
  Rect cell(SB b) {
    Rect page{};
    REQUIRE(u.view().canvas().lanePageRect(node(), page));
    u.d.move({(page.x0 + page.x1) * 0.5f, page.y1 - 2.0f});  // onto its page: the column shows (SW-A-06)
    u.d.step();
    Rect r{};
    REQUIRE(u.view().canvas().spreadButtonRect(node(), b, r));
    return r;
  }
};

// The EQ module by Tab at `w`: "eq" first highlights the primitive; Down to the module.
doc::DeviceId placeEq(Ui& u, graph::Point2 w) {
  const size_t h0 = u.history();
  u.d.move(u.view().canvas().toDevice(w));
  REQUIRE(u.d.press("Tab") == KeyResult::Widget);
  u.d.step();
  REQUIRE(u.menu() != nullptr);
  u.d.type("eq");
  for (int k = 0; k < 12 && u.menu()->highlightedEntry() != nullptr && u.menu()->highlightedEntry()->name != "EQ"; ++k) {
    u.d.press("Down");
    u.d.step();
  }
  REQUIRE(u.menu()->highlightedEntry() != nullptr);
  REQUIRE(u.menu()->highlightedEntry()->name == "EQ");
  u.d.press("Return");
  u.d.step();
  u.view().sync();
  REQUIRE(u.history() == h0 + 1);
  u.d.tree().layoutNow();
  u.d.step();
  return u.newest();
}

// BR.N (user 2026-12-05: "the multiple tabs ... need to scale WITH the module inside"): module `node`'s tab row spans its
// page — the page hugs the block (5 units round it) unless the block is too narrow for 12-unit tabs; All and the first
// row of `lanes` sit edge to edge from the 4-unit inset to (within the rounding) the far inset; a tab 12 … 44 units wide,
// 22 tall; a second row (lanes 9–16) directly above the first, the same cells.
void checkStripFits(const ProjectCanvas& c, uint32_t node, const Rect& block, float s, uint32_t lanes) {
  Rect page{}, all{};
  REQUIRE(c.lanePageRect(node, page));
  REQUIRE(c.laneTabRect(node, ProjectCanvas::kAllTab, all));
  const float pad = std::round(5.0f * s), inset = std::round(4.0f * s), nominal = std::round(22.0f * s);
  const float minW = std::round(12.0f * s), maxW = 2.0f * nominal;
  CHECK(page.x0 == doctest::Approx(std::round(block.x0) - pad));
  Rect first{}, last{};
  REQUIRE(c.laneTabRect(node, 0, first));
  REQUIRE(c.laneTabRect(node, std::min(lanes, ProjectCanvas::kLaneTabsPerRow) - 1, last));
  const float w = first.x1 - first.x0, h = first.y1 - first.y0;
  CHECK(w >= minW);
  CHECK(w <= maxW);
  CHECK(h == doctest::Approx(nominal));
  CHECK(all.x0 == doctest::Approx(page.x0 + inset));
  CHECK(all.y1 == doctest::Approx(page.y0));
  CHECK(first.x0 == doctest::Approx(all.x1));
  CHECK(last.x1 <= page.x1 - inset + 0.5f);  // never past the page
  const bool widened = page.x1 > std::round(block.x1) + pad + 0.5f;
  if (widened) CHECK(w == doctest::Approx(minW));  // only the narrowest tabs widen the page
  // MD.5: … exactly — the page's remainder is spread over the tabs (they differ by at most a pixel); the whole-pixel
  // cell left up to lanes + 1 px unused at the right.
  else if (w < maxW - 1.0f) CHECK(last.x1 == doctest::Approx(page.x1 - inset));
  Rect before{};
  for (uint32_t lane = 0; lane < lanes; ++lane) {
    CAPTURE(lane);
    Rect t{};
    REQUIRE(c.laneTabRect(node, lane, t));
    CHECK(std::fabs((t.x1 - t.x0) - w) <= 1.0f);
    CHECK(t.x0 == std::round(t.x0));  // on whole pixels
    CHECK(t.x1 == std::round(t.x1));
    CHECK(t.y1 - t.y0 == doctest::Approx(h));
    const uint32_t row = lane / ProjectCanvas::kLaneTabsPerRow, col = lane % ProjectCanvas::kLaneTabsPerRow;
    if (col == 0) CHECK(t.x0 == doctest::Approx(first.x0));  // (the row above starts at lane 1's x)
    else CHECK(t.x0 == doctest::Approx(before.x1));          // edge to edge
    CHECK(t.y1 == doctest::Approx(page.y0 - h * static_cast<float>(row)));
    before = t;
  }
}

}  // namespace

TEST_CASE("lane strip: the tab row scales with the module at 4, 8 and 16 lanes and five zooms (Matrix, Delay Tap, "
          "Merge); every tab hit by a click on its drawn centre; real dispatch") {
  Ui u;
  const doc::DeviceId fan = u.place(u.spot(0, 0), "lanes", "Lanes");
  const doc::DeviceId mx = u.place(u.spot(1, 0), "matrix", "Matrix");
  const doc::DeviceId tap = u.place(u.spot(2, 0), "delay tap", "Delay Tap");
  const doc::DeviceId merge = u.place(u.spot(3, 0), "merge", "Merge");
  cable(u, fan, mx);
  cable(u, mx, tap);
  cable(u, tap, merge);
  settle(u);
  for (const uint32_t lanes : {4u, 8u, 16u}) {  // (2 lanes are a stereo cable: no tabs)
    CAPTURE(lanes);
    REQUIRE(u.ctx.store().dispatch(doc::ops::setLaneCount(*u.ctx.doc(), u.ctx.store().ids(), mx, lanes)->command).ok());
    settle(u);
    REQUIRE(u.node(mx).maskLanes == lanes);
    for (const double zoom : {0.5, 0.83, 1.0, 1.801, 2.071}) {
      CAPTURE(zoom);
      for (const doc::DeviceId g : {mx, tap, merge}) {
        if (u.node(g).maskLanes == 0) continue;  // (a Merge's output is stereo: its tabs are its input's)
        zoomOn(u, g, zoom);
        const ProjectCanvas& c = u.view().canvas();
        const uint32_t node = u.pp().nodeOf(g);
        const Node& n = u.node(g);
        checkStripFits(c, node, c.deviceRect(n.x, n.y, n.w, n.h), static_cast<float>(zoom) * u.d.tree().scale(), lanes);
        // Every tab: a click on its drawn centre shows its lane's page; All the master page.
        for (uint32_t lane = 0; lane < lanes; ++lane) {
          CAPTURE(lane);
          Rect t{};
          REQUIRE(c.laneTabShownRect(node, lane, t));
          const ProjectCanvas::LaneTabHit hit = c.laneTabAt(mid(t));
          CHECK(hit.node == node);
          CHECK(hit.lane == lane);
          u.d.click(mid(t));
          u.d.step();
          CHECK(tabOf(u, g) == lane);
        }
        Rect all{};
        REQUIRE(c.laneTabShownRect(node, ProjectCanvas::kAllTab, all));
        u.d.click(mid(all));
        settle(u);
        CHECK_FALSE(u.ctx.laneTab().has_value());
      }
    }
  }
  CHECK(u.node(tap).maskLanes == 16);  // (the Delay Tap was on the cable throughout: checked at every N)
}

TEST_CASE("lane strip: scales with the module, hits match drawing, tab / All / double-click / Spread at three zooms and during a wheel zoom; real dispatch") {
  Rig r;
  Ui& u = r.u;
  const float us = u.d.tree().scale();
  for (const double zoom : {0.5, 1.0, 2.0}) {
    CAPTURE(zoom);
    zoomOn(u, r.vca, zoom);
    const ProjectCanvas& c = u.view().canvas();
    const float s = static_cast<float>(zoom) * us;
    // Node units × zoom: the cell (22), the page's margin round the block (5), the column's cells (the tabs').
    Rect cell0{}, page{};
    REQUIRE(c.laneTabRect(r.node(), 0, cell0));
    REQUIRE(c.lanePageRect(r.node(), page));
    const Node& n = u.node(r.vca);
    const Rect block = c.deviceRect(n.x, n.y, n.w, n.h);
    checkStripFits(c, r.node(), block, s, 8);  // BR.N: the tabs share the page's width
    CHECK(std::round(block.x0) - page.x0 == doctest::Approx(std::round(5.0f * s)));
    const Rect tool = r.cell(SB::Tool);
    CHECK(tool.x1 - tool.x0 == doctest::Approx(std::round(22.0f * s)));  // the column keeps the nominal cell
    // Every tab: its drawn part's centre hits it; just above it, nothing; just under it (the cards) the module's page.
    for (uint32_t lane = 0; lane < 8; ++lane) {
      CAPTURE(lane);
      const Rect t = r.shown(lane);
      const ProjectCanvas::LaneTabHit h = c.laneTabAt(mid(t));
      CHECK(h.node == r.node());
      CHECK(h.lane == lane);
      CHECK_FALSE(c.laneTabAt({mid(t).x, t.y0 - 1.0f}).valid());
      CHECK_FALSE(c.laneTabAt({mid(t).x, t.y1 + 1.0f}).valid());
      CHECK(c.lanePageAt({mid(t).x, t.y1 + 1.0f}) == r.node());
    }
    // A click on lane 4's tab: its page; All: the master page; a double-click on lane 6: off, again: on.
    u.d.click(mid(r.shown(3)));
    settle(u);
    CHECK(tabOf(u, r.vca) == 3u);
    u.d.click(mid(r.shown(ProjectCanvas::kAllTab)));
    settle(u);
    CHECK_FALSE(u.ctx.laneTab().has_value());
    const size_t h0 = u.history();
    u.d.doubleClick(mid(r.shown(5)));
    settle(u);
    CHECK(offOf(u, r.vca) == (1u << 5));
    u.d.doubleClick(mid(r.shown(5)));
    settle(u);
    CHECK(offOf(u, r.vca) == 0u);
    CHECK(u.history() == h0 + 2);
    CHECK_FALSE(u.ctx.laneTab().has_value());
    // The Spread tool: on, off.
    u.d.click(mid(r.cell(SB::Tool)));
    settle(u);
    CHECK(u.ctx.spreadToolOn(r.vca));
    u.d.click(mid(r.cell(SB::Tool)));
    settle(u);
    CHECK_FALSE(u.ctx.spreadToolOn(r.vca));
    // The page under the block (its margin): a press there grabs and moves the module (down, then back up).
    const Vec2 plate{(block.x0 + block.x1) * 0.5f, page.y1 - 2.0f * s};
    REQUIRE(c.nodeAt(plate) == kNone);
    REQUIRE(c.lanePageAt(plate) == r.node());
    const float y0 = u.node(r.vca).y;
    u.d.drag(plate, {plate.x, plate.y + 40.0f}, 6);
    settle(u);
    CHECK(u.node(r.vca).y > y0);
    u.d.drag({plate.x, plate.y + 40.0f}, plate, 6);
    settle(u);
  }
  // During a wheel zoom (Ctrl+wheel, a frame after each notch): the cell is the zoom's at every frame and a click on a
  // tab's drawn centre hits it.
  zoomOn(u, r.vca, 1.0);
  Rect page{};
  REQUIRE(u.view().canvas().lanePageRect(r.node(), page));
  const Vec2 at{(page.x0 + page.x1) * 0.5f, page.y1 + 30.0f};
  for (int notch = 0; notch < 3; ++notch) {
    CAPTURE(notch);
    (void)u.d.wheel(at, 1.0f, 0.0f, mod::kCtrl);
    u.d.step();
    CHECK(u.view().canvas().deviceScale() / us > 1.0f);
    const Node& n = u.node(r.vca);
    checkStripFits(u.view().canvas(), r.node(), u.view().canvas().deviceRect(n.x, n.y, n.w, n.h), u.view().canvas().deviceScale(), 8);
    u.d.click(mid(r.shown(2)));
    u.d.step();
    CHECK(tabOf(u, r.vca) == 2u);
    u.d.click(mid(r.shown(ProjectCanvas::kAllTab)));
    u.d.step();
    CHECK_FALSE(u.ctx.laneTab().has_value());
  }
}

TEST_CASE("lane strip: an EQ on an 8-lane cable is grabbed and moved by its body and its header at three zooms, opened by its capsule's title strip; real dispatch") {
  Ui u;
  const doc::DeviceId fan = u.place(u.spot(0, 0), "lanes", "Lanes");
  const doc::DeviceId eq = placeEq(u, u.spot(1, 0));
  const doc::DeviceId merge = u.place(u.spot(4, 0), "merge", "Merge");
  cable(u, fan, eq);
  cable(u, eq, merge);
  settle(u);
  REQUIRE(u.node(eq).maskLanes == 8);
  REQUIRE(u.node(eq).group);
  for (const double zoom : {0.5, 1.0, 2.0}) {
    CAPTURE(zoom);
    // Its header (the face's top strip) and its body: the middle of the response plot, between the bands.
    for (const bool header : {true, false}) {
      CAPTURE(header);
      zoomOn(u, eq, zoom);
      const Node& n = u.node(eq);
      const Vec2 p = header ? u.at(eq, {20.0f, 6.0f}) : u.at(eq, {n.w / n.scale * 0.5f, n.h / n.scale * 0.5f});
      REQUIRE(u.view().canvas().nodeAt(p) == u.pp().nodeOf(eq));
      const float x0 = n.x, y0 = n.y;
      u.d.drag(p, {p.x + 50.0f, p.y + 30.0f}, 8);
      settle(u);
      CHECK(u.node(eq).x != x0);
      CHECK(u.node(eq).y != y0);
    }
  }
  // Opened: its bands sit on the lane cable inside it (each its own tab strip, drawn over the capsule under its title
  // strip): the title strip takes the press and moves the EQ.
  u.view().setGroupOpen(eq, true);
  settle(u);
  bool innerTabs = false;
  for (const Node& m : u.pp().nodes) innerTabs = innerTabs || (m.capsule == u.pp().nodeOf(eq) && m.maskLanes == 8);
  CHECK(innerTabs);
  for (const double zoom : {0.75, 1.0, 2.0}) {
    CAPTURE(zoom);
    zoomOn(u, eq, zoom);
    const Node& n = u.node(eq);
    // Every point along the title strip: no tab, no column cell.
    for (int k = 1; k < 16; ++k) {
      const Vec2 p = u.view().canvas().toDevice({n.x + n.w * static_cast<float>(k) / 16.0f, n.y + 8.0f});
      if (!u.view().canvas().rect().contains(p)) continue;
      CAPTURE(k);
      CHECK_FALSE(u.view().canvas().laneTabAt(p).valid());
      CHECK_FALSE(u.view().canvas().spreadButtonAt(p).valid());
    }
    const Vec2 p = u.view().canvas().toDevice({n.x + 60.0f, n.y + 8.0f});
    const float x0 = n.x;
    u.d.drag(p, {p.x + 50.0f, p.y + 30.0f}, 8);
    settle(u);
    CHECK(u.node(eq).x != x0);
  }
}

TEST_CASE("info line: a lane tab, All, every Spread cell, the page, a knob of the face and the toolbar say what they are in the status bar's left end; it goes when the pointer leaves") {
  Rig r;
  Ui& u = r.u;
  zoomOn(u, r.vca, 1.0);
  const ProjectCanvas& c = u.view().canvas();
  auto hover = [&](Vec2 p) {
    u.d.move(p);
    u.d.step();
    return infoLine(u);
  };
  CHECK(hover(mid(r.shown(2))).starts_with("Lane 3: processed"));
  CHECK(infoLine(u).find("Double-click: this lane on / off") != std::string::npos);
  CHECK(infoLine(u).find("Right-click") != std::string::npos);
  CHECK(hover(mid(r.shown(4))).starts_with("Lane 5: processed"));  // the next tab: re-read
  CHECK(hover(mid(r.shown(ProjectCanvas::kAllTab))).starts_with("All lanes"));
  const std::pair<SB, const char*> cells[] = {{SB::Tool, "Spread tool — Click"},     {SB::Even, "Even spread — Click"},
                                              {SB::Random, "Random spread — Click"}, {SB::Scatter, "Scatter spread — Click"},
                                              {SB::Clear, "Clear spread — Click"}};
  for (const auto& [b, text] : cells) {
    CAPTURE(text);
    CHECK(hover(mid(r.cell(b))).starts_with(text));
  }
  // The page round the block.
  Rect page{};
  REQUIRE(c.lanePageRect(r.node(), page));
  CHECK(hover({(page.x0 + page.x1) * 0.5f, page.y1 - 2.0f}).find("lane page") != std::string::npos);  // (BR.N: under it)
  // A knob of the module's face (the VCA's dial).
  CHECK_FALSE(hover(u.at(r.vca, {85.0f, 61.0f})).empty());
  // The toolbar's Play button.
  CHECK(hover(u.d.center("main/control-bar/play")).starts_with("Play — "));
  // Out of the window: cleared (the status message, none here, shows).
  u.d.leave();
  u.d.step();
  CHECK(infoLine(u).empty());
  // A status message set while the pointer stays: it shows until the pointer moves onto something else.
  (void)hover(mid(r.shown(2)));
  u.ctx.setStatus("Something happened");
  u.d.step();
  CHECK(infoLine(u) == "Something happened");
  CHECK(hover(mid(r.shown(3))).starts_with("Lane 4"));
  // With the detail view shown, the info view beside it says it (the status line keeps the status message).
  u.ctx.setStatus("");
  u.ctx.setDetailVisible(true);
  settle(u);
  CHECK(hover(mid(r.shown(2))).empty());
  CHECK(u.shell->infoTitle().starts_with("Lane 3"));
}

TEST_CASE("info line: every control of the toolbar has a name and a description") {
  Rig r;
  Ui& u = r.u;
  Widget* bar = u.d.find("main/control-bar");
  REQUIRE(bar != nullptr);
  uint32_t checked = 0;
  for (size_t i = 0; i < bar->childCount(); ++i) {
    Widget& w = bar->child(i);
    if (!w.visible() || dynamic_cast<Control*>(&w) == nullptr || dynamic_cast<Label*>(&w) != nullptr) continue;
    CAPTURE(w.name());
    const IRect rc = w.rect();
    u.d.move({static_cast<float>(rc.x) + static_cast<float>(rc.w) * 0.5f, static_cast<float>(rc.y) + static_cast<float>(rc.h) * 0.5f});
    u.d.step();
    CHECK(infoLine(u).find(" — ") != std::string::npos);
    ++checked;
  }
  CHECK(checked >= 10);
}

namespace {
// A VCA on 8 lanes at `zoom`: lane 3 off, lanes 2 and 5 with their own values, lane 6's page, the Spread column shown
// (the pointer on the page). `info`: the pointer on lane 3's tab instead (the info line names it).
void renderStrip(double zoom, const char* golden, bool info = false) {
  Rig r;
  Ui& u = r.u;
  REQUIRE(u.ctx.store().dispatch(doc::ops::setLaneMask(*u.ctx.doc(), r.vca, 0b100u)->command).ok());
  const doc::DeviceId value = test_blocks::member(*u.ctx.doc(), r.vca, doc::kVcaValueName);
  for (const uint32_t lane : {1u, 4u})
    REQUIRE(u.ctx.store().dispatch(doc::ops::setLaneParam(*u.ctx.doc(), value, lane, 0.3 + 0.1 * lane)->command).ok());
  u.ctx.setLaneTab(ViewContext::LaneTab{r.vca, 5});
  settle(u);
  {
    const Node& n = u.node(r.fan);
    circuit::CircuitCanvas::View v;
    v.zoom = zoom;
    v.x = n.x - 60.0 / zoom;
    v.y = n.y - 200.0 / zoom;
    u.view().canvas().setView(v);
    settle(u);
  }
  Rect page{};
  REQUIRE(u.view().canvas().lanePageRect(r.node(), page));
  u.d.move(info ? mid(r.shown(2)) : Vec2{page.x1 - 2.0f, page.y1 - 2.0f});
  u.d.step();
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

TEST_CASE("render: lane-strip-50 — the strip, the stack and the Spread column at 50 % zoom, in proportion to the module") {
  renderStrip(0.5, "lane-strip-50");
}
TEST_CASE("render: lane-strip-100 — the same at 100 %") { renderStrip(1.0, "lane-strip-100"); }
TEST_CASE("render: lane-strip-200 — the same at 200 %") { renderStrip(2.0, "lane-strip-200"); }
TEST_CASE("render: lane-strip-info — the info line in the status bar names the lane tab under the pointer") {
  renderStrip(1.0, "lane-strip-info", true);
}

// BR.W (bug_reports/2026-12-06_11-55-58, user: "surrounding container should shrink and grow with it so its a constant
// size relative to the object inside"): an S-drag (real key + pointer events) scales the VCA on 8 lanes down to 0.5×
// and up to 2×; at each size its page hugs the block by the same margin times the block's scale (never widened to
// full-size tabs: the face sat in the old, big page's corner), the tabs, the cards and the Spread column scale with it,
// and a tab's centre still picks its lane (hits follow the drawing).
TEST_CASE("lane strip (BR.W): the page, tabs and Spread column scale with an S-resized block — a constant margin round its face") {
  Rig r;
  Ui& u = r.u;
  zoomOn(u, r.vca, 1.0);
  ProjectCanvas& c = u.view().canvas();
  const float z = c.deviceScale();
  // The block's device rect, its page and what sits round it, at the block's scale `k`.
  auto check = [&](float k) {
    CAPTURE(k);
    const Node& n = u.node(r.vca);
    CHECK(n.scale == doctest::Approx(k));
    CHECK(c.laneScale(r.node()) == doctest::Approx(z * k));
    const Vec2 b0 = c.toDevice({n.x, n.y}), b1 = c.toDevice({n.x + n.w, n.y + n.h});
    Rect page{}, all{}, first{};
    REQUIRE(c.lanePageRect(r.node(), page));
    REQUIRE(c.laneTabRect(r.node(), ProjectCanvas::kAllTab, all));
    REQUIRE(c.laneTabRect(r.node(), 0, first));
    const float pad = std::round(5.0f * z * k);
    CHECK(page.x0 == doctest::Approx(std::round(b0.x) - pad));
    CHECK(page.y0 == doctest::Approx(std::round(b0.y) - pad));
    CHECK(page.x1 == doctest::Approx(std::round(b1.x) + pad));  // not widened: the tabs fit the block's own width
    CHECK(page.y1 == doctest::Approx(std::round(b1.y) + pad));
    CHECK(first.y1 - first.y0 == doctest::Approx(std::round(22.0f * z * k)));
    CHECK(all.x0 == doctest::Approx(page.x0 + std::round(4.0f * z * k)));
    CHECK(c.laneTabCellPx(r.node()) == doctest::Approx(std::round(22.0f * z * k)));
    const Rect tool = r.cell(SB::Tool);
    CHECK(tool.x1 - tool.x0 == doctest::Approx(std::round(22.0f * z * k)));
    CHECK(tool.y0 == doctest::Approx(page.y0));
    // A press on lane 4's tab (what is drawn of it) shows lane 4's page; All the master page again.
    u.d.click(mid(r.shown(3)));
    u.d.step();
    CHECK(tabOf(u, r.vca) == std::optional<uint32_t>(3u));
    u.d.click(mid(r.shown(ProjectCanvas::kAllTab)));
    u.d.step();
    CHECK_FALSE(tabOf(u, r.vca).has_value());
  };
  // S + a drag of the block's bottom-right corner (from its centre) by (dx, dy) device px.
  auto sDrag = [&](float dx, float dy) {
    const Node& n = u.node(r.vca);
    const Vec2 m = c.toDevice({n.x + n.w * 0.5f, n.y + n.h * 0.5f});
    u.d.keyDown('s');
    u.d.move(m);
    u.d.down(m, PointerButton::Left);
    for (int i = 1; i <= 4; ++i) u.d.move({m.x + dx * static_cast<float>(i) / 4.0f, m.y + dy * static_cast<float>(i) / 4.0f});
    u.d.up({m.x + dx, m.y + dy}, PointerButton::Left);
    u.d.keyUp('s');
    u.d.advance(1.0);
    settle(u);
  };
  check(1.0f);
  {  // half its size: the corner half a diagonal in
    const Node& n = u.node(r.vca);
    sDrag(-n.w * z * 0.5f, -n.h * z * 0.5f);
  }
  REQUIRE(u.view().blockScale(r.vca) == doctest::Approx(0.5f));
  check(0.5f);
  {  // twice its own size: from 0.5×, the corner three of its (halved) diagonals out (k = k0 · (1 + 3))
    const Node& n = u.node(r.vca);
    sDrag(n.w * z * 3.0f, n.h * z * 3.0f);
  }
  REQUIRE(u.view().blockScale(r.vca) == doctest::Approx(2.0f));
  check(2.0f);
}
