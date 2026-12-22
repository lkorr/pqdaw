// MX.18 (docs/plans/MX.md "MX.18"; src/views/src/project_patch/root.cpp): unbounded zoom into nested circuit areas and
// cable editing inside them. Everything through REAL DISPATCH in the shell's project patch view (pointer, wheel and keys
// through the window):
//   - the CB.1 cable gestures inside a Math module's circuit area — hover lights a free segment and shows its resize
//     cursor, a drag moves it (stored in the interior's own units, one undo step), a double-click resets it — in the
//     unrooted view and at nesting depth 3 (the view rooted there);
//   - Ctrl+wheel into a Math module nested 8 deep and back out: the view roots itself level by level, a marker's device
//     rect stays put across every re-root (< 0.5 px), and the world coordinates on screen stay small at every depth;
//   - editing at depth 8: a module dragged, a cable drawn, an equation typed;
//   - the ways in and out: double-click on an area, Backspace, the crumbs; F back to the whole project;
//   - the zoom step's floor (the whole circuit with a margin) and cap;
//   - nothing runs while the view stands still at depth (frames, rebuilds, cable placements).
//   - the ROUND FACE of a single operation: a double-click opens the one-line bubble; a longer equation turns the module
//     into the full face and back, each one undo step;
//   - GOLDENS: the view at depth 3 and at depth 8, a segment dragged inside an area, the round faces (a sheet of
//     operations idle / hovered / selected / bypassed beside a full face) at 1x and 2x.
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
#include "pq/document/modules_math.h"
#include "pq/document/math_expr.h"
#include "pq/ui/image.h"
#include "pq/ui/test_driver.h"
#include "pq/views/circuit/ortho.h"
#include "pq/views/fake_transport.h"
#include "pq/views/panel/math_program_editor.h"
#include "pq/views/project_patch/project_patch_view.h"
#include "pq/views/shell/shell.h"
#include "views_test_util.h"

using namespace pq;
using namespace pq::ui;
using namespace pq::views;
using namespace pq::views::project_patch;
using circuit::kOrthoNone;
using circuit::kOrthoSlots;
using circuit::OrthoPath;

namespace {

// Each level: a module of three operations whose sin(A) is made the next level. (Three, with A read twice: the cable
// from sin into the product bends — a free segment at every depth — and each level's area is a third or less of the
// one around it.)
constexpr std::string_view kTop = "sin(2 * A) + B";
// (each level: `sin(2 * A) * A` in the letter its module reads: BR22.C)
constexpr size_t kDepth = 8;

const doc::DeviceLibrary& devLib() {
  static std::unique_ptr<doc::DeviceLibrary> lib = [] {
    auto r = doc::loadDeviceLibrary(std::string(PQ_TEST_DATA_DIR) + "/../stdlib");
    REQUIRE_MESSAGE(r.ok(), (r.ok() ? std::string() : r.error().message));
    return std::move(*r);
  }();
  return *lib;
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

struct DeepUi {
  FakeTransport port;
  ViewContext ctx{port};
  TestDriver d;
  std::unique_ptr<Shell> shell;
  std::vector<doc::DeviceId> level;  // level[0]: the Math module on the track; level[i]: nested i deep
  std::vector<doc::DeviceId> more;   // further Math modules on the track (`extra`'s equations, in order)

  explicit DeepUi(size_t depth = kDepth, uint32_t w = 1600, uint32_t h = 900, float scale = 1.0f, std::string_view top = kTop,
                  std::vector<std::string> extra = {})
      : d(w, h, scale) {
    ctx.setDeviceLibrary(&devLib());
    doc::DocumentStore& st = ctx.store();
    auto run = [&](const doc::ops::EditResult& e) {
      REQUIRE_MESSAGE(e.ok(), (e.ok() ? std::string() : e.error().message));
      REQUIRE(st.dispatch(e->command).ok());
      return *e;
    };
    const doc::TrackId track = run(doc::ops::createTrack(*st.current(), st.ids(), doc::TrackKind::Midi, {}, "Math")).tracks.at(0);
    doc::IdSource local;
    doc::MathRoles l;
    const doc::ops::Edit e = run(doc::ops::pasteBlocks(*st.current(), st.ids(), track, doc::mathBlocks(local, {}, &l)));
    level.push_back(e.devices.at(l.group.value - 1));
    (void)run(doc::ops::setMathEquation(*st.current(), st.ids(), level[0], top));
    for (const std::string& eq : extra) {
      doc::IdSource loc;
      doc::MathRoles r;
      const doc::ops::Edit x = run(doc::ops::pasteBlocks(*st.current(), st.ids(), track, doc::mathBlocks(loc, {}, &r)));
      more.push_back(x.devices.at(r.group.value - 1));
      (void)run(doc::ops::setMathEquation(*st.current(), st.ids(), more.back(), eq));
    }
    for (size_t i = 1; i <= depth; ++i) {
      // The sine module inside the level before: given two operations, it holds an area of its own.
      doc::DeviceId sine;
      std::string letter;
      const doc::DeviceLoc at = doc::findDevice(*st.current(), level.back());
      REQUIRE(at.track != nullptr);
      for (const doc::DevicePtr& dv : at.track->devices)
        if (const std::string eq = dv->group == level.back() ? equationOf(*st.current(), dv->id) : std::string(); eq.starts_with("sin(")) {
          sine = dv->id;
          letter = eq.substr(4, 1);
        }
      REQUIRE(sine.valid());
      (void)run(doc::ops::setMathEquation(*st.current(), st.ids(), sine, "sin(2 * " + letter + ") * " + letter));
      level.push_back(sine);
    }
    auto s = Shell::create(d.tree(), ctx);
    REQUIRE_MESSAGE(s.ok(), (s.ok() ? "" : s.error().message));
    shell = std::move(*s);
    d.tree().layoutNow();
    view().setPushAnimated(false);
    view().setShown(true, false);
    view().canvas().setCablesAnimated(false);
    d.tree().layoutNow();
    d.tree().setFocus(&view().canvas());
    d.step();
  }
  ~DeepUi() { d.tree().setRoot(std::make_unique<Widget>()); }
  ProjectPatchView& view() const {
    ProjectPatchView* v = findProjectPatch(*shell);
    REQUIRE(v != nullptr);
    return *v;
  }
  ProjectCanvas& canvas() const { return view().canvas(); }
  const ProjectPatch& pp() const { return view().patch(); }
  size_t history() const { return ctx.store().history().cursor(); }
  size_t depth() const { return view().rootPath().size(); }
  // The model node that is group `g`'s module with its circuit area (in a rooted model: also the root's own).
  uint32_t nodeOf(doc::DeviceId g) const {
    for (uint32_t i = 0; i < pp().nodes.size(); ++i)
      if (pp().nodes[i].kind == NodeKind::Device && pp().nodes[i].device == g) return i;
    return kNone;
  }
  const Node& node(doc::DeviceId g) const {
    const uint32_t n = nodeOf(g);
    REQUIRE(n != kNone);
    return pp().nodes[n];
  }
  // The block inside `g`'s area whose equation is `eq`.
  uint32_t kid(doc::DeviceId g, std::string_view eq) const {
    for (const uint32_t k : node(g).areaKids)
      if (equationOf(*ctx.doc(), pp().nodes[k].device) == eq) return k;
    FAIL("no inner module " << eq);
    return kNone;
  }
  Vec2 dev(graph::Point2 w) const { return canvas().toDevice(w); }
  Rect devRect(const Node& n) const {
    const Vec2 a = dev({n.x, n.y}), b = dev({n.x + n.w, n.y + n.h});
    return {a.x, a.y, b.x, b.y};
  }
  Vec2 centre(const Node& n) const { return dev({n.x + n.w * 0.5f, n.y + n.h * 0.5f}); }
  Vec2 areaCentre(doc::DeviceId g) const {
    const Node& n = node(g);
    return dev({n.areaX + n.areaW * 0.5f, n.areaY + n.areaH * 0.5f});
  }
  void settle() {
    d.tree().layoutNow();
    d.step();
    d.step();
    d.step();
  }
  // The view set (at once) inside level `i`: its interior shown whole, then a little closer so its area covers the
  // canvas (the view is rooted in it).
  void go(size_t i) {
    REQUIRE(view().enterInterior(level.at(i), false));
    settle();
    const Node& n = node(level.at(i));
    const ui::IRect cr = canvas().rect();
    const double us = d.tree().scale();
    circuit::CircuitCanvas::View v;
    v.zoom = 1.05 * std::max(cr.w / us / n.areaW, cr.h / us / n.areaH);
    v.x = n.areaX + n.areaW * 0.5 - cr.w / us / v.zoom * 0.5;
    v.y = n.areaY + n.areaH * 0.5 - cr.h / us / v.zoom * 0.5;
    canvas().setView(v);
    settle();
    d.advance(0.3);
    REQUIRE(view().root() == level.at(i));
  }
  // A routable orthogonal cable between two blocks of `g`'s area with a free segment: its model edge and that slot.
  struct Seg {
    uint32_t edge = kNone, wire = kNone;
    uint8_t slot = kOrthoNone;
  };
  Seg segmentIn(doc::DeviceId g) const {
    const uint32_t host = nodeOf(g);
    const ProjectScene& ps = view().scene();
    for (uint32_t w = 0; w < ps.modelEdge.size(); ++w) {
      const uint32_t k = ps.modelEdge[w];
      if (k >= pp().edges.size()) continue;
      const Edge& e = pp().edges[k];
      if (!e.ortho || !e.routable || pp().nodes[e.from].capsule != host || pp().nodes[e.to].capsule != host) continue;
      if (pp().nodes[e.from].kind != NodeKind::Device || pp().nodes[e.to].kind != NodeKind::Device) continue;
      const OrthoPath* p = canvas().cablePath(w);
      if (p == nullptr) continue;
      for (uint8_t s = 0; s < kOrthoSlots; ++s)
        if (p->free[s].seg != kOrthoNone && p->free[s].hi - p->free[s].lo > 0.0f) return {k, w, s};
    }
    return {};
  }
  graph::Point2 segMid(const Seg& s) const {
    const OrthoPath* p = canvas().cablePath(s.wire);
    REQUIRE(p != nullptr);
    const graph::Point2 a = p->p[p->free[s.slot].seg], b = p->p[p->free[s.slot].seg + 1];
    return {0.5f * (a.x + b.x), 0.5f * (a.y + b.y)};
  }
  Image render() {
    REQUIRE(d.enableGpu().ok());
    d.leave();
    d.advance(0.3);
    auto img = d.render();
    REQUIRE_MESSAGE(img.ok(), (img.ok() ? "" : img.error().message));
    return std::move(*img);
  }
  Image shotOfCanvas() {
    Image img = render();
    const ui::IRect cr = canvas().rect();
    Image out;
    out.width = static_cast<uint32_t>(cr.w);
    out.height = static_cast<uint32_t>(cr.h);
    out.rgba.resize(size_t{out.width} * out.height * 4);
    for (uint32_t y = 0; y < out.height; ++y)
      for (uint32_t x = 0; x < out.width; ++x) {
        const uint8_t* p = img.pixel(static_cast<uint32_t>(cr.x) + x, static_cast<uint32_t>(cr.y) + y);
        std::copy(p, p + 4, out.pixel(x, y));
      }
    return out;
  }
};

// The CB.1 gestures on a cable inside `g`'s area, as the view shows it now: hover, drag (stored in the interior's own
// units), undo / redo, double-click reset.
void cableGestures(DeepUi& u, doc::DeviceId g) {
  const DeepUi::Seg s = u.segmentIn(g);
  REQUIRE(s.edge != kNone);
  const doc::WireId wire = u.pp().edges[s.edge].wire;
  const uint8_t hop = u.pp().edges[s.edge].hop;
  const OrthoPath p0 = *u.canvas().cablePath(s.wire);
  const bool vertical = p0.free[s.slot].vertical;
  const float scale = std::min(u.pp().nodes[u.pp().edges[s.edge].from].scale, u.pp().nodes[u.pp().edges[s.edge].to].scale);
  const Vec2 mid = u.dev(u.segMid(s));
  // Hover: lit, the resize cursor of its axis.
  u.d.move(mid);
  CHECK(u.d.tree().cursor() == (vertical ? Cursor::ResizeEW : Cursor::ResizeNS));
  const circuit::CircuitCanvas::CableSegment hs = u.canvas().hoveredCableSegment();
  CHECK(hs.wire == s.wire);
  CHECK(hs.free());
  // A drag towards the side with more room, by 12 px (past the 5 px snap).
  const float room = std::max(p0.free[s.slot].hi - p0.free[s.slot].pos, p0.free[s.slot].pos - p0.free[s.slot].lo);
  const float sign = p0.free[s.slot].hi - p0.free[s.slot].pos >= p0.free[s.slot].pos - p0.free[s.slot].lo ? 1.0f : -1.0f;
  const float px = std::min(12.0f, 0.8f * room * u.canvas().deviceScale());
  REQUIRE(px > 6.0f);
  const Vec2 by = vertical ? Vec2{sign * px, 0.0f} : Vec2{0.0f, sign * px};
  const size_t h0 = u.history();
  u.d.down(mid);
  for (int i = 1; i <= 6; ++i) u.d.move({mid.x + by.x * static_cast<float>(i) / 6.0f, mid.y + by.y * static_cast<float>(i) / 6.0f}, mod::kAlt);
  CHECK(u.canvas().routingCable());
  CHECK(u.history() == h0);
  u.d.up({mid.x + by.x, mid.y + by.y}, PointerButton::Left, mod::kAlt);
  u.settle();
  CHECK_FALSE(u.canvas().routingCable());
  CHECK(u.history() == h0 + 1);
  CHECK(u.ctx.store().history().undoLabel() == "Route Cable");
  const doc::Wire* w = doc::findWire(*u.ctx.doc(), wire);
  REQUIRE(w != nullptr);
  REQUIRE(w->route.size() > hop);
  const float stored = s.slot == circuit::kOrthoMid ? w->route[hop].mid : s.slot == circuit::kOrthoFirst ? w->route[hop].first
                       : s.slot == circuit::kOrthoRail ? w->route[hop].rail : w->route[hop].last;
  // In the interior's own units: device px ÷ (px per world unit × the blocks' scale in this model).
  const float want = sign * px / (u.canvas().deviceScale() * scale);
  CHECK(stored == doctest::Approx(want).epsilon(0.02));
  // The rebuilt scene draws it where it was dropped.
  const DeepUi::Seg s1 = u.segmentIn(g);
  REQUIRE(s1.wire != kNone);
  const OrthoPath p1 = *u.canvas().cablePath(s1.wire);
  CHECK((p1.free[s.slot].pos - p1.free[s.slot].base) * u.canvas().deviceScale() == doctest::Approx(sign * px).epsilon(0.02));
  // Undo / redo.
  REQUIRE(u.ctx.undo());
  u.settle();
  CHECK(doc::findWire(*u.ctx.doc(), wire)->route.empty());
  REQUIRE(u.ctx.redo());
  u.settle();
  CHECK_FALSE(doc::findWire(*u.ctx.doc(), wire)->route.empty());
  // A double-click on the segment: automatic again.
  const DeepUi::Seg s2 = u.segmentIn(g);
  const Vec2 at = u.dev(u.segMid(s2));
  u.d.move(at);
  u.d.doubleClick(at);
  u.settle();
  const OrthoPath p2 = *u.canvas().cablePath(u.segmentIn(g).wire);
  CHECK(p2.free[s.slot].pos == doctest::Approx(p2.free[s.slot].base));
  CHECK(doc::findWire(*u.ctx.doc(), wire)->route.empty());
}

}  // namespace

TEST_CASE("MX.18 cables inside a Math circuit area (real dispatch): hover lights a segment, a drag moves it — stored in the "
          "interior's units, one undo step — a double-click resets it") {
  DeepUi u(0);
  // The area editable, the module not covering the canvas (the project's frame).
  const Node& n = u.node(u.level[0]);
  circuit::CircuitCanvas::View v;
  v.zoom = 1.2 / n.areaScale;
  v.x = n.areaX - 60.0 / v.zoom;
  v.y = n.areaY - 60.0 / v.zoom;
  u.canvas().setView(v);
  u.settle();
  REQUIRE(u.depth() == 0);
  cableGestures(u, u.level[0]);
}

TEST_CASE("MX.18 cables at nesting depth 3 (real dispatch): the same gestures in the view rooted there; the offset reads "
          "the same from the project's frame") {
  DeepUi u(3);
  u.go(3);
  REQUIRE(u.depth() == 4);  // (the module on the track, then three levels)
  CHECK(u.view().root() == u.level[3]);
  CHECK(u.node(u.level[3]).areaScale == 1.0f);
  cableGestures(u, u.level[3]);
  // Dragged again, then seen from the project's frame: the same stored offset, drawn at that model's scale.
  const DeepUi::Seg s = u.segmentIn(u.level[3]);
  const doc::WireId wire = u.pp().edges[s.edge].wire;
  const Vec2 mid = u.dev(u.segMid(s));
  const bool vertical = u.canvas().cablePath(s.wire)->free[s.slot].vertical;
  const OrthoPath p0 = *u.canvas().cablePath(s.wire);
  const float sign = p0.free[s.slot].hi - p0.free[s.slot].pos >= p0.free[s.slot].pos - p0.free[s.slot].lo ? 1.0f : -1.0f;
  u.d.move(mid);
  u.d.down(mid);
  for (int i = 1; i <= 6; ++i) u.d.move(vertical ? Vec2{mid.x + sign * 2.0f * static_cast<float>(i), mid.y} : Vec2{mid.x, mid.y + sign * 2.0f * static_cast<float>(i)}, mod::kAlt);
  u.d.up(vertical ? Vec2{mid.x + sign * 12.0f, mid.y} : Vec2{mid.x, mid.y + sign * 12.0f}, PointerButton::Left, mod::kAlt);
  u.settle();
  const float off = u.pp().edges[u.segmentIn(u.level[3]).edge].route.off[s.slot];
  CHECK(off != 0.0f);
  u.view().fitAll(false);
  u.settle();
  REQUIRE(u.depth() == 0);
  bool found = false;
  for (const Edge& e : u.pp().edges)
    if (e.wire == wire && e.ortho && e.routable) {
      CHECK(e.route.off[s.slot] == off);
      found = true;
    }
  CHECK(found);
}

TEST_CASE("MX.18 Ctrl+wheel into a Math module nested 8 deep and back out: the view roots itself level by level, a marker "
          "stays put across every re-root (< 0.5 px), world coordinates stay small") {
  DeepUi u;
  const doc::DeviceId deep = u.level[kDepth];
  REQUIRE(u.depth() == 0);
  REQUIRE(u.nodeOf(deep) != kNone);
  MESSAGE("level 8 in the project's frame: scale " << u.node(deep).scale << ", area scale " << u.node(deep).areaScale);
  CHECK(u.node(deep).areaScale < 1e-3f);  // (far under what one float world can show)
  float worst = 0.0f;
  size_t reroots = 0;
  // One notch about the marker's area, then the re-root check by hand so the marker is measured on both sides of it.
  auto notch = [&](float dir) {
    const Vec2 at = u.areaCentre(deep);
    u.d.wheel(at, dir, 0.0f, mod::kCtrl);
    const size_t d0 = u.depth();
    const Rect r0 = u.devRect(u.node(deep));
    const Vec2 c0 = u.areaCentre(deep);
    u.view().rootCheck();
    if (u.depth() != d0) {
      ++reroots;
      const Rect r1 = u.devRect(u.node(deep));
      const Vec2 c1 = u.areaCentre(deep);
      // (Compared where it is on screen: its edges while they are near the canvas, its area's centre always.)
      worst = std::max({worst, std::fabs(c1.x - c0.x), std::fabs(c1.y - c0.y)});
      if (std::fabs(r0.x0) < 1e5f && std::fabs(r0.x1) < 1e5f)
        worst = std::max({worst, std::fabs(r1.x0 - r0.x0), std::fabs(r1.y0 - r0.y0), std::fabs(r1.x1 - r0.x1), std::fabs(r1.y1 - r0.y1)});
    }
    u.d.step();
  };
  int notches = 0;
  for (; notches < 600 && !(u.view().root() == deep && u.canvas().view().zoom >= 1.0); ++notches) notch(1.0f);
  MESSAGE("in: " << notches << " notches, " << reroots << " re-roots, worst marker move " << worst << " px");
  REQUIRE(u.view().root() == deep);
  CHECK(u.depth() == kDepth + 1);
  CHECK(reroots >= kDepth + 1);
  CHECK(worst < 0.5f);
  // Rooted: the interior in its own units — scale 1, coordinates of the order of the blocks.
  CHECK(u.node(deep).areaScale == 1.0f);
  for (const uint32_t k : u.node(deep).areaKids) {
    const Node& n = u.pp().nodes[k];
    CHECK(n.scale == 1.0f);
    CHECK(std::fabs(n.x) < 5000.0f);
    CHECK(std::fabs(n.y) < 5000.0f);
    CHECK(n.minZoom == doctest::Approx(metrics::kAreaEditZoom));
  }
  // At full face detail: its blocks are painted as faces and take the pointer.
  u.d.advance(0.3);
  const uint32_t mul = u.kid(deep, "2 * A");
  CHECK(u.pp().nodes[mul].mathOp);  // (a single operation: its round face)
  CHECK(u.canvas().nodeAt(u.centre(u.pp().nodes[mul])) == mul);
  // And back out.
  const size_t in = reroots;
  worst = 0.0f;
  for (notches = 0; notches < 600 && !(u.depth() == 0 && u.canvas().view().zoom <= 1.0); ++notches) notch(-1.0f);
  MESSAGE("out: " << notches << " notches, " << reroots - in << " re-roots, worst marker move " << worst << " px");
  CHECK(u.depth() == 0);
  CHECK(reroots - in >= kDepth + 1);
  CHECK(worst < 0.5f);
  CHECK_FALSE(u.pp().rooted);
}

TEST_CASE("MX.18 the view's place as a path and a local view: out to the project and back in gives the same view (doubles)") {
  DeepUi u;
  u.go(kDepth);
  REQUIRE(u.view().root() == u.level[kDepth]);
  const circuit::CircuitCanvas::View v0 = u.canvas().view();
  for (size_t i = kDepth; i-- > 0;) u.go(i);
  u.view().fitAll(false);
  u.settle();
  REQUIRE(u.depth() == 0);
  u.go(kDepth);
  const circuit::CircuitCanvas::View v1 = u.canvas().view();
  CHECK(v1.zoom == doctest::Approx(v0.zoom).epsilon(1e-9));
  CHECK(v1.x == doctest::Approx(v0.x).epsilon(1e-9));
  CHECK(v1.y == doctest::Approx(v0.y).epsilon(1e-9));
}

TEST_CASE("MX.18 editing at depth 8 (real dispatch): a module dragged, a cable deleted and drawn again; each one undo step") {
  DeepUi u;
  const doc::DeviceId deep = u.level[kDepth];
  u.go(kDepth);
  REQUIRE(u.view().root() == deep);
  const std::string eq0 = equationOf(*u.ctx.doc(), deep);
  const std::string top0 = equationOf(*u.ctx.doc(), u.level[0]);
  // A module dragged by its frame: it moves with the pointer, its place stored in its group's units.
  {
    const uint32_t mul = u.kid(deep, "2 * A");
    const doc::DeviceId md = u.pp().nodes[mul].device;
    const graph::Point2 was{u.pp().nodes[mul].x, u.pp().nodes[mul].y};
    const Vec2 grab = u.centre(u.pp().nodes[mul]);  // (its round face: a press on it is the block's)
    REQUIRE(u.canvas().nodeAt(grab) == mul);
    const size_t h0 = u.history();
    u.d.drag(grab, {grab.x - 30.0f, grab.y + 24.0f}, 8);
    u.settle();
    const uint32_t now = u.nodeOf(md);
    REQUIRE(now != kNone);
    const float s = u.canvas().deviceScale();
    CHECK(u.pp().nodes[now].x == doctest::Approx(was.x - 30.0f / s).epsilon(0.02));
    CHECK(u.pp().nodes[now].y == doctest::Approx(was.y + 24.0f / s).epsilon(0.02));
    CHECK(u.view().root() == deep);
    CHECK(equationOf(*u.ctx.doc(), deep) == eq0);  // (a move is no edit of the circuit)
    (void)h0;
  }
  // The cable 2 * A → sin(A) deleted (hover + Delete), then drawn again from jack to jack: the equations follow at every
  // level above.
  {
    const uint32_t mul = u.kid(deep, "2 * A");
    uint32_t sine = kNone;
    for (const uint32_t k : u.node(deep).areaKids)
      if (equationOf(*u.ctx.doc(), u.pp().nodes[k].device).starts_with("sin")) sine = k;
    REQUIRE(sine != kNone);
    const doc::DeviceId md = u.pp().nodes[mul].device, sd = u.pp().nodes[sine].device;
    auto cabled = [&] {
      for (const doc::Wire& w : doc::wiresOf(*u.ctx.doc()))
        if (!w.fromNoteSource() && !w.toMixer() && w.from == md && w.to == sd) return true;
      return false;
    };
    REQUIRE(cabled());
    uint32_t wire = kNone;
    for (uint32_t w = 0; w < u.view().scene().modelEdge.size(); ++w) {
      const uint32_t k = u.view().scene().modelEdge[w];
      if (k < u.pp().edges.size() && u.pp().edges[k].from == mul && u.pp().edges[k].to == sine) wire = w;
    }
    REQUIRE(wire != kNone);
    const std::span<const graph::Point2> pts = u.canvas().cablePoints(wire);
    REQUIRE(pts.size() >= 2);
    const graph::Point2 a = pts[pts.size() / 2 - 1], b = pts[pts.size() / 2];
    const Vec2 on = u.dev({0.5f * (a.x + b.x), 0.5f * (a.y + b.y)});
    const size_t h0 = u.history();
    u.d.move(on);
    u.d.step();
    REQUIRE(u.canvas().hovered().kind == circuit::CanvasHit::Kind::Wire);
    u.d.press("Delete");
    u.settle();
    CHECK(u.history() == h0 + 1);
    CHECK_FALSE(cabled());
    CHECK(equationOf(*u.ctx.doc(), u.level[0]) != top0);
    CHECK(u.view().root() == deep);
    const uint32_t mul1 = u.nodeOf(md), sine1 = u.nodeOf(sd);
    REQUIRE(mul1 != kNone);
    REQUIRE(sine1 != kNone);
    const Vec2 from = u.dev(u.canvas().portWorld(mul1, 0, false));
    const Vec2 to = u.dev(u.canvas().portWorld(sine1, static_cast<uint32_t>(u.pp().nodes[sine1].mainIn), true));
    REQUIRE(u.canvas().pinAt(from).valid());
    u.d.drag(from, to, 10);
    u.settle();
    CHECK(u.history() == h0 + 2);
    CHECK(cabled());
    CHECK(equationOf(*u.ctx.doc(), deep) == eq0);
    CHECK(equationOf(*u.ctx.doc(), u.level[0]) == top0);
    REQUIRE(u.ctx.undo());
    u.settle();
    CHECK_FALSE(cabled());
    CHECK(u.view().root() == deep);
    REQUIRE(u.ctx.redo());
    u.settle();
  }
  // An equation typed: a double-click on the round 2 * A opens the one-line bubble; "3 * A" set there rewrites every
  // level above; one undo step.
  {
    const uint32_t mul = u.kid(deep, "2 * A");
    const doc::DeviceId md = u.pp().nodes[mul].device;
    const size_t h0 = u.history();
    u.d.doubleClick(u.centre(u.pp().nodes[mul]));
    u.settle();
    panel::MathProgramEditor* ed = panel::mathProgramEditorOf(u.canvas());
    REQUIRE(ed != nullptr);
    CHECK(ed->oneLine());
    for (int i = 0; i < 5; ++i) u.d.press("Backspace");
    u.d.type("3 * A");
    u.d.press("Enter");
    u.settle();
    CHECK(panel::mathProgramEditorOf(u.canvas()) == nullptr);
    CHECK(u.history() == h0 + 1);
    CHECK(equationOf(*u.ctx.doc(), md) == "3 * A");
    CHECK(equationOf(*u.ctx.doc(), deep) == "sin(3 * A) * A");
    CHECK(equationOf(*u.ctx.doc(), u.level[0]) != top0);
    CHECK(u.view().root() == deep);
    REQUIRE(u.ctx.undo());
    u.settle();
    CHECK(equationOf(*u.ctx.doc(), deep) == eq0);
    CHECK(equationOf(*u.ctx.doc(), u.level[0]) == top0);
  }
}

TEST_CASE("MX.18 round face (real dispatch): inside a Math module's area a click selects the module, a double-click opens "
          "the one-line bubble; a longer equation typed there turns it into the compact face with its own circuit (one undo "
          "step), and that face typed back to one operation turns round; MX.18b: on the track the module is round too, "
          "and its bubble retypes it into the full face (scopes, trace tap) in one step") {
  DeepUi u(0, 1600, 900, 1.0f, "A * (1 - B)", {"A * B"});
  {  // MX.18b (Q?-MX.18-a): on the track — round, its pins on its rim, its bubble on a double-click
    const doc::DeviceId top = u.more[0];
    REQUIRE(u.node(top).mathOp);
    CHECK(u.node(top).panelRound);
    CHECK(u.node(top).h == doctest::Approx((doc::kMathOpLabelH + doc::kMathOpDiameter) * u.node(top).scale));
    CHECK(u.node(top).inputs.size() >= 2);  // A and B
    CHECK(doc::panelTaps(*doc::findDevice(*u.ctx.doc(), top).device->panel).empty());
    {
      const Node& n = u.node(top);
      circuit::CircuitCanvas::View v;
      v.zoom = 2.0 / n.scale;
      v.x = n.x - 100.0 / v.zoom;
      v.y = n.y - 100.0 / v.zoom;
      u.canvas().setView(v);
      u.settle();
    }
    const size_t h = u.history();
    u.d.doubleClick(u.centre(u.node(top)));
    u.settle();
    panel::MathProgramEditor* ed = panel::mathProgramEditorOf(u.canvas());
    REQUIRE(ed != nullptr);
    CHECK(ed->oneLine());
    CHECK(ed->text() == "A * B");
    u.d.type(" + C");
    u.d.press("Enter");
    u.settle();
    CHECK(panel::mathProgramEditorOf(u.canvas()) == nullptr);
    CHECK(u.history() == h + 1);
    CHECK(equationOf(*u.ctx.doc(), top) == "A * B + C");
    CHECK_FALSE(u.node(top).mathOp);  // the full face, with its scopes and their tap
    CHECK(doc::panelTaps(*doc::findDevice(*u.ctx.doc(), top).device->panel).size() == 1);
    REQUIRE(u.ctx.undo());
    u.settle();
    CHECK(u.node(top).mathOp);
    CHECK(equationOf(*u.ctx.doc(), top) == "A * B");
  }
  REQUIRE(u.view().enterInterior(u.level[0], false));
  u.settle();
  const doc::DeviceId g = u.pp().nodes[u.kid(u.level[0], "A * C")].device;
  auto look = [&] {  // the module at 2 px a unit
    const Node& n = u.node(g);
    circuit::CircuitCanvas::View v;
    v.zoom = 2.0 / n.scale;
    v.x = n.x - 100.0 / v.zoom;
    v.y = n.y - 100.0 / v.zoom;
    u.canvas().setView(v);
    u.settle();
  };
  look();
  {
    const Node& n = u.node(g);
    REQUIRE(n.mathOp);
    CHECK(n.panelRound);
    CHECK_FALSE(n.circuit);
    CHECK(n.h == doctest::Approx((doc::kMathOpLabelH + doc::kMathOpDiameter) * n.scale));
    CHECK(n.bypassHover);  // (BP.1: its Bypass button shows on hover)
    CHECK(n.inputs.size() >= 2);
  }
  // A click: the block's (selected), no bubble.
  u.d.click(u.centre(u.node(g)));
  u.settle();
  CHECK(u.view().selectedDevices() == std::vector<doc::DeviceId>{g});
  CHECK(panel::mathProgramEditorOf(u.canvas()) == nullptr);
  // A double-click: the bubble on its text; " + B" typed at its end, Enter.
  const size_t h0 = u.history();
  u.d.doubleClick(u.centre(u.node(g)));
  u.settle();
  panel::MathProgramEditor* ed = panel::mathProgramEditorOf(u.canvas());
  REQUIRE(ed != nullptr);
  CHECK(ed->oneLine());
  CHECK(ed->text() == "A * C");
  u.d.type(" + B");
  u.d.press("Enter");
  u.settle();
  CHECK(panel::mathProgramEditorOf(u.canvas()) == nullptr);
  CHECK(u.history() == h0 + 1);
  CHECK(equationOf(*u.ctx.doc(), g) == "A * C + B");
  CHECK_FALSE(u.node(g).mathOp);
  CHECK(u.node(g).circuit);  // the compact face, its two operations in its area — each a round module
  for (const uint32_t k : u.node(g).areaKids) CHECK(u.pp().nodes[k].mathOp);
  REQUIRE(u.ctx.undo());
  u.settle();
  CHECK(u.node(g).mathOp);
  CHECK(equationOf(*u.ctx.doc(), g) == "A * C");
  REQUIRE(u.ctx.redo());
  u.settle();
  REQUIRE_FALSE(u.node(g).mathOp);
  // The compact face's equation box (8, 8, 164 wide): typed back to one operation.
  look();
  const size_t h1 = u.history();
  const Node& n = u.node(g);
  u.d.click(u.dev({n.x + 90.0f * n.scale, n.y + 21.0f * n.scale}));
  u.settle();
  for (int i = 0; i < 12; ++i) u.d.press("Backspace");
  u.d.type("tanh(A)");
  u.d.press("Enter");
  u.settle();
  CHECK(u.history() == h1 + 1);
  CHECK(equationOf(*u.ctx.doc(), g) == "tanh(A)");
  CHECK(u.node(g).mathOp);
  REQUIRE(u.ctx.undo());
  u.settle();
  CHECK_FALSE(u.node(g).mathOp);
}

TEST_CASE("render: math-op-sheet (MX.18: the round faces inside a Math module's area — × + − ÷ sin tanh min z⁻¹ × 0.5 "
          "1 − x² < — idle, one hovered, one selected, one bypassed, beside a compact face of two operations), 1x and 2x") {
  constexpr std::string_view kSheet = "min(A * B + (C - D) / F, tanh(sin(G))) * 0.5 + (1 - H[-1]) ^ 2 * (A < B)";
  for (const float s : {1.0f, 2.0f}) {
    const std::string sfx = s == 1.0f ? "-1x" : "-2x";
    DeepUi u(0, static_cast<uint32_t>(1500 * s), static_cast<uint32_t>(800 * s), s, kSheet);
    auto kid = [&](std::string_view eq) { return u.pp().nodes[u.kid(u.level[0], eq)].device; };
    // One child given two operations: the compact face beside the round ones.
    {
      doc::DocumentStore& st = u.ctx.store();
      const auto e = doc::ops::setMathEquation(*st.current(), st.ids(), kid("A < B"), "A < B * 0.5");
      REQUIRE(e.ok());
      REQUIRE(st.dispatch(e->command).ok());
      u.settle();
    }
    REQUIRE(u.view().enterInterior(u.level[0], false));
    u.settle();
    size_t round = 0;
    for (const uint32_t k : u.node(u.level[0]).areaKids) round += u.pp().nodes[k].mathOp ? 1 : 0;
    CHECK(round >= 11);
    // − bypassed, + selected, 1 − hovered (its input is cabled: the ring and the Bypass button, the glyph stays); × 0.5
    // and the rest idle.
    // (A switched-off module inside leaves the outer module with no equation — MX.10 —, so its face is laid out again:
    // its interior shown whole once more.)
    REQUIRE(u.view().toggleDevicesActive(std::vector<doc::DeviceId>{kid("C - D")}));
    u.settle();
    REQUIRE(u.view().enterInterior(u.level[0], false));
    u.settle();
    u.d.click(u.centre(u.node(kid("I + J"))));
    u.settle();
    u.d.move(u.centre(u.node(kid("1 - I"))));
    u.settle();
    REQUIRE(u.d.enableGpu().ok());
    u.d.advance(0.3);
    auto img = u.d.render();
    REQUIRE(img.ok());
    const ui::IRect cr = u.canvas().rect();
    Image out;
    out.width = static_cast<uint32_t>(cr.w);
    out.height = static_cast<uint32_t>(cr.h);
    out.rgba.resize(size_t{out.width} * out.height * 4);
    for (uint32_t y = 0; y < out.height; ++y)
      for (uint32_t x = 0; x < out.width; ++x) {
        const uint8_t* p = img->pixel(static_cast<uint32_t>(cr.x) + x, static_cast<uint32_t>(cr.y) + y);
        std::copy(p, p + 4, out.pixel(x, y));
      }
    checkImage("math-op-sheet" + sfx, out);
  }
}

TEST_CASE("render: deep-zoom-depth3 / -depth8 (MX.18: the view rooted 3 and 8 levels inside nested Math modules: the "
          "interior at full detail, the next level in its module's area, the container path) and math-area-segment-drag "
          "(a cable's segment held mid-drag inside a circuit area)") {
  {
    DeepUi u(kDepth, 1200, 800);
    u.go(3);
    REQUIRE(u.view().enterInterior(u.level[3], false));
    u.settle();
    checkImage("deep-zoom-depth3", u.shotOfCanvas());
    u.go(kDepth);
    REQUIRE(u.view().enterInterior(u.level[kDepth], false));
    u.settle();
    checkImage("deep-zoom-depth8", u.shotOfCanvas());
  }
  {
    DeepUi u(0, 1200, 800, 1.0f, "A * (1 - B) + sin(C)");
    REQUIRE(u.view().enterInterior(u.level[0], false));
    u.settle();
    const DeepUi::Seg s = u.segmentIn(u.level[0]);
    REQUIRE(s.edge != kNone);
    const OrthoPath p0 = *u.canvas().cablePath(s.wire);
    const bool vertical = p0.free[s.slot].vertical;
    const float sign = p0.free[s.slot].hi - p0.free[s.slot].pos >= p0.free[s.slot].pos - p0.free[s.slot].lo ? 1.0f : -1.0f;
    const Vec2 mid = u.dev(u.segMid(s));
    REQUIRE(u.d.enableGpu().ok());
    u.d.move(mid);
    u.d.down(mid);
    for (int i = 1; i <= 6; ++i) u.d.move(vertical ? Vec2{mid.x + sign * 3.0f * static_cast<float>(i), mid.y} : Vec2{mid.x, mid.y + sign * 3.0f * static_cast<float>(i)}, mod::kAlt);
    REQUIRE(u.canvas().routingCable());
    u.d.advance(0.3);
    auto img = u.d.render();
    REQUIRE(img.ok());
    const ui::IRect cr = u.canvas().rect();
    Image out;
    out.width = static_cast<uint32_t>(cr.w);
    out.height = static_cast<uint32_t>(cr.h);
    out.rgba.resize(size_t{out.width} * out.height * 4);
    for (uint32_t y = 0; y < out.height; ++y)
      for (uint32_t x = 0; x < out.width; ++x) {
        const uint8_t* p = img->pixel(static_cast<uint32_t>(cr.x) + x, static_cast<uint32_t>(cr.y) + y);
        std::copy(p, p + 4, out.pixel(x, y));
      }
    checkImage("math-area-segment-drag", out);
    u.d.up(vertical ? Vec2{mid.x + sign * 18.0f, mid.y} : Vec2{mid.x, mid.y + sign * 18.0f}, PointerButton::Left, mod::kAlt);
    u.settle();
  }
}

TEST_CASE("MX.18 in and out (real dispatch): a double-click on an area shows that interior, Backspace goes one container "
          "out, a crumb goes to its level, F shows the whole project") {
  DeepUi u(3);
  // The module on the track at a readable size: its area holds the next level as a sketch.
  const Node& n = u.node(u.level[0]);
  circuit::CircuitCanvas::View v;
  v.zoom = 1.0;
  v.x = n.x - 80.0;
  v.y = n.y - 80.0;
  u.canvas().setView(v);
  u.settle();
  CHECK(u.view().crumbs().empty());  // (in no area)
  auto arrive = [&] {
    u.d.advance(0.6);
    u.settle();
    CHECK_FALSE(u.view().animatingView());
  };
  // Double-click on the area: the interior of level 0, whole.
  u.d.doubleClick(u.areaCentre(u.level[0]));
  arrive();
  {
    const Node& o = u.node(u.level[0]);
    const Rect a{u.dev({o.areaX, o.areaY}).x, u.dev({o.areaX, o.areaY}).y, u.dev({o.areaX + o.areaW, o.areaY + o.areaH}).x, u.dev({o.areaX + o.areaW, o.areaY + o.areaH}).y};
    const ui::IRect cr = u.canvas().rect();
    CHECK(a.x0 >= static_cast<float>(cr.x) - 1.0f);
    CHECK(a.x1 <= static_cast<float>(cr.right()) + 1.0f);
    CHECK(a.y0 >= static_cast<float>(cr.y) - 1.0f);
    CHECK(a.y1 <= static_cast<float>(cr.bottom()) + 1.0f);
    CHECK(std::max((a.x1 - a.x0) / static_cast<float>(cr.w), (a.y1 - a.y0) / static_cast<float>(cr.h)) > 0.9f);
  }
  // Again on the nested module's area, twice: two levels further in; the view roots itself on the way.
  // (Near the area's top-left corner: its middle may be on the next level's module, whose area would be entered.)
  auto corner = [&](doc::DeviceId g) {
    const Node& o = u.node(g);
    return u.dev({o.areaX + o.areaW * 0.06f, o.areaY + o.areaH * 0.08f});
  };
  u.d.doubleClick(corner(u.level[1]));
  arrive();
  u.d.doubleClick(corner(u.level[2]));
  arrive();
  CHECK(u.depth() >= 1);
  std::vector<ProjectPatchView::Crumb> cs = u.view().crumbs();
  REQUIRE(cs.size() == 4);  // the track, levels 0, 1, 2
  CHECK(cs[0].name == "Math");
  CHECK(cs[3].group == u.level[2]);
  // Backspace (nothing selected): one container out.
  u.canvas().clearSelection();
  u.d.press("Backspace");
  arrive();
  cs = u.view().crumbs();
  REQUIRE(cs.size() == 3);
  CHECK(cs.back().group == u.level[1]);
  // A crumb: the first group's interior; then the track's crumb: the project's frame, the module framed.
  u.d.advance(0.1);
  REQUIRE(u.d.enableGpu().ok());
  (void)u.d.render();  // (the crumbs are laid out when painted)
  REQUIRE(u.view().goToCrumb(1));
  arrive();
  cs = u.view().crumbs();
  REQUIRE(cs.size() == 2);
  CHECK(cs.back().group == u.level[0]);
  REQUIRE(u.view().goToCrumb(0));
  arrive();
  CHECK(u.depth() == 0);
  CHECK(u.view().crumbs().empty());
  // F from deep inside: the whole project.
  u.go(3);
  REQUIRE(u.depth() == 4);
  u.d.press("f");
  arrive();
  CHECK(u.depth() == 0);
  CHECK_FALSE(u.pp().rooted);
}

TEST_CASE("MX.18 zoom steps: out stops where the whole circuit shows with a margin; in stops at the cap where there is no "
          "interior under the pointer") {
  DeepUi u(1);
  u.view().fitAll(false);
  u.settle();
  const ui::IRect cr = u.canvas().rect();
  const Vec2 centre{static_cast<float>(cr.x) + static_cast<float>(cr.w) * 0.5f, static_cast<float>(cr.y) + static_cast<float>(cr.h) * 0.5f};
  for (int i = 0; i < 200; ++i) u.d.wheel(centre, -1.0f, 0.0f, mod::kCtrl);
  u.settle();
  const double floor = u.canvas().zoomFloor();
  CHECK(u.canvas().view().zoom == doctest::Approx(floor));
  CHECK(floor <= 1.0);
  // The whole scene is on screen there, taking at least a quarter of it one way.
  const circuit::CircuitScene& sc = *u.canvas().scene();
  const double sw = (sc.x1 - sc.x0) * floor, sh = (sc.y1 - sc.y0) * floor;
  CHECK(sw <= cr.w + 1.0);
  CHECK(sh <= cr.h + 1.0);
  CHECK((floor == doctest::Approx(1.0) || std::max(sw / cr.w, sh / cr.h) >= 0.49));
  // In, the pointer on the canvas's empty corner far from any area: the cap.
  const Vec2 corner{static_cast<float>(cr.right()) - 4.0f, static_cast<float>(cr.bottom()) - 4.0f};
  REQUIRE(u.canvas().nodeAt(corner) == kNone);
  for (int i = 0; i < 200; ++i) u.d.wheel(corner, 1.0f, 0.0f, mod::kCtrl);
  u.settle();
  CHECK(u.canvas().view().zoom == doctest::Approx(16.0));
  CHECK(u.depth() == 0);
}

TEST_CASE("MX.18 a root that goes (undo past the module's creation) leaves the view in what is left") {
  DeepUi u(2);
  u.go(2);
  REQUIRE(u.depth() == 3);
  // Undo the edits that gave the levels their operations (the history may take several in one step): the view is
  // rooted in the deepest level that still has an area, each time, and in the project's frame once none has.
  size_t before = u.depth();
  for (int i = 0; i < 8 && u.depth() > 0; ++i) {
    if (!u.ctx.undo()) break;
    u.settle();
    CHECK(u.depth() <= before);
    before = u.depth();
    CHECK(u.pp().rooted == (u.depth() > 0));
    if (u.depth() > 0) {
      const doc::Device* dv = doc::findDevice(*u.ctx.doc(), u.view().root()).device;
      REQUIRE(dv != nullptr);
      CHECK(u.node(u.view().root()).circuit);
      CHECK(u.node(u.view().root()).areaScale == 1.0f);
    }
    REQUIRE(u.canvas().scene() != nullptr);
    CHECK(std::isfinite(u.canvas().view().zoom));
    CHECK(std::isfinite(u.canvas().view().x));
  }
  CHECK(u.depth() == 0);
  CHECK_FALSE(u.pp().rooted);
  // Redo brings the modules back; the view stays where it is (the project's frame).
  REQUIRE(u.ctx.redo());
  u.settle();
  CHECK(u.depth() == 0);
}

TEST_CASE("MX.18 still at depth 8: no frames, no rebuilds, no cable placements; a paint draws only what is inside") {
  DeepUi u;
  u.go(kDepth);
  REQUIRE(u.d.enableGpu().ok());
  u.d.leave();
  u.d.advance(1.0);
  REQUIRE(u.view().root() == u.level[kDepth]);
  CHECK_FALSE(u.d.tree().needsFrame());
  const uint64_t frames = u.d.framesDrawn(), rebuilds = u.view().stats().rebuilds, reroots = u.view().stats().reroots;
  const uint64_t places = u.canvas().cablePlaces(), passes = u.canvas().cableLanePasses();
  u.d.advance(2.0);
  CHECK(u.d.framesDrawn() == frames);
  CHECK(u.view().stats().rebuilds == rebuilds);
  // Forced repaints: drawn again, nothing rebuilt, placed or re-rooted.
  double ms = 0.0;
  for (int i = 0; i < 20; ++i) {
    u.canvas().markDirty();
    const auto t0 = std::chrono::steady_clock::now();
    u.d.advance(1.0 / 60.0);
    ms += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
  }
  CHECK(u.d.framesDrawn() > frames);
  CHECK(u.view().stats().rebuilds == rebuilds);
  CHECK(u.view().stats().reroots == reroots);
  CHECK(u.canvas().cablePlaces() == places);
  CHECK(u.canvas().cableLanePasses() == passes);
  // What the model holds at depth 8: the root's module (not drawn), its two sockets and its blocks — nothing of the
  // eight levels around it.
  CHECK(u.pp().nodes.size() <= 8);
  CHECK(u.pp().bands.size() == 1);
  MESSAGE("depth 8: model nodes " << u.pp().nodes.size() << ", nodes painted " << u.canvas().stats().nodesPainted << ", mean frame "
                                  << ms / 20.0 << " ms (check build)");
}
