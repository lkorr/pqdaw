// MD.2 (docs/plans/MD.md; pq/views/depth_arcs.h "MD.2"): DEPTH ARCS ON EVERY MODULATABLE CONTROL, by real window
// events (the test driver's pointer events through the tree to the project patch canvas, its group panels and the
// native faces inside them) at three zoom levels, one control of each type a cable reaches:
//   - a linear slider (the Envelope module's Amount: a generic "slider" element) — a band beside its groove
//   - a native face's own control (the Envelope editor's attack breakpoint: MetaFace, linear along its travel)
//   - the VCA's dial (the "dial" rich element) — arcs between its markers and its rim
//   - an arc control (the Phase Accumulator's Pitch: the "arc" rich element, a negative sweep)
// For each: a click on the cable puts it in the modulation focus and the arc shows (its hover help names the cable);
// a drag along the control's own axis sets the depth by the control's own law (its travel on screen), one undo step;
// Alt+click flips the polarity (one step) without panning; undo; MD.3: with the focus cleared the arc is still shown
// (quiet) and a drag on it still sets the depth. Goldens: depth-band-slider, depth-arcs-vca, depth-band-envelope; MD.3's
// idle rings (no focus): depth-ring-idle-vca, depth-ring-idle-wavetable.
#include <doctest/doctest.h>

#include <cmath>
#include <functional>

#include "lanes_face_fixture.h"
#include "pq/document/commands.h"
#include "pq/document/lower.h"
#include "pq/document/meta.h"
#include "pq/meta/registry.h"
#include "pq/views/meta/face_targets.h"
#include "pq/document/edit_devices.h"
#include "pq/document/edit_tracks.h"
#include "pq/document/modules.h"

using namespace lanes_face_fixture;

namespace {

void settle(Ui& u) {
  u.d.step();
  u.view().sync();
  u.d.tree().layoutNow();
  u.d.step();
}

// The native engine block inside module group `g` (its "meta:" device).
doc::DeviceId engineOf(const doc::Project& p, doc::DeviceId g) {
  const doc::DeviceLoc l = doc::findDevice(p, g);
  REQUIRE(l.track != nullptr);
  for (const doc::Device* d : doc::groupMembersDeep(l.track->devices, g))
    if (d->patch.rfind(doc::kMetaDevicePrefix, 0) == 0) return d->id;
  FAIL("no engine block");
  return {};
}

// One control type: the module placed, the block / param its control edits, a point of its first depth arc (the
// module's panel units), the direction a drag raises the depth, and the drag's law: the whole travel is
// max(units · px per unit, floorPx) device px (a range [units, unitsHi] where the face fits its travel to its values).
struct Spec {
  const char* query;
  const char* name;
  std::function<doc::DeviceId(const doc::Project&, doc::DeviceId)> block;
  std::string param;
  Vec2 onArc;
  Vec2 along;  // a step along the arc (another point of it, when a cable lies over this one)
  Vec2 up;
  float units, unitsHi, floorPx;
};

struct Rig {
  Ui u;
  Spec s;
  doc::DeviceId lfo, mod, block;
  doc::WireId cable;
  explicit Rig(Spec spec) : s(std::move(spec)) {
    lfo = u.place(u.spot(0, 0), "lfo", "LFO");
    mod = u.place(u.spot(2, 1), s.query, s.name);  // (LF.1: clear of the LFO's wider panel, so its cable shows)
    block = s.block(*u.ctx.doc(), mod);
    REQUIRE(block.valid());
    doc::Wire w;
    w.from = lfo;
    w.to = block;
    w.param = s.param;
    auto e = doc::ops::connect(*u.ctx.doc(), u.ctx.store().ids(), w);
    REQUIRE_MESSAGE(e.ok(), (e.ok() ? std::string() : e.error().message));
    REQUIRE(u.ctx.store().dispatch(e->command).ok());
    cable = e->wires.at(0);
    settle(u);
    REQUIRE(wire().law == doc::WireLaw::Depth);
    REQUIRE(wire().amount == doc::kDefaultWireAmount);
  }
  const doc::Wire& wire() const { return *doc::findWire(*u.ctx.doc(), cable); }
  void zoom(double z) {
    const Node& n = u.node(mod);
    circuit::CircuitCanvas::View v;
    v.zoom = z;
    v.x = n.x - 600.0 / z;
    v.y = n.y - 300.0 / z;
    u.view().canvas().setView(v);
    settle(u);
  }
  // A point of the first arc not under a cable (the cable into the control may cross its arc; a cable is pressed first).
  Vec2 onArc() const {
    for (int k = 0; k < 12; ++k) {
      const Vec2 m = u.at(mod, {s.onArc.x + s.along.x * static_cast<float>(k), s.onArc.y + s.along.y * static_cast<float>(k)});
      if (u.view().canvas().edgeAt(m) == kNone) return m;
    }
    FAIL("every point of the arc tried is under a cable");
    return {};
  }
  float pxPerUnit() const { return u.at(mod, {1.0f, 0.0f}).x - u.at(mod, {0.0f, 0.0f}).x; }
  // A click on empty canvas (no block, pin, cable or band under it) clears the selection and with it the modulation
  // focus; where the band fills the view (zoom 3), Esc does.
  void clickEmpty() {
    const IRect cr = u.view().canvas().rect();
    for (float y = static_cast<float>(cr.y + cr.h) - 40.0f; y > static_cast<float>(cr.y) + 40.0f; y -= 17.0f)
      for (float x = static_cast<float>(cr.x + cr.w) - 40.0f; x > static_cast<float>(cr.x) + 160.0f; x -= 23.0f)
        if (u.view().canvas().hitTest({x, y}).kind == circuit::CanvasHit::Kind::None && u.view().canvas().nodeAt({x, y}) == kNone &&
            u.view().canvas().edgeAt({x, y}) == kNone && u.view().canvas().bandAt({x, y}) == kNone &&
            u.d.widgetAt({x, y}) == &u.view().canvas()) {
          u.d.advance(0.6);  // (never a double-click)
          u.d.click({x, y});
          settle(u);
          u.d.advance(0.6);
          return;
        }
    u.d.tree().setFocus(&u.view().canvas());
    (void)u.d.press("Escape");
    settle(u);
  }
  Vec2 onCable() const {
    uint32_t edge = kNone;
    for (uint32_t i = 0; i < u.pp().edges.size(); ++i)
      if (u.pp().edges[i].kind == EdgeKind::Modulation && u.pp().edges[i].wire == cable) edge = i;
    REQUIRE(edge != kNone);
    const Edge& e = u.pp().edges[edge];
    const IRect cr = u.view().canvas().rect();
    auto ok = [&](Vec2 m) {
      const bool shown = m.x > cr.x + 150 && m.y > cr.y + 20 && m.x < cr.x + cr.w - 20 && m.y < cr.y + cr.h - 20;
      // (clear of both plugs: a press on a cable's end picks the end up)
      const Vec2 a = u.view().canvas().toDevice(e.points.front()), b = u.view().canvas().toDevice(e.points.back());
      const bool clear = std::hypot(m.x - a.x, m.y - a.y) > 30.0f && std::hypot(m.x - b.x, m.y - b.y) > 30.0f;
      return shown && clear && u.view().canvas().edgeAt(m) == edge && u.view().canvas().nodeAt(m) == kNone &&
             !u.view().canvas().pinAt(m).valid() && u.view().canvas().lanePageAt(m) == kNone;
    };
    for (size_t i = e.points.size() - 1; i-- > 0;)
      for (float t = 0.9f; t > 0.05f; t -= 0.1f) {
        const Vec2 m = u.view().canvas().toDevice({e.points[i].x + (e.points[i + 1].x - e.points[i].x) * t,
                                                   e.points[i].y + (e.points[i + 1].y - e.points[i].y) * t});
        if (ok(m)) return m;
      }
    float x0 = e.points.front().x, x1 = x0, y0 = e.points.front().y, y1 = y0;
    for (const graph::Point2& q : e.points) x0 = std::min(x0, q.x), x1 = std::max(x1, q.x), y0 = std::min(y0, q.y), y1 = std::max(y1, q.y);
    for (float y = y1 + 40.0f; y >= y0 - 40.0f; y -= 2.0f)
      for (float x = x1; x >= x0; x -= 2.0f)
        if (const Vec2 m = u.view().canvas().toDevice({x, y}); ok(m)) return m;
    FAIL("no point on the cable");
    return {};
  }
  bool focused() const {
    const std::vector<doc::WireId>& f = u.ctx.modulationFocus();
    return std::find(f.begin(), f.end(), cable) != f.end();
  }
};

void exercise(Spec spec) {
  Rig r(std::move(spec));
  Ui& u = r.u;
  for (const double zoom : {0.75, 1.0, 3.0}) {
    CAPTURE(zoom);
    r.zoom(zoom);
    r.clickEmpty();
    CHECK(u.ctx.modulationFocus().empty());
    // The cable selected: its arc shows on the control (the hover help names it).
    const Vec2 pc = r.onCable();
    u.d.click(pc);
    settle(u);
    REQUIRE_MESSAGE(r.focused(), "DEBUG cable at " << pc.x << "," << pc.y << " sel " << u.view().canvas().selection().nodes.size() << "/"
                    << u.view().canvas().selection().wires.size() << " edge " << u.view().canvas().edgeAt(pc) << " hit " << (int)u.view().canvas().hitTest(pc).kind);
    u.d.move(r.onArc());
    u.d.step();
    if (!u.ctx.detailVisible()) {
      auto* l = dynamic_cast<Label*>(u.d.find("main/status-bar/message"));
      REQUIRE(l != nullptr);
      // MX.5: on a number curve (the VCA's dial) the depth reads in units (lower.h depthInUnits)
      const bool units = doc::depthInUnits(*u.ctx.doc(), r.wire());
      CHECK_MESSAGE(l->text().find(units ? "depth +0.5 " : "depth +50 %") != std::string::npos, l->text());
    }
    // A drag along the control's axis: the depth by the control's own law, one undo step.
    constexpr float kD = 20.0f;
    const double depth0 = r.wire().amount;
    const float ppu = r.pxPerUnit();
    // BR.X: depth in units (the VCA's dial) — the law × the travel one unit spans there (≥ kDepthMinUnitTravel): faster
    // than the travel law, so the arc's end follows the pointer.
    const bool unitsDrag = doc::depthInUnits(*u.ctx.doc(), r.wire());
    const double travelHi = std::min(1.0, depth0 + kD / std::max(r.s.units * ppu, r.s.floorPx));
    const double hi = std::min(1.0, depth0 + kD / (std::max(r.s.units * ppu, r.s.floorPx) * (unitsDrag ? kDepthMinUnitTravel : 1.0f)));
    const double lo = std::min(1.0, depth0 + kD / std::max(r.s.unitsHi * ppu, r.s.floorPx));
    size_t h0 = u.history();
    const Vec2 a = r.onArc();
    u.d.drag(a, {a.x + r.s.up.x * kD, a.y + r.s.up.y * kD}, 5);
    settle(u);
    CHECK(r.wire().amount >= lo - 2e-3);
    CHECK(r.wire().amount <= hi + 2e-3);
    CHECK(r.wire().amount > depth0);
    if (unitsDrag) CHECK(r.wire().amount > travelHi + 2e-3);
    REQUIRE(u.history() == h0 + 1);
    REQUIRE(u.ctx.store().undo());
    settle(u);
    CHECK(r.wire().amount == depth0);
    // Alt+click on the arc: the polarity flips (one step), the canvas does not pan; undo.
    const circuit::CircuitCanvas::View v0 = u.view().canvas().view();
    h0 = u.history();
    const bool bi0 = r.wire().bipolar;
    u.d.click(r.onArc(), mod::kAlt);
    settle(u);
    CHECK(r.wire().bipolar == !bi0);
    REQUIRE(u.history() == h0 + 1);
    CHECK(u.view().canvas().view().x == v0.x);
    CHECK(u.view().canvas().view().y == v0.y);
    REQUIRE(u.ctx.store().undo());
    settle(u);
    CHECK(r.wire().bipolar == bi0);
    // MD.3: the focus cleared, the range is still shown and a drag on it still sets the depth (one step).
    r.clickEmpty();
    CHECK_FALSE(r.focused());
    h0 = u.history();
    u.d.drag(r.onArc(), {r.onArc().x + r.s.up.x * kD, r.onArc().y + r.s.up.y * kD}, 5);
    settle(u);
    CHECK(r.wire().amount > depth0);
    CHECK(u.history() == h0 + 1);
    REQUIRE(u.ctx.store().undo());
    settle(u);
    CHECK(r.wire().amount == depth0);
    u.d.advance(0.6);  // (the next zoom's first click is no double-click)
  }
}

}  // namespace

TEST_CASE("MD.2 depth bands: a linear slider (the Envelope's Amount) — select, drag = depth, Alt+click, undo; three zooms") {
  // The Amount slider: a vertical "slider" at (184, 12), 16 × 104 — its groove y 13 … 91 (78 units) at x 8, the first
  // band 6.5 right of it.
  exercise({"envelope", "Envelope", engineOf, "amount", {184.0f + 14.5f, 12.0f + 20.0f}, {0.0f, 4.0f}, {0.0f, -1.0f}, 78.0f, 78.0f, 0.0f});
}

TEST_CASE("MD.2 depth bands: a native face's control (the Envelope editor's attack) — select, drag = depth, Alt+click, undo; three zooms") {
  // The attack's band 7 above the peak's level (y 26) from x 20 along its travel (44 … 176 units: the face's fit),
  // dragged left / right (the breakpoint's axis), never less than 150 px for the whole travel.
  exercise({"envelope", "Envelope", engineOf, "attack", {24.0f, 19.0f}, {4.0f, 0.0f}, {1.0f, 0.0f}, 44.0f, 176.0f, 150.0f});
}

TEST_CASE("MD.2 depth arcs: the VCA's dial — select, drag = depth, Alt+click, undo; three zooms") {
  // The dial (120 × 120, centre (60, 61)): the first arc at radius 51; the dial's law: its diameter (93 units), never
  // less than 150 px.
  auto value = [](const doc::Project& p, doc::DeviceId g) { return test_blocks::member(p, g, doc::kVcaValueName); };
  exercise({"vca", "VCA", value, std::string(doc::kValueParam), {60.0f, 61.0f - 51.0f}, {4.0f, 0.3f}, {0.0f, -1.0f}, 93.0f, 93.0f, 150.0f});
}

TEST_CASE("MD.2 depth arcs: an arc control (the Phase Accumulator's Pitch) — select, drag = depth, Alt+click, undo; three zooms") {
  // Pitch: an arc round (60, 64), radius 39, track 7, from 36° sweeping −72° (through 3 o'clock): the first depth arc at
  // radius 47; its own law, 300 px for the whole travel.
  auto pitch = [](const doc::Project& p, doc::DeviceId g) { return test_blocks::member(p, g, doc::kPaPitch); };
  exercise({"phase accumulator", "Phase Accumulator", pitch, std::string(doc::kValueParam), {60.0f + 47.0f, 64.0f}, {0.0f, 3.0f}, {0.0f, -1.0f}, 0.0f,
            0.0f, 300.0f});
}

// BR22.E (bug report 2026-12-21 23-13-22): the Pitch arc's ZOOM. Its button (108, 103) steps ±96, ±12, ±1 semitones; 300 px
// of drag cover what is shown, for the value, its spread and its depth alike; no undo step is made by zooming, and a value
// outside the range shown is kept and dragged from where it is.
TEST_CASE("arc zoom (BR22.E): the Phase Accumulator's Pitch at ±12 and ±1 semitones — value, readout, depth and spread drags, a value outside the range; real dispatch") {
  auto pitch = [](const doc::Project& p, doc::DeviceId g) { return test_blocks::member(p, g, doc::kPaPitch); };
  Rig r({"phase accumulator", "Phase Accumulator", pitch, std::string(doc::kValueParam), {60.0f + 47.0f, 64.0f}, {0.0f, 3.0f}, {0.0f, -1.0f}, 0.0f, 0.0f, 300.0f});
  Ui& u = r.u;
  r.zoom(2.0);
  const doc::Binding b = doc::controlBinding(r.block, std::string(doc::kValueParam));
  const dsp::Curve curve = doc::phaseAccumulatorCurve(doc::kPaPitch);
  auto cents = [&] { return dsp::evalCurve(curve, doc::findDevice(*u.ctx.doc(), r.block).device->param(doc::kValueParam)->value); };
  auto set = [&](double c) {
    REQUIRE(u.ctx.store().dispatch(doc::SetDeviceParam{r.block, std::string(doc::kValueParam), dsp::curvePosition(curve, c, 0.5)}).ok());
    settle(u);
  };
  const Vec2 button{108.0f, 103.0f}, track{60.0f + 39.0f * std::cos(0.45f), 64.0f + 39.0f * std::sin(0.45f)};
  auto click = [&] {
    u.d.advance(0.6);
    u.d.click(u.at(r.mod, button));
    settle(u);
    u.d.advance(0.6);
  };
  auto drag = [&](Vec2 from, float px) {
    const size_t h0 = u.history();
    u.d.drag(from, {from.x, from.y - px}, 6);
    settle(u);
    CHECK(u.history() == h0 + 1);
    u.d.advance(0.6);
  };
  // 30 px up from +3 st: a tenth of what is shown (the curve is straight between ±12 st).
  struct Level {
    double width, step;  // of the travel; cents per 30 px
  };
  const double one = 200.0 / 4800.0;
  for (const Level& l : {Level{1.0, 480.0}, Level{0.5, 240.0}, Level{one, 20.0}}) {
    CAPTURE(l.width);
    set(300.0);
    drag(u.at(r.mod, track), 30.0f);
    CHECK(cents() == doctest::Approx(300.0 + l.step).epsilon(1e-6));  // (at ±1 semitone: outside the range, kept, moved)
    const double depth0 = r.wire().amount;
    drag(r.onArc(), 30.0f);
    CHECK(r.wire().amount == doctest::Approx(depth0 + 0.1 * l.width).epsilon(l.width < 0.1 ? 1e-4 : 2e-3));
    REQUIRE(u.ctx.store().undo());
    settle(u);
    const size_t h0 = u.history();
    const double before = cents();
    click();
    CHECK(u.history() == h0);
    CHECK(cents() == before);
  }
  // Round again: the whole travel. The hover help names the range.
  set(0.0);
  for (const char* name : {"\xC2\xB1" "96", "\xC2\xB1" "12", "\xC2\xB1" "1"}) {
    CAPTURE(name);
    u.d.move(u.at(r.mod, {60.0f, 64.0f}));
    u.d.step();
    u.d.move(u.at(r.mod, button));
    u.d.step();
    const std::unique_ptr<panel::PanelTarget> t = panel::makeDocPanelTarget(u.ctx, r.mod, {});
    CHECK(t->position(b) == doctest::Approx(0.5));
    if (auto* l = dynamic_cast<Label*>(u.d.find("main/status-bar/message")); l != nullptr && !u.ctx.detailVisible())
      CHECK_MESSAGE(l->text().find(std::string("Zoom: ") + name) != std::string::npos, l->text());
    click();
  }
}

namespace {
// A module's panel alone (2×) with one LFO cable (depth, bipolar) into `param` of the block `block` finds, focused
// (MD.3: or not: its idle ring).
Image panelImage(const char* key, const std::function<doc::DeviceId(const doc::Project&, doc::DeviceId)>& block,
                 const std::string& param, double knob, double depth, bool bipolar, bool focus = true,
                 std::pair<uint32_t, double> zoom = {0, 0.0}) {
  FakeTransport port;
  ViewContext ctx{port};
  ctx.setDeviceLibrary(&devLib());
  doc::DocumentStore& st = ctx.store();
  auto t = doc::ops::createTrack(*st.current(), st.ids(), doc::TrackKind::Audio, {}, "Arcs");
  REQUIRE(t.ok());
  REQUIRE(st.dispatch(t->command).ok());
  const doc::TrackId track = t->tracks.at(0);
  auto add = [&](const char* id) {
    auto e = doc::ops::addDevice(*st.current(), st.ids(), track, id, doc::DeviceKind::AudioEffect, doc::ops::kOffPath);
    REQUIRE(e.ok());
    REQUIRE(st.dispatch(e->command).ok());
    return e->devices.at(0);
  };
  const doc::DeviceId g = add(key);
  const doc::DeviceId b = block(*st.current(), g);
  REQUIRE(b.valid());
  if (knob >= 0.0) REQUIRE(st.dispatch(doc::SetDeviceParam{b, param, knob}).ok());
  const doc::DeviceId lfo = add("module:lfo");
  auto w = doc::ops::connectDepthWire(*st.current(), st.ids(), lfo, std::string(doc::kMainPort), b, param, depth, bipolar);
  REQUIRE_MESSAGE(w.ok(), (w.ok() ? std::string() : w.error().message));
  REQUIRE(st.dispatch(w->command).ok());
  if (focus) ctx.setModulationFocus({w->wires.at(0)});
  const doc::Panel* p = doc::findDevice(*ctx.doc(), g).device->panel.get();
  REQUIRE(p != nullptr);
  constexpr float kScale = 2.0f;
  TestDriver d(static_cast<uint32_t>(p->width * kScale), static_cast<uint32_t>(p->height * kScale), kScale);
  panel::PanelHost* host = nullptr;
  auto f = std::make_unique<panel::GroupPanelFace>(panel::docPanelSource(ctx, g, false),
                                                   panel::makeDocPanelTarget(ctx, g, [&host]() -> Widget* { return host; }));
  if (zoom.first != 0) f->target().setViewValue(zoom.first, "zoom", zoom.second);  // BR22.E
  host = &d.setRoot<panel::PanelHost>("panel", std::move(f));
  d.tree().layoutNow();
  REQUIRE(d.enableGpu().ok());
  d.advance(0.05);
  auto img = d.render();
  REQUIRE_MESSAGE(img.ok(), (img.ok() ? "" : img.error().message));
  Image out = std::move(*img);
  d.tree().setRoot(std::make_unique<Widget>());
  return out;
}
}  // namespace

TEST_CASE("render: arc-zoom — the Phase Accumulator's Pitch at ±12 st with a +7 st depth on +2 st, and at ±1 st with the value beyond it") {
  auto pitch = [](const doc::Project& p, doc::DeviceId g) { return test_blocks::member(p, g, doc::kPaPitch); };
  const std::string v(doc::kValueParam);
  checkImage("arc-zoom-12", panelImage("module:phase_acc", pitch, v, 0.5 + 200.0 / 4800.0, 700.0 / 4800.0, false, true, {4, 1.0}));
  checkImage("arc-zoom-1-beyond", panelImage("module:phase_acc", pitch, v, 0.5 + 200.0 / 4800.0, -0.03, false, true, {4, 2.0}));
}

TEST_CASE("MD.2 depth arcs: goldens — a slider's band, the VCA's dial, an Envelope face control's band") {
  auto value = [](const doc::Project& p, doc::DeviceId g) { return test_blocks::member(p, g, doc::kVcaValueName); };
  checkImage("depth-band-slider", panelImage("module:envelope", engineOf, "amount", 0.45, 0.3, false));
  checkImage("depth-arcs-vca", panelImage("module:vca", value, std::string(doc::kValueParam), 0.6, -0.2, true));
  checkImage("depth-band-envelope", panelImage("module:envelope", engineOf, "attack", -1.0, 0.25, false));
}

TEST_CASE("MD.3 idle rings: goldens — the VCA's dial and the Wavetable's Fold with a Depth cable and nothing selected") {
  auto value = [](const doc::Project& p, doc::DeviceId g) { return test_blocks::member(p, g, doc::kVcaValueName); };
  checkImage("depth-ring-idle-vca", panelImage("module:vca", value, std::string(doc::kValueParam), 0.6, -0.2, true, false));
  checkImage("depth-ring-idle-wavetable", panelImage("module:wavetable", engineOf, "fold", 0.2, 0.5, false, false));
}

TEST_CASE("MD.2 depth arcs: the Wavetable face's own Fold knob (bug report 2026-12-05_14-49-46) — the arc, its drag, Alt+click") {
  // The native face as a circuit shows it inside an opened group (its own knobs: fold at (38, 212), radius 12, track
  // 3.5: the first arc at radius 16.75), bound to the document; a cable from an LFO into the engine's Fold in focus.
  FakeTransport port;
  ViewContext ctx{port};
  ctx.setDeviceLibrary(&devLib());
  doc::DocumentStore& st = ctx.store();
  auto t = doc::ops::createTrack(*st.current(), st.ids(), doc::TrackKind::Audio, {}, "Fold");
  REQUIRE(t.ok());
  REQUIRE(st.dispatch(t->command).ok());
  auto add = [&](const char* id) {
    auto e = doc::ops::addDevice(*st.current(), st.ids(), t->tracks.at(0), id, doc::DeviceKind::AudioEffect, doc::ops::kOffPath);
    REQUIRE(e.ok());
    REQUIRE(st.dispatch(e->command).ok());
    return e->devices.at(0);
  };
  const doc::DeviceId wt = engineOf(*st.current(), add("module:wavetable"));
  const doc::DeviceId lfo = add("module:lfo");
  doc::Wire ends;
  ends.from = lfo;
  ends.to = wt;
  ends.param = "fold";
  auto w = doc::ops::connect(*st.current(), st.ids(), ends);
  REQUIRE(w.ok());
  REQUIRE(st.dispatch(w->command).ok());
  const doc::WireId cable = w->wires.at(0);
  auto wire = [&]() -> const doc::Wire& { return *doc::findWire(*ctx.doc(), cable); };
  REQUIRE(wire().law == doc::WireLaw::Depth);
  const meta::Type* type = meta::findType("wavetable");
  REQUIRE(type != nullptr);
  std::unique_ptr<MetaFace> face = makeFace(*type);
  REQUIRE(face != nullptr);
  face->bind(std::make_unique<DocTarget>(ctx, wt, "", *type), nullptr);
  const Vec2 onArc{38.0f, 212.0f - 16.75f};
  CHECK(MetaFace::isDepthPart(face->hitTest(onArc, 2.0f)));  // MD.3: shown without a focus too
  ctx.setModulationFocus({cable});
  CHECK(MetaFace::isDepthPart(face->hitTest(onArc, 2.0f)));
  CHECK(face->altPress(onArc));
  std::string title, body;
  face->describe(face->hitTest(onArc, 2.0f), title, body);
  CHECK(body.find("depth +50 %") != std::string::npos);
  auto ptr = [&](FacePointer::Kind k, float dy, ui::Mods mods = mod::kNone) {
    FacePointer e;
    e.kind = k;
    e.local = onArc;
    e.device = {100.0f, 100.0f + dy};
    e.pxPerUnit = 2.0f;
    e.mods = mods;
    return e;
  };
  // A drag up 30 device px: the knob's own law (60 units = 120 px at 2 px per unit, never less than 150 px): +0.2.
  const double d0 = wire().amount;
  const size_t h0 = st.history().cursor();
  REQUIRE(face->onPointer(ptr(FacePointer::Kind::Down, 0.0f)));
  CHECK(face->dragging());
  CHECK(face->onPointer(ptr(FacePointer::Kind::Move, -30.0f)));
  CHECK(face->onPointer(ptr(FacePointer::Kind::Up, -30.0f)));
  CHECK(wire().amount == doctest::Approx(d0 + 30.0 / 150.0).epsilon(1e-3));
  CHECK(st.history().cursor() == h0 + 1);
  REQUIRE(st.undo());
  CHECK(wire().amount == d0);
  const bool bi0 = wire().bipolar;
  REQUIRE(face->onPointer(ptr(FacePointer::Kind::Down, 0.0f, mod::kAlt)));
  (void)face->onPointer(ptr(FacePointer::Kind::Up, 0.0f, mod::kAlt));
  CHECK(wire().bipolar == !bi0);
  face.reset();
}

TEST_CASE("BR.X depth in units: on a VCA curve far out on its log part an arc still spans kDepthMinUnitArc (visible, grabbable)") {
  FakeTransport port;
  ViewContext ctx{port};
  ctx.setDeviceLibrary(&devLib());
  doc::DocumentStore& st = ctx.store();
  auto t = doc::ops::createTrack(*st.current(), st.ids(), doc::TrackKind::Audio, {}, "Arcs");
  REQUIRE(t.ok());
  REQUIRE(st.dispatch(t->command).ok());
  auto add = [&](const char* id) {
    auto e = doc::ops::addDevice(*st.current(), st.ids(), t->tracks.at(0), id, doc::DeviceKind::AudioEffect, doc::ops::kOffPath);
    REQUIRE(e.ok());
    REQUIRE(st.dispatch(e->command).ok());
    return e->devices.at(0);
  };
  const doc::DeviceId g = add("module:vca");
  const doc::DeviceId b = test_blocks::member(*st.current(), g, doc::kVcaValueName);
  const doc::DeviceId lfo = add("module:lfo");
  auto w = doc::ops::connectDepthWire(*st.current(), st.ids(), lfo, std::string(doc::kMainPort), b, std::string(doc::kValueParam), 0.5, true);
  REQUIRE(w.ok());
  REQUIRE(st.dispatch(w->command).ok());
  const dsp::Curve c = dsp::curvePreset(dsp::CurvePreset::Vca, -500.0, 500.0);
  REQUIRE(doc::depthInUnits(c));
  for (const double value : {100.0, -300.0, 0.0}) {
    CAPTURE(value);
    const double pos = dsp::curvePosition(c, value, 0.5);
    DepthWireIndex index;
    std::vector<DepthArc> out;
    depthArcs(*ctx.doc(), index, {}, b, doc::kValueParam, pos, out, {}, &c);
    REQUIRE(out.size() == 1);
    const DepthArc& a = out[0];
    // bipolar: both sides, each at least the minimum (or to the end of the travel)
    CHECK(a.hi - pos >= std::min(kDepthMinUnitArc, 1.0 - pos) - 1e-6);
    CHECK(pos - a.lo >= std::min(kDepthMinUnitArc, pos) - 1e-6);
    CHECK(a.lo < pos);
    CHECK(a.hi > pos);
    if (value != 0.0) CHECK(a.unitTravel < 0.01f);  // one unit: a sliver there (the drag's floor applies)
    else CHECK(a.unitTravel > 0.1f);                // the fine zone: the arc as it is
  }
}
