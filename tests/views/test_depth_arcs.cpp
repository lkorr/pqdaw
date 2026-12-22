// MD.1 (docs/plans/MD.md; pq/views/depth_arcs.h; model.h "Modulation wires"): DEPTH ARCS by real window events (the
// test driver's pointer events through the tree to the project patch canvas and its faces), at three zoom levels:
//   - hovering an arc names it in the status bar's info line (FD.13)
//   - a click on a cable (or on the block at its source) puts its Depth cables in the modulation focus; the knobs they
//     reach show their arcs; a click on empty canvas clears it
//   - a drag on the arc sets the cable's depth (the knob's drag law: 200 device px = the whole travel), one undo step;
//     a drag on the knob itself still moves the knob, not the depth
//   - Alt+click on the arc toggles the cable's polarity (one undo step); the circuit does not pan
//   - the cable's context menu: Unipolar / Bipolar / Raw / Invert / Reset Depth (50 %), one undo step each
//   - goldens depth-arcs-unipolar, depth-arcs-bipolar and depth-arcs-stacked (two cables on one knob, the focused one
//     on top) of the Saturator's panel
#include <doctest/doctest.h>

#include <cmath>

#include "lanes_face_fixture.h"
#include "pq/document/commands.h"
#include "pq/ui/overlay.h"
#include "pq/views/depth_arcs.h"
#include "pq/document/edit_devices.h"
#include "pq/document/edit_tracks.h"

using namespace lanes_face_fixture;

namespace {

void settle(Ui& u) {
  u.d.step();
  u.view().sync();
  u.d.tree().layoutNow();
  u.d.step();
}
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

// An LFO and a Saturator, free blocks a cable's length apart; the user's cable (ops::connect: a Depth cable, bipolar
// for an LFO, depth 0.5) from the LFO into the Saturator's Drive knob.
struct Rig {
  Ui u;
  doc::DeviceId lfo, sat, drive;
  doc::WireId cable;
  Rig() {
    lfo = u.place(u.spot(0, 0), "lfo", "LFO");
    // (BR22.B: the LFO stops at the track's left edge, 104 units right of its old place: one column on for the Saturator,
    // or the cable between the two is too short to click)
    sat = u.place(u.spot(2, 1), "saturator", "Saturator");
    drive = test_blocks::member(*u.ctx.doc(), sat, "Drive");
    REQUIRE(drive.valid());
    doc::Wire w;
    w.from = lfo;
    w.to = drive;
    w.param = std::string(doc::kValueParam);
    auto e = doc::ops::connect(*u.ctx.doc(), u.ctx.store().ids(), w);
    REQUIRE(e.ok());
    REQUIRE(u.ctx.store().dispatch(e->command).ok());
    cable = e->wires.at(0);
    settle(u);
    REQUIRE(wire().law == doc::WireLaw::Depth);
    REQUIRE(wire().amount == doc::kDefaultWireAmount);
    REQUIRE(wire().bipolar);
  }
  const doc::Wire& wire() const { return *doc::findWire(*u.ctx.doc(), cable); }
  double knobPos() const {
    const doc::DeviceValue* v = doc::findDevice(*u.ctx.doc(), drive).device->param(doc::kValueParam);
    return v != nullptr ? v->value : -1.0;
  }
  void zoom(double z) {
    const Node& n = u.node(sat);
    circuit::CircuitCanvas::View v;
    v.zoom = z;
    v.x = n.x - 600.0 / z;
    v.y = n.y - 300.0 / z;
    u.view().canvas().setView(v);
    settle(u);
  }
  // Block `g` on screen at the current zoom (its left edge 200 px into the canvas).
  void show(doc::DeviceId g) {
    const Node& n = u.node(g);
    circuit::CircuitCanvas::View v = u.view().canvas().view();
    v.x = n.x - 200.0 / v.zoom;
    v.y = n.y - 200.0 / v.zoom;
    u.view().canvas().setView(v);
    settle(u);
  }
  // The Drive knob on the Saturator's face (its panel: a "knob" at (8, 20), 60 × 100 → the dial's centre (38, 70),
  // radius 24.5, its track 3 wide: the first depth arc at radius 29).
  Vec2 centre() const { return u.at(sat, {38.0f, 70.0f}); }
  Vec2 onArc() const { return u.at(sat, {38.0f, 70.0f - 29.0f}); }
  // A point of empty canvas on screen (no block, pin, cable or lane under it), right of the Saturator if there is room.
  Vec2 empty() {
    const IRect cr = u.view().canvas().rect();
    for (float y = static_cast<float>(cr.y + cr.h) - 40.0f; y > static_cast<float>(cr.y) + 40.0f; y -= 17.0f)
      for (float x = static_cast<float>(cr.x + cr.w) - 40.0f; x > static_cast<float>(cr.x) + 160.0f; x -= 23.0f)
        if (u.view().canvas().hitTest({x, y}).kind == circuit::CanvasHit::Kind::None && u.view().canvas().nodeAt({x, y}) == kNone &&
            u.d.widgetAt({x, y}) == &u.view().canvas())
          return {x, y};
    FAIL("no empty canvas");
    return {};
  }
  // A point of the cable (the canvas's own wire hit test).
  Vec2 onCable() const {
    uint32_t edge = kNone;
    for (uint32_t i = 0; i < u.pp().edges.size(); ++i)
      if (u.pp().edges[i].kind == EdgeKind::Modulation && u.pp().edges[i].wire == cable) edge = i;
    REQUIRE(edge != kNone);
    const Edge& e = u.pp().edges[edge];
    for (size_t i = e.points.size() - 1; i-- > 0;)  // from the knob's end (on screen at every zoom here)
      for (float t = 0.9f; t > 0.05f; t -= 0.1f) {
        const Vec2 m = u.view().canvas().toDevice({e.points[i].x + (e.points[i + 1].x - e.points[i].x) * t,
                                                   e.points[i].y + (e.points[i + 1].y - e.points[i].y) * t});
        const IRect cr = u.view().canvas().rect();
        const bool shown = m.x > cr.x + 150 && m.y > cr.y + 20 && m.x < cr.x + cr.w - 20 && m.y < cr.y + cr.h - 20;
        if (shown && u.view().canvas().edgeAt(m) == edge && u.view().canvas().nodeAt(m) == kNone) return m;
      }
    float x0 = e.points.front().x, x1 = x0, y0 = e.points.front().y, y1 = y0;  // then a grid over the route's box
    for (const graph::Point2& q : e.points) x0 = std::min(x0, q.x), x1 = std::max(x1, q.x), y0 = std::min(y0, q.y), y1 = std::max(y1, q.y);
    const IRect cr = u.view().canvas().rect();
    for (float y = y1 + 40.0f; y >= y0 - 40.0f; y -= 2.0f)
      for (float x = x1; x >= x0; x -= 2.0f) {
        const Vec2 m = u.view().canvas().toDevice({x, y});
        const bool shown = m.x > cr.x + 150 && m.y > cr.y + 20 && m.x < cr.x + cr.w - 20 && m.y < cr.y + cr.h - 20;
        if (shown && u.view().canvas().edgeAt(m) == edge && u.view().canvas().nodeAt(m) == kNone) return m;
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

TEST_CASE("MD.1 depth arcs: select the cable or its source -> arcs; drag an arc = depth, the knob = its value; Alt+click = polarity; the menu; undo — three zooms; real dispatch") {
  Rig r;
  Ui& u = r.u;
  for (const double zoom : {0.75, 1.0, 3.0}) {
    CAPTURE(zoom);
    r.zoom(zoom);
    // Nothing selected: no focus, a press on the arc's place is the knob's.
    u.d.click(r.empty());
    settle(u);
    CHECK(u.ctx.modulationFocus().empty());
    // A click on the cable: it is the focus.
    const Vec2 pc = r.onCable();
    u.d.click(pc);
    settle(u);
    REQUIRE(r.focused());
    // FD.13's info line: hovering the arc names its source, depth and polarity.
    u.d.move(r.onArc());
    u.d.step();
    if (!u.ctx.detailVisible()) {
      auto* l = dynamic_cast<Label*>(u.d.find("main/status-bar/message"));
      REQUIRE(l != nullptr);
      CHECK(l->text().find("depth +50 % bipolar") != std::string::npos);
    }
    // A drag up the arc: +50 device px = +0.25 depth (the knob's 200 px law), one undo step; the knob stays.
    const double knob0 = r.knobPos(), depth0 = r.wire().amount;
    size_t h0 = u.history();
    u.d.drag(r.onArc(), {r.onArc().x, r.onArc().y - 50.0f}, 5);
    settle(u);
    CHECK(r.wire().amount == doctest::Approx(std::min(1.0, depth0 + 0.25)).epsilon(1e-3));
    CHECK(r.knobPos() == knob0);
    CHECK(u.history() == h0 + 1);
    REQUIRE(u.ctx.store().undo());
    settle(u);
    CHECK(r.wire().amount == depth0);
    // A drag on the knob's dial moves the knob, not the depth.
    h0 = u.history();
    u.d.drag(r.centre(), {r.centre().x, r.centre().y - 20.0f}, 4);
    settle(u);
    CHECK(r.knobPos() > knob0);
    CHECK(r.wire().amount == depth0);
    CHECK(u.history() == h0 + 1);
    REQUIRE(u.ctx.store().undo());
    settle(u);
    // Alt+click on the arc: the polarity flips (one step), the canvas does not pan.
    const circuit::CircuitCanvas::View v0 = u.view().canvas().view();
    h0 = u.history();
    const bool bi0 = r.wire().bipolar;
    u.d.click(r.onArc(), mod::kAlt);
    settle(u);
    CHECK(r.wire().bipolar == !bi0);
    CHECK(u.history() == h0 + 1);
    CHECK(u.view().canvas().view().x == v0.x);
    CHECK(u.view().canvas().view().y == v0.y);
    REQUIRE(u.ctx.store().undo());
    settle(u);
    CHECK(r.wire().bipolar == bi0);
    // The cable's menu: Unipolar / Bipolar / Raw / Invert / Reset Depth.
    u.d.click(r.onCable(), mod::kNone, PointerButton::Right);
    settle(u);
    Menu* m = openMenu(u);
    REQUIRE(m != nullptr);
    for (const char* label : {"Unipolar", "Bipolar", "Raw (Adds in the Knob's Units)", "Invert", "Reset Depth (50 %)"})
      CHECK(itemOf(*m, label) != nullptr);
    CHECK(itemOf(*m, "Bipolar")->checked == r.wire().bipolar);
    h0 = u.history();
    choose(u, *m, "Invert");
    CHECK(r.wire().amount == -depth0);
    CHECK(u.history() == h0 + 1);
    u.d.click(r.onCable(), mod::kNone, PointerButton::Right);
    settle(u);
    REQUIRE((m = openMenu(u)) != nullptr);
    choose(u, *m, "Reset Depth (50 %)");
    CHECK(r.wire().amount == doc::kDefaultWireAmount);
    u.d.click(r.onCable(), mod::kNone, PointerButton::Right);
    settle(u);
    REQUIRE((m = openMenu(u)) != nullptr);
    choose(u, *m, "Unipolar");
    CHECK_FALSE(r.wire().bipolar);
    u.d.click(r.onCable(), mod::kNone, PointerButton::Right);
    settle(u);
    REQUIRE((m = openMenu(u)) != nullptr);
    choose(u, *m, "Raw (Adds in the Knob's Units)");
    CHECK(r.wire().law == doc::WireLaw::Raw);
    CHECK(r.wire().amount == 1.0);
    u.d.click(r.onCable(), mod::kNone, PointerButton::Right);
    settle(u);
    REQUIRE((m = openMenu(u)) != nullptr);
    CHECK(itemOf(*m, "Raw (Adds in the Knob's Units)")->checked);
    CHECK_FALSE(itemOf(*m, "Invert")->enabled);
    choose(u, *m, "Bipolar");  // back to a Depth cable, bipolar, at 0.5
    CHECK(r.wire().law == doc::WireLaw::Depth);
    CHECK(r.wire().bipolar);
    CHECK(r.wire().amount == doc::kDefaultWireAmount);
    // A click on empty canvas clears the focus; a click on the LFO block (its plate, no control) puts its cable in it.
    u.d.click(r.empty());
    settle(u);
    CHECK_FALSE(r.focused());
    r.show(r.lfo);  // (the LFO on screen at this zoom)
    u.d.click(u.at(r.lfo, {3.0f, 70.0f}));
    settle(u);
    CHECK(r.focused());
    // MD.5: the focus has a second writer (the Device view's cable layer: a cable deselected there clears it). The
    // block still selected here, clicked again, lights its cables again (the view compared against the selection it
    // had last set the focus from, and did nothing).
    u.ctx.setModulationFocus({});
    settle(u);
    CHECK_FALSE(r.focused());
    u.d.advance(0.6);
    u.d.click(u.at(r.lfo, {3.0f, 70.0f}));
    settle(u);
    CHECK(r.focused());
    u.d.advance(0.6);  // (the next zoom's first click is no double-click: that opens the node menu)
  }
}

namespace {
// The Saturator's panel alone (2×), its Drive knob reached by `cables` (depth, bipolar) from as many LFOs; the last
// cable focused.
Image arcsImage(const std::vector<std::pair<double, bool>>& cables) {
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
  const doc::DeviceId sat = add("module:saturator");
  const doc::DeviceId drive = test_blocks::member(*st.current(), sat, "Drive");
  REQUIRE(st.dispatch(doc::SetDeviceParam{drive, std::string(doc::kValueParam), 0.4}).ok());
  doc::WireId last;
  for (const auto& [depth, bipolar] : cables) {
    const doc::DeviceId lfo = add("module:lfo");
    auto w = doc::ops::connectDepthWire(*st.current(), st.ids(), lfo, std::string(doc::kMainPort), drive,
                                        std::string(doc::kValueParam), depth, bipolar);
    REQUIRE(w.ok());
    REQUIRE(st.dispatch(w->command).ok());
    last = w->wires.at(0);
  }
  ctx.setModulationFocus({last});
  const doc::Panel* p = doc::findDevice(*ctx.doc(), sat).device->panel.get();
  REQUIRE(p != nullptr);
  constexpr float kScale = 2.0f;
  TestDriver d(static_cast<uint32_t>(p->width * kScale), static_cast<uint32_t>(p->height * kScale), kScale);
  panel::PanelHost* host = nullptr;
  auto f = std::make_unique<panel::GroupPanelFace>(panel::docPanelSource(ctx, sat, false),
                                                   panel::makeDocPanelTarget(ctx, sat, [&host]() -> Widget* { return host; }));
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

TEST_CASE("MD.1 depth arcs: goldens — a unipolar arc, a bipolar arc, two stacked (the focused one outermost)") {
  checkImage("depth-arcs-unipolar", arcsImage({{0.3, false}}));
  checkImage("depth-arcs-bipolar", arcsImage({{0.25, true}}));
  checkImage("depth-arcs-stacked", arcsImage({{0.3, false}, {-0.2, true}}));
}

// MD.5 (audit #31, #30, #20): the arcs' colours are per SOURCE on a control — eight LFO modules into one knob: the
// first six all differ (a colour was the source block's id modulo 6: one in six pairs alike, and keyed on the block
// inside the module); a range past an end of the travel is flagged; selecting an LFO module focuses its cable.
TEST_CASE("MD.5 depth arcs: a colour per source on one control (no two of six alike), overflow flags, the focus of a selected module") {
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
  const doc::DeviceId sat = add("module:saturator");
  const doc::DeviceId drive = test_blocks::member(*st.current(), sat, "Drive");
  std::vector<doc::DeviceId> lfos;
  std::vector<doc::WireId> wires;
  for (int i = 0; i < 8; ++i) {
    lfos.push_back(add("module:lfo"));
    auto w = doc::ops::connectDepthWire(*st.current(), st.ids(), lfos.back(), std::string(doc::kMainPort), drive,
                                        std::string(doc::kValueParam), i == 0 ? 0.9 : -0.2, i == 1);
    REQUIRE(w.ok());
    REQUIRE(st.dispatch(w->command).ok());
    wires.push_back(w->wires.at(0));
  }
  std::vector<DepthArc> arcs;
  depthArcs(*ctx.doc(), ctx.depthWires(), {}, drive, doc::kValueParam, 0.4, arcs);
  REQUIRE(arcs.size() == 8);
  for (size_t i = 0; i < 6; ++i)
    for (size_t j = i + 1; j < 6; ++j) CHECK(arcs[i].colour != arcs[j].colour);
  // The same again: stable.
  std::vector<DepthArc> again;
  depthArcs(*ctx.doc(), ctx.depthWires(), {}, drive, doc::kValueParam, 0.4, again);
  CHECK(again == arcs);
  // 0.4 + 0.9 runs past the top; 0.4 ± 0.2 (bipolar) and 0.4 − 0.2 stay inside.
  CHECK(arcs[0].overHi);
  CHECK_FALSE(arcs[0].overLo);
  CHECK_FALSE(arcs[1].overHi);
  CHECK_FALSE(arcs[1].overLo);
  depthArcs(*ctx.doc(), ctx.depthWires(), {}, drive, doc::kValueParam, 0.1, arcs);
  CHECK(arcs[1].overLo);   // 0.1 − 0.2
  CHECK(arcs[2].overLo);
  CHECK_FALSE(arcs[2].overHi);
  // The focus a selection gives: the module (its cable leaves a block inside it), several, none.
  const doc::DeviceId one[1] = {lfos[3]};
  CHECK(modulationFocusOf(*ctx.doc(), {}, one) == std::vector<doc::WireId>{wires[3]});
  const doc::DeviceId two[3] = {lfos[5], sat, lfos[1]};
  std::vector<doc::WireId> want{wires[1], wires[5]};
  std::sort(want.begin(), want.end());
  CHECK(modulationFocusOf(*ctx.doc(), {}, two) == want);
  const doc::DeviceId target[1] = {drive};
  CHECK(modulationFocusOf(*ctx.doc(), {}, target).empty());
  // The text names source and control; a small depth has a decimal.
  const doc::Wire* w0 = doc::findWire(*ctx.doc(), wires[0]);
  REQUIRE(w0 != nullptr);
  // BR.AL: then the span in the control's units — the Drive at the knob and at knob + depth (clamped to the travel).
  const doc::Device* dv = doc::findDevice(*ctx.doc(), drive).device;
  REQUIRE(dv->curve(doc::kValueParam) != nullptr);
  const dsp::Curve dc = *dv->curve(doc::kValueParam);
  const double knob = dv->param(doc::kValueParam) != nullptr ? dv->param(doc::kValueParam)->value : dv->defaultPosition.value_or(0.0);
  auto span = [&](double depth) {
    return " (" + formatCurveUnits(dc, dsp::evalCurveUnits(dc, knob)) + " … " +
           formatCurveUnits(dc, dsp::evalCurveUnits(dc, std::min(knob + depth, 1.0))) + ")";
  };
  CHECK(depthText(*ctx.doc(), *w0) == "LFO → Drive: depth +90 % unipolar" + span(0.9));
  auto fine = doc::ops::setWireAmount(*ctx.doc(), wires[0], 0.045);
  REQUIRE(fine.ok());
  REQUIRE(st.dispatch(fine->command).ok());
  CHECK(depthText(*ctx.doc(), *doc::findWire(*ctx.doc(), wires[0])) == "LFO → Drive: depth +4.5 % unipolar" + span(0.045));
  MESSAGE(depthText(*ctx.doc(), *doc::findWire(*ctx.doc(), wires[0])));
}
