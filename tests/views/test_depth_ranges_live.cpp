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

#include "lanes_face_fixture.h"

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
    for (float y = y1 + 20.0f; y >= y0 - 20.0f; y -= 1.0f)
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
    CHECK_MESSAGE(r.status().find("Modulation: Envelope: depth +50 %") != std::string::npos, r.status());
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
