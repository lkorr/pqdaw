// CB.1 (docs/plans/CB.md; user 2026-12-08: "not-modulating wires will just be normal run-of-the-mill Max/MSP-like cables
// with right angles, no physics, and a clean easy intuitive way to shuffle and order the cabling around. Modulation
// wires can for now continue to be the physics cables"): in the project patch view a cable that does not end on a
// parameter is an orthogonal path; a cable into a parameter still hangs and swings. Which is which, the gestures on a
// segment through the real pointer dispatch (hover, drag, re-order across a neighbour, double-click, the menu's Tidy),
// undo / redo, save / load, the cable gestures that were there before (select, Delete, X-cut and re-plug, Tab insert),
// and "nothing is computed while nothing moves". Goldens: ortho-bundle, ortho-feedback, ortho-lanes-1x / -2x.

#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <memory>
#include <string>
#include <vector>

#include "../ui/golden_check.h"
#include "pq/document/devices.h"
#include "pq/document/edit_devices.h"
#include "pq/document/edit_tracks.h"
#include "pq/document/modules_math.h"
#include "pq/document/serialize.h"
#include "pq/ui/image.h"
#include "pq/ui/overlay.h"
#include "pq/ui/test_driver.h"
#include "pq/views/circuit/cables.h"
#include "pq/views/circuit/node_catalog.h"
#include "pq/views/circuit/node_menu.h"
#include "pq/views/circuit/ortho.h"
#include "pq/views/fake_transport.h"
#include "pq/views/project_patch/project_patch_view.h"
#include "pq/views/shell/shell.h"
#include "views_test_util.h"

using namespace pq;
using namespace pq::ui;
using namespace pq::views;
using namespace pq::views::project_patch;
using circuit::kOrthoFirst;
using circuit::kOrthoLane;
using circuit::kOrthoLast;
using circuit::kOrthoMid;
using circuit::kOrthoNone;
using circuit::kOrthoRail;
using circuit::OrthoPath;
using circuit::OrthoShape;
using graph::Point2;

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

// An audio track in the shell's project patch view at zoom 1: free blocks placed on a grid by the real node menu (Tab, a
// name, Enter), cabled by document wires.
struct Ui {
  FakeTransport port;
  ViewContext ctx{port};
  TestDriver d;
  std::unique_ptr<Shell> shell;
  doc::TrackId track;

  explicit Ui(float scale = 1.0f) : d(static_cast<uint32_t>(1600 * scale), static_cast<uint32_t>(900 * scale), scale) {
    circuit::clearRecentNodes();
    ctx.setDeviceLibrary(&devLib());
    doc::DocumentStore& st = ctx.store();
    auto e = doc::ops::createTrack(*st.current(), st.ids(), doc::TrackKind::Audio, {}, "Cables");
    REQUIRE(e.ok());
    REQUIRE(st.dispatch(e->command).ok());
    track = e->tracks.at(0);
    ctx.setShelved(kNothingShelved);  // SV.1: the pictures have the status bar's Device button
    auto s = Shell::create(d.tree(), ctx);
    REQUIRE_MESSAGE(s.ok(), (s.ok() ? "" : s.error().message));
    shell = std::move(*s);
    d.tree().layoutNow();
    view().setPushAnimated(false);
    view().setShown(true, false);
    d.tree().layoutNow();
    view().focusBand(track, false);
    d.tree().layoutNow();
    frame();
    d.tree().setFocus(&view().canvas());
  }
  ~Ui() { d.tree().setRoot(std::make_unique<Widget>()); }
  void frame() {
    view().sync();
    const Band& b = view().patch().bands[view().patch().bandOf(track)];
    circuit::CircuitCanvas::View v;
    v.zoom = 1.0;
    v.x = b.x0 - 40.0f;
    v.y = b.y - 40.0f;
    view().canvas().setView(v);
    d.tree().layoutNow();
    d.step();
  }
  ProjectPatchView& view() const {
    ProjectPatchView* v = findProjectPatch(*shell);
    REQUIRE(v != nullptr);
    return *v;
  }
  ProjectCanvas& canvas() const { return view().canvas(); }
  const ProjectPatch& pp() const { return view().patch(); }
  const circuit::CircuitScene& scene() const { return *view().scene().scene; }
  size_t history() const { return ctx.store().history().cursor(); }
  Vec2 dev(Point2 w) const { return canvas().toDevice(w); }
  const Node& node(doc::DeviceId g) const {
    const uint32_t n = pp().nodeOf(g);
    REQUIRE(n != kNone);
    return pp().nodes[n];
  }
  circuit::NodeMenu* menu() const {
    for (size_t i = shell->overlay().childCount(); i-- > 0;)
      if (auto* m = dynamic_cast<circuit::NodeMenu*>(&shell->overlay().child(i))) return m;
    return nullptr;
  }
  doc::DeviceId newest() const {
    doc::DeviceId best;
    doc::forEachTrack(*ctx.doc(), [&](const doc::Track& t, const doc::Track*) {
      for (const doc::DevicePtr& x : t.devices)
        if (x->id.value > best.value) best = x->id;
    });
    if (const doc::DeviceLoc l = doc::findDevice(*ctx.doc(), best); l.device != nullptr && l.device->group.valid())
      best = doc::outermostGroup(l.track->devices, best);
    return best;
  }
  // Tab at world point `w`, `query` typed, Enter: the block placed (or, over a cable, inserted into it).
  doc::DeviceId place(Point2 w, std::string_view query, std::string_view name) {
    const size_t h0 = history();
    d.move(dev(w));
    REQUIRE(d.press("Tab") == KeyResult::Widget);
    d.step();
    REQUIRE(menu() != nullptr);
    d.type(query);
    REQUIRE(menu()->highlightedEntry() != nullptr);
    CHECK(menu()->highlightedEntry()->name == name);
    d.press("Return");
    d.step();
    view().sync();
    CHECK(menu() == nullptr);
    CHECK(history() == h0 + 1);
    d.tree().layoutNow();
    d.step();
    return newest();
  }
  Point2 spot(float col, float row) const {
    const Band& b = pp().bands[pp().bandOf(track)];
    return {b.x0 + 200.0f + 260.0f * col, b.y + 220.0f + 180.0f * row};
  }
  // A signal cable: main output → main input.
  doc::WireId cable(doc::DeviceId from, doc::DeviceId to) {
    doc::Wire w;
    w.id = ctx.store().ids().wire();
    w.from = from;
    w.to = to;
    auto r = ctx.store().dispatch(doc::AddWire{w});
    REQUIRE_MESSAGE(r.ok(), (r.ok() ? "" : r.error().message));
    settle(true);
    return w.id;
  }
  // A modulation cable: `from`'s main output onto the first control of `to`'s face (found under the pointer, as a drop
  // would find it).
  doc::WireId modCable(doc::DeviceId from, doc::DeviceId to) {
    REQUIRE(d.enableGpu().ok());  // (a module's panel lays out at its first paint: its controls are there from then)
    d.advance(0.3);
    const Node& n = node(to);
    std::string key;
    for (float fy = 0.1f; fy < 1.0f && key.empty(); fy += 0.1f)
      for (float fx = 0.1f; fx < 1.0f && key.empty(); fx += 0.1f) key = canvas().faceParamAt(dev({n.x + fx * n.w, n.y + fy * n.h})).param;
    REQUIRE_MESSAGE(!key.empty(), "the block's face shows no control");
    doc::DeviceId target = to;
    if (const size_t at = key.rfind('@'); at != std::string::npos) {
      target = doc::DeviceId{static_cast<uint32_t>(std::stoul(key.substr(at + 1)))};
      key.resize(at);
    }
    doc::Wire w;
    w.id = ctx.store().ids().wire();
    w.from = from;
    w.to = target;
    w.param = key;
    auto r = ctx.store().dispatch(doc::AddWire{w});
    REQUIRE_MESSAGE(r.ok(), (r.ok() ? "" : r.error().message));
    settle(true);
    d.advance(0.3);
    return w.id;
  }
  void settle(bool sync = false) {
    if (sync) view().sync();  // (a forced sync rebuilds the scene: the selection goes)
    d.tree().layoutNow();
    d.step();
    d.step();
  }
  const doc::Wire* docWire(doc::WireId id) const { return doc::findWire(*ctx.doc(), id); }
  uint32_t edgeOfDoc(doc::WireId id) const {
    for (uint32_t k = 0; k < pp().edges.size(); ++k)
      if (pp().edges[k].wire == id && pp().edges[k].hop == 0 && pp().edges[k].cable && pp().edges[k].drawnTo == kNone) return k;
    // (a wire onto a control inside a closed module is drawn onto the module's block: by its target's block)
    const doc::Wire* w = docWire(id);
    for (uint32_t k = 0; w != nullptr && k < pp().edges.size(); ++k)
      if (pp().edges[k].wire == id && pp().edges[k].cable) return k;
    return kNone;
  }
  // The scene wire of document wire `id` (its first stretch).
  uint32_t wireOf(doc::WireId id) const {
    const uint32_t k = edgeOfDoc(id);
    const ProjectScene& ps = view().scene();
    for (uint32_t w = 0; k != kNone && w < ps.modelEdge.size(); ++w)
      if (ps.modelEdge[w] == k) return w;
    FAIL("no scene wire for the document wire");
    return kNone;
  }
  const OrthoPath& path(doc::WireId id) const {
    const OrthoPath* p = canvas().cablePath(wireOf(id));
    REQUIRE(p != nullptr);
    return *p;
  }
  // The middle of free segment `slot` of the cable (world).
  Point2 segMid(doc::WireId id, uint8_t slot) const {
    const OrthoPath& p = path(id);
    REQUIRE(p.free[slot].seg != kOrthoNone);
    const Point2 a = p.p[p.free[slot].seg], b = p.p[p.free[slot].seg + 1];
    return {0.5f * (a.x + b.x), 0.5f * (a.y + b.y)};
  }
  float pos(doc::WireId id, uint8_t slot = kOrthoMid) const { return path(id).free[slot].pos; }
  float base(doc::WireId id, uint8_t slot = kOrthoMid) const { return path(id).free[slot].base; }
  Cursor cursorAt(Vec2 p) {
    d.move(p);
    return d.tree().cursor();
  }
  // A drag of the cable's free segment by (dx, dy) device px, in steps; `release` false: the button stays down.
  void dragSegment(doc::WireId id, uint8_t slot, Vec2 by, bool release = true, Mods m = mod::kNone) {
    const Vec2 from = dev(segMid(id, slot));
    d.move(from);
    d.down(from);  // (Alt at the press pans the canvas: the modifier comes during the drag)
    for (int i = 1; i <= 6; ++i) d.move({from.x + by.x * static_cast<float>(i) / 6.0f, from.y + by.y * static_cast<float>(i) / 6.0f}, m);
    if (release) {
      d.up({from.x + by.x, from.y + by.y}, PointerButton::Left, m);
      settle();
    }
  }
  // Where the block's main input is drawn (device px).
  Vec2 mainIn(doc::DeviceId g) const {
    const uint32_t n = pp().nodeOf(g);
    REQUIRE(n != kNone);
    const Node& nd = pp().nodes[n];
    REQUIRE(nd.mainIn >= 0);
    return dev(canvas().portWorld(n, static_cast<uint32_t>(nd.mainIn), true));
  }
  bool wired(doc::DeviceId from, doc::DeviceId to) const {
    for (const doc::Wire& w : doc::wiresOf(*ctx.doc()))
      if (!w.fromNoteSource() && !w.toMixer() && w.from == from && w.to == to && w.param.empty()) return true;
    return false;
  }
  Image render() {
    REQUIRE(d.enableGpu().ok());
    d.leave();
    d.advance(0.3);
    auto img = d.render();
    REQUIRE_MESSAGE(img.ok(), (img.ok() ? "" : img.error().message));
    return std::move(*img);
  }
};

bool orthogonal(std::span<const Point2> p) {
  for (size_t i = 0; i + 1 < p.size(); ++i)
    if (p[i].x != p[i + 1].x && p[i].y != p[i + 1].y) return false;
  return true;
}

}  // namespace

TEST_CASE("ortho cables: a cable into an input is orthogonal and still; a cable into a parameter still hangs and swings") {
  Ui u;
  const doc::DeviceId a = u.place(u.spot(0, 0), "vca", "VCA"), b = u.place(u.spot(1, 1), "vca", "VCA"), c = u.place(u.spot(2, 0), "vca", "VCA");
  const doc::WireId ab = u.cable(a, b), bc = u.cable(b, c);
  const doc::WireId mod = u.modCable(a, c);
  const ProjectPatch& pp = u.pp();
  const circuit::CircuitScene& sc = u.scene();
  // By what each cable connects to: orthogonal exactly when its target port is no parameter (nothing about the module).
  uint32_t signal = 0, modulation = 0;
  for (uint32_t k = 0; k < pp.edges.size(); ++k) {
    const Edge& e = pp.edges[k];
    if (!e.cable) {
      CHECK_FALSE(e.ortho);
      continue;
    }
    const Node& to = pp.nodes[e.to];
    const Port* tp = e.toPort < to.inputs.size() ? &to.inputs[e.toPort] : nullptr;
    const bool intoParam = tp != nullptr && (tp->param || tp->anchored);
    CAPTURE(k);
    CHECK(e.ortho == !intoParam);
    uint32_t w = kNone;
    for (uint32_t i = 0; i < u.view().scene().modelEdge.size(); ++i)
      if (u.view().scene().modelEdge[i] == k) w = i;
    REQUIRE(w != kNone);
    const circuit::SceneWire& sw = sc.wires[w];
    CHECK(sw.cable);
    CHECK(sw.ortho == e.ortho);
    const std::span<const Point2> pts = u.canvas().cablePoints(w);
    if (e.ortho) {
      ++signal;
      REQUIRE(u.canvas().cablePath(w) != nullptr);
      CHECK(pts.size() <= circuit::kOrthoMaxPoints);
      CHECK(orthogonal(pts));
      CHECK(sw.pointCount == pts.size());  // the scene's points are the same path (far chunks, grid)
      for (uint32_t i = 0; i < sw.pointCount; ++i) CHECK(sc.points[sw.firstPoint + i] == pts[i]);
    } else {
      ++modulation;
      CHECK(u.canvas().cablePath(w) == nullptr);
      CHECK(pts.size() >= circuit::kCableMinPoints);  // a rope
      CHECK_FALSE(orthogonal(pts));
    }
  }
  CHECK(signal >= 2);
  CHECK(modulation == 1);
  // The two signal cables leave their outputs and enter their inputs horizontally.
  for (const doc::WireId id : {ab, bc}) {
    const OrthoPath& p = u.path(id);
    CHECK(p.shape == OrthoShape::Z);
    CHECK(p.p[0].y == p.p[1].y);
    CHECK(p.p[1].x > p.p[0].x);
    CHECK(p.p[p.n - 2].y == p.p[p.n - 1].y);
    CHECK(p.p[p.n - 1].x > p.p[p.n - 2].x);
  }
  CHECK_FALSE(u.pp().edges[u.edgeOfDoc(mod)].ortho);
  // A block lifted (the canvas's block drag): the rope swings (frames run until it settles), the orthogonal cables are
  // simply where their ports are — at once, asleep.
  CHECK(u.canvas().cablesAnimated());
  CHECK_FALSE(u.canvas().cablesMoving());
  const uint32_t lifted[1] = {u.view().scene().sceneNode[u.pp().nodeOf(a)]};
  const Point2 out0 = u.canvas().cablePoints(u.wireOf(ab)).front();
  u.canvas().setNodeDrag(lifted, {-40.0f, 25.0f});
  CHECK(u.canvas().cablesMoving());  // the modulation rope out of the lifted block
  {
    const std::span<const Point2> pts = u.canvas().cablePoints(u.wireOf(ab));
    CHECK(orthogonal(pts));
    CHECK(pts.front().x == doctest::Approx(out0.x - 40.0f).epsilon(0.001));  // plugged into the lifted block's output, now
    CHECK(pts.front().y == doctest::Approx(out0.y + 25.0f).epsilon(0.001));
  }
  u.canvas().clearNodeDrag();
  CHECK(u.canvas().cablePoints(u.wireOf(ab)).front() == out0);
  double t = 0.0;
  while (t < 3.0 && (u.canvas().cablesMoving() || u.d.tree().needsFrame())) u.d.advance(1.0 / 144.0), t += 1.0 / 144.0;
  CHECK(t < 2.5);
  CHECK_FALSE(u.canvas().cablesMoving());
  CHECK(orthogonal(u.canvas().cablePoints(u.wireOf(ab))));
  CHECK(orthogonal(u.canvas().cablePoints(u.wireOf(bc))));
}

TEST_CASE("ortho cables: hover lights a free segment and shows its resize cursor; a drag moves it, stored relative, one undo step") {
  Ui u;
  const doc::DeviceId a = u.place(u.spot(0, 0), "vca", "VCA"), b = u.place(u.spot(1, 1), "vca", "VCA");
  const doc::WireId ab = u.cable(a, b);
  REQUIRE(u.path(ab).shape == OrthoShape::Z);
  CHECK(u.docWire(ab)->route.empty());
  const float x0 = u.pos(ab);
  CHECK(x0 == doctest::Approx(u.base(ab)));
  CHECK(x0 == doctest::Approx(0.5f * (u.path(ab).p[0].x + u.path(ab).p[3].x)));  // the midpoint
  // Hover: the vertical is free along x (ResizeEW) and lit; a stub is not free (no resize cursor).
  const Vec2 mid = u.dev(u.segMid(ab, kOrthoMid));
  CHECK(u.cursorAt(mid) == Cursor::ResizeEW);
  const circuit::CircuitCanvas::CableSegment hs = u.canvas().hoveredCableSegment();
  CHECK(hs.wire == u.wireOf(ab));
  CHECK(hs.free());
  CHECK(hs.slot == kOrthoMid);
  CHECK(hs.vertical);
  CHECK(u.canvas().hovered().kind == circuit::CanvasHit::Kind::Wire);
  const Point2 s0 = u.path(ab).p[0], s1 = u.path(ab).p[1];
  const Vec2 stub = u.dev({s0.x + 0.6f * (s1.x - s0.x), s0.y});
  CHECK(u.cursorAt(stub) != Cursor::ResizeEW);
  CHECK(u.cursorAt(stub) != Cursor::ResizeNS);
  CHECK(u.canvas().hoveredCableSegment().valid());
  CHECK_FALSE(u.canvas().hoveredCableSegment().free());
  // A click on the segment selects the cable and stores nothing.
  const size_t h0 = u.history();
  u.d.move(mid);
  u.d.click(mid);
  u.settle();
  CHECK(u.canvas().wireSelected(u.wireOf(ab)));
  CHECK(u.history() == h0);
  // A drag of 31 px right (well clear of the snap to its automatic place): the segment follows the pointer while the
  // button is down — nothing in the document yet — and on release the offset is stored on the wire.
  u.dragSegment(ab, kOrthoMid, {31.0f, 4.0f}, false);
  CHECK(u.canvas().routingCable());
  CHECK(u.pos(ab) == doctest::Approx(x0 + 31.0f));
  CHECK(u.docWire(ab)->route.empty());
  CHECK(u.history() == h0);
  CHECK(u.d.tree().cursor() == Cursor::ResizeEW);
  u.d.up({mid.x + 31.0f, mid.y + 4.0f});
  u.settle();
  CHECK_FALSE(u.canvas().routingCable());
  CHECK(u.history() == h0 + 1);
  CHECK(u.ctx.store().history().undoLabel() == "Route Cable");
  CHECK(u.ctx.store().lastChanges().metaOnly());  // view only: no compile
  REQUIRE(u.docWire(ab)->route.size() == 1);
  CHECK(u.docWire(ab)->route[0].mid == doctest::Approx(31.0f));
  CHECK(u.docWire(ab)->route[0].rail == 0.0f);
  CHECK(u.pos(ab) == doctest::Approx(x0 + 31.0f));  // the rebuilt scene draws what the drag showed
  CHECK(u.base(ab) == doctest::Approx(x0));
  CHECK(orthogonal(u.canvas().cablePoints(u.wireOf(ab))));
  CHECK(u.canvas().wireSelected(u.wireOf(ab)));  // (the press selected it)
  // Undo / redo.
  REQUIRE(u.ctx.undo());
  u.settle();
  CHECK(u.docWire(ab)->route.empty());
  CHECK(u.pos(ab) == doctest::Approx(x0));
  REQUIRE(u.ctx.redo());
  u.settle();
  CHECK(u.pos(ab) == doctest::Approx(x0 + 31.0f));
  // Dragged far past the target: clamped so the last stub keeps its minimum; far the other way: the first stub.
  u.dragSegment(ab, kOrthoMid, {600.0f, 0.0f});
  CHECK(u.pos(ab) == doctest::Approx(u.path(ab).p[3].x - circuit::kOrthoMinStub));
  CHECK(u.pos(ab) == doctest::Approx(u.path(ab).free[kOrthoMid].hi));
  u.dragSegment(ab, kOrthoMid, {-900.0f, 0.0f});
  CHECK(u.pos(ab) == doctest::Approx(u.path(ab).p[0].x + circuit::kOrthoMinStub));
  CHECK(u.history() == h0 + 3);
  // Released within the snap of its automatic place: exactly there (the offset is gone from the wire); with Alt: no snap.
  const float back = u.base(ab) - u.pos(ab);
  u.dragSegment(ab, kOrthoMid, {back + 3.0f, 0.0f});
  CHECK(u.pos(ab) == doctest::Approx(u.base(ab)));
  CHECK(u.docWire(ab)->route.empty());
  u.dragSegment(ab, kOrthoMid, {30.0f, 0.0f});
  u.dragSegment(ab, kOrthoMid, {-27.0f, 0.0f}, true, mod::kAlt);
  CHECK(u.pos(ab) == doctest::Approx(u.base(ab) + 3.0f));
  // Esc during a drag: back where it was, nothing stored.
  const size_t h1 = u.history();
  u.dragSegment(ab, kOrthoMid, {50.0f, 0.0f}, false);
  CHECK(u.pos(ab) == doctest::Approx(u.base(ab) + 53.0f));
  (void)u.d.keyDown(key::kEscape);
  u.d.up(u.dev(u.segMid(ab, kOrthoMid)));
  u.settle();
  CHECK_FALSE(u.canvas().routingCable());
  CHECK(u.pos(ab) == doctest::Approx(u.base(ab) + 3.0f));
  CHECK(u.history() == h1);
}

TEST_CASE("ortho cables: a segment is pressed, a key changes the cables, then it is dragged: that cable moves, or nothing when it is gone") {
  Ui u;
  const doc::DeviceId a = u.place(u.spot(0, 0), "vca", "VCA"), b = u.place(u.spot(1, 1), "vca", "VCA");
  const doc::DeviceId c = u.place(u.spot(1.7f, 0.3f), "vca", "VCA"), e = u.place(u.spot(2.7f, 1.3f), "vca", "VCA");
  const doc::WireId other = u.cable(a, b), pressed = u.cable(c, e);
  const auto press = [&] {
    const Vec2 at = u.dev(u.segMid(pressed, kOrthoMid));
    u.d.move(at);
    u.d.down(at);
  };
  const auto drag = [&](Vec2 from) {  // 31 px right, let go
    for (int i = 1; i <= 6; ++i) u.d.move({from.x + 31.0f * static_cast<float>(i) / 6.0f, from.y});
    u.d.up({from.x + 31.0f, from.y});
    u.settle();
  };
  SUBCASE("it is still there") {
    REQUIRE(u.ctx.store().dispatch(doc::RemoveWire{other}).ok());
    u.settle(true);
    const char* key = "Ctrl+Z";  // the earlier cable comes back
    SUBCASE("one more before it") {}
    SUBCASE("one less before it") {
      REQUIRE(u.ctx.undo());
      u.settle(true);
      key = "Ctrl+Y";
    }
    const uint32_t was = u.wireOf(pressed);
    press();
    CHECK(u.d.press(key) == KeyResult::Action);
    u.settle(true);
    REQUIRE(u.wireOf(pressed) != was);
    const size_t h = u.history();
    drag(u.dev(u.segMid(pressed, kOrthoMid)));
    CHECK(u.history() == h + 1);
    REQUIRE(u.docWire(pressed)->route.size() == 1);
    CHECK(u.docWire(pressed)->route[0].mid == doctest::Approx(31.0f));
    if (const doc::Wire* w = u.docWire(other); w != nullptr) CHECK(w->route.empty());
  }
  SUBCASE("it is gone") {
    const Vec2 at = u.dev(u.segMid(pressed, kOrthoMid));
    press();
    CHECK(u.d.press("Ctrl+Z") == KeyResult::Action);
    u.settle(true);
    REQUIRE(u.docWire(pressed) == nullptr);
    const size_t h = u.history();
    drag(at);
    CHECK_FALSE(u.canvas().routingCable());
    CHECK(u.history() == h);
    CHECK(u.docWire(other)->route.empty());
  }
}

TEST_CASE("circuit: a selection box with Shift adds to the blocks that were selected, also after an undo has put others before them") {
  Ui u;
  const doc::DeviceId first = u.place(u.spot(0, 0), "vca", "VCA"), kept = u.place(u.spot(1, 0), "vca", "VCA");
  (void)u.place(u.spot(2, 0), "vca", "VCA");
  REQUIRE(u.ctx.store().dispatch(doc::ops::deleteDevices(*u.ctx.doc(), std::vector<doc::DeviceId>{first})->command).ok());
  u.settle(true);
  const uint32_t n = u.pp().nodeOf(kept);
  REQUIRE(n != kNone);
  const uint32_t one[1] = {u.view().scene().sceneNode[n]};
  REQUIRE(one[0] != kNone);
  u.canvas().select(one, {});
  REQUIRE(u.view().selectedDevices() == std::vector<doc::DeviceId>{kept});
  const Vec2 from = u.dev(u.spot(1.0f, 1.9f));  // on nothing
  REQUIRE(u.canvas().nodeAt(from) == kNone);
  u.d.move(from);
  u.d.down(from, PointerButton::Left, mod::kShift);
  u.d.move({from.x + 30.0f, from.y + 20.0f}, mod::kShift);
  CHECK(u.view().selectedDevices() == std::vector<doc::DeviceId>{kept});
  CHECK(u.d.press("Ctrl+Z") == KeyResult::Action);
  u.settle(true);
  REQUIRE(u.pp().nodeOf(kept) != n);
  u.d.move({from.x + 40.0f, from.y + 30.0f}, mod::kShift);
  CHECK(u.view().selectedDevices() == std::vector<doc::DeviceId>{kept});
  u.d.up({from.x + 40.0f, from.y + 30.0f}, PointerButton::Left, mod::kShift);
  CHECK(u.view().selectedDevices() == std::vector<doc::DeviceId>{kept});
}

TEST_CASE("ortho cables: the offset is relative — moving a block (real drag) keeps it; nothing is laned again during the lift") {
  Ui u;
  const doc::DeviceId a = u.place(u.spot(0, 0), "vca", "VCA"), b = u.place(u.spot(1, 1), "vca", "VCA");
  const doc::WireId ab = u.cable(a, b);
  u.dragSegment(ab, kOrthoMid, {-24.0f, 0.0f});
  REQUIRE(u.docWire(ab)->route.size() == 1);
  CHECK(u.docWire(ab)->route[0].mid == doctest::Approx(-24.0f));
  const float end0 = u.path(ab).p[3].x;
  // Block b lifted and moved right / up: the path follows its port live, the vertical stays 24 left of the (moving)
  // midpoint; the bundle pass does not run per move.
  const Node& nb = u.node(b);
  const Vec2 grip = u.dev({nb.x + 0.5f * nb.w, nb.y + 6.0f});
  u.d.move(grip);
  u.d.down(grip);
  u.d.move({grip.x + 10.0f, grip.y - 5.0f});
  const uint64_t passes = u.canvas().cableLanePasses();
  for (int i = 2; i <= 8; ++i) u.d.move({grip.x + 10.0f * static_cast<float>(i), grip.y - 5.0f * static_cast<float>(i)});
  CHECK(u.canvas().cableLanePasses() == passes);
  CHECK(u.path(ab).p[3].x == doctest::Approx(end0 + 80.0f));
  CHECK(u.pos(ab) - u.base(ab) == doctest::Approx(-24.0f));
  CHECK(u.base(ab) == doctest::Approx(0.5f * (u.path(ab).p[0].x + u.path(ab).p[3].x)));
  u.d.up({grip.x + 80.0f, grip.y - 40.0f});
  u.settle();
  // Dropped: the wire's stored offset is untouched, the path is drawn from it at the block's new place.
  CHECK(u.docWire(ab)->route[0].mid == doctest::Approx(-24.0f));
  CHECK(u.pos(ab) - u.base(ab) == doctest::Approx(-24.0f));
  CHECK(u.path(ab).p[3].x > end0 + 40.0f);
}

TEST_CASE("ortho cables: cables in one channel get lanes; dragging one across its neighbour re-orders them (one undo step)") {
  Ui u;
  // Two outputs in a column into two inputs in a column, both going down: the same midpoint.
  // (rows within the band: its lane runs along its bottom)
  const doc::DeviceId a = u.place(u.spot(0, 0), "vca", "VCA"), b = u.place(u.spot(0, 0.72f), "vca", "VCA");
  const doc::DeviceId c = u.place(u.spot(1.5f, 0.3f), "vca", "VCA"), e = u.place(u.spot(1.5f, 1.4f), "vca", "VCA");
  doc::WireId ac = u.cable(a, e), be = u.cable(b, c);  // a far down, b up a little: they share the channel
  REQUIRE(u.path(ac).shape == OrthoShape::Z);
  REQUIRE(u.path(be).shape == OrthoShape::Z);
  REQUIRE(u.base(ac) == doctest::Approx(u.base(be)));
  const float m = u.base(ac);
  // Evenly spaced about the midpoint, never on top of each other. (`be` is whichever got the left lane.)
  if (u.pos(be) > u.pos(ac)) std::swap(ac, be);
  CHECK(u.pos(be) == doctest::Approx(m - 0.5f * kOrthoLane));
  CHECK(u.pos(ac) == doctest::Approx(m + 0.5f * kOrthoLane));
  CHECK(u.docWire(ac)->route.empty());
  CHECK(u.docWire(be)->route.empty());
  CHECK_FALSE(u.canvas().cableLanes(u.wireOf(ac)).automatic());
  // The left one (b → e) dragged right across the other and let go a little past the lane on its right: it snaps to
  // exactly one lane right of where the other sits without it (the midpoint) — re-ordered, tidy, one step.
  const size_t h0 = u.history();
  u.dragSegment(be, kOrthoMid, {(m + kOrthoLane + 1.5f) - u.pos(be), 0.0f}, false);
  CHECK(u.pos(be) == doctest::Approx(m + kOrthoLane));
  CHECK(u.pos(ac) == doctest::Approx(m));  // the other closed up to the midpoint, now on the left
  u.d.up(u.dev(u.segMid(be, kOrthoMid)));
  u.settle();
  CHECK(u.history() == h0 + 1);
  CHECK(u.ctx.store().history().undoLabel() == "Route Cable");
  REQUIRE(u.docWire(be)->route.size() == 1);
  CHECK(u.docWire(be)->route[0].mid == doctest::Approx(kOrthoLane));
  CHECK(u.docWire(ac)->route.empty());
  CHECK(u.pos(be) == doctest::Approx(m + kOrthoLane));
  CHECK(u.pos(ac) == doctest::Approx(m));
  // One undo: both back in their automatic lanes.
  REQUIRE(u.ctx.undo());
  u.settle();
  CHECK(u.docWire(be)->route.empty());
  CHECK(u.pos(be) == doctest::Approx(m - 0.5f * kOrthoLane));
  CHECK(u.pos(ac) == doctest::Approx(m + 0.5f * kOrthoLane));
  // Without the snap (Alt), dropped 4 right of the midpoint — on top of the other: it stays under the pointer, the
  // other makes room on its left; the offsets of both are stored (the bundle stays as arranged), one step.
  u.dragSegment(be, kOrthoMid, {(m + 4.0f) - u.pos(be), 0.0f}, false, mod::kAlt);
  CHECK(u.pos(be) == doctest::Approx(m + 4.0f));
  CHECK(u.pos(ac) == doctest::Approx(m + 4.0f - kOrthoLane));
  u.d.up(u.dev(u.segMid(be, kOrthoMid)), PointerButton::Left, mod::kAlt);
  u.settle();
  CHECK(u.history() == h0 + 1);
  REQUIRE(u.docWire(be)->route.size() == 1);
  REQUIRE(u.docWire(ac)->route.size() == 1);
  CHECK(u.docWire(be)->route[0].mid == doctest::Approx(4.0f));
  CHECK(u.docWire(ac)->route[0].mid == doctest::Approx(4.0f - kOrthoLane));
  CHECK(u.pos(be) == doctest::Approx(m + 4.0f));
  CHECK(u.pos(ac) == doctest::Approx(m + 4.0f - kOrthoLane));
  CHECK(u.canvas().cableLanes(u.wireOf(ac)).automatic());  // arranged: the pass leaves the bundle alone
  CHECK(u.canvas().cableLanes(u.wireOf(be)).automatic());
  REQUIRE(u.ctx.undo());
  u.settle();
  CHECK(u.docWire(be)->route.empty());
  CHECK(u.docWire(ac)->route.empty());
  CHECK(u.pos(ac) == doctest::Approx(m + 0.5f * kOrthoLane));
}

TEST_CASE("ortho cables: a double-click returns a segment to automatic; Tidy Cables resets the selection or the whole view") {
  Ui u;
  const doc::DeviceId a = u.place(u.spot(0, 0), "vca", "VCA"), b = u.place(u.spot(1, 1), "vca", "VCA"), c = u.place(u.spot(2, 0), "vca", "VCA");
  const doc::WireId ab = u.cable(a, b), bc = u.cable(b, c);
  u.dragSegment(ab, kOrthoMid, {28.0f, 0.0f});
  u.dragSegment(bc, kOrthoMid, {-22.0f, 0.0f});
  REQUIRE(u.docWire(ab)->route.size() == 1);
  REQUIRE(u.docWire(bc)->route.size() == 1);
  CHECK(u.view().routedCables() == 1);  // (bc is selected: the count is of the selection)
  // Double-click on ab's segment: automatic again, one step.
  const size_t h0 = u.history();
  u.d.doubleClick(u.dev(u.segMid(ab, kOrthoMid)));
  u.settle();
  CHECK(u.docWire(ab)->route.empty());
  CHECK(u.pos(ab) == doctest::Approx(u.base(ab)));
  CHECK(u.history() == h0 + 1);
  CHECK(u.docWire(bc)->route.size() == 1);
  REQUIRE(u.ctx.undo());
  u.settle();
  REQUIRE(u.docWire(ab)->route.size() == 1);
  // The cable's menu (right click on it): Tidy Selected Cables resets the selected cable only.
  const Vec2 onAb = u.dev(u.segMid(ab, kOrthoMid));
  u.d.move(onAb);
  u.d.click(onAb);
  u.settle();
  REQUIRE(u.canvas().wireSelected(u.wireOf(ab)));
  u.d.click(u.dev(u.segMid(ab, kOrthoMid)), mod::kNone, PointerButton::Right);
  u.d.step();
  views::test::clickMenuItem(u.d, u.shell->overlay(), "Tidy Selected Cables");
  u.settle();
  CHECK(u.docWire(ab)->route.empty());
  CHECK(u.docWire(bc)->route.size() == 1);
  CHECK(u.ctx.store().history().undoLabel() == "Tidy Cables");
  REQUIRE(u.ctx.undo());
  u.settle();
  // Nothing selected: the band's menu resets every cable in the view, one step.
  u.canvas().clearSelection();
  CHECK(u.view().routedCables() == 2);
  const size_t h1 = u.history();
  CHECK(u.view().tidyCables());
  u.settle();
  CHECK(u.docWire(ab)->route.empty());
  CHECK(u.docWire(bc)->route.empty());
  CHECK(u.history() == h1 + 1);
  CHECK(u.pos(bc) == doctest::Approx(u.base(bc)));
  CHECK_FALSE(u.view().tidyCables());  // nothing left to tidy: no step
  CHECK(u.history() == h1 + 1);
  REQUIRE(u.ctx.undo());
  u.settle();
  CHECK(u.docWire(ab)->route.size() == 1);
  CHECK(u.docWire(bc)->route.size() == 1);
}

TEST_CASE("ortho cables: a feedback cable is the 5-segment path under the blocks; its rail drags up / down, its verticals sideways") {
  Ui u;
  const doc::DeviceId a = u.place(u.spot(0, 0), "vca", "VCA"), b = u.place(u.spot(1, 0), "vca", "VCA");
  const doc::WireId ab = u.cable(a, b);
  const doc::WireId ba = u.cable(b, a);  // back into the first: a loop (played with a sample's delay)
  const OrthoPath p = u.path(ba);
  REQUIRE(p.shape == OrthoShape::S);
  REQUIRE(p.n == 6);
  CHECK(orthogonal(u.canvas().cablePoints(u.wireOf(ba))));
  const Node& na = u.node(a);
  const Node& nb = u.node(b);
  CHECK(p.p[1].x > p.p[0].x);  // out to the right of b's output
  CHECK(p.p[4].x < p.p[5].x);  // into a's input from its left
  const float bottom = std::max(na.y + na.h, nb.y + nb.h), top = std::min(na.y, nb.y);
  CHECK((p.p[2].y >= bottom + circuit::kOrthoClearance - 0.01f || p.p[2].y <= top - circuit::kOrthoClearance + 0.01f));  // past both blocks
  CHECK(u.path(ab).shape != OrthoShape::S);
  // The rail: free along y.
  const Vec2 rail = u.dev(u.segMid(ba, kOrthoRail));
  CHECK(u.cursorAt(rail) == Cursor::ResizeNS);
  const float y0 = u.pos(ba, kOrthoRail);
  u.dragSegment(ba, kOrthoRail, {3.0f, 40.0f});
  CHECK(u.pos(ba, kOrthoRail) == doctest::Approx(y0 + 40.0f));
  REQUIRE(u.docWire(ba)->route.size() == 1);
  CHECK(u.docWire(ba)->route[0].rail == doctest::Approx(40.0f));
  CHECK(u.docWire(ba)->route[0].mid == 0.0f);
  // Its first vertical: sideways, never closer to the output than the minimum stub.
  CHECK(u.cursorAt(u.dev(u.segMid(ba, kOrthoFirst))) == Cursor::ResizeEW);
  const float x1 = u.pos(ba, kOrthoFirst);
  u.dragSegment(ba, kOrthoFirst, {25.0f, 0.0f});
  CHECK(u.pos(ba, kOrthoFirst) == doctest::Approx(x1 + 25.0f));
  u.dragSegment(ba, kOrthoFirst, {-300.0f, 0.0f});
  CHECK(u.pos(ba, kOrthoFirst) == doctest::Approx(u.path(ba).p[0].x + circuit::kOrthoMinStub));
  CHECK(u.docWire(ba)->route[0].rail == doctest::Approx(40.0f));  // each slot keeps its own offset
}

TEST_CASE("ortho cables: offsets are saved with the project and read back; a re-plugged or cut cable starts automatic") {
  Ui u;
  const doc::DeviceId a = u.place(u.spot(0, 0), "vca", "VCA"), b = u.place(u.spot(1, 1), "vca", "VCA"), c = u.place(u.spot(2, 0.4f), "vca", "VCA");
  const doc::WireId ab = u.cable(a, b);
  u.dragSegment(ab, kOrthoMid, {37.0f, 0.0f});
  REQUIRE(u.docWire(ab)->route.size() == 1);
  auto text = doc::serializeProject(*u.ctx.doc(), u.ctx.store().view());
  REQUIRE(text.ok());
  CHECK(text->find("\"route\"") != std::string::npos);
  doc::LoadOptions lo;
  auto back = doc::parseProject(*text, lo);
  REQUIRE_MESSAGE(back.ok(), (back.ok() ? "" : back.error().message));
  const doc::Wire* w = doc::findWire(*back->project, ab);
  REQUIRE(w != nullptr);
  CHECK(w->route == u.docWire(ab)->route);
  // An automatic cable writes no "route".
  REQUIRE(u.ctx.undo());
  auto plain = doc::serializeProject(*u.ctx.doc(), u.ctx.store().view());
  REQUIRE(plain.ok());
  CHECK(plain->find("\"route\"") == std::string::npos);
  REQUIRE(u.ctx.redo());
  u.settle();
  // X over the cable cuts it; its source half onto another input: the new cable is orthogonal, on its automatic path.
  const size_t h0 = u.history();
  u.d.move(u.dev(u.segMid(ab, kOrthoMid)));
  u.d.keyDown('x');
  u.d.keyUp('x');
  u.d.step();
  REQUIRE(u.canvas().cutting());
  const Vec2 cin = u.mainIn(c);
  u.d.move(cin);
  u.d.click(cin);
  u.d.step();
  u.view().sync();
  if (u.canvas().cutting()) {  // the other half still hangs: let it go on empty canvas
    const Vec2 empty = u.dev(u.spot(3.0f, 1.2f));
    u.d.move(empty);
    u.d.click(empty);
    u.d.step();
  }
  u.settle();
  INFO("status: " << u.ctx.status());
  CHECK_FALSE(u.canvas().cutting());
  CHECK(u.wired(a, c));
  CHECK_FALSE(u.wired(a, b));
  CHECK(u.history() == h0 + 1);
  for (const doc::Wire& x : doc::wiresOf(*u.ctx.doc()))
    if (x.from == a && x.to == c) {
      CHECK(x.route.empty());
      CHECK(u.path(x.id).shape == OrthoShape::Z);
      CHECK(u.pos(x.id) == doctest::Approx(u.base(x.id)));
    }
}

TEST_CASE("ortho cables: select, Delete and insert-on-cable work on the orthogonal path") {
  Ui u;
  const doc::DeviceId a = u.place(u.spot(0, 0), "vca", "VCA"), b = u.place(u.spot(1.6f, 1), "vca", "VCA");
  const doc::WireId ab = u.cable(a, b);
  const OrthoPath p = u.path(ab);
  // Every segment of the path is the cable under the pointer (and nothing a few px off it is).
  for (uint32_t i = 0; i + 1 < p.n; ++i) {
    const Point2 m{0.5f * (p.p[i].x + p.p[i + 1].x), 0.5f * (p.p[i].y + p.p[i + 1].y)};
    if (std::hypot(p.p[i + 1].x - p.p[i].x, p.p[i + 1].y - p.p[i].y) < 24.0f) continue;
    CAPTURE(i);
    const circuit::CanvasHit hit = u.canvas().hitTest(u.dev(m));
    CHECK(hit.kind == circuit::CanvasHit::Kind::Wire);
    CHECK(hit.index == u.wireOf(ab));
    CHECK(u.canvas().cableSegmentAt(u.dev(m)).seg == i);
    const bool vertical = p.p[i].x == p.p[i + 1].x;
    const circuit::CanvasHit off = u.canvas().hitTest(u.dev({m.x + (vertical ? 12.0f : 0.0f), m.y + (vertical ? 0.0f : 12.0f)}));
    CHECK_FALSE((off.kind == circuit::CanvasHit::Kind::Wire && off.index == u.wireOf(ab)));
  }
  // Tab over its vertical inserts a block into it: a → new → b, both orthogonal.
  const doc::DeviceId mid = u.place(u.segMid(ab, kOrthoMid), "vca", "VCA");
  CHECK(mid != a);
  CHECK(mid != b);
  CHECK(u.wired(a, mid));
  CHECK(u.wired(mid, b));
  CHECK_FALSE(u.wired(a, b));
  doc::WireId am;
  for (const doc::Wire& x : doc::wiresOf(*u.ctx.doc())) {
    if (x.fromNoteSource() || x.toMixer() || !x.param.empty()) continue;
    CHECK(x.route.empty());
    CHECK(orthogonal(u.canvas().cablePoints(u.wireOf(x.id))));
    if (x.from == a && x.to == mid) am = x.id;
  }
  REQUIRE(am.valid());
  // A click on a stub selects the cable; Delete removes it (one step).
  const OrthoPath q = u.path(am);
  const Vec2 onStub = u.dev({q.p[q.n - 1].x - 0.5f * (q.p[q.n - 1].x - q.p[q.n - 2].x), q.p[q.n - 1].y});
  const size_t h0 = u.history();
  u.d.move(onStub);
  u.d.click(onStub);
  u.settle();
  REQUIRE(u.canvas().wireSelected(u.wireOf(am)));
  CHECK(u.d.press("Delete") != KeyResult::Unhandled);
  u.settle();
  CHECK(u.docWire(am) == nullptr);
  CHECK(u.history() == h0 + 1);
}

TEST_CASE("ortho cables: a still view computes nothing — no path, no bundle pass, no frames; paints and hovers do not either") {
  Ui u;
  const doc::DeviceId a = u.place(u.spot(0, 0), "vca", "VCA"), b = u.place(u.spot(0, 0.8f), "vca", "VCA");
  const doc::DeviceId c = u.place(u.spot(1.5f, 0.6f), "vca", "VCA"), e = u.place(u.spot(2.4f, 1.4f), "vca", "VCA");
  const doc::WireId ac = u.cable(a, c);
  (void)u.cable(b, e);
  (void)u.cable(e, a);  // a feedback cable too
  REQUIRE(u.d.enableGpu().ok());
  u.d.advance(1.0);
  CHECK(u.canvas().cablesAnimated());  // the app's setting: ropes would swing; orthogonal cables have nothing to
  const uint64_t places = u.canvas().cablePlaces(), passes = u.canvas().cableLanePasses();
  CHECK(places > 0);
  CHECK_FALSE(u.canvas().cablesMoving());
  CHECK_FALSE(u.d.tree().needsFrame());
  // Idle time: no frames at all.
  const uint64_t frames = u.d.framesDrawn();
  u.d.advance(2.0);
  CHECK(u.d.framesDrawn() == frames);
  // Repaints (forced), hovering along and off the cables, a click that selects one: drawn again, nothing placed.
  const uint64_t painted = u.canvas().stats().cablesPainted;
  for (int i = 0; i < 12; ++i) {
    u.canvas().markDirty();
    u.d.advance(1.0 / 60.0);
  }
  CHECK(u.d.framesDrawn() > frames);
  CHECK(u.canvas().stats().cablesPainted >= painted);
  const Point2 m = u.segMid(ac, kOrthoMid);
  for (int i = -20; i <= 20; i += 4) {
    u.d.move(u.dev({m.x + static_cast<float>(i), m.y + 0.5f * static_cast<float>(i)}));
    u.d.advance(1.0 / 60.0);
  }
  u.d.click(u.dev(m));
  u.d.advance(0.5);
  CHECK(u.canvas().wireSelected(u.wireOf(ac)));
  // A pan and a zoom move no cable in the world: still nothing.
  u.canvas().panBy(30.0f, -12.0f);
  u.d.advance(0.3);
  u.canvas().zoomAt(u.dev(m), 1.3);
  u.d.advance(0.6);
  CHECK(u.canvas().cablePlaces() == places);
  CHECK(u.canvas().cableLanePasses() == passes);
  CHECK_FALSE(u.canvas().cablesMoving());
  CHECK_FALSE(u.d.tree().needsFrame());
}

// ---- goldens ---------------------------------------------------------------------------------------------------------

namespace {
// Three sources into two targets through one channel (a fan-out, a fan-in, up and down), two of the cables arranged by
// hand, and a modulation rope for contrast.
void bundleScene(Ui& u) {
  const doc::DeviceId a = u.place(u.spot(0, 0), "vca", "VCA"), b = u.place(u.spot(0, 0.7f), "vca", "VCA"), c = u.place(u.spot(0, 1.4f), "vca", "VCA");
  const doc::DeviceId x = u.place(u.spot(1.7f, 0.35f), "vca", "VCA"), y = u.place(u.spot(1.7f, 1.05f), "vca", "VCA");
  const doc::WireId ax = u.cable(a, x), by = u.cable(b, y), cx = u.cable(c, x);
  (void)u.cable(a, y);
  (void)u.modCable(c, y);
  u.dragSegment(cx, kOrthoMid, {-40.0f, 0.0f});
  u.dragSegment(ax, kOrthoMid, {-2.0f * kOrthoLane - 4.0f, 0.0f});
  (void)by;
  u.canvas().clearSelection();
  u.settle();
}
}  // namespace

TEST_CASE("render: ortho-bundle — parallel lanes, a bundle arranged by hand, a fan-out, beside a modulation rope") {
  Ui u;
  bundleScene(u);
  checkImage("ortho-bundle", u.render());
}

TEST_CASE("render: ortho-feedback — a loop: the forward cable and the 5-segment cable back under the blocks") {
  Ui u;
  const doc::DeviceId a = u.place(u.spot(0, 0), "vca", "VCA"), b = u.place(u.spot(1, 0), "vca", "VCA"), c = u.place(u.spot(2, 1), "vca", "VCA");
  (void)u.cable(a, b);
  (void)u.cable(b, c);
  (void)u.cable(c, a);
  (void)u.cable(b, a);
  u.canvas().clearSelection();
  u.settle();
  checkImage("ortho-feedback", u.render());
}

namespace {
void lanesScene(Ui& u) {
  const doc::DeviceId fan = u.place(u.spot(0, 0), "lanes", "Lanes");
  const doc::DeviceId tap = u.place(u.spot(1, 0.45f), "delay tap", "Delay Tap");
  const doc::DeviceId merge = u.place(u.spot(2, 0), "merge", "Merge");
  const doc::DeviceId vca = u.place(u.spot(3, 0.45f), "vca", "VCA");
  (void)u.cable(fan, tap);
  (void)u.cable(tap, merge);
  (void)u.cable(merge, vca);  // merged: a plain cable beside the ribbons
  u.canvas().clearSelection();
  u.settle();
}
}  // namespace

TEST_CASE("render: ortho-lanes-1x — lane ribbons turn their corners (grooves, count badge, arrow along the path)") {
  Ui u;
  lanesScene(u);
  checkImage("ortho-lanes-1x", u.render());
}

TEST_CASE("render: ortho-lanes-2x — the same at 2×") {
  Ui u(2.0f);
  lanesScene(u);
  checkImage("ortho-lanes-2x", u.render());
}

// ---- CB.2: modules over cables, the thinner look, the arrows (docs/plans/CB.md "CB.2") -------------------------------

namespace {
// Whether the pixel at world point `w` of `img` is the audio cable's blue (the tube; the canvas, the faces and the
// selection's amber are not).
bool cableBlue(const Ui& u, const Image& img, Point2 w) {
  const Vec2 p = u.dev(w);
  const auto x = static_cast<uint32_t>(std::lround(p.x)), y = static_cast<uint32_t>(std::lround(p.y));
  REQUIRE(x < img.width);
  REQUIRE(y < img.height);
  const uint8_t* c = img.pixel(x, y);
  return c[2] > 180 && c[2] > c[0] + 50;
}
// Block `g` dragged by its body so that its centre lands on world point `to` (a real pointer drag).
// (Ctrl: it only moves; without it a block dropped on a cable goes into it, CD.1.)
void dragBlockOnto(Ui& u, doc::DeviceId g, Point2 to) {
  const Node nd = u.node(g);
  // Where a press takes the block (not a control of its face, once the face is laid out; not a port).
  Point2 grip{nd.x + 0.5f * nd.w, nd.y + 6.0f};
  bool found = false;
  for (float fy = 0.04f; fy < 1.0f && !found; fy += 0.04f)
    for (float fx = 0.5f; fx < 1.0f && !found; fx += 0.04f) {
      const Point2 q{nd.x + fx * nd.w, nd.y + fy * nd.h};
      const circuit::CanvasHit hit = u.canvas().hitTest(u.dev(q));
      if (hit.kind == circuit::CanvasHit::Kind::Node && hit.index == u.view().scene().sceneNode[u.pp().nodeOf(g)] &&
          u.canvas().faceParamAt(u.dev(q)).param.empty())
        grip = q, found = true;
    }
  REQUIRE(found);
  const Vec2 from = u.dev(grip), by{(to.x - (nd.x + 0.5f * nd.w)), (to.y - (nd.y + 0.5f * nd.h))};
  u.d.move(from);
  u.d.down(from, PointerButton::Left, mod::kCtrl);
  for (int i = 1; i <= 8; ++i) u.d.move({from.x + by.x * static_cast<float>(i) / 8.0f, from.y + by.y * static_cast<float>(i) / 8.0f}, mod::kCtrl);
  u.d.up({from.x + by.x, from.y + by.y}, PointerButton::Left, mod::kCtrl);
  u.settle(true);
}
}  // namespace

TEST_CASE("ortho cables (CB.2): a block dragged onto a cable covers it — hidden there, the press is the block's; its ends and "
          "the rest still show and take the pointer; selected, it stays under") {
  Ui u;
  const doc::DeviceId a = u.place(u.spot(0, 0), "vca", "VCA"), b = u.place(u.spot(2.4f, 0), "vca", "VCA");
  const doc::DeviceId c = u.place(u.spot(1.2f, 1), "vca", "VCA");
  const doc::WireId ab = u.cable(a, b);
  const OrthoPath p0 = u.path(ab);
  REQUIRE(p0.n == 2);  // (one row: a straight cable)
  const Point2 mid{0.5f * (p0.p[0].x + p0.p[1].x), p0.p[0].y};
  const uint32_t w = u.wireOf(ab);
  {
    const circuit::CanvasHit hit = u.canvas().hitTest(u.dev(mid));
    CHECK(hit.kind == circuit::CanvasHit::Kind::Wire);
    CHECK(hit.index == w);
    const Image img = u.render();
    CHECK(cableBlue(u, img, mid));
  }
  // c onto the cable's middle.
  dragBlockOnto(u, c, mid);
  const Node nc = u.node(c);
  REQUIRE(mid.x > nc.x + 0.3f * nc.w);
  REQUIRE(mid.x < nc.x + 0.7f * nc.w);
  REQUIRE(mid.y > nc.y + 0.3f * nc.h);
  REQUIRE(mid.y < nc.y + 0.7f * nc.h);
  const OrthoPath p = u.path(ab);
  CHECK(p.n == 2);  // the cable did not move: it runs under the block
  const uint32_t w1 = u.wireOf(ab);
  // Under the block (a quarter in from its left edge, on the cable's line: the face's dark dial): no cable, no hit.
  const Point2 under{nc.x + 0.25f * nc.w, mid.y}, left{nc.x - 30.0f, mid.y}, right{nc.x + nc.w + 30.0f, mid.y};
  {
    const circuit::CanvasHit hit = u.canvas().hitTest(u.dev(under));
    CHECK(hit.kind == circuit::CanvasHit::Kind::Node);
    CHECK(hit.index == u.view().scene().sceneNode[u.pp().nodeOf(c)]);
    CHECK(u.canvas().cableSegmentAt(u.dev(under)).wire == UINT32_MAX);
    CHECK(u.view().canvas().edgeAt(u.dev(under)) == kNone);
    for (const Point2 q : {left, right}) {
      const circuit::CanvasHit beside = u.canvas().hitTest(u.dev(q));
      CHECK(beside.kind == circuit::CanvasHit::Kind::Wire);
      CHECK(beside.index == w1);
    }
    // Its end stubs: just outside the blocks it connects.
    const circuit::CanvasHit stubA = u.canvas().hitTest(u.dev({p.p[0].x + 12.0f, p.p[0].y}));
    const circuit::CanvasHit stubB = u.canvas().hitTest(u.dev({p.p[1].x - 12.0f, p.p[1].y}));
    CHECK(stubA.kind == circuit::CanvasHit::Kind::Wire);
    CHECK(stubB.kind == circuit::CanvasHit::Kind::Wire);
  }
  {
    u.canvas().clearSelection();
    u.settle();
    const Image img = u.render();
    CHECK_FALSE(cableBlue(u, img, under));
    CHECK(cableBlue(u, img, left));
    CHECK(cableBlue(u, img, right));
    CHECK(cableBlue(u, img, {p.p[0].x + 12.0f, p.p[0].y}));  // the stubs reach their jacks
    CHECK(cableBlue(u, img, {p.p[1].x - 12.0f, p.p[1].y}));
    checkImage("ortho-under-module", img);
  }
  // A press on the covered stretch selects the block, not the cable; no document change.
  {
    const size_t h0 = u.history();
    u.d.move(u.dev(under));
    u.d.click(u.dev(under));
    u.settle();
    CHECK_FALSE(u.canvas().wireSelected(u.wireOf(ab)));
    CHECK(u.history() == h0);
  }
  // Selected (a click beside the block), the cable and its halo stay under the block.
  {
    u.d.move(u.dev(left));
    u.d.click(u.dev(left));
    u.settle();
    REQUIRE(u.canvas().wireSelected(u.wireOf(ab)));
    const Image img = u.render();
    // What is drawn at the covered point is the block's face: the same pixel with the cable selected or not.
    u.canvas().clearSelection();
    u.settle();
    const Image plain = u.render();
    const Vec2 dp = u.dev(under);
    for (int dy = -6; dy <= 6; ++dy)
      for (int dx = -6; dx <= 6; ++dx) {
        const auto x = static_cast<uint32_t>(std::lround(dp.x) + dx), y = static_cast<uint32_t>(std::lround(dp.y) + dy);
        const uint8_t *s = img.pixel(x, y), *q = plain.pixel(x, y);
        CHECK(std::abs(int(s[0]) - int(q[0])) + std::abs(int(s[1]) - int(q[1])) + std::abs(int(s[2]) - int(q[2])) <= 6);
      }
  }
  // Moved away again, the cable is whole.
  dragBlockOnto(u, c, {mid.x, mid.y + 220.0f});
  {
    const circuit::CanvasHit hit = u.canvas().hitTest(u.dev(mid));
    CHECK(hit.kind == circuit::CanvasHit::Kind::Wire);
    const Image img = u.render();
    CHECK(cableBlue(u, img, mid));
  }
}

TEST_CASE("ortho cables (CB.2): the segment being dragged stays on top of a block it is dragged over") {
  Ui u;
  const doc::DeviceId a = u.place(u.spot(0, 0), "vca", "VCA"), b = u.place(u.spot(2.4f, 1.6f), "vca", "VCA");
  const doc::DeviceId c = u.place(u.spot(0.6f, 0.9f), "vca", "VCA");
  const doc::WireId ab = u.cable(a, b);
  const Node nc = u.node(c);
  REQUIRE(u.d.enableGpu().ok());
  u.d.advance(0.3);
  // The vertical dragged left until it runs through c's box: still on top (and still the pointer's) while held.
  const float target = nc.x + 0.25f * nc.w;
  u.dragSegment(ab, kOrthoMid, {target - u.pos(ab), 0.0f}, false, mod::kAlt);
  CHECK(u.pos(ab) == doctest::Approx(target).epsilon(0.01));
  const Point2 on{u.pos(ab), nc.y + 0.5f * nc.h};
  {
    auto held = u.d.render();
    REQUIRE(held.ok());
    CHECK(cableBlue(u, *held, on));
  }
  u.d.up(u.dev({target, u.segMid(ab, kOrthoMid).y}), PointerButton::Left, mod::kAlt);
  u.settle();
  u.canvas().clearSelection();
  u.settle();
  // Released: under the block.
  const Image img = u.render();
  CHECK_FALSE(cableBlue(u, img, on));
  CHECK(u.canvas().hitTest(u.dev(on)).kind == circuit::CanvasHit::Kind::Node);
}

TEST_CASE("render: ortho-arrows-2x — three arrows on the straights of a long Z, two round a short jog, one on a short cable") {
  Ui u(2.0f);
  const doc::DeviceId a = u.place(u.spot(0, 0), "vca", "VCA"), b = u.place(u.spot(1.5f, 0.7f), "vca", "VCA");
  const doc::DeviceId c = u.place(u.spot(2.6f, 0.6f), "vca", "VCA"), e = u.place(u.spot(3.4f, 0.6f), "vca", "VCA");
  (void)u.cable(a, b);  // a long Z
  (void)u.cable(b, c);  // a short jog
  (void)u.cable(c, e);  // a short cable
  u.canvas().clearSelection();
  u.settle();
  checkImage("ortho-arrows-2x", u.render());
}

// ---- CB.2 item 5 (user 2026-12-09: "typing in 'zX' in tab menu while hovering over a cable should give you the option
// to just append a z-x delay to that cable") ------------------------------------------------------------------------

TEST_CASE("node menu (CB.2): the delay a query names — z5, z-5, z^-5, z⁻5; 1 … 65536; z, z0 and names are none") {
  CHECK(ProjectPatchView::delayQuery("z5") == 5);
  CHECK(ProjectPatchView::delayQuery("Z5") == 5);
  CHECK(ProjectPatchView::delayQuery("z-5") == 5);
  CHECK(ProjectPatchView::delayQuery("z^-5") == 5);
  CHECK(ProjectPatchView::delayQuery("z\xE2\x81\xBB" "5") == 5);                   // z⁻5
  CHECK(ProjectPatchView::delayQuery("z\xE2\x81\xBB\xC2\xB9\xC2\xB2") == 12);      // z⁻¹²
  CHECK(ProjectPatchView::delayQuery("z\xE2\x81\xBB\xE2\x81\xB4\xE2\x81\xB0") == 40);  // z⁻⁴⁰
  CHECK(ProjectPatchView::delayQuery("  z12 ") == 12);
  CHECK(ProjectPatchView::delayQuery("z1") == 1);
  CHECK(ProjectPatchView::delayQuery("z65536") == doc::kMathMaxDelay);
  CHECK(ProjectPatchView::delayQuery("z65537") == 0);
  CHECK(ProjectPatchView::delayQuery("z99999999999999999999") == 0);
  CHECK(ProjectPatchView::delayQuery("z") == 0);
  CHECK(ProjectPatchView::delayQuery("z0") == 0);
  CHECK(ProjectPatchView::delayQuery("z-") == 0);
  CHECK(ProjectPatchView::delayQuery("z^5") == 0);
  CHECK(ProjectPatchView::delayQuery("z5x") == 0);
  CHECK(ProjectPatchView::delayQuery("z 5") == 0);
  CHECK(ProjectPatchView::delayQuery("zebra") == 0);
  CHECK(ProjectPatchView::delayQuery("5") == 0);
  CHECK(ProjectPatchView::delayQuery("") == 0);
  CHECK(ProjectPatchView::delayChoice(5).equation == "A[-5]");
}

TEST_CASE("node menu (CB.2, real dispatch): Tab over a cable, z5, Enter — the cable runs through a Math module A[-5]; one undo "
          "step; z and z0 show the normal results; with no cable the delay is placed like any module") {
  Ui u;
  const doc::DeviceId a = u.place(u.spot(0, 0), "vca", "VCA"), b = u.place(u.spot(1.8f, 1), "vca", "VCA");
  const doc::WireId ab = u.cable(a, b);
  auto typedFirst = [&] {
    circuit::NodeMenu* m = u.menu();
    REQUIRE(m != nullptr);
    return m->typedOffer() != nullptr && m->highlighted() >= 0 &&
           m->rows()[static_cast<size_t>(m->highlighted())].kind == circuit::NodeMenu::Row::Kind::Typed && m->highlighted() == 0;
  };
  // A point on the cable: the middle of its longest segment.
  auto onCable = [&](doc::WireId id) {
    const OrthoPath& p = u.path(id);
    Point2 best = p.p[0];
    float len = -1.0f;
    for (uint32_t i = 0; i + 1 < p.n; ++i)
      if (const float l = std::fabs(p.p[i + 1].x - p.p[i].x) + std::fabs(p.p[i + 1].y - p.p[i].y); l > len)
        len = l, best = {0.5f * (p.p[i].x + p.p[i + 1].x), 0.5f * (p.p[i].y + p.p[i + 1].y)};
    return best;
  };
  const size_t h0 = u.history();
  u.d.move(u.dev(onCable(ab)));
  REQUIRE(u.d.press("Tab") == KeyResult::Widget);
  u.d.step();
  REQUIRE(u.menu() != nullptr);
  // `z` alone: the normal search (no offer); `z0`: none either.
  u.d.type("z");
  CHECK(u.menu()->typedOffer() == nullptr);
  u.d.type("0");
  CHECK(u.menu()->typedOffer() == nullptr);
  CHECK(u.d.press("Backspace") != KeyResult::Unhandled);
  u.d.type("5");
  REQUIRE(typedFirst());
  CHECK(u.menu()->typedOffer()->label == "Delay z^-5 (5 samples)");
  CHECK(u.history() == h0);
  u.d.press("Return");
  u.d.step();
  u.view().sync();
  CHECK(u.menu() == nullptr);
  CHECK(u.history() == h0 + 1);  // ONE undo step
  u.settle();
  const doc::DeviceId m = u.newest();
  REQUIRE(m.valid());
  CHECK(m != a);
  CHECK(m != b);
  {
    const std::optional<std::string> eq = doc::mathCircuitEquation(*u.ctx.doc(), m);
    REQUIRE(eq.has_value());
    CHECK(*eq == "A[-5]");
  }
  CHECK(u.wired(a, m));
  CHECK(u.wired(m, b));
  CHECK_FALSE(u.wired(a, b));
  // Undo: the cable as it was, the module gone.
  REQUIRE(u.ctx.undo());
  u.settle(true);
  CHECK(u.history() == h0);
  CHECK(u.wired(a, b));
  CHECK(doc::findDevice(*u.ctx.doc(), m).device == nullptr);

  // No cable under the pointer: the entry is there too and places the module free, unwired.
  const Point2 empty = u.spot(0.9f, 1.9f);
  u.d.move(u.dev(empty));
  REQUIRE(u.d.press("Tab") == KeyResult::Widget);
  u.d.step();
  REQUIRE(u.menu() != nullptr);
  u.d.type("z^-1");
  REQUIRE(typedFirst());
  CHECK(u.menu()->typedOffer()->label == "Delay z^-1 (1 sample)");
  u.d.press("Return");
  u.d.step();
  u.view().sync();
  CHECK(u.history() == h0 + 1);
  u.settle();
  const doc::DeviceId z1 = u.newest();
  {
    const std::optional<std::string> eq = doc::mathCircuitEquation(*u.ctx.doc(), z1);
    REQUIRE(eq.has_value());
    CHECK(*eq == "A[-1]");
  }
  CHECK(u.wired(a, b));
  CHECK_FALSE(u.wired(a, z1));
  CHECK_FALSE(u.wired(z1, b));
  const Node& nz = u.node(z1);
  CHECK(std::fabs(nz.x + 0.5f * nz.w - empty.x) < 0.5f * nz.w + 1.0f);  // at the pointer
  CHECK(std::fabs(nz.y + 0.5f * nz.h - empty.y) < 0.5f * nz.h + 1.0f);

  // A lane cable takes it too (the delay goes into the ribbon).
  const doc::DeviceId fan = u.place(u.spot(0, 2.6f), "lanes", "Lanes"), merge = u.place(u.spot(2, 3.2f), "merge", "Merge");
  const doc::WireId fm = u.cable(fan, merge);
  const size_t h1 = u.history();
  {  // (the lane cable in the middle of the canvas: it lies near the band's foot, which may be under the canvas's edge)
    circuit::CircuitCanvas::View v = u.view().canvas().view();
    v.y = onCable(fm).y - 300.0;
    u.view().canvas().setView(v);
    u.settle();
  }
  u.d.move(u.dev(onCable(fm)));
  u.d.step();
  REQUIRE(u.view().canvas().hovered().kind == circuit::CanvasHit::Kind::Wire);  // (Tab over the cable, not beside it)
  REQUIRE(u.d.press("Tab") == KeyResult::Widget);
  u.d.step();
  REQUIRE(u.menu() != nullptr);
  u.d.type("z-300");
  REQUIRE(typedFirst());
  u.d.press("Return");
  u.d.step();
  u.view().sync();
  u.settle();
  CHECK(u.history() == h1 + 1);
  const doc::DeviceId zl = u.newest();
  {
    const std::optional<std::string> eq = doc::mathCircuitEquation(*u.ctx.doc(), zl);
    REQUIRE(eq.has_value());
    CHECK(*eq == "A[-300]");
  }
  CHECK(u.wired(fan, zl));
  CHECK(u.wired(zl, merge));
  CHECK_FALSE(u.wired(fan, merge));
}

// BR17.F (ticket 2026-12-17_19-08-54): `y=<expr>` in the node menu is a Math module set to it.
TEST_CASE("node menu (BR17.F): y=<expr> names a Math module's equation; other queries none") {
  CHECK(ProjectPatchView::mathQuery("y=tanh(x)") == "tanh(x)");  // (BR21.C: as typed)
  CHECK(ProjectPatchView::mathQuery("y = a * (1 - b)") == "a * (1 - b)");
  CHECK(ProjectPatchView::mathQuery("  y=2x") == "2 * x");
  CHECK(ProjectPatchView::mathQuery("y=") == "");
  CHECK(ProjectPatchView::mathQuery("y=tanh(") == "");
  CHECK(ProjectPatchView::mathQuery("y") == "");
  CHECK(ProjectPatchView::mathQuery("y == x") == "");
  CHECK(ProjectPatchView::mathQuery("tanh(x)") == "");
  CHECK(ProjectPatchView::mathQuery("yes") == "");
  CHECK(ProjectPatchView::mathChoice("tanh(X)").equation == "tanh(X)");
}

TEST_CASE("node menu (BR17.F, real dispatch): Tab, y=tanh(x), Enter spawns a Math module set to tanh(X); over a cable it "
          "goes into the cable through X; one undo step each") {
  Ui u;
  const doc::DeviceId a = u.place(u.spot(0, 0), "vca", "VCA"), b = u.place(u.spot(1.8f, 1), "vca", "VCA");
  const doc::WireId ab = u.cable(a, b);
  auto onCable = [&](doc::WireId id) {
    const OrthoPath& p = u.path(id);
    Point2 best = p.p[0];
    float len = -1.0f;
    for (uint32_t i = 0; i + 1 < p.n; ++i)
      if (const float l = std::fabs(p.p[i + 1].x - p.p[i].x) + std::fabs(p.p[i + 1].y - p.p[i].y); l > len)
        len = l, best = {0.5f * (p.p[i].x + p.p[i + 1].x), 0.5f * (p.p[i].y + p.p[i + 1].y)};
    return best;
  };
  // Free: at an empty place.
  size_t h0 = u.history();
  u.d.move(u.dev(u.spot(0.9f, 1.9f)));
  REQUIRE(u.d.press("Tab") == KeyResult::Widget);
  u.d.step();
  REQUIRE(u.menu() != nullptr);
  u.d.type("y=");
  CHECK(u.menu()->typedOffer() == nullptr);  // nothing to place yet
  u.d.type("tanh(x)");
  REQUIRE(u.menu()->typedOffer() != nullptr);
  CHECK(u.menu()->typedOffer()->label == "Math: tanh(x)");
  REQUIRE(u.menu()->highlighted() == 0);
  CHECK(u.menu()->rows()[0].kind == circuit::NodeMenu::Row::Kind::Typed);
  u.d.press("Return");
  u.d.step();
  u.view().sync();
  CHECK(u.menu() == nullptr);
  CHECK(u.history() == h0 + 1);
  u.settle();
  const doc::DeviceId free = u.newest();
  {
    const std::optional<doc::MathInfo> m = doc::mathInfo(*u.ctx.doc(), free);
    REQUIRE(m.has_value());
    CHECK(m->equation == "tanh(x)");
    CHECK(m->roles.sides['X' - 'A'].valid());
  }
  CHECK(u.wired(a, b));
  // Over the cable: into it.
  h0 = u.history();
  u.d.move(u.dev(onCable(ab)));
  REQUIRE(u.d.press("Tab") == KeyResult::Widget);
  u.d.step();
  REQUIRE(u.menu() != nullptr);
  u.d.type("y = x * 2");
  REQUIRE(u.menu()->typedOffer() != nullptr);
  CHECK(u.menu()->typedOffer()->label == "Math: x * 2");
  u.d.press("Return");
  u.d.step();
  u.view().sync();
  CHECK(u.history() == h0 + 1);
  u.settle();
  const doc::DeviceId m = u.newest();
  REQUIRE(m != free);
  CHECK(doc::mathInfo(*u.ctx.doc(), m)->equation == "x * 2");
  CHECK(u.wired(a, m));
  CHECK(u.wired(m, b));
  CHECK_FALSE(u.wired(a, b));
  REQUIRE(u.ctx.undo());
  u.settle(true);
  CHECK(u.wired(a, b));
}

