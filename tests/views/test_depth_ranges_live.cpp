// MD.3 (docs/plans/MD.md; pq/views/depth_arcs.h "MD.3"): MODULATION RANGES IN THE REAL APP — the user's flow, by real
// window events only (the test driver's pointer events through the tree to the project patch canvas): a new MIDI track
// (its default instrument, Basic Synth, opened as its capsule), a cable dragged from the Basic Synth's Envelope output
// onto its Wavetable's Fold knob. Then, at two zoom levels:
//   - with nothing selected the Fold knob shows the cable's range: hovering it names the cable and says what a drag
//     does (the status bar), a drag on it sets the depth (one undo step) and leaves the knob alone;
//   - a drag on the knob body still turns the knob's base, not the depth;
//   - Alt+click on the ring flips the polarity (one step);
//   - a click on the cable inside the opened capsule selects the cable (not the capsule) and puts it in the
//     modulation focus (its ranges lit).
// Before MD.3 the range showed only while the cable was in the modulation focus, and inside an opened capsule a click on
// a cable selected the capsule and never set the focus: no range was ever shown there.
#include <doctest/doctest.h>

#include <cmath>
#include <functional>

#include "lanes_face_fixture.h"
#include "pq/document/modules_effects.h"

using namespace lanes_face_fixture;

namespace {

void settle(Ui& u) {
  u.d.step();
  u.view().sync();
  u.d.tree().layoutNow();
  u.d.step();
}

doc::DeviceId engineOf(const doc::Project& p, doc::DeviceId g) {
  const doc::DeviceLoc l = doc::findDevice(p, g);
  REQUIRE(l.track != nullptr);
  for (const doc::Device* d : doc::groupMembersDeep(l.track->devices, g))
    if (d->patch.rfind(doc::kMetaDevicePrefix, 0) == 0) return d->id;
  FAIL("no engine block");
  return {};
}

struct Live {
  Ui u{doc::TrackKind::Midi};
  doc::DeviceId synth, wt, env, engine;
  doc::WireId cable;

  Live() {
    doc::forEachTrack(*u.ctx.doc(), [&](const doc::Track& t, const doc::Track*) {
      for (const doc::DevicePtr& d : t.devices)
        if (d->name == doc::kDefaultInstrumentName) synth = d->id;
    });
    REQUIRE(synth.valid());
    wt = test_blocks::member(*u.ctx.doc(), synth, "Wavetable");
    env = test_blocks::member(*u.ctx.doc(), synth, "Envelope");
    REQUIRE(wt.valid());
    REQUIRE(env.valid());
    engine = engineOf(*u.ctx.doc(), wt);
    if (!u.view().groupOpen(synth)) u.view().setGroupOpen(synth, true);  // (as the app shows a new track's instrument)
    settle(u);
    zoom(1.0);
    // The user's cable: a drag from the Envelope's output onto the Wavetable's Fold knob.
    const size_t h0 = u.history();
    const uint32_t n = u.pp().nodeOf(env);
    REQUIRE(n != kNone);
    const Vec2 out = u.view().canvas().toDevice(u.view().canvas().portWorld(n, 0, false));
    const Vec2 fold = foldCentre();
    u.d.drag(out, fold, 12);
    settle(u);
    REQUIRE(u.history() == h0 + 1);
    for (const doc::Wire& w : doc::wiresOf(*u.ctx.doc()))
      if (!w.toMixer() && w.to == engine && w.param == "fold") cable = w.id;
    REQUIRE(cable.valid());
    REQUIRE(wire().law == doc::WireLaw::Depth);
    REQUIRE(wire().amount == doc::kDefaultWireAmount);
  }
  const doc::Wire& wire() const { return *doc::findWire(*u.ctx.doc(), cable); }
  double fold() const {
    const doc::DeviceValue* v = doc::findDevice(*u.ctx.doc(), engine).device->param("fold");
    return v != nullptr ? v->value : 0.0;
  }
  void zoom(double z) {
    const Node& n = u.node(wt);
    circuit::CircuitCanvas::View v;
    v.zoom = z;
    v.x = n.x + n.w * 0.5f - 700.0 / z;
    v.y = n.y + n.h * 0.5f - 350.0 / z;
    u.view().canvas().setView(v);
    settle(u);
  }
  // The Fold knob's centre on screen: the middle of the points where the canvas finds the Fold control.
  Vec2 foldCentre() const {
    const Node& n = u.node(wt);
    const Vec2 a = u.view().canvas().toDevice({n.x, n.y}), b = u.view().canvas().toDevice({n.x + n.w, n.y + n.h});
    double sx = 0.0, sy = 0.0;
    int count = 0;
    for (float y = a.y; y <= b.y; y += 1.0f)
      for (float x = a.x; x <= b.x; x += 1.0f)
        if (const doc::Binding c = u.view().controlAt({x, y}); c.device == engine && c.name == "fold") {
          sx += x;
          sy += y;
          ++count;
        }
    REQUIRE(count > 0);
    return {static_cast<float>(sx / count), static_cast<float>(sy / count)};
  }
  std::string status() const {
    auto* l = dynamic_cast<Label*>(u.d.find("main/status-bar/message"));
    REQUIRE(l != nullptr);
    return l->text();
  }
  // A point of the Fold knob's range ring right above the knob: coming down from above, the first point where a short
  // drag changes the cable's depth (undone; anything else a probe did is undone too). None: no ring to grab.
  Vec2 onRing() {
    const Vec2 c = foldCentre();
    for (float dy = 50.0f; dy > 1.0f; dy -= 1.0f) {
      const Vec2 p{c.x, c.y - dy};
      if (u.view().canvas().edgeAt(p) != kNone) continue;
      const size_t h0 = u.history();
      const double d0 = wire().amount;
      u.d.advance(0.6);
      u.d.drag(p, {p.x, p.y - 6.0f}, 2);
      settle(u);
      const bool ring = wire().amount != d0;
      while (u.history() > h0) REQUIRE(u.ctx.store().undo());
      settle(u);
      if (ring) {
        u.d.move({p.x - 200.0f, p.y + 200.0f});  // (the drag's status note fades, the hover help shows)
        u.d.advance(6.0);
        u.d.move(p);
        u.d.step();
        return p;
      }
    }
    FAIL("no modulation range to grab on the Fold knob");
    return {};
  }
  // A click on empty canvas: nothing selected, no modulation focus.
  void clickEmpty() {
    const IRect cr = u.view().canvas().rect();
    for (float y = static_cast<float>(cr.y + cr.h) - 40.0f; y > static_cast<float>(cr.y) + 40.0f; y -= 17.0f)
      for (float x = static_cast<float>(cr.x + cr.w) - 40.0f; x > static_cast<float>(cr.x) + 160.0f; x -= 23.0f)
        if (u.view().canvas().hitTest({x, y}).kind == circuit::CanvasHit::Kind::None && u.view().canvas().nodeAt({x, y}) == kNone &&
            u.view().canvas().edgeAt({x, y}) == kNone && u.view().canvas().bandAt({x, y}) == kNone &&
            u.d.widgetAt({x, y}) == &u.view().canvas()) {
          u.d.advance(0.6);
          u.d.click({x, y});
          settle(u);
          u.d.advance(0.6);
          return;
        }
    u.d.tree().setFocus(&u.view().canvas());
    (void)u.d.press("Escape");
    settle(u);
  }
  // A point of the cable inside the opened capsule (over no block in it), clear of its plugs.
  Vec2 onCable() const {
    uint32_t edge = kNone;
    for (uint32_t i = 0; i < u.pp().edges.size(); ++i)
      if (u.pp().edges[i].kind == EdgeKind::Modulation && u.pp().edges[i].wire == cable) edge = i;
    REQUIRE(edge != kNone);
    const Edge& e = u.pp().edges[edge];
    const Vec2 a = u.view().canvas().toDevice(e.points.front()), b = u.view().canvas().toDevice(e.points.back());
    float x0 = e.points.front().x, x1 = x0, y0 = e.points.front().y, y1 = y0;
    for (const graph::Point2& q : e.points) x0 = std::min(x0, q.x), x1 = std::max(x1, q.x), y0 = std::min(y0, q.y), y1 = std::max(y1, q.y);
    // (EV.1: a hanging cable sags below its ends; with the taller Envelope this one crosses the gap between the
    // Wavetable and the Envelope ≈ 30 units below its ends' box — the default layout, as a user sees it.)
    for (float y = y1 + 80.0f; y >= y0 - 20.0f; y -= 1.0f)
      for (float x = x0; x <= x1; x += 1.0f) {
        const Vec2 m = u.view().canvas().toDevice({x, y});
        if (std::hypot(m.x - a.x, m.y - a.y) > 25.0f && std::hypot(m.x - b.x, m.y - b.y) > 25.0f &&
            u.view().canvas().edgeAt(m) == edge && u.view().canvas().nodeAt(m) == u.pp().nodeOf(synth) &&
            !u.view().canvas().pinAt(m).valid())
          return m;
      }
    FAIL("no point on the cable");
    return {};
  }
  bool focused() const {
    const std::vector<doc::WireId>& f = u.ctx.modulationFocus();
    return std::find(f.begin(), f.end(), cable) != f.end();
  }
};

}  // namespace

TEST_CASE("MD.3 ranges live: a cable dragged onto Basic Synth's Fold -> its ring without a selection; ring drag = depth, knob drag = base, Alt+click, cable click in the capsule; real dispatch") {
  Live r;
  Ui& u = r.u;
  for (const double zoom : {1.0, 2.0}) {
    CAPTURE(zoom);
    r.zoom(zoom);
    r.clickEmpty();
    REQUIRE(u.ctx.modulationFocus().empty());
    // Nothing selected: the ring is there; its hover help names the cable and says what a drag does.
    const Vec2 ring = r.onRing();
    CHECK_MESSAGE(r.status().find("Modulation: Envelope \u2192 ") != std::string::npos, r.status());  // (MD.5: and its control)
    CHECK_MESSAGE(r.status().find(": depth +50 %") != std::string::npos, r.status());
    CHECK_MESSAGE(r.status().find("Drag the ring to set the depth") != std::string::npos, r.status());
    // A drag up the ring: the depth grows, the knob stays, one undo step.
    const double fold0 = r.fold(), depth0 = r.wire().amount;
    size_t h0 = u.history();
    u.d.drag(ring, {ring.x, ring.y - 30.0f}, 6);
    settle(u);
    CHECK(r.wire().amount > depth0 + 0.05);
    CHECK(r.fold() == fold0);
    CHECK(u.history() == h0 + 1);
    REQUIRE(u.ctx.store().undo());
    settle(u);
    CHECK(r.wire().amount == depth0);
    // A drag on the knob body: the knob's base moves, the depth stays.
    const Vec2 c = r.foldCentre();
    h0 = u.history();
    u.d.drag(c, {c.x, c.y - 20.0f}, 4);
    settle(u);
    CHECK(r.fold() > fold0);
    CHECK(r.wire().amount == depth0);
    CHECK(u.history() == h0 + 1);
    REQUIRE(u.ctx.store().undo());
    settle(u);
    // Alt+click on the ring: the polarity flips (one step).
    const bool bi0 = r.wire().bipolar;
    h0 = u.history();
    u.d.advance(0.6);
    u.d.click(r.onRing(), mod::kAlt);
    settle(u);
    CHECK(r.wire().bipolar == !bi0);
    CHECK(u.history() == h0 + 1);
    REQUIRE(u.ctx.store().undo());
    settle(u);
    // A click on the cable inside the opened capsule: the cable selected, in the modulation focus.
    u.d.advance(0.6);
    u.d.click(r.onCable());
    settle(u);
    CHECK(u.view().selectedWires() == std::vector<doc::WireId>{r.cable});
    CHECK(r.focused());
    u.d.advance(0.6);
  }
}

// CB.3: the user's Envelope → Fold cable (the Envelope's output on its right, the Wavetable to its left) goes round the
// Envelope — down past its corner, under it, then up to the knob — never over its face (its Gate chips and knob labels,
// EV.1b), and the canvas hits it where it is drawn (under the Envelope), at zoom 1 and 2.
TEST_CASE("CB.3 feedback cable: Basic Synth's Envelope -> Fold goes round the Envelope, hit where drawn") {
  Live r;
  Ui& u = r.u;
  for (const double zoom : {1.0, 2.0}) {
    CAPTURE(zoom);
    r.zoom(zoom);
    u.d.advance(2.5);  // the dropped cable has swung onto its rest shape (kCableMaxAwakeSeconds)
    const ProjectScene& ps = u.view().scene();
    uint32_t sw = kNone, edge = kNone;
    for (uint32_t k = 0; k < ps.modelEdge.size(); ++k)
      if (ps.modelEdge[k] < u.pp().edges.size() && u.pp().edges[ps.modelEdge[k]].wire == r.cable) sw = k, edge = ps.modelEdge[k];
    REQUIRE(sw != kNone);
    const uint32_t en = ps.sceneNode[u.pp().nodeOf(r.env)];
    REQUIRE(en != kNone);
    const circuit::SceneNode& n = ps.scene->nodes[en];
    const std::span<const graph::Point2> p = u.view().canvas().cablePoints(sw);
    REQUIRE(p.size() >= 8);
    CHECK(p.back().x < n.x);  // (the knob lies left of the Envelope: a feedback cable)
    size_t low = 0;
    for (size_t i = 1; i + 1 < p.size(); ++i) {
      CAPTURE(i);
      CHECK_FALSE((p[i].x > n.x + 3.0f && p[i].x < n.x + n.w - 3.0f && p[i].y > n.y + 3.0f && p[i].y < n.y + n.h - 3.0f));
      if (p[i].x > n.x + 0.25f * n.w && p[i].x < n.x + 0.75f * n.w && (low == 0 || p[i].y > p[low].y)) low = i;
    }
    REQUIRE(low != 0);
    CHECK(p[low].y > n.y + n.h);  // under the Envelope
    const Vec2 at = u.view().canvas().toDevice(p[low]);
    if (u.view().canvas().rect().contains(at)) CHECK(u.view().canvas().edgeAt(at) == edge);
  }
}

namespace {
Menu* openMenu(const Ui& u) {
  for (size_t i = u.shell->overlay().childCount(); i-- > 0;)
    if (auto* m = dynamic_cast<Menu*>(&u.shell->overlay().child(i))) return m;
  return nullptr;
}
}  // namespace

// MD.5 (the audit of MD.1 – MD.3): the ring's gestures as the shared DepthArcDrag has them now, by real window events at
// three zooms — a click or a drag there and back leaves no undo step; Shift pressed mid-drag carries on from the depth
// reached (it jumped); a double-click resets the depth; Alt flips the polarity on the release of a click and never on
// an Alt+drag; the knob's right-click menu has the cable's depth items; the status names source and control.
TEST_CASE("MD.5 ring gestures live: click / there-and-back = no step, Shift mid-drag no jump, double-click resets, Alt+drag flips nothing, the knob's menu; zoom 0.5, 1, 2; real dispatch") {
  Live r;
  Ui& u = r.u;
  for (const double zoom : {0.5, 1.0, 2.0}) {
    CAPTURE(zoom);
    r.zoom(zoom);
    r.clickEmpty();
    const Vec2 ring = r.onRing();
    CHECK_MESSAGE(r.status().find("Envelope → ") != std::string::npos, r.status());
    CHECK_MESSAGE(r.status().find("fold: depth +50 % ") != std::string::npos, r.status());
    CHECK_MESSAGE(r.status().find("double-click it: the default depth") != std::string::npos, r.status());
    const double depth0 = r.wire().amount, fold0 = r.fold();
    REQUIRE(depth0 == doc::kDefaultWireAmount);
    // A click on the ring: nothing changes, no undo step.
    size_t h0 = u.history();
    u.d.advance(0.6);
    u.d.click(ring);
    settle(u);
    CHECK(u.history() == h0);
    CHECK(r.wire().amount == depth0);
    // A drag up and back to where it began: the depth moved on the way, no undo step is left.
    u.d.advance(0.6);
    u.d.move(ring);
    REQUIRE(u.d.down(ring));
    u.d.move({ring.x, ring.y - 20.0f});
    settle(u);
    CHECK(r.wire().amount > depth0 + 0.05);
    u.d.move(ring);
    u.d.up(ring);
    settle(u);
    CHECK(r.wire().amount == depth0);
    CHECK(u.history() == h0);
    // Shift pressed, then released, mid-drag: the depth stays where it is at that moment and moves on at the new rate.
    u.d.advance(0.6);
    u.d.move(ring);
    REQUIRE(u.d.down(ring));
    u.d.move({ring.x, ring.y - 20.0f});
    const double coarse = r.wire().amount;
    CHECK(coarse > depth0 + 0.05);
    u.d.move({ring.x, ring.y - 20.0f}, mod::kShift);
    CHECK(r.wire().amount == coarse);  // (it jumped back towards the start: the whole delta was scaled by a tenth)
    u.d.move({ring.x, ring.y - 30.0f}, mod::kShift);
    const double fine = r.wire().amount;
    CHECK(fine > coarse);
    CHECK(fine - coarse < 0.2 * (coarse - depth0));  // 10 px at a tenth against 20 px
    u.d.move({ring.x, ring.y - 30.0f});
    CHECK(r.wire().amount == fine);
    u.d.up({ring.x, ring.y - 30.0f});
    settle(u);
    CHECK(u.history() == h0 + 1);
    CHECK(r.fold() == fold0);
    // A double-click on the ring: the default depth, one more step.
    u.d.advance(0.6);
    u.d.doubleClick(ring);
    settle(u);
    CHECK(r.wire().amount == doc::kDefaultWireAmount);
    CHECK(u.history() == h0 + 2);
    CHECK(r.fold() == fold0);
    REQUIRE(u.ctx.store().undo());
    REQUIRE(u.ctx.store().undo());
    settle(u);
    REQUIRE(r.wire().amount == depth0);
    // Alt+drag that begins on the ring: no flip, no step, the view stays. Alt+click: the flip, on the release.
    const bool bi0 = r.wire().bipolar;
    const circuit::CircuitCanvas::View v0 = u.view().canvas().view();
    h0 = u.history();
    u.d.advance(0.6);
    u.d.drag(ring, {ring.x + 40.0f, ring.y + 25.0f}, 6, mod::kAlt);
    settle(u);
    CHECK(r.wire().bipolar == bi0);
    CHECK(u.history() == h0);
    CHECK(u.view().canvas().view().x == v0.x);
    CHECK(u.view().canvas().view().y == v0.y);
    u.d.advance(0.6);
    u.d.move(ring, mod::kAlt);
    REQUIRE(u.d.down(ring, PointerButton::Left, mod::kAlt));
    settle(u);
    CHECK(r.wire().bipolar == bi0);  // not on the press
    u.d.up(ring, PointerButton::Left, mod::kAlt);
    settle(u);
    CHECK(r.wire().bipolar == !bi0);
    CHECK(u.history() == h0 + 1);
    CHECK_MESSAGE(r.status().find(bi0 ? "unipolar" : "bipolar") != std::string::npos, r.status());
    REQUIRE(u.ctx.store().undo());
    settle(u);
    // The knob's right-click menu (on the ring): the cable's depth items in a submenu of their own.
    u.d.advance(0.6);
    u.d.click(ring, mod::kNone, PointerButton::Right);
    settle(u);
    Menu* m = openMenu(u);
    REQUIRE(m != nullptr);
    const MenuItem* sub = nullptr;
    for (const MenuItem& it : m->items())
      if (it.label == "Modulation: Envelope") sub = &it;
    REQUIRE(sub != nullptr);
    const MenuItem* invert = nullptr;
    for (const MenuItem& it : sub->submenu) {
      if (it.label == "Invert") invert = &it;
      if (it.label == "Bipolar") CHECK(it.checked == bi0);
    }
    REQUIRE(invert != nullptr);
    h0 = u.history();
    const std::function<void()> run = invert->onChoose;
    (void)u.d.press("Escape");
    settle(u);
    REQUIRE(openMenu(u) == nullptr);
    run();
    settle(u);
    CHECK(r.wire().amount == -depth0);
    CHECK(u.history() == h0 + 1);
    REQUIRE(u.ctx.store().undo());
    settle(u);
    REQUIRE(r.wire().amount == depth0);
    u.d.advance(0.6);
  }
}

// BR22.C (ticket 2026-12-21_23-03-38 "the bipolar/unipolar depth slider thingie has dissapeared"): a Raw cable into a knob had
// no ring at all, and nothing at the knob to give it a depth again.
TEST_CASE("BR22.C: a Raw cable into a knob has its ring too — a drag gives it a depth, Alt+click too (one step each); the "
          "knob's menu; the cable selected") {
  Live r;
  Ui& u = r.u;
  auto e = doc::ops::setWireLaw(*u.ctx.doc(), r.cable, doc::WireLaw::Raw);
  REQUIRE(e.ok());
  REQUIRE(u.ctx.store().dispatch(e->command).ok());
  settle(u);
  r.clickEmpty();
  const Vec2 ring = r.onRing();
  REQUIRE(r.wire().raw());  // (the probe is undone)
  CHECK_MESSAGE(r.status().find(": raw") != std::string::npos, r.status());
  const double fold0 = r.fold();
  size_t h0 = u.history();
  u.d.drag(ring, {ring.x, ring.y - 30.0f}, 6);
  settle(u);
  CHECK(r.wire().depth());
  CHECK(r.wire().amount > 0.05);
  CHECK(r.wire().amount < 0.4);  // (from 0, not from the default depth)
  CHECK(r.fold() == fold0);
  CHECK(u.history() == h0 + 1);
  REQUIRE(u.ctx.store().undo());
  settle(u);
  REQUIRE(r.wire().raw());
  u.d.advance(0.6);
  h0 = u.history();
  u.d.click(r.onRing(), mod::kAlt);
  settle(u);
  CHECK(r.wire().depth());
  CHECK(u.history() == h0 + 1);
  REQUIRE(u.ctx.store().undo());
  settle(u);
  std::vector<MenuItem> items;
  appendControlDepthItems(items, u.ctx, r.engine, "fold");
  CHECK(items.size() == 2);  // the cable's submenu, a separator
  u.d.advance(0.6);
  u.d.click(r.onCable());
  settle(u);
  CHECK(r.focused());
}
