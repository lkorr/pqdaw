// MX.11 (docs/plans/MX.md "MX.11"; pq/views/project_patch/project_patch.h Node "CIRCUIT AREAS"): the circuit area on
// the Math face — a Math module of more than one operation holds its interior IN its face, real blocks fitted into the
// area; zoomed out a miniature, zoomed in editable in place. Everything through REAL DISPATCH in the shell's project
// patch view (pointer and keys through the window), each edit then undone:
//   - at the face's normal size a press on the area is the face's: it selects the Math module, types nothing into an
//     inner equation, and no inner jack takes a cable;
//   - zoomed in (Ctrl+wheel over the area), a cable dragged from one inner module's Out onto another's input changes
//     the outer equation (MX.9's sync), as do deleting an inner module (click it, Delete) and typing an inner
//     module's equation; Tab adds a node into the Math group;
//   - an inner module given an equation of several operations shows its own area (two levels);
//   - level of detail: under the area's detail zoom its inner faces are boxes (not painted, not laid out), from it they
//     are painted; inner modules carry no trace taps.
//   - GOLDENS: the face at zoom 1 with its area, the area zoomed in, two levels, each at 1x and 2x.
#include <doctest/doctest.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "../ui/golden_check.h"
#include "pq/document/devices.h"
#include "pq/document/edit_devices.h"
#include "pq/document/edit_modules.h"
#include "pq/document/edit_tracks.h"
#include "pq/document/modules_eq.h"
#include "pq/document/modules_math.h"
#include "pq/document/math_expr.h"
#include "pq/ui/image.h"
#include "pq/ui/test_driver.h"
#include "pq/views/circuit/node_catalog.h"
#include "pq/views/circuit/node_menu.h"
#include "pq/views/fake_transport.h"
#include "pq/views/panel/group_panel_face.h"
#include "pq/views/panel/math_equation.h"
#include "pq/views/panel/math_program_editor.h"
#include "pq/views/project_patch/project_patch_view.h"
#include "pq/views/shell/shell.h"
#include "views_test_util.h"

using namespace pq;
using namespace pq::ui;
using namespace pq::views;
using namespace pq::views::project_patch;

namespace {

// 1 - B, A * D, sin(C), D + F: four inner modules (math_expr.h mathExprModules).
constexpr std::string_view kEquation = "A * (1 - B) + sin(C)";

const doc::DeviceLibrary& devLib() {
  static std::unique_ptr<doc::DeviceLibrary> lib = [] {
    auto r = doc::loadDeviceLibrary(std::string(PQ_TEST_DATA_DIR) + "/../stdlib");
    REQUIRE_MESSAGE(r.ok(), (r.ok() ? std::string() : r.error().message));
    return std::move(*r);
  }();
  return *lib;
}

doc::DeviceId buildMath(doc::DocumentStore& st, std::string_view equation) {
  auto run = [&](const doc::ops::EditResult& e) {
    REQUIRE_MESSAGE(e.ok(), (e.ok() ? std::string() : e.error().message));
    REQUIRE(st.dispatch(e->command).ok());
    return *e;
  };
  const doc::TrackId track = run(doc::ops::createTrack(*st.current(), st.ids(), doc::TrackKind::Midi, {}, "Math")).tracks.at(0);
  doc::IdSource local;
  doc::MathRoles l;
  const doc::ops::Edit e = run(doc::ops::pasteBlocks(*st.current(), st.ids(), track, doc::mathBlocks(local, {}, &l)));
  const doc::DeviceId g = e.devices.at(l.group.value - 1);
  (void)run(doc::ops::setMathEquation(*st.current(), st.ids(), g, equation));
  return g;
}

std::string equationOf(const doc::Project& p, doc::DeviceId g) {
  const std::optional<doc::MathInfo> mi = doc::mathInfo(p, g);
  return mi ? mi->equation : std::string();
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

struct AreaUi {
  FakeTransport port;
  ViewContext ctx{port};
  TestDriver d;
  std::unique_ptr<Shell> shell;
  doc::DeviceId g;

  explicit AreaUi(std::string_view equation = kEquation, uint32_t w = 1600, uint32_t h = 900, float scale = 1.0f) : d(w, h, scale) {
    ctx.setDeviceLibrary(&devLib());
    g = buildMath(ctx.store(), equation);
    auto s = Shell::create(d.tree(), ctx);
    REQUIRE_MESSAGE(s.ok(), (s.ok() ? "" : s.error().message));
    shell = std::move(*s);
    d.tree().layoutNow();
    view().setPushAnimated(false);
    view().setShown(true, false);
    view().canvas().setCablesAnimated(false);
    d.tree().layoutNow();
    look(1.0);
    d.tree().setFocus(&view().canvas());
  }
  ~AreaUi() { d.tree().setRoot(std::make_unique<Widget>()); }
  ProjectPatchView& view() const {
    ProjectPatchView* v = findProjectPatch(*shell);
    REQUIRE(v != nullptr);
    return *v;
  }
  ProjectCanvas& canvas() const { return view().canvas(); }
  const ProjectPatch& pp() const { return view().patch(); }
  uint32_t owner() const {
    const uint32_t n = pp().nodeOf(g);
    REQUIRE(n != kNone);
    return n;
  }
  const Node& node() const { return pp().nodes[owner()]; }
  std::string equation() const { return equationOf(*ctx.doc(), g); }
  size_t history() const { return ctx.store().history().cursor(); }
  // The view at `zoom` with the Math module's top-left 40 units in.
  void look(double zoom) {
    const Node& n = node();
    circuit::CircuitCanvas::View v;
    v.zoom = zoom;
    v.x = n.x - 40.0;
    v.y = n.y - 40.0;
    canvas().setView(v);
    d.tree().layoutNow();
    d.step();
  }
  // The inner module (a kid of `area`'s node; the outer module's by default) whose equation is `eq`.
  uint32_t kid(std::string_view eq, uint32_t area = kNone) const {
    const Node& o = pp().nodes[area == kNone ? owner() : area];
    for (const uint32_t k : o.areaKids)
      if (equationOf(*ctx.doc(), pp().nodes[k].device) == eq) return k;
    FAIL("no inner module " << eq);
    return kNone;
  }
  Vec2 dev(graph::Point2 w) const { return canvas().toDevice(w); }
  Vec2 local(uint32_t n, Vec2 l) const {
    const Node& k = pp().nodes[n];
    return dev({k.x + l.x * k.scale, k.y + l.y * k.scale});
  }
  // MX.18: the middle of an inner module's round face (one operation): a press there is the block's, a double-click
  // opens its one-line bubble.
  Vec2 mid(uint32_t n) const { return local(n, {doc::kMathOpMargin + doc::kMathOpDiameter * 0.5f, doc::kMathOpLabelH + doc::kMathOpDiameter * 0.5f}); }
  // MX.18: the bubble on inner module `n`'s equation (a double-click on its round face), the text erased, `eq` typed, Enter.
  void retype(uint32_t n, std::string_view eq) {
    d.doubleClick(mid(n));
    d.step();
    panel::MathProgramEditor* ed = panel::mathProgramEditorOf(canvas());
    REQUIRE(ed != nullptr);
    for (size_t i = ed->text().size(); i-- > 0;) d.press("Backspace");
    d.type(eq);
    d.press("Enter");
    d.step();
  }
  Vec2 outJack(uint32_t n) const { return dev(canvas().portWorld(n, 0, false)); }
  Vec2 inJack(uint32_t n) const { return dev(canvas().portWorld(n, static_cast<uint32_t>(pp().nodes[n].mainIn), true)); }
  // Ctrl+wheel over the area's centre until what is inside shows at `scale` on screen (the area editable: ≥ 0.75).
  void zoomIn(double scale = 1.0) {
    const Node& o = node();
    const Vec2 at = dev({o.areaX + o.areaW * 0.5f, o.areaY + o.areaH * 0.5f});
    for (int i = 0; i < 80 && canvas().view().zoom * node().areaScale < scale; ++i) {
      const double z0 = canvas().view().zoom;
      d.wheel(at, 1.0f, 0.0f, mod::kCtrl);
      d.step();
      REQUIRE(canvas().view().zoom > z0);  // (a notch up zooms in)
    }
    REQUIRE(canvas().view().zoom * node().areaScale >= scale);
    d.advance(0.3);  // (the zoom settles: faces laid out at it)
  }
};

}  // namespace

TEST_CASE("MX.11 circuit area: a Math module of several operations holds its inner modules as real blocks in its face's "
          "area — sockets for its letters, Out on the right, every inner module compact (no trace tap)") {
  AreaUi u;
  const Node& o = u.node();
  REQUIRE(o.circuit);
  REQUIRE(o.groupPanel);
  CHECK(o.areaKids.size() == 4);
  REQUIRE(o.areaIn != kNone);
  REQUIRE(o.areaOut != kNone);
  // The letters' sockets on the area's left edge (A, B, C: each feeds an inner module), Out on its right edge.
  const Node& in = u.pp().nodes[o.areaIn];
  CHECK(in.outputs.size() == 3);
  CHECK(in.x == doctest::Approx(o.areaX));
  CHECK(u.pp().nodes[o.areaOut].x == doctest::Approx(o.areaX + o.areaW));
  // Inside the area, inside the face; scaled down to fit (never above the face's own scale).
  for (const uint32_t k : o.areaKids) {
    const Node& n = u.pp().nodes[k];
    CHECK(n.capsule == u.owner());
    CHECK(n.x >= o.areaX - 0.01f);
    CHECK(n.x + n.w <= o.areaX + o.areaW + 0.01f);
    CHECK(n.y >= o.areaY - 0.01f);
    CHECK(n.y + n.h <= o.areaY + o.areaH + 0.01f);
    CHECK(n.scale == doctest::Approx(o.areaScale));
    const doc::Device* d = doc::findDevice(*u.ctx.doc(), n.device).device;
    REQUIRE(d != nullptr);
    REQUIRE(d->hasPanel());
    CHECK(doc::panelTaps(*d->panel).empty());  // no trace tap inside
  }
  CHECK(o.areaScale < 1.0f);
  // Every inner wire is drawn: the cables of the circuit (sides → modules → Out) are edges of the model.
  size_t inner = 0;
  for (const Edge& e : u.pp().edges)
    if (u.pp().nodes[e.from].capsule == u.owner() && u.pp().nodes[e.to].capsule == u.owner()) ++inner;
  CHECK(inner >= 6);  // B→1-A, A→A*B, (1-A)→A*B, C→sin, A*B→+, sin→+, +→Out
  CHECK(checkAgainstGraph(u.pp(), *u.ctx.doc(), *u.view().lowered()) == "");
}

TEST_CASE("MX.11 circuit area at the face's normal size: a press on it is the face's — it selects the module, types into "
          "no inner equation, takes no cable onto an inner jack; nothing changes — real dispatch") {
  AreaUi u;
  // (MX.18: the inner modules are round faces, so the area is drawn larger than before; under the edit zoom whatever
  // the face's size.)
  u.look(0.6 * metrics::kAreaEditZoom / u.node().areaScale);
  REQUIRE(u.canvas().view().zoom * u.node().areaScale < metrics::kAreaEditZoom);
  const size_t h0 = u.history();
  const std::string eq0 = u.equation();
  const uint32_t sine = u.kid("sin(C)");
  // The inner module's face: the press is the outer module's (its node), and no bubble opens.
  const Vec2 box = u.mid(sine);
  CHECK(u.canvas().nodeAt(box) == u.owner());
  u.d.click(box);
  u.d.step();
  CHECK(u.view().selectedDevices() == std::vector<doc::DeviceId>{u.g});
  CHECK(panel::mathProgramEditorOf(u.canvas()) == nullptr);
  CHECK(u.history() == h0);
  CHECK(u.equation() == eq0);
  // An inner jack is no pin at this size.
  const ProjectCanvas::PinHit hit = u.canvas().pinAt(u.inJack(u.kid("D + F")));
  CHECK((!hit.valid() || u.pp().nodes[hit.node].capsule != u.owner()));
  // A drag from an inner Out jack moves the module (a nudge, view state), wires nothing.
  const Node before = u.node();
  u.d.drag(u.outJack(u.kid("A * D")), u.outJack(u.kid("sin(C)")), 6);
  u.d.step();
  CHECK(u.history() == h0);
  CHECK(u.equation() == eq0);
  CHECK((u.node().x != before.x || u.node().y != before.y));
}

TEST_CASE("MX.11 circuit area zoomed in: a cable dragged between two inner modules rewrites the outer equation (one undo "
          "step); undo restores — real dispatch") {
  AreaUi u;
  u.zoomIn();
  const std::string eq0 = u.equation();
  const size_t h0 = u.history();
  const uint32_t from = u.kid("sin(C)"), to = u.kid("1 - B");
  // The jacks take the pointer now.
  const ProjectCanvas::PinHit src = u.canvas().pinAt(u.outJack(from));
  REQUIRE(src.valid());
  CHECK(src.node == from);
  u.d.drag(u.outJack(from), u.inJack(to), 10);
  u.d.step();
  CHECK(u.history() == h0 + 1);
  const std::string eq1 = u.equation();
  CHECK(eq1 != eq0);
  CHECK(doc::parseMathExpr(eq1).has_value());
  CHECK(eq1.find("sin(C)") != std::string::npos);
  MESSAGE("after the cable: " << eq1);
  REQUIRE(u.ctx.store().undo());
  u.d.step();
  CHECK(u.equation() == eq0);
}

TEST_CASE("MX.11 circuit area zoomed in: an inner module selected and deleted rewrites the outer equation (its input "
          "there reads its typed value); undo restores — real dispatch") {
  AreaUi u;
  u.zoomIn();
  const std::string eq0 = u.equation();
  const size_t h0 = u.history();
  const uint32_t sine = u.kid("sin(C)");
  const doc::DeviceId sd = u.pp().nodes[sine].device;
  // A press on its round face (MX.18: the press is the block's) selects it.
  const Vec2 frame = u.mid(sine);
  REQUIRE(u.canvas().nodeAt(frame) == sine);
  u.d.click(frame);
  u.d.step();
  REQUIRE(u.view().selectedDevices() == std::vector<doc::DeviceId>{sd});
  u.d.press("Delete");
  u.d.step();
  CHECK(u.history() == h0 + 1);
  CHECK(doc::findDevice(*u.ctx.doc(), sd).device == nullptr);
  const std::string eq1 = u.equation();
  CHECK(eq1 != eq0);
  CHECK(eq1.find("sin") == std::string::npos);
  MESSAGE("after the delete: " << eq1);
  REQUIRE(u.ctx.store().undo());
  u.d.step();
  CHECK(u.equation() == eq0);
  CHECK(doc::findDevice(*u.ctx.doc(), sd).device != nullptr);
}

TEST_CASE("MX.11 circuit area zoomed in: an inner module's equation typed in its box rewrites the outer equation; one "
          "with several operations gets its own area (two levels); undo restores — real dispatch") {
  AreaUi u;
  u.zoomIn();
  const std::string eq0 = u.equation();
  const size_t h0 = u.history();
  const uint32_t sine = u.kid("sin(C)");
  u.retype(sine, "cos(C)");  // (MX.18: its round face's one-line bubble)
  CHECK(u.history() == h0 + 1);
  CHECK(u.equation() == "A * (1 - B) + cos(C)");
  // Two operations inside: that module holds its own area, its two modules in it.
  u.retype(u.kid("cos(C)"), "cos(2 * C)");
  CHECK(u.history() == h0 + 2);
  CHECK(u.equation() == "A * (1 - B) + cos(2 * C)");
  const uint32_t nested = u.kid("cos(2 * C)");
  CHECK(u.pp().nodes[nested].circuit);
  CHECK(u.pp().nodes[nested].areaKids.size() == 2);
  CHECK(u.pp().nodes[nested].areaScale < u.node().areaScale);
  CHECK(checkAgainstGraph(u.pp(), *u.ctx.doc(), *u.view().lowered()) == "");
  REQUIRE(u.ctx.store().undo());
  REQUIRE(u.ctx.store().undo());
  u.d.step();
  CHECK(u.equation() == eq0);
}

TEST_CASE("MX.15 / MX.18 circuit area zoomed in: a delay module is the round face z^-1000; a double-click opens its "
          "one-line bubble, A[-250] typed there rewrites the outer equation (one undo step); a refused n changes nothing "
          "— real dispatch") {
  AreaUi u("A + 0.5 * y[-1000]");
  u.zoomIn();
  const size_t h0 = u.history();
  const uint32_t delay = u.kid("B[-1000]");
  CHECK(u.pp().nodes[delay].mathOp);
  {
    const doc::Device& dv = *doc::findDevice(*u.ctx.doc(), u.pp().nodes[delay].device).device;
    REQUIRE(dv.hasPanel());
    CHECK(dv.panel->find(2)->text(doc::kMathOpField, "") == "z");
    CHECK(dv.panel->find(2)->text(doc::kMathOpAfterField, "") == "-1000");
  }
  // The circle's middle (the round face: kMathOpMargin + its radius across, its radius down).
  const Vec2 mid = u.local(delay, {doc::kMathOpMargin + doc::kMathOpDiameter * 0.5f, doc::kMathOpLabelH + doc::kMathOpDiameter * 0.5f});
  u.d.doubleClick(mid);
  u.d.step();
  panel::MathProgramEditor* ed = panel::mathProgramEditorOf(u.canvas());
  REQUIRE(ed != nullptr);
  CHECK(ed->oneLine());
  CHECK(ed->text() == "B[-1000]");
  for (size_t k = 0; k < 12; ++k) u.d.press("Backspace");
  u.d.type("B[-70000]");  // (past the cap: refused, the bubble stays open)
  u.d.press("Enter");
  u.d.step();
  CHECK(u.history() == h0);
  CHECK(u.equation() == "A + 0.5 * y[-1000]");
  REQUIRE(panel::mathProgramEditorOf(u.canvas()) != nullptr);
  for (size_t k = 0; k < 12; ++k) u.d.press("Backspace");
  u.d.type("B[-250]");
  u.d.press("Enter");
  u.d.step();
  CHECK(panel::mathProgramEditorOf(u.canvas()) == nullptr);
  CHECK(u.history() == h0 + 1);
  CHECK(u.equation() == "A + 0.5 * y[-250]");
  REQUIRE(u.ctx.store().undo());
  u.d.step();
  CHECK(u.equation() == "A + 0.5 * y[-1000]");
}

TEST_CASE("MX.11 circuit area zoomed in: Tab over the area adds the chosen node INTO the Math module — real dispatch") {
  AreaUi u;
  u.zoomIn();
  const size_t members0 = doc::groupMembers(doc::findDevice(*u.ctx.doc(), u.g).track->devices, u.g).size();
  const std::string eq0 = u.equation();
  const Node& o = u.node();
  // Empty room in the area on the canvas: no block, pin or cable under it (only the Math module's face).
  const ui::IRect cr = u.canvas().rect();
  std::optional<Vec2> spot;
  for (float fy = 0.95f; fy > 0.05f && !spot; fy -= 0.05f)
    for (float fx = 0.05f; fx < 0.95f && !spot; fx += 0.05f) {
      const Vec2 q = u.dev({o.areaX + o.areaW * fx, o.areaY + o.areaH * fy});
      if (q.x < static_cast<float>(cr.x) + 4.0f || q.y < static_cast<float>(cr.y) + 4.0f || q.x > static_cast<float>(cr.right()) - 4.0f ||
          q.y > static_cast<float>(cr.bottom()) - 4.0f)
        continue;
      const circuit::CanvasHit h = u.canvas().hitTest(q);
      if (h.kind == circuit::CanvasHit::Kind::Node && h.index == u.view().scene().sceneNode[u.owner()] && u.canvas().nodeAt(q) == u.owner())
        spot = q;
    }
  REQUIRE(spot.has_value());
  const Vec2 at = *spot;
  CHECK(u.canvas().areaAt(u.canvas().toWorld(at)) == u.owner());
  u.d.move(at);
  REQUIRE(u.d.press("Tab") == KeyResult::Widget);
  u.d.step();
  circuit::NodeMenu* m = nullptr;
  for (size_t i = u.shell->overlay().childCount(); i-- > 0 && m == nullptr;)
    m = dynamic_cast<circuit::NodeMenu*>(&u.shell->overlay().child(i));
  REQUIRE(m != nullptr);
  int32_t row = -1;
  for (int32_t i = 0; i < static_cast<int32_t>(m->rows().size()) && row < 0; ++i) {
    const circuit::NodeMenu::Row& r = m->rows()[static_cast<size_t>(i)];
    if (r.kind == circuit::NodeMenu::Row::Kind::Entry && m->catalog().entries[r.entry].name == "VCA") row = i;
  }
  REQUIRE(row >= 0);
  m->setHighlighted(row);
  REQUIRE(u.d.press("Return") == KeyResult::Widget);
  u.d.step();
  u.view().sync();
  INFO("status: " << u.ctx.status());
  const auto members = doc::groupMembers(doc::findDevice(*u.ctx.doc(), u.g).track->devices, u.g);
  CHECK(members.size() == members0 + 1);
  // (Not cabled: the circuit's text stays.)
  CHECK(u.equation() == eq0);
  CHECK(u.node().areaKids.size() == 5);
}

TEST_CASE("MX.11 circuit area level of detail: under its detail zoom its inner faces are boxes — not painted, not laid "
          "out —; from it they are painted (MX.18: round faces from the sketch zoom)") {
  AreaUi u;
  REQUIRE(u.d.enableGpu().ok());
  auto panels = [&] {
    u.canvas().markDirty();
    REQUIRE(u.d.render().ok());
    return u.canvas().stats().panelsPainted;
  };
  auto innerShown = [&] {
    size_t n = 0;
    for (const uint32_t k : u.node().areaKids) n += u.canvas().faceVisible(u.view().scene().sceneNode[k]) ? 1u : 0u;
    return n;
  };
  // Under the sketch zoom: outlines, no faces (no layout, tiles or polls).
  u.look(0.8 * metrics::kAreaSketchZoom / u.node().areaScale);
  const uint32_t far = panels();
  CHECK(innerShown() == 0);
  // MX.18: from the sketch zoom on a round face (one operation) is its face — the same circle, smaller.
  u.look(0.5 * metrics::kAreaDetailZoom / u.node().areaScale);
  REQUIRE(u.canvas().view().zoom * u.node().areaScale < metrics::kAreaDetailZoom);
  CHECK(innerShown() == 4);
  u.look(1.0);
  u.zoomIn(metrics::kAreaDetailZoom * 1.2);
  u.look(u.canvas().view().zoom);  // (BR.Y: the detail zoom is 0.75 now, not 0.3 — the area is larger on screen: the view back on the module)
  CHECK(innerShown() == 4);
  CHECK(panels() >= 5);  // the Math face and its four inner faces
  (void)far;
}

TEST_CASE("MX.11 circuit area: the frame of a patch with a 20-operation Math module zoomed out vs a one-operation one "
          "(the same face without an area)" * doctest::test_suite("perf")) {
  const std::string big = "sin(A) * cos(B) + tanh(A * B) - abs(C) * (1 - D) + min(A, B) * max(C, D) + sqrt(abs(A)) + B * C * D";
  REQUIRE(doc::mathExprModules(*doc::parseMathExpr(big)).nodes.size() >= 20);
  auto frameMs = [&](std::string_view eq) {
    AreaUi u(eq);
    REQUIRE(u.d.enableGpu().ok());
    u.look(1.0);
    std::vector<double> ms;
    for (int i = 0; i < 40; ++i) {
      u.canvas().markDirty();
      const auto t0 = std::chrono::steady_clock::now();
      REQUIRE(u.d.render().ok());
      ms.push_back(std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count());
    }
    std::sort(ms.begin(), ms.end());
    size_t inner = 0;
    for (const uint32_t k : u.node().areaKids) inner += u.canvas().faceVisible(u.view().scene().sceneNode[k]) ? 1u : 0u;
    // (MX.18: every inner module is a round face, drawn as its face from the sketch zoom on; outlines under it)
    CHECK(inner == (u.canvas().view().zoom * u.node().areaScale >= metrics::kAreaSketchZoom ? u.node().areaKids.size() : 0u));
    return std::pair{ms[20], u.canvas().stats().panelsPainted};
  };
  const auto [leaf, leafPanels] = frameMs("A * B");
  const auto [area, areaPanels] = frameMs(big);
  MESSAGE("canvas frame at zoom 1 (median of 40): one-operation face " << leaf << " ms (" << leafPanels << " panels), 20-operation "
                                                                        << "face with its area " << area << " ms (" << areaPanels << " panels)");
}

TEST_CASE("render: math-area-face / -zoomed / -nested (MX.11: the face at zoom 1 with its circuit area, the area zoomed "
          "in, an inner module of two operations with its own area), 1x and 2x") {
  for (const float s : {1.0f, 2.0f}) {
    const std::string sfx = s == 1.0f ? "-1x" : "-2x";
    AreaUi u(kEquation, static_cast<uint32_t>(1200 * s), static_cast<uint32_t>(800 * s), s);
    REQUIRE(u.d.enableGpu().ok());
    // The canvas region round a world rect, in device px (the driver's image).
    auto shot = [&](float x0, float y0, float x1, float y1) {
      u.d.advance(0.3);
      auto img = u.d.render();
      REQUIRE_MESSAGE(img.ok(), (img.ok() ? "" : img.error().message));
      const ui::IRect cr = u.canvas().rect();
      const Vec2 a = u.dev({x0, y0}), b = u.dev({x1, y1});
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
    };
    {
      const Node& o = u.node();
      checkImage("math-area-face" + sfx, shot(o.x - 16.0f, o.y - 16.0f, o.x + o.w + 16.0f, o.y + o.h + 16.0f));
    }
    u.zoomIn(1.0);
    {
      const Node& o = u.node();
      checkImage("math-area-zoomed" + sfx, shot(o.areaX - 8.0f * o.areaScale, o.areaY - 8.0f * o.areaScale,
                                                 o.areaX + o.areaW + 8.0f * o.areaScale, o.areaY + o.areaH + 8.0f * o.areaScale));
    }
    // An inner module of two operations (typed through its box), the view on it.
    u.retype(u.kid("sin(C)"), "sin(2 * C)");  // (MX.18: its round face's one-line bubble)
    const uint32_t nested = u.kid("sin(2 * C)");
    REQUIRE(u.pp().nodes[nested].circuit);
    {
      // The view centred on it, zoomed so its own area's inside is drawn in full.
      const Node& n = u.pp().nodes[nested];
      circuit::CircuitCanvas::View v;
      v.zoom = 0.9 / n.areaScale;  // (its inner blocks drawn in full; the glyphs of its own face not huge)
      const ui::IRect cr = u.canvas().rect();
      v.x = n.x + n.w * 0.5 - cr.w / (2.0 * v.zoom * s);
      v.y = n.y + n.h * 0.5 - cr.h / (2.0 * v.zoom * s);
      u.canvas().setView(v);
      u.d.tree().layoutNow();
      u.d.step();
      const Node& m = u.pp().nodes[u.kid("sin(2 * C)")];
      checkImage("math-area-nested" + sfx, shot(m.x - 8.0f * m.scale, m.y - 8.0f * m.scale, m.x + m.w + 8.0f * m.scale, m.y + m.h + 8.0f * m.scale));
    }
  }
}

TEST_CASE("BP.1 bypass button on an inner module (MX.18: its round face; real dispatch): it shows while the pointer is over the inner module; a "
          "click bypasses that module, one undo step; render math-area-bypass-hover-1x") {
  AreaUi u(kEquation, 1200, 800, 1.0f);
  REQUIRE(u.d.enableGpu().ok());
  u.zoomIn(1.0);
  const uint32_t k = u.kid("sin(C)");
  const Node n = u.pp().nodes[k];  // (a copy: the model is rebuilt by every edit)
  CHECK(n.bypassable);
  CHECK(n.bypassHover);  // a round face: no header, the button on hover
  CHECK_FALSE(u.node().bypassHover);  // the outer face: always
  LaneRect r;
  REQUIRE(u.view().bypassButton(n, r));
  const Vec2 at = u.dev({(r.x0 + r.x1) * 0.5f, (r.y0 + r.y1) * 0.5f});
  u.d.move(at);
  u.d.step();
  CHECK(u.canvas().info().title == "Bypass (on)");
  {
    u.d.advance(0.3);
    auto img = u.d.render();
    REQUIRE_MESSAGE(img.ok(), (img.ok() ? "" : img.error().message));
    const Vec2 a = u.dev({n.x - 6.0f * n.scale, n.y - 6.0f * n.scale}), b = u.dev({n.x + n.w + 6.0f * n.scale, n.y + n.h + 6.0f * n.scale});
    const ui::IRect cr = u.canvas().rect();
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
    checkImage("math-area-bypass-hover-1x", out);
  }
  const size_t h0 = u.history();
  const std::string eq = u.equation();
  u.d.click(at);
  u.d.step();
  CHECK_FALSE(doc::findDevice(*u.ctx.doc(), n.device).device->active);
  CHECK(u.history() == h0 + 1);
  CHECK(u.d.press("Ctrl+Z") == KeyResult::Action);
  u.d.step();
  CHECK(doc::findDevice(*u.ctx.doc(), n.device).device->active);
  CHECK(u.equation() == eq);
}

TEST_CASE("render: math-area-delay (MX.15 / MX.18: a comb's area zoomed in — the delay module's round face, z with "
          "−1000 raised), 1x and 2x") {
  for (const float s : {1.0f, 2.0f}) {
    const std::string sfx = s == 1.0f ? "-1x" : "-2x";
    AreaUi u("A + 0.5 * y[-1000]", static_cast<uint32_t>(1200 * s), static_cast<uint32_t>(800 * s), s);
    REQUIRE(u.d.enableGpu().ok());
    u.zoomIn(1.0);
    u.d.advance(0.3);
    auto img = u.d.render();
    REQUIRE_MESSAGE(img.ok(), (img.ok() ? "" : img.error().message));
    const Node& o = u.node();
    const ui::IRect cr = u.canvas().rect();
    const Vec2 a = u.dev({o.areaX - 8.0f * o.areaScale, o.areaY - 8.0f * o.areaScale});
    const Vec2 b = u.dev({o.areaX + o.areaW + 8.0f * o.areaScale, o.areaY + o.areaH + 8.0f * o.areaScale});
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
    checkImage("math-area-delay" + sfx, out);
  }
}

// ---- BR.Y: sketches (bug 2026-12-08_20-36-25: inner modules were empty rectangles until zoomed far in) --------------
TEST_CASE("BR.Y circuit area: under its detail zoom an inner module is a SKETCH — its equation fitted into its box, its "
          "cables drawn — not an empty outline; a still view fits no text again; far out (under the sketch zoom) the "
          "bare outlines, no cables; from the detail zoom the real faces (MX.18: a round one-operation face is its face "
          "from the sketch zoom — the sketch is for the rest, here an inner module of two operations)") {
  AreaUi u;
  REQUIRE(u.d.enableGpu().ok());
  {  // sin(A) given two operations: the compact face with its own circuit — not round, so a sketch under the detail zoom
    doc::DocumentStore& st = u.ctx.store();
    const auto e = doc::ops::setMathEquation(*st.current(), st.ids(), u.pp().nodes[u.kid("sin(C)")].device, "sin(2 * C)");
    REQUIRE(e.ok());
    REQUIRE(st.dispatch(e->command).ok());
    u.look(1.0);
  }
  auto roundKid = [&](uint32_t k) { return u.pp().nodes[k].mathOp; };
  size_t sketched = 0;
  for (const uint32_t k : u.node().areaKids) sketched += roundKid(k) ? 0u : 1u;
  REQUIRE(sketched == 1);
  auto paint = [&] {
    u.canvas().markDirty();
    REQUIRE(u.d.render().ok());
    return u.canvas().stats();
  };
  // The cables inside the area (both ends on a kid or on one of the area's sockets).
  auto inArea = [&](uint32_t n) {
    const Node& o = u.node();
    return n == o.areaIn || n == o.areaOut || std::find(o.areaKids.begin(), o.areaKids.end(), n) != o.areaKids.end();
  };
  uint32_t inner = 0, outer = 0;
  for (const Edge& e : u.pp().edges) (inArea(e.from) && inArea(e.to) ? inner : outer) += 1;
  REQUIRE(inner >= 4);
  // The scene says what each sketch reads: the inner module's equation.
  for (const uint32_t k : u.node().areaKids) {
    const circuit::SceneNode& sn = u.view().scene().scene->nodes[u.view().scene().sceneNode[k]];
    REQUIRE(sn.sketch < u.view().scene().scene->strings.size());
    CHECK(u.view().scene().scene->strings[sn.sketch] == equationOf(*u.ctx.doc(), u.pp().nodes[k].device));
    CHECK(sn.sketchZoom > 0.0f);
    if (roundKid(k)) CHECK(sn.sketchZoom == sn.boxZoom);  // (its face from the sketch level on)
    else CHECK(sn.sketchZoom < sn.boxZoom);
  }
  u.look(0.4 * metrics::kAreaDetailZoom / u.node().areaScale);
  const double shown = u.canvas().view().zoom * u.node().areaScale;
  REQUIRE(shown < metrics::kAreaDetailZoom);
  REQUIRE(shown >= metrics::kAreaSketchZoom);
  const circuit::CircuitCanvas::Stats a = paint();
  for (const uint32_t k : u.node().areaKids)  // (no faces but the round ones)
    CHECK(u.canvas().faceVisible(u.view().scene().sceneNode[k]) == roundKid(k));
  const circuit::CircuitCanvas::Stats b = paint();
  CHECK(b.sketchTexts - a.sketchTexts == sketched);  // the sketched inner module's equation drawn
  CHECK(b.sketchFits == a.sketchFits);                               // … from its cached fit (a still view fits nothing)
  CHECK(b.cablesPainted >= inner);                                   // the inner cables drawn
  MESSAGE("sketch level: on-screen scale " << shown << ", " << b.cablesPainted << " cables painted (" << inner
                                                     << " inside the area, " << outer << " outside)");
  // Far out: bare outlines.
  u.look(metrics::kAreaSketchZoom * 0.8 / u.node().areaScale);
  const circuit::CircuitCanvas::Stats c = paint();
  const circuit::CircuitCanvas::Stats d = paint();
  CHECK(d.sketchTexts == c.sketchTexts);
  CHECK(d.cablesPainted <= outer);
  // From the detail zoom on: the real faces, no sketch text.
  u.look(1.0);
  u.zoomIn(metrics::kAreaDetailZoom * 1.2);
  const circuit::CircuitCanvas::Stats e = paint();
  const circuit::CircuitCanvas::Stats f = paint();
  CHECK(f.sketchTexts == e.sketchTexts);
  for (const uint32_t k : u.node().areaKids) CHECK(u.canvas().faceVisible(u.view().scene().sceneNode[k]));
}

TEST_CASE("render: math-area-sketch (BR.Y: the biquad of bug 2026-12-08_20-36-25 — its inner modules as sketches with "
          "their equations and cables, at zoom 1, 2 and the ticket's 3.977), 1x and 2x") {
  for (const float s : {1.0f, 2.0f}) {
    const std::string sfx = s == 1.0f ? "-1x" : "-2x";
    AreaUi u("A * X + B * X[-1] + X[-2] - B * y[-1] - A * y[-2]", static_cast<uint32_t>(1280 * s), static_cast<uint32_t>(800 * s), s);
    REQUIRE(u.d.enableGpu().ok());
    for (const double zoom : {1.0, 2.0, 3.977}) {
      const Node& o = u.node();
      circuit::CircuitCanvas::View v;
      v.zoom = zoom;
      const ui::IRect cr = u.canvas().rect();
      v.x = o.areaX + o.areaW * 0.5 - cr.w / (2.0 * zoom * s);
      v.y = o.areaY + o.areaH * 0.5 - cr.h / (2.0 * zoom * s);
      u.canvas().setView(v);
      u.d.tree().layoutNow();
      u.d.step();
      u.d.advance(0.3);
      auto img = u.d.render();
      REQUIRE_MESSAGE(img.ok(), (img.ok() ? "" : img.error().message));
      const Node& n = u.node();
      const Vec2 p0 = u.dev({n.areaX - 6.0f, n.areaY - 6.0f}), p1 = u.dev({n.areaX + n.areaW + 6.0f, n.areaY + n.areaH + 6.0f});
      const int32_t ix0 = std::clamp(static_cast<int32_t>(std::floor(p0.x)), cr.x, cr.right());
      const int32_t iy0 = std::clamp(static_cast<int32_t>(std::floor(p0.y)), cr.y, cr.bottom());
      const int32_t ix1 = std::clamp(static_cast<int32_t>(std::ceil(p1.x)), ix0 + 1, cr.right());
      const int32_t iy1 = std::clamp(static_cast<int32_t>(std::ceil(p1.y)), iy0 + 1, cr.bottom());
      Image out;
      out.width = static_cast<uint32_t>(ix1 - ix0);
      out.height = static_cast<uint32_t>(iy1 - iy0);
      out.rgba.resize(size_t{out.width} * out.height * 4);
      for (uint32_t y = 0; y < out.height; ++y)
        for (uint32_t x = 0; x < out.width; ++x) {
          const uint8_t* px = img->pixel(static_cast<uint32_t>(ix0) + x, static_cast<uint32_t>(iy0) + y);
          std::copy(px, px + 4, out.pixel(x, y));
        }
      checkImage("math-area-sketch-z" + std::to_string(static_cast<int>(zoom)) + sfx, out);
    }
  }
}

// ---- MX.17: cables out of inputs; a new input at the area's left edge (bug 2026-12-08_20-57-19) ------------------------
namespace {
// The edge point (an output of the area's In socket strip) labelled `letter`, in device px.
Vec2 edgePoint(const AreaUi& u, std::string_view letter) {
  const Node& o = u.node();
  REQUIRE(o.areaIn != kNone);
  const Node& in = u.pp().nodes[o.areaIn];
  for (uint32_t i = 0; i < in.outputs.size(); ++i)
    if (in.outputs[i].label == letter) return u.dev(u.canvas().portWorld(o.areaIn, i, false));
  FAIL("no edge point " << letter);
  return {};
}
// A point on the area's left edge at fraction `t` of its height (device px).
Vec2 leftEdge(const AreaUi& u, float t) {
  const Node& o = u.node();
  return u.dev({o.areaX, o.areaY + o.areaH * t});
}
// The cables (not normals) into inner module `n`'s main input.
size_t cablesIntoMain(const AreaUi& u, uint32_t n) {
  size_t c = 0;
  for (const doc::Wire& w : doc::wiresOf(*u.ctx.doc()))
    c += w.to == u.pp().nodes[n].device && w.param == doc::kMainPort && !w.normal ? 1 : 0;
  return c;
}
}  // namespace

TEST_CASE("MX.17 circuit area (real dispatch): a plain press on an inner module's INPUT jack draws a cable out of it — "
          "released on an edge input point it reads that letter, on another module's output that module (as if drawn "
          "the other way); released where pressed it was a click; each one undo step") {
  AreaUi u;  // A * (1 - B) + sin(C)
  u.zoomIn(1.0);
  const uint32_t sine = u.kid("sin(C)");
  REQUIRE(cablesIntoMain(u, sine) == 1);  // C
  // A click on the jack: no cable, nothing changes.
  const size_t h0 = u.history();
  u.d.click(u.inJack(sine));
  u.d.step();
  CHECK(u.history() == h0);
  CHECK(u.equation() == "A * (1 - B) + sin(C)");
  // Out of the jack onto the edge point B: sin reads C + B.
  u.d.drag(u.inJack(sine), edgePoint(u, "B"), 6);
  u.d.step();
  CHECK(u.equation() == "A * (1 - B) + sin(C + B)");
  CHECK(u.history() == h0 + 1);
  REQUIRE(u.ctx.store().undo());
  u.d.step();
  CHECK(u.equation() == "A * (1 - B) + sin(C)");
  // Out of the jack onto another inner module's output: that module feeds it.
  const uint32_t one = u.kid("1 - B");
  u.d.drag(u.inJack(u.kid("sin(C)")), u.outJack(one), 6);
  u.d.step();
  CHECK(u.equation() == "A * (1 - B) + sin(C + (1 - B))");
  CHECK(u.history() == h0 + 1);
  REQUIRE(u.ctx.store().undo());
  u.d.step();
  CHECK(u.equation() == "A * (1 - B) + sin(C)");
}

TEST_CASE("MX.17 circuit area (real dispatch): a cable out of an inner input jack taken to the area's LEFT EDGE shows the "
          "ghost of a new input (\"+ D\") and, released, adds it — the next free letter, its jack and typed value on the "
          "face, cabled to that jack; the text follows; one undo step; undo takes it all back; the next one is F (never "
          "E)") {
  AreaUi u;
  u.zoomIn(1.0);
  {  // the area's left edge well inside the canvas
    circuit::CircuitCanvas::View v = u.canvas().view();
    v.x = u.node().areaX - 60.0;
    u.canvas().setView(v);
    u.d.tree().layoutNow();
    u.d.step();
  }
  REQUIRE(u.d.enableGpu().ok());
  const size_t h0 = u.history();
  const float faceH = u.node().h;
  // Held over the edge: the ghost point and its letter.
  const Vec2 from = u.inJack(u.kid("sin(C)")), edge = leftEdge(u, 0.9f);
  u.d.move(from);
  u.d.down(from);
  for (int i = 1; i <= 6; ++i) {
    u.d.move({from.x + (edge.x - from.x) * static_cast<float>(i) / 6.0f, from.y + (edge.y - from.y) * static_cast<float>(i) / 6.0f});
    u.d.step();
  }
  {
    const ProjectCanvas::EdgeInput ghost = u.canvas().edgeGhost();
    REQUIRE(ghost.valid());
    CHECK(ghost.group == u.g);
    CHECK(ghost.letter == 3);  // D
    CHECK(ghost.at.x == doctest::Approx(u.node().areaX));
    // The ghost and its "+ D", the cable snapped onto it (golden math-area-edge-input-1x: the area's left part).
    auto img = u.d.render();
    REQUIRE_MESSAGE(img.ok(), (img.ok() ? "" : img.error().message));
    const Node& o = u.node();
    const ui::IRect cr = u.canvas().rect();
    const Vec2 p0 = u.dev({o.areaX - 14.0f, o.areaY - 4.0f}), p1 = u.dev({o.areaX + o.areaW * 0.6f, o.areaY + o.areaH + 4.0f});
    const int32_t ix0 = std::clamp(static_cast<int32_t>(std::floor(p0.x)), cr.x, cr.right());
    const int32_t iy0 = std::clamp(static_cast<int32_t>(std::floor(p0.y)), cr.y, cr.bottom());
    const int32_t ix1 = std::clamp(static_cast<int32_t>(std::ceil(p1.x)), ix0 + 1, cr.right());
    const int32_t iy1 = std::clamp(static_cast<int32_t>(std::ceil(p1.y)), iy0 + 1, cr.bottom());
    Image out;
    out.width = static_cast<uint32_t>(ix1 - ix0);
    out.height = static_cast<uint32_t>(iy1 - iy0);
    out.rgba.resize(size_t{out.width} * out.height * 4);
    for (uint32_t y = 0; y < out.height; ++y)
      for (uint32_t x = 0; x < out.width; ++x) {
        const uint8_t* px = img->pixel(static_cast<uint32_t>(ix0) + x, static_cast<uint32_t>(iy0) + y);
        std::copy(px, px + 4, out.pixel(x, y));
      }
    checkImage("math-area-edge-input-1x", out);
  }
  u.d.up(edge);
  u.d.step();
  INFO("no equation because: " << doc::mathInfo(*u.ctx.doc(), u.g)->reason << "; status: " << u.ctx.status());
  CHECK(u.equation() == "A * (1 - B) + sin(C + D)");
  CHECK(u.history() == h0 + 1);
  {
    const doc::MathInfo mi = *doc::mathInfo(*u.ctx.doc(), u.g);
    REQUIRE(mi.roles.sides[3].valid());
    // Its row on the face (the face grew), its typed value 0, its edge point in the area.
    CHECK(u.node().h > faceH);
    CHECK(doc::valueBlockUnits(*doc::findDevice(*u.ctx.doc(), mi.roles.sides[3].value).device) == doctest::Approx(0.0));
    (void)edgePoint(u, "D");
  }
  // Undo: the input, its row and the cable go in one step.
  REQUIRE(u.ctx.store().undo());
  u.d.step();
  CHECK(u.equation() == "A * (1 - B) + sin(C)");
  CHECK_FALSE(doc::mathInfo(*u.ctx.doc(), u.g)->roles.sides[3].valid());
  CHECK(u.node().h == doctest::Approx(faceH));
  REQUIRE(u.ctx.store().redo());
  u.d.step();
  // Again from another jack: D is taken, E is the constant — F.
  u.zoomIn(1.0);
  const uint32_t prod = u.kid("A * D");
  {
    const Vec2 a = u.inJack(prod), b = leftEdge(u, 0.7f);  // (between the points of C and D)
    REQUIRE(u.canvas().rect().contains(a));
    u.d.move(a);
    u.d.down(a);
    for (int i = 1; i <= 6; ++i) {
      u.d.move({a.x + (b.x - a.x) * static_cast<float>(i) / 6.0f, a.y + (b.y - a.y) * static_cast<float>(i) / 6.0f});
      u.d.step();
    }
    CHECK(u.canvas().edgeGhost().valid());
    CHECK(u.canvas().edgeGhost().letter == 5);
    u.d.up(b);
    u.d.step();
  }

  CHECK(u.equation() == "(A + F) * (1 - B) + sin(C + D)");
  CHECK(doc::mathInfo(*u.ctx.doc(), u.g)->roles.sides[5].valid());
  CHECK_FALSE(doc::mathInfo(*u.ctx.doc(), u.g)->roles.sides[4].valid());
}

TEST_CASE("MX.17 circuit area: the face re-laid out UNDER the held cable (the module gains an input row mid-drag: the "
          "patch and the scene are rebuilt) — no crash, the ghost follows the new layout and the release still adds "
          "the input (real dispatch)") {
  AreaUi u;
  u.zoomIn(1.0);
  const uint32_t sine = u.kid("sin(C)");
  const doc::DeviceId sineDev = u.pp().nodes[sine].device;
  const Vec2 from = u.inJack(sine);
  u.d.move(from);
  u.d.down(from);
  u.d.move({from.x - 12.0f, from.y + 6.0f});
  u.d.step();
  // Mid-drag: another input appears on the module (D), cabled into the `1 - A` module: the face grows a row, every
  // node index changes.
  const uint32_t one = u.kid("1 - B");
  const doc::ops::EditResult grow =
      doc::ops::addMathInput(*u.ctx.doc(), u.ctx.store().ids(), u.g, u.pp().nodes[one].device, std::string(doc::kMainPort));
  REQUIRE_MESSAGE(grow.ok(), (grow.ok() ? std::string() : grow.error().message));
  REQUIRE(u.ctx.store().dispatch(grow->command).ok());
  for (int i = 0; i < 3; ++i) {
    u.d.move({from.x - 20.0f - 6.0f * static_cast<float>(i), from.y + 8.0f});
    u.d.step();
  }
  REQUIRE(u.equation() == "A * (1 - (B + D)) + sin(C)");
  const Vec2 edge = leftEdge(u, 0.92f);  // (where the edge is now)
  u.d.move(edge);
  u.d.step();
  const ProjectCanvas::EdgeInput ghost = u.canvas().edgeGhost();
  REQUIRE(ghost.valid());
  CHECK(ghost.letter == 5);  // F: D was taken under the drag
  u.d.up(edge);
  u.d.step();
  CHECK(u.equation() == "A * (1 - (B + D)) + sin(C + F)");
  // (the cable went into the module the drag began on)
  bool found = false;
  for (const doc::Wire& w : doc::wiresOf(*u.ctx.doc()))
    found = found || (w.to == sineDev && w.from == doc::mathInfo(*u.ctx.doc(), u.g)->roles.sides[5].in);
  CHECK(found);
}

// BR23.A (ticket 2026-12-22_17-17-46): the inside of a Math module is a group's inside too.
TEST_CASE("circuit area zoomed in (BR23.A, real dispatch): a drag on its background selects inner modules and does not move the module") {
  AreaUi u;
  u.zoomIn();
  const Node o = u.node();
  const uint32_t own = u.owner();
  auto clear = [&](Vec2 p) { return u.canvas().interiorAt(own, p) && u.canvas().nodeAt(p) == own && !u.canvas().pinAt(p).valid() && u.canvas().edgeAt(p) == kNone; };
  std::optional<Vec2> a;
  const Node& k = u.pp().nodes[u.kid("sin(C)")];
  for (float d = 1.0f; !a && d < 200.0f; d += 1.0f)  // up and left of the sine's block
    if (const Vec2 p = u.dev({k.x - d * o.areaScale, k.y - d * o.areaScale}); clear(p)) a = p;
  REQUIRE(a.has_value());
  u.d.drag(*a, u.mid(u.kid("sin(C)")), 6);
  u.d.step();
  const std::vector<doc::DeviceId> sel = u.view().selectedDevices();
  CHECK(std::find(sel.begin(), sel.end(), u.pp().nodes[u.kid("sin(C)")].device) != sel.end());
  CHECK(std::find(sel.begin(), sel.end(), u.g) == sel.end());
  CHECK(u.node().x == o.x);
  CHECK(u.node().y == o.y);
  u.d.click(*a);
  u.d.step();
  CHECK(u.view().selectedDevices() == std::vector<doc::DeviceId>{u.g});
}
