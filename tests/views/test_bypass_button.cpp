// BP.1 (docs/plans/TD.md "BP.1"; ProjectPatchView::bypassButton): the Bypass button on every module face in the circuit
// view, through REAL DISPATCH in the shell's project patch view (pointer and keys through the window):
//   - a stock module's closed face (a Utility) has it in its top-right corner, lit; a click switches the module off
//     (dimmed: veiled, the button at full strength, unlit), one undo step; Ctrl+Z switches it on again;
//   - a module in the selection: the click switches every selected module (one step);
//   - an opened user group (Ctrl+G's capsule) has it in its title strip, left of the panel-window button; a module inside
//     the open group has its own;
//   - atoms and value blocks have none (a user group's inside);
//   - the info line names it ("Bypass (on)");
//   - GOLDENS: bypass-stock-module (on and off) and bypass-user-group (the capsule's strip).
// The compact Math face's hover button: test_math_circuit_area.cpp.
#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <memory>
#include <string>
#include <vector>

#include "../support/blocks.h"
#include "../ui/golden_check.h"
#include "pq/document/devices.h"
#include "pq/document/edit_devices.h"
#include "pq/document/edit_tracks.h"
#include "pq/ui/image.h"
#include "pq/ui/test_driver.h"
#include "pq/views/fake_transport.h"
#include "pq/views/project_patch/project_patch_view.h"
#include "pq/views/shell/shell.h"
#include "views_test_util.h"

using namespace pq;
using namespace pq::ui;
using namespace pq::views;
using namespace pq::views::project_patch;

namespace {

const doc::DeviceLibrary& devLib() {
  static std::unique_ptr<doc::DeviceLibrary> lib = [] {
    auto r = doc::loadDeviceLibrary(std::string(PQ_TEST_DATA_DIR) + "/../stdlib");
    REQUIRE_MESSAGE(r.ok(), (r.ok() ? std::string() : r.error().message));
    return std::move(*r);
  }();
  return *lib;
}

void checkImage(const std::string& name, const Image& img) {
  auto ref = readPng(std::string(PQ_TEST_DATA_DIR) + "/views/golden/" + name + ".png");
  if (!ref) {
    (void)writePng(name + ".actual.png", img);
    FAIL_CHECK("no golden " << name << ": wrote " << name << ".actual.png");
    return;
  }
  ImageDiff d;
  CHECK(pq::ui::test::matchesGolden(name, img, *ref, true, &d));
  MESSAGE(name << ": " << pq::ui::test::describe(d));
}

// An audio track: Utility → Saturator → Utility on its path, the second Utility grouped (Ctrl+G: an opened capsule).
struct BypassUi {
  FakeTransport port;
  ViewContext ctx{port};
  TestDriver d{1600, 900};
  std::unique_ptr<Shell> shell;
  doc::TrackId track;
  doc::DeviceId util, sat, util2, group;

  explicit BypassUi(bool gpu = false) {
    ctx.setDeviceLibrary(&devLib());
    doc::DocumentStore& st = ctx.store();
    auto run = [&](const doc::ops::EditResult& e) {
      REQUIRE_MESSAGE(e.ok(), (e.ok() ? std::string() : e.error().message));
      REQUIRE(st.dispatch(e->command).ok());
      return *e;
    };
    track = run(doc::ops::createTrack(*st.current(), st.ids(), doc::TrackKind::Audio, {}, "Bypass")).tracks.at(0);
    util = test_blocks::addModule(st, track, "utility");
    sat = test_blocks::addModule(st, track, "saturator");
    util2 = test_blocks::addModule(st, track, "utility");
    const doc::DeviceId one[] = {util2};
    group = run(doc::ops::groupInCircuit(st.current(), st.ids(), devLib(), one)).devices.at(0);
    auto s = Shell::create(d.tree(), ctx);
    REQUIRE_MESSAGE(s.ok(), (s.ok() ? "" : s.error().message));
    shell = std::move(*s);
    d.tree().layoutNow();
    if (gpu) REQUIRE(d.enableGpu().ok());
    view().setPushAnimated(false);
    view().setShown(true, false);
    view().canvas().setCablesAnimated(false);
    d.tree().layoutNow();
    look(util);
    d.tree().setFocus(&view().canvas());
  }
  ~BypassUi() { d.tree().setRoot(std::make_unique<Widget>()); }
  ProjectPatchView& view() const {
    ProjectPatchView* v = findProjectPatch(*shell);
    REQUIRE(v != nullptr);
    return *v;
  }
  ProjectCanvas& canvas() const { return view().canvas(); }
  uint32_t nodeOf(doc::DeviceId id) const {
    const uint32_t n = view().patch().nodeOf(id);
    REQUIRE(n != kNone);
    return n;
  }
  const Node& node(doc::DeviceId id) const { return view().patch().nodes[nodeOf(id)]; }
  void look(doc::DeviceId id) {
    const Node& n = node(id);
    circuit::CircuitCanvas::View v;
    v.zoom = 1.0;
    v.x = n.x - 60.0;
    v.y = n.y - 60.0;
    canvas().setView(v);
    d.tree().layoutNow();
    d.step();
  }
  // The centre of module `id`'s Bypass button (device px).
  Vec2 button(doc::DeviceId id) const {
    LaneRect r;
    REQUIRE(view().bypassButton(node(id), r));
    return canvas().toDevice({(r.x0 + r.x1) * 0.5f, (r.y0 + r.y1) * 0.5f});
  }
  bool active(doc::DeviceId id) const { return doc::findDevice(*ctx.doc(), id).device->active; }
  size_t history() const { return ctx.store().history().cursor(); }
  // The canvas region round a world rect (device px of the driver's image).
  Image shot(float x0, float y0, float x1, float y1) {
    d.advance(0.3);
    auto img = d.render();
    REQUIRE_MESSAGE(img.ok(), (img.ok() ? "" : img.error().message));
    const IRect cr = canvas().rect();
    const Vec2 a = canvas().toDevice({x0, y0}), b = canvas().toDevice({x1, y1});
    const int32_t ix0 = std::clamp(static_cast<int32_t>(std::floor(a.x)), cr.x, cr.right());
    const int32_t iy0 = std::clamp(static_cast<int32_t>(std::floor(a.y)), cr.y, cr.bottom());
    const int32_t ix1 = std::clamp(static_cast<int32_t>(std::ceil(b.x)), ix0 + 1, cr.right());
    const int32_t iy1 = std::clamp(static_cast<int32_t>(std::ceil(b.y)), iy0 + 1, cr.bottom());
    Image out;
    out.width = static_cast<uint32_t>(ix1 - ix0);
    out.height = static_cast<uint32_t>(iy1 - iy0);
    out.rgba.resize(size_t{out.width} * out.height * 4);
    for (uint32_t y = 0; y < out.height; ++y)
      for (uint32_t x = 0; x < out.width; ++x) {
        const uint8_t* p = img->pixel(static_cast<uint32_t>(ix0) + x, static_cast<uint32_t>(iy0) + y);
        std::copy(p, p + 4, out.pixel(x, y));
      }
    return out;
  }
};

}  // namespace

TEST_CASE("BP.1 bypass button (real dispatch): a click on a stock module's button switches it off (dimmed), one undo step; "
          "Ctrl+Z switches it on") {
  BypassUi u;
  const Node n = u.node(u.util);  // (a copy: the model is rebuilt by every edit)
  CHECK(n.bypassable);
  CHECK_FALSE(n.bypassHover);
  LaneRect r;
  REQUIRE(u.view().bypassButton(n, r));
  CHECK(r.x1 <= n.x + n.w);  // in the face's top-right corner
  CHECK(r.x0 >= n.x + n.w * 0.5f);
  CHECK(r.y0 >= n.y);
  CHECK(r.y1 <= n.y + n.h * 0.5f);
  const Vec2 at = u.button(u.util);
  u.d.move(at);
  u.d.step();
  CHECK(u.canvas().info().title == "Bypass (on)");
  const size_t h0 = u.history();
  u.d.click(at);
  u.d.step();
  CHECK_FALSE(u.active(u.util));
  CHECK_FALSE(u.node(u.util).active);  // the face draws veiled (dimmed)
  CHECK(u.active(u.sat));
  CHECK(u.history() == h0 + 1);
  CHECK(u.d.press("Ctrl+Z") == KeyResult::Action);
  u.d.step();
  CHECK(u.active(u.util));
  CHECK(u.history() == h0);
  // A press elsewhere on the face is the face's: no bypass.
  u.d.click(u.canvas().toDevice({n.x + 8.0f, n.y + n.h - 8.0f}));
  u.d.step();
  CHECK(u.active(u.util));
}

TEST_CASE("BP.1 bypass button (real dispatch): on a selected module it switches the whole selection, one undo step") {
  BypassUi u;
  const ProjectScene& sc = u.view().scene();
  const uint32_t sel[] = {sc.sceneNode[u.nodeOf(u.util)], sc.sceneNode[u.nodeOf(u.sat)]};
  REQUIRE(sel[0] != kNone);
  REQUIRE(sel[1] != kNone);
  u.canvas().select(sel, {});
  u.d.step();
  const size_t h0 = u.history();
  u.d.click(u.button(u.sat));
  u.d.step();
  CHECK_FALSE(u.active(u.util));
  CHECK_FALSE(u.active(u.sat));
  CHECK(u.history() == h0 + 1);
  // Not in the selection: only that module.
  u.d.click(u.button(u.util2));
  u.d.step();
  CHECK_FALSE(u.active(u.util2));
  CHECK(u.active(u.group));
  CHECK(u.history() == h0 + 2);
}

TEST_CASE("BP.1 bypass button (real dispatch): an opened user group has it in its title strip; a module inside it has its "
          "own; atoms and value blocks have none") {
  BypassUi u;
  const Node& g = u.node(u.group);
  REQUIRE(g.group);
  REQUIRE(g.groupOpen);
  LaneRect r;
  REQUIRE(u.view().bypassButton(g, r));
  const LaneRect p = ProjectPatchView::panelButtonRect(g);
  CHECK(r.x1 <= p.x0);  // left of the panel-window button
  CHECK(r.y0 == doctest::Approx(p.y0));
  u.look(u.group);
  const size_t h0 = u.history();
  u.d.click(u.button(u.group));
  u.d.step();
  CHECK_FALSE(u.active(u.group));
  CHECK(u.active(u.util2));
  CHECK(u.history() == h0 + 1);
  // The module inside the open group: its own button.
  u.d.click(u.button(u.util2));
  u.d.step();
  CHECK_FALSE(u.active(u.util2));
  // No atom or value block carries one (the Utility's inside: its value blocks).
  for (const Node& n : u.view().patch().nodes) {
    if (n.kind != NodeKind::Device || !n.device.valid()) continue;
    const doc::Device* dv = doc::findDevice(*u.ctx.doc(), n.device).device;
    REQUIRE(dv != nullptr);
    CHECK(n.bypassable == (!doc::isAtomDevice(*dv) && !doc::isValueDevice(*dv)));
  }
}

TEST_CASE("render: bypass-stock-module (on, off) and bypass-user-group (BP.1: the button on a face's corner and in a "
          "capsule's strip)") {
  BypassUi u(true);
  {
    const Node n = u.node(u.util);
    const float x0 = n.x - 12.0f, y0 = n.y - 12.0f, x1 = n.x + n.w + 12.0f, y1 = n.y + n.h + 12.0f;
    checkImage("bypass-stock-module", u.shot(x0, y0, x1, y1));
    u.d.click(u.button(u.util));
    u.d.move(u.canvas().toDevice({n.x - 40.0f, n.y - 40.0f}));  // (the pointer off it)
    u.d.step();
    REQUIRE_FALSE(u.active(u.util));
    checkImage("bypass-stock-module-off", u.shot(x0, y0, x1, y1));
  }
  u.look(u.group);
  {
    const Node g = u.node(u.group);
    checkImage("bypass-user-group", u.shot(g.x + g.w - 140.0f, g.y - 8.0f, g.x + g.w + 8.0f, g.y + 40.0f));
  }
}
