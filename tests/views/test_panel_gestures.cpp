// GU.13 (GU.f2 / GU.f3: one panel system): a LEAF's knob (a native engine's: its synthetic panel) and a GROUP's knob (a
// module's: its panel's element bound to a value block) take the same gestures through real window / overlay dispatch —
// the wheel (a run of notches one undo step), a typed value, Delete (the default), the right-click menu (Show
// Automation, Knob Curve), macro map mode (pick a macro, click the knob: mapped) — and show the same things (the
// automation LED, the live modulation ring). The fixture: Keys (MIDI): instrument → Utility → an Audio Effect Rack whose
// chain holds the Saturator (a module) and a Wavetable (a native engine: a leaf).

#include <doctest/doctest.h>

#include <algorithm>
#include <memory>
#include <string>
#include <vector>

#include "../support/blocks.h"
#include "pq/document/edit_devices.h"
#include "pq/document/edit_panels.h"
#include "pq/document/edit_tracks.h"
#include "pq/document/main_path.h"
#include "pq/document/racks.h"
#include "pq/ui/controls.h"
#include "pq/ui/overlay.h"
#include "pq/ui/test_driver.h"
#include "pq/views/arrangement/arrangement.h"
#include "pq/views/arrangement/automation.h"
#include "pq/views/depth_arcs.h"
#include "pq/views/device_chain/device_chain.h"
#include "pq/views/devices/device_model.h"
#include "pq/views/fake_transport.h"
#include "pq/views/panel/block_frame.h"
#include "pq/views/shell/shell.h"
#include "views_test_util.h"

using namespace pq;
using namespace pq::ui;
using namespace pq::views;

namespace {

const doc::DeviceLibrary& library() {
  static std::unique_ptr<doc::DeviceLibrary> lib = [] {
    auto r = doc::loadDeviceLibrary(std::string(PQ_TEST_DATA_DIR) + "/../stdlib");
    REQUIRE_MESSAGE(r.ok(), (r.ok() ? std::string() : r.error().message));
    return std::move(*r);
  }();
  return *lib;
}

Vec2 mid(const IRect& r) { return {static_cast<float>(r.x) + static_cast<float>(r.w) / 2.0f, static_cast<float>(r.y) + static_cast<float>(r.h) / 2.0f}; }

struct Ui {
  FakeTransport port;
  ViewContext ctx{port};
  TestDriver d{2600, 900};
  std::unique_ptr<Shell> shell;
  doc::TrackId keys;
  doc::DeviceId sat, rack, drive, leaf;
  std::string leafParam;  // a knob of the leaf

  Ui() {
    ctx.setDeviceLibrary(&library());
    doc::DocumentStore& st = ctx.store();
    keys = run(doc::ops::createTrack(*st.current(), st.ids(), doc::TrackKind::Midi, {}, "Keys")).tracks[0];
    (void)test_blocks::addModule(st, keys, "utility");
    sat = test_blocks::addModule(st, keys, "saturator");
    drive = test_blocks::member(*st.current(), sat, "Drive");
    REQUIRE(drive.valid());
    rack = run(doc::ops::groupDevices(*st.current(), st.ids(), std::vector<doc::DeviceId>{sat})).devices[0];
    // The leaf: a native engine (its synthetic panel: its module's, the Wavetable's fold knob a knob element).
    leaf = run(doc::ops::addToChain(*st.current(), st.ids(), doc::rackOf(*st.current(), rack)->chains[0].id, "meta:wavetable",
                                    doc::DeviceKind::AudioEffect))
               .devices.at(0);
    leafParam = "fold";
    ctx.setShelved(kNothingShelved);  // SV.1: the shared code is reached through the Device view
    auto s = Shell::create(d.tree(), ctx);
    REQUIRE_MESSAGE(s.ok(), (s.ok() ? "" : s.error().message));
    shell = std::move(*s);
    dynamic_cast<Splitter&>(*d.find("main/body")).setPosition(300.0f);
    ctx.setSelectedTrack(keys);
    ctx.setDetailVisible(true);
    ctx.setDetailMode(DetailMode::Device);
    d.tree().layoutNow();
  }
  ~Ui() { d.tree().setRoot(std::make_unique<Widget>()); }

  doc::ops::Edit run(const doc::ops::EditResult& e) {
    REQUIRE_MESSAGE(e.ok(), (e.ok() ? std::string() : e.error().message));
    REQUIRE(ctx.store().dispatch(e->command).ok());
    return *e;
  }
  DeviceChainView& view() const {
    DeviceChainView* v = findDeviceChain(*shell);
    REQUIRE(v != nullptr);
    return *v;
  }
  size_t history() const { return ctx.store().history().cursor(); }
  // The two knobs under test: (block, param) — the leaf's, the module's Drive.
  struct Knob {
    doc::DeviceId device;
    std::string param;
  };
  std::vector<Knob> knobs() const { return {{leaf, leafParam}, {drive, std::string(doc::kValueParam)}}; }
  Vec2 at(const Knob& k) {
    d.tree().layoutNow();
    const std::optional<IRect> r = view().controlRect(k.device, k.param);
    REQUIRE(r.has_value());
    return mid(*r);
  }
  // The knob position its panel shows (through the panel's own target).
  double pos(const Knob& k) {
    panel::PanelHost* h = view().controlHost(k.device, k.param);
    REQUIRE(h != nullptr);
    return h->panelFace()->target().position(doc::controlBinding(k.device, k.param));
  }
  double stored(const Knob& k) const {
    const doc::DeviceValue* v = doc::findDevice(*ctx.doc(), k.device).device->param(k.param);
    return v != nullptr ? v->value : -1.0;
  }
  Menu* lastMenu() {
    for (size_t i = shell->overlay().childCount(); i-- > 0;)
      if (auto* m = dynamic_cast<Menu*>(&shell->overlay().child(i))) return m;
    return nullptr;
  }
};

}  // namespace

TEST_CASE("panel gestures: a leaf's and a group's knob — the wheel (a run = one undo step), a typed value, Delete") {
  Ui u;
  REQUIRE(u.view().panelOf(u.leaf) != nullptr);  // the leaf: a framed panel of the one system
  REQUIRE(u.view().panelOf(u.sat) == nullptr);   // the module: its group frame's panel
  for (const Ui::Knob& k : u.knobs()) {
    CAPTURE(k.param);
    const Vec2 c = u.at(k);
    // The wheel: two notches up, one run, one undo step after the run ends.
    const double p0 = u.pos(k);
    const size_t h0 = u.history();
    u.d.move(c);
    u.d.wheel(c, 1.0f);
    u.d.wheel(c, 1.0f);
    CHECK(u.pos(k) > p0);
    CHECK(u.stored(k) == doctest::Approx(u.pos(k)));  // applied at once (live), the step still open
    u.d.advance(panel::PanelHost::kWheelRunSeconds + 0.1);
    CHECK(u.history() == h0 + 1);
    REQUIRE(u.ctx.undo());
    CHECK(u.pos(k) == doctest::Approx(p0));
    // A typed value: a press gives the knob the keys; digits open the type-in, Enter commits one step.
    u.d.click(c);
    const size_t h1 = u.history();
    u.d.press("5");
    CHECK(u.d.type("0"));
    u.d.press("Return");
    u.d.step();
    CHECK(u.history() == h1 + 1);
    CHECK(u.pos(k) != doctest::Approx(p0));
    // Delete: back to its default (one step).
    u.d.press("Delete");
    u.d.step();
    CHECK(u.history() == h1 + 2);
  }
}

TEST_CASE("panel gestures: a leaf's and a group's knob — right-click Show Automation and Knob Curve; the LED") {
  Ui u;
  for (const Ui::Knob& k : u.knobs()) {
    CAPTURE(k.param);
    u.d.click(u.at(k), mod::kNone, PointerButton::Right);
    Menu* m = u.lastMenu();
    REQUIRE(m != nullptr);
    int32_t show = -1;
    bool curve = false;
    for (size_t i = 0; i < m->items().size(); ++i) {
      if (m->items()[i].label == "Show Automation") show = static_cast<int32_t>(i);
      curve = curve || m->items()[i].label == "Knob Curve";
    }
    REQUIRE(show >= 0);
    CHECK(curve);
    const size_t h0 = u.history();
    m->choose(show);
    u.d.step();
    auto* arr = dynamic_cast<ArrangementView*>(u.d.find("main/body/top/track-area/arrangement"));
    REQUIRE(arr != nullptr);
    const std::vector<doc::ParamRef> shown = arr->automation().shownLanes(u.keys);
    CHECK(std::find(shown.begin(), shown.end(), doc::ParamRef::device(k.device, k.param)) != shown.end());
    CHECK(u.history() == h0);  // view state
    // An automation lane on it: its LED (the frame that shows the control marks it).
    auto l = std::make_shared<doc::AutomationLane>();
    l->id = u.ctx.store().ids().lane();
    l->param = doc::ParamRef::device(k.device, k.param);
    l->paramName = k.param;
    l->points.push_back({0, 0.2f, 0.0f, u.ctx.store().ids().breakpoint()});
    l->points.push_back({4 * kPpq, 0.8f, 0.0f, u.ctx.store().ids().breakpoint()});
    REQUIRE(u.ctx.store().dispatch(doc::AddAutomationLane{u.keys, l}).ok());
    u.d.tree().layoutNow();
    const auto marks = u.view().automationMarks(k.device);
    REQUIRE(marks.size() == 1);
    CHECK(marks[0].first == k.param);
    // Automated, the knob shows the envelope at the playhead (not its stored position).
    u.port.setPlayheadTick(2 * kPpq);
    u.view().applyAutomation();
    CHECK(u.pos(k) == doctest::Approx(0.5).epsilon(0.02));
  }
}

TEST_CASE("panel gestures: map mode maps a leaf's and a group's knob alike (a macro, then the knob: one step)") {
  Ui u;
  DeviceChainView& v = u.view();
  v.setMapMode(u.rack);
  u.d.tree().layoutNow();
  int macro = 1;
  for (const Ui::Knob& k : u.knobs()) {
    CAPTURE(k.param);
    const std::optional<IRect> m = v.controlRect(u.rack, "macro" + std::to_string(macro));
    REQUIRE(m.has_value());
    const size_t h0 = u.history();
    u.d.click(mid(*m));
    CHECK(v.mapMacro() == macro - 1);
    u.d.click(u.at(k));
    CHECK(u.history() == h0 + 1);
    bool mapped = false;
    const std::optional<doc::RackInfo> ri = doc::rackOf(*u.ctx.doc(), u.rack);
    REQUIRE(ri.has_value());
    for (const doc::RackMapping& x : ri->mappings)
      mapped = mapped || (x.device == k.device && x.param == k.param && static_cast<int>(x.macro) == macro - 1);
    CHECK(mapped);
    ++macro;
  }
  u.d.tree().setFocus(&v);
  u.d.press("Escape");
  CHECK_FALSE(v.mapRack().valid());
  // Mapped, each knob shows the mapping's range as its live ring, and turning it turns its macro.
  v.refreshRings();
  for (const Ui::Knob& k : u.knobs()) {
    CAPTURE(k.param);
    panel::PanelHost* h = v.controlHost(k.device, k.param);
    REQUIRE(h != nullptr);
    const ui::ModulationRing* ring = h->panelFace()->target().modulation(doc::controlBinding(k.device, k.param));
    REQUIRE(ring != nullptr);
    CHECK(ring->active);
  }
}

TEST_CASE("panel gestures: a module knob's drag edits the document once per frame; the release keeps the last value, a lost window focus restores") {
  Ui u;
  const Ui::Knob k{u.drive, std::string(doc::kValueParam)};
  size_t events = 0;
  const doc::ListenerId sub = u.ctx.store().subscribe([&](const doc::StoreEvent&) { ++events; });
  u.d.setHoldMoves(true);
  const size_t h0 = u.history();
  const Vec2 at = u.at(k);
  u.d.move(at);
  u.d.down(at);
  u.d.step();
  events = 0;
  for (const float dy : {20.0f, 40.0f, 60.0f}) u.d.move({at.x, at.y - dy});
  CHECK(events == 0);
  u.d.step();
  CHECK(events == 1);
  const double v1 = u.stored(k);
  CHECK(v1 > 0.5);
  u.d.move({at.x, at.y - 70.0f});
  u.d.up({at.x, at.y - 70.0f});  // no frame between
  const double v2 = u.stored(k);
  CHECK(v2 == doctest::Approx(v1 + 10.0 / 200.0));
  CHECK(u.history() == h0 + 1);
  u.d.step();
  u.d.down(at);
  u.d.move({at.x, at.y + 50.0f});
  u.d.tree().cancelInteraction();  // (the window lost the focus: UiTree::cancelInteraction)
  u.d.step();
  CHECK(u.stored(k) == v2);
  CHECK(u.history() == h0 + 1);
  u.ctx.store().unsubscribe(sub);
}

TEST_CASE("panel gestures: detents (TX.detent) — a knob drag sticks at the Saturator's 0 dB and leaves it without a jump; "
          "Shift ignores it; a wheel notch across it lands on it — real dispatch") {
  Ui u;
  const Ui::Knob k{u.drive, std::string(doc::kValueParam)};
  const dsp::Curve* c = doc::findDevice(*u.ctx.doc(), u.drive).device->curve(doc::kValueParam);
  REQUIRE(c != nullptr);
  REQUIRE(c->segments == 2);
  REQUIRE(c->points[1].detent);
  REQUIRE(c->points[1].t == 0.5);  // 0 dB: the knob's default
  CHECK(u.stored(k) == 0.5);
  const Vec2 at = u.at(k);
  // From the detent: held for 6 px (the knob's 200 px travel: ±0.03), then free with the held travel subtracted.
  u.d.down(at);
  double prev = u.pos(k);
  for (int px = 1; px <= 30; ++px) {
    u.d.move({at.x, at.y - static_cast<float>(px)});
    const double p = u.pos(k);
    CAPTURE(px);
    if (px <= 6) CHECK(p == 0.5);
    else CHECK(p == doctest::Approx(0.5 + (px - 6) / 200.0));
    CHECK(p - prev <= 1.0 / 200.0 + 1e-9);  // never a jump
    prev = p;
  }
  // Back down through it in the same gesture: held again over its whole zone (12 px when crossing), then below.
  for (int px = 29; px >= -30; --px) {
    u.d.move({at.x, at.y - static_cast<float>(px)});
    const double p = u.pos(k);
    CAPTURE(px);
    CHECK(prev - p <= 1.0 / 200.0 + 1e-9);
    CHECK(p <= prev);
    if (px >= -6 && px <= 6) CHECK(p == 0.5);
    prev = p;
  }
  CHECK(u.pos(k) == doctest::Approx(0.5 - 24.0 / 200.0));
  u.d.up({at.x, at.y + 30.0f});
  u.d.step();
  CHECK(u.stored(k) == doctest::Approx(0.5 - 24.0 / 200.0));
  REQUIRE(u.ctx.undo());
  CHECK(u.stored(k) == 0.5);
  // Shift (fine): no detent — 2 px is a tenth of 2 / 200.
  u.d.down(at, PointerButton::Left, mod::kShift);
  u.d.move({at.x, at.y - 2.0f}, mod::kShift);
  CHECK(u.pos(k) == doctest::Approx(0.5 + 0.1 * 2.0 / 200.0));
  u.d.up({at.x, at.y - 2.0f}, PointerButton::Left, mod::kShift);
  u.d.step();
  REQUIRE(u.ctx.undo());
  // The wheel: from just below 0 dB a notch (1 % of the travel) lands on it; the next leaves it.
  (void)u.run(doc::ops::setDeviceParam(*u.ctx.doc(), u.drive, std::string(doc::kValueParam), 0.495));
  u.d.move(at);
  u.d.wheel(at, 1.0f);
  CHECK(u.pos(k) == 0.5);
  u.d.wheel(at, 1.0f);
  CHECK(u.pos(k) == doctest::Approx(0.51));
  u.d.wheel(at, -1.0f);
  CHECK(u.pos(k) == doctest::Approx(0.50));
  u.d.wheel(at, -1.0f);
  CHECK(u.pos(k) == doctest::Approx(0.49));
  u.d.advance(panel::PanelHost::kWheelRunSeconds + 0.1);
}

namespace {

// A Compressor before the fixture's other devices: its times are in seconds, shown in ms below 1 s.
struct Times : Ui {
  doc::DeviceId comp = test_blocks::addModule(ctx.store(), keys, "compressor", 1);
  Knob knob(std::string_view name) {
    const Knob k{test_blocks::member(*ctx.doc(), comp, name), std::string(doc::kValueParam)};
    REQUIRE(k.device.valid());
    d.tree().layoutNow();
    const Vec2 c = at(k);
    REQUIRE(c.x < 2600.0f);
    return k;
  }
  // The value in the control's units (seconds, dB).
  double units(const Knob& k) const { return dsp::evalCurveUnits(*doc::findDevice(*ctx.doc(), k.device).device->curve(k.param), stored(k)); }
  // Typed as a user does: a click, the first digit opens the type-in, the rest is text, Enter.
  void typed(const Knob& k, std::string_view text) {
    d.click(at(k));
    (void)d.press(text.substr(0, 1));
    if (text.size() > 1) CHECK(d.type(text.substr(1)));
    (void)d.press("Return");
    d.step();
  }
};

}  // namespace

TEST_CASE("panel gestures (audit ux-1): a typed number has the unit the control shows; a decimal comma; no number for an unknown unit") {
  Times u;
  const Ui::Knob attack = u.knob("Attack"), release = u.knob("Release");
  REQUIRE(u.units(attack) < 0.01);  // (reads in ms)
  u.typed(attack, "20");
  CHECK(u.units(attack) == doctest::Approx(0.020));  // it was the end of its range, 1 s
  u.typed(attack, "1,5");
  CHECK(u.units(attack) == doctest::Approx(0.0015));  // it was 1
  const size_t h0 = u.history();
  u.typed(attack, "20 foo");
  CHECK(u.units(attack) == doctest::Approx(0.0015));
  CHECK(u.history() == h0);
  u.typed(attack, "0.25 s");
  CHECK(u.units(attack) == doctest::Approx(0.25));
  u.typed(release, "1.5 s");
  CHECK(u.units(release) == doctest::Approx(1.5));
  u.typed(release, "2");  // (it reads "1.50 s")
  CHECK(u.units(release) == doctest::Approx(2.0));
  u.typed(release, "300 ms");
  CHECK(u.units(release) == doctest::Approx(0.3));
}

TEST_CASE("typed values (audit ux-1): both readers take a bare time or frequency in the unit shown, in the other one if only that is in range") {
  dsp::Curve c = dsp::curvePreset(dsp::CurvePreset::Linear, 0.0, 10.0);
  c.unit = dsp::CurveUnit::Seconds;
  CHECK(parseCurveUnits(c, "250", 0.02) == 0.25);
  CHECK(parseCurveUnits(c, "2", 1.0) == 2.0);
  CHECK(parseCurveUnits(c, "2 MS", 1.0) == 0.002);
  CHECK_FALSE(parseCurveUnits(c, "2 Hz", 1.0).has_value());
  c.unit = dsp::CurveUnit::Hz;
  c.min = 20.0, c.max = 20000.0;
  CHECK(parseCurveUnits(c, "2", 5000.0) == 2000.0);   // reads "5.00 kHz"
  CHECK(parseCurveUnits(c, "440", 5000.0) == 440.0);  // (440 kHz is no value of it)
  CHECK(parseCurveUnits(c, "50", 440.0) == 50.0);
  CHECK(parseCurveUnits(c, "5", 440.0) == 5000.0);
  CHECK(parseCurveUnits(c, "5 Hz", 440.0) == 5.0);  // (said: as said)
  CHECK(parseCurveUnits(c, "1,5k", 100.0) == 1500.0);
  c.unit = dsp::CurveUnit::Percent;
  CHECK(parseCurveUnits(c, "50%", 0.0) == 0.5);
  c.unit = dsp::CurveUnit::None;
  CHECK(parseCurveUnits(c, "7 st", 0.0, "st") == 7.0);
  CHECK_FALSE(parseCurveUnits(c, "7 st", 0.0).has_value());

  devices::ParamInfo p;
  p.unit = devices::DisplayUnit::Seconds;
  p.min = 0.001;
  p.max = 5.0;
  CHECK(devices::parseValue(p, "2", 1.2).value_or(-1.0) == doctest::Approx(2.0));  // it was 2 ms
  CHECK(devices::parseValue(p, "250", 1.2).value_or(-1.0) == doctest::Approx(0.25));  // (250 s is no value of it)
  CHECK(devices::parseValue(p, "250", 0.02).value_or(-1.0) == doctest::Approx(0.25));
  CHECK(devices::parseValue(p, "12,5 ms", 1.2).value_or(-1.0) == doctest::Approx(0.0125));
  CHECK_FALSE(devices::parseValue(p, "12 foo", 0.02).has_value());
}

TEST_CASE("panel gestures (audit ux-5): Shift pressed or let go in the middle of a knob's drag does not move the value") {
  Times u;
  const Ui::Knob k = u.knob("Attack");
  const Vec2 c = u.at(k);
  const size_t h0 = u.history();
  u.d.down(c);
  u.d.move({c.x, c.y - 60.0f});
  const double p1 = u.pos(k);
  u.d.move({c.x, c.y - 60.0f}, mod::kShift);  // the pointer rests
  CHECK(u.pos(k) == doctest::Approx(p1).epsilon(1e-9));  // it went back by nine tenths of the drag
  u.d.move({c.x, c.y - 70.0f}, mod::kShift);
  const double p2 = u.pos(k);
  CHECK(p2 - p1 == doctest::Approx(10.0 * 0.1 / 200.0).epsilon(1e-3));
  u.d.move({c.x, c.y - 70.0f});
  CHECK(u.pos(k) == doctest::Approx(p2).epsilon(1e-9));
  u.d.move({c.x, c.y - 80.0f});
  CHECK(u.pos(k) - p2 == doctest::Approx(10.0 / 200.0).epsilon(1e-3));
  u.d.up({c.x, c.y - 80.0f});
  CHECK(u.history() == h0 + 1);
}

TEST_CASE("panel gestures (audit ux-11): text a knob cannot read leaves its value, and the status line says so") {
  Times u;
  const Ui::Knob k = u.knob("Attack");
  const double p0 = u.pos(k);
  const size_t h0 = u.history();
  u.typed(k, "5x");
  CHECK(u.pos(k) == p0);
  CHECK(u.history() == h0);
  CHECK(u.ctx.status() == "'5x' is not a value");
}

TEST_CASE("panel gestures (audit ux-13): Ctrl+click on a knob types a value, a Ctrl+double-click resets nothing") {
  Times u;
  const Ui::Knob k = u.knob("Attack");
  u.typed(k, "20");
  REQUIRE(u.units(k) == doctest::Approx(0.020));
  const size_t h0 = u.history();
  const Vec2 c = u.at(k);
  u.d.click(c, mod::kCtrl);
  CHECK(u.d.type("50"));
  (void)u.d.press("Return");
  u.d.step();
  CHECK(u.units(k) == doctest::Approx(0.050));
  CHECK(u.history() == h0 + 1);
  u.d.doubleClick(c, mod::kCtrl);
  CHECK(u.d.type("70"));
  (void)u.d.press("Return");
  u.d.step();
  CHECK(u.units(k) == doctest::Approx(0.070));
  CHECK(u.history() == h0 + 2);
}
