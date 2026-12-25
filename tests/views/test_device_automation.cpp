// T4.18 device automation in the views, through the real shell: the lane chooser's device sections (device params,
// rack macros and selector, chain volume / pan, wire amounts), a device param's lane drawn in its knob's scale and named
// "<device>: <param>", the first click on its line creating the lane (with the param's name) and a breakpoint in one
// undo step, a knob's "Show Automation" opening its lane in the arrangement, automated knobs showing the envelope at
// the playhead with an LED (grey and their own value once overridden by hand; the 30 Hz timer only while playing),
// lanes surviving a device move in the Device view and leaving with a deleted device (one undo step each), and the
// golden `device-automation`.

#include <doctest/doctest.h>

#include <algorithm>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "../support/blocks.h"
#include "pq/document/main_path.h"
#include "pq/views/devices/device_model.h"
#include "pq/core/automation_curve.h"
#include "pq/document/automation_curve.h"
#include "pq/document/devices.h"
#include "pq/document/edit_clips.h"
#include "pq/document/edit_devices.h"
#include "pq/document/edit_meta.h"
#include "pq/document/edit_tracks.h"
#include "pq/ui/controls.h"
#include "pq/ui/image.h"
#include "pq/ui/offscreen.h"
#include "pq/ui/overlay.h"
#include "pq/ui/test_driver.h"
#include "pq/views/arrangement/arrangement.h"
#include "pq/views/arrangement/automation.h"
#include "pq/views/device_chain/device_chain.h"
#include "pq/views/panel/block_frame.h"
#include "pq/views/devices/knob_curve_menu.h"
#include "pq/views/fake_transport.h"
#include "pq/views/shell/shell.h"
#include "pq/views/view_scenes.h"
#include "../support/knob_positions.h"
#include "../ui/golden_check.h"
#include "views_test_util.h"

using namespace pq;
using namespace pq::ui;
using namespace pq::views;

namespace {

constexpr Ticks kBar = kTicksPerWhole;
constexpr const char* kArr = "main/body/top/track-area/arrangement";

const doc::DeviceLibrary& library() {
  static std::unique_ptr<doc::DeviceLibrary> lib = [] {
    auto r = doc::loadDeviceLibrary(std::string(PQ_TEST_DATA_DIR) + "/../stdlib");
    REQUIRE_MESSAGE(r.ok(), (r.ok() ? std::string() : r.error().message));
    return std::move(*r);
  }();
  return *lib;
}

Vec2 mid(const IRect& r) { return {static_cast<float>(r.x) + static_cast<float>(r.w) / 2.0f, static_cast<float>(r.y) + static_cast<float>(r.h) / 2.0f}; }

// GU.11 (one hierarchy): Keys: its instrument group -> a Utility module -> an Envelope (a native engine: a leaf, its
// frame a face panel); a free LFO module wired into the Envelope's attack. Bass: its instrument group. The arrangement
// above, the Device view below (Keys). (Was BasicSynth -> LFO -> Auto Filter, the filter's frequency automated: the
// Envelope's attack is a knob of the same exponential, octave-default law.)
struct Ui {
  FakeTransport port;
  ViewContext ctx{port};
  TestDriver d{1600, 900};
  std::unique_ptr<Shell> shell;
  ArrangementView* arr = nullptr;
  doc::TrackId keys, bass;
  doc::DeviceId inst, lfo, filter, util, rack;
  doc::WireId wire;

  Ui() {
    ctx.setDeviceLibrary(&library());
    doc::DocumentStore& st = ctx.store();
    keys = run(doc::ops::createTrack(*st.current(), st.ids(), doc::TrackKind::Midi, {}, "Keys")).tracks[0];
    bass = run(doc::ops::createTrack(*st.current(), st.ids(), doc::TrackKind::Midi, {}, "Bass")).tracks[0];
    inst = doc::mainPath(*st.current(), track(keys)).blocks.at(0)->id;
    lfo = test_blocks::addModule(st, keys, "lfo", doc::ops::kOffPath);
    util = test_blocks::addModule(st, keys, "utility");
    // (after the Utility: appended to a path that holds only the instrument group, a native engine goes into it)
    filter = run(doc::ops::addMetaDevice(*st.current(), st.ids(), keys, "envelope")).devices[0];
    wire = run(doc::ops::connectDepthWire(*st.current(), st.ids(), lfo, "y", filter, "attack", 0.3)).wires[0];
    ctx.setShelved(kNothingShelved);  // SV.1: the shared code is reached through the Device view
    auto s = Shell::create(d.tree(), ctx);
    REQUIRE_MESSAGE(s.ok(), (s.ok() ? "" : s.error().message));
    shell = std::move(*s);
    arr = dynamic_cast<ArrangementView*>(d.find(kArr));
    REQUIRE(arr != nullptr);
    dynamic_cast<Splitter&>(*d.find("main/body")).setPosition(330.0f);
    GridSpec g;
    g.mode = GridMode::Fixed;
    g.fixedExp = 2;
    ctx.setGrid(g);
    ctx.setSelectedTrack(keys);
    ctx.setDetailVisible(true);
    ctx.setDetailMode(DetailMode::Device);
    d.tree().layoutNow();
    arr->setTimeView(0.0, 120.0 / static_cast<double>(kBar));
    d.tree().layoutNow();
    d.step();
  }
  ~Ui() { d.tree().setRoot(std::make_unique<Widget>()); }

  doc::ops::Edit run(const doc::ops::EditResult& e) {
    REQUIRE_MESSAGE(e.ok(), (e.ok() ? std::string() : e.error().message));
    REQUIRE(ctx.store().dispatch(e->command).ok());
    return *e;
  }
  const doc::Track& track(doc::TrackId id) const { return *doc::findTrackPtr(*ctx.doc(), id); }
  DeviceChainView& view() const {
    DeviceChainView* v = findDeviceChain(*shell);
    REQUIRE(v != nullptr);
    return *v;
  }
  ArrangementAutomation& au() const { return arr->automation(); }
  size_t history() const { return ctx.store().history().cursor(); }
  const doc::AutomationLane* lane(const doc::ParamRef& r) const { return findAutomationLane(*ctx.doc(), r).lane; }
  // GU.13: the filter's param as its patch declares it, on the block's own knob curve; the value its control shows (in
  // units: the position its panel shows through that curve — an automated control: the envelope at the playhead).
  devices::ParamInfo info(std::string_view param) const {
    const doc::Device& dv = *doc::findDevice(*ctx.doc(), filter).device;
    const devices::DeviceSignature sig = devices::signatureOf(*library().patchOf(dv));
    const devices::ParamInfo* p = sig.findParam(param);
    REQUIRE(p != nullptr);
    devices::ParamInfo out = *p;
    out.curve = devices::storedCurve(*p, dv);
    return out;
  }
  double shown(std::string_view param) const {
    panel::BlockFrame* f = view().panelOf(filter);
    REQUIRE(f != nullptr);
    return devices::fromPosition(info(param), f->target().position(doc::controlBinding(filter, std::string(param))));
  }
  // GU.1: the knob position of a device param's value in units (lanes and params store positions).
  double pos(doc::DeviceId dev, std::string_view param, double v) const {
    return knob_positions::positionOf(*ctx.doc(), dev, param, v, library());
  }
  // A lane on Keys with points ({bars, value}); a device param's values in units (stored as knob positions).
  void addLane(doc::ParamRef r, std::string name, std::vector<std::pair<double, float>> pts) {
    auto l = std::make_shared<doc::AutomationLane>();
    l->id = ctx.store().ids().lane();
    l->param = r;
    l->paramName = std::move(name);
    for (const auto& [bars, v] : pts)
      l->points.push_back({static_cast<Ticks>(bars * static_cast<double>(kBar)), v, 0.0f, ctx.store().ids().breakpoint()});
    knob_positions::lanePositions(*ctx.doc(), r, l->paramName, l->points, library());
    REQUIRE(ctx.store().dispatch(doc::AddAutomationLane{keys, l}).ok());
  }
  AutomationBand band(const doc::ParamRef& r) {
    d.tree().layoutNow();
    const auto b = au().band(keys, r, false);
    REQUIRE(b.has_value());
    return *b;
  }
  Menu* lastMenu() {
    for (size_t i = shell->overlay().childCount(); i-- > 0;)
      if (auto* m = dynamic_cast<Menu*>(&shell->overlay().child(i))) return m;
    return nullptr;
  }
};

}  // namespace

TEST_CASE("device automation (views): the first click on a device param's line makes its lane and a point (one undo step)") {
  Ui u;
  const doc::ParamRef freq = doc::ParamRef::device(u.filter, "attack");
  u.au().showParam(u.keys, freq);
  const AutomationBand b = u.band(freq);
  CHECK(b.lane == nullptr);
  const size_t h0 = u.history();
  // The dashed line at the knob's value (the attack's default; GU.1: lanes are positions), at bar 2.
  REQUIRE(u.view().panelOf(u.filter) != nullptr);
  const double p1k = u.pos(u.filter, "attack", u.shown("attack"));
  u.d.click({u.arr->xOfTick(2.0 * kBar), u.au().yOfValue(b, p1k)});
  REQUIRE(u.history() == h0 + 1);
  const doc::AutomationLane* l = u.lane(freq);
  REQUIRE(l != nullptr);
  CHECK(l->paramName == "attack");
  REQUIRE(l->points.size() == 1);
  CHECK(l->points[0].tick == 2 * kBar);
  CHECK(l->points[0].value == doctest::Approx(p1k).epsilon(0.02));
  CHECK(doc::laneHome(*u.ctx.doc(), freq)->id == u.keys);
  // A drag moves it in the knob's (exponential) scale, as one more step; the readout is the knob's text.
  const AutomationBand b2 = u.band(freq);
  const Vec2 at = *u.au().pointPos(b2, l->points[0].id);
  u.d.move(at);
  u.d.down(at);
  u.d.move({at.x, at.y - 5.0f});
  u.d.move({at.x, at.y - 10.0f});
  MESSAGE("readout: " << u.au().readout());
  CHECK(u.au().readout().find("s") != std::string::npos);
  u.d.up({at.x, at.y - 10.0f});
  CHECK(u.history() == h0 + 2);
  CHECK(u.lane(freq)->points[0].value > p1k);
  REQUIRE(u.ctx.undo());
  REQUIRE(u.ctx.undo());
  CHECK(u.lane(freq) == nullptr);
}

TEST_CASE("device automation (views): a knob's Show Automation opens its lane; automated knobs show the envelope and an LED") {
  Ui u;
  REQUIRE(u.view().panelOf(u.filter) != nullptr);
  u.view().revealDevice(u.filter);
  u.d.tree().layoutNow();
  const std::optional<IRect> knob = u.view().controlRect(u.filter, "attack");  // the face's control (its panel's)
  REQUIRE(knob.has_value());
  u.d.click(mid(*knob), mod::kNone, PointerButton::Right);
  Menu* m = u.lastMenu();
  REQUIRE(m != nullptr);
  int32_t show = -1;
  for (size_t i = 0; i < m->items().size(); ++i)
    if (m->items()[i].label == "Show Automation") show = static_cast<int32_t>(i);
  REQUIRE(show >= 0);
  const size_t h0 = u.history();
  m->choose(show);
  u.d.step();
  const std::vector<doc::ParamRef> shown = u.au().shownLanes(u.keys);
  CHECK(std::find(shown.begin(), shown.end(), doc::ParamRef::device(u.filter, "attack")) != shown.end());
  CHECK(u.history() == h0);  // showing a lane is view state
  // A right-click on the title bar (no knob) has no Show Automation.
  u.d.press("Escape");
  u.d.step();

  // Automated: the knob shows the envelope at the playhead and carries the LED; it moves with the playhead.
  u.addLane(doc::ParamRef::device(u.filter, "attack"), "attack", {{0.0, 0.01f}, {2.0, 2.0f}});
  CHECK(u.shown("attack") == doctest::Approx(0.01).epsilon(1e-4));
  u.port.setPlayheadTick(kBar);
  u.view().applyAutomation();
  // GU.1: halfway in knob position (the lane stores positions), not halfway in seconds.
  const devices::ParamInfo attack = u.info("attack");
  const double halfway = devices::fromPosition(attack, 0.5 * (u.pos(u.filter, "attack", 0.01) + u.pos(u.filter, "attack", 2.0)));
  CHECK(halfway < 0.5 * (0.01 + 2.0));
  CHECK(u.shown("attack") == doctest::Approx(halfway).epsilon(1e-4));
  const auto marks = u.view().automationMarks(u.filter);
  REQUIRE(marks.size() == 1);
  CHECK(marks[0].first == "attack");
  CHECK_FALSE(marks[0].second);  // red: automated, not overridden
  CHECK_FALSE(u.view().automationPolling());  // stopped: no timer
  u.ctx.togglePlay();
  CHECK(u.view().automationPolling());
  u.ctx.togglePlay();
  u.port.setPlayheadTick(kBar);  // playing started from the start marker: back to bar 2
  u.view().applyAutomation();
  CHECK_FALSE(u.view().automationPolling());
  // A hand edit overrides it (Live): the knob keeps its own value; Re-enable brings the envelope back.
  REQUIRE(u.ctx.store().dispatch(doc::SetDeviceParam{u.filter, "attack", u.pos(u.filter, "attack", 0.3)}).ok());
  CHECK(u.ctx.automationOverridden(doc::ParamRef::device(u.filter, "attack")));
  CHECK(u.shown("attack") == doctest::Approx(0.3).epsilon(1e-6));
  CHECK(u.view().automationMarks(u.filter).at(0).second);  // its LED grey
  u.ctx.reenableAutomation();
  CHECK_FALSE(u.view().automationMarks(u.filter).at(0).second);
  CHECK(u.shown("attack") == doctest::Approx(halfway).epsilon(1e-4));
}

TEST_CASE("device automation (views): moving the device to another track takes its lane along; deleting it removes the lane") {
  Ui u;
  const doc::ParamRef freq = doc::ParamRef::device(u.filter, "attack");
  u.addLane(freq, "attack", {{0.0, 0.01f}, {2.0, 2.0f}});
  u.au().showLanes(u.keys, true);
  CHECK(findAutomationLane(*u.ctx.doc(), freq).owner == u.keys);
  const size_t h0 = u.history();
  u.run(doc::ops::moveDevice(*u.ctx.doc(), u.filter, u.bass, doc::kAppend));
  CHECK(u.history() == h0 + 1);
  CHECK(findAutomationLane(*u.ctx.doc(), freq).owner == u.bass);
  u.au().showLanes(u.bass, true);
  CHECK(u.au().shownLanes(u.bass).size() >= 1);
  REQUIRE(u.ctx.undo());
  u.ctx.setSelectedTrack(u.keys);
  u.d.tree().layoutNow();
  const doc::DeviceId one[1] = {u.filter};
  u.view().select(one);
  REQUIRE(u.view().deleteSelected());
  CHECK(u.history() == h0 + 1);
  CHECK(u.lane(freq) == nullptr);
  CHECK_FALSE(paramValid(*u.ctx.doc(), freq));
  REQUIRE(u.ctx.undo());
  CHECK(u.lane(freq) != nullptr);
}

TEST_CASE("render: device-automation matches the golden image") {
  uint32_t w = 0, h = 0;
  viewSceneDefaultSize("device-automation", w, h);
  GpuOptions o;
  o.validation = true;
  auto img = renderViewScene("device-automation", {}, w, h, {}, o, &library());
  REQUIRE_MESSAGE(img.ok(), (img.ok() ? "" : img.error().message));
  const std::string path = std::string(PQ_TEST_DATA_DIR) + "/views/golden/device-automation.png";
  auto ref = readPng(path);
  if (!ref) (void)writePng("device-automation.actual.png", *img);
  REQUIRE_MESSAGE(ref.ok(), (ref.ok() ? "" : ref.error().message));
  ImageDiff diff;
  CHECK(pq::ui::test::matchesGolden("device-automation", *img, *ref, true, &diff));
  MESSAGE("device-automation: " << pq::ui::test::describe(diff));
}

// ---- TX.knob-curves: the Knob Curve submenu on a knob, the knob re-mapped, one undo step; meta faces; the golden ----

TEST_CASE("knob curves (views): a knob's Knob Curve submenu switches its curve, the knob re-maps, the value stays, one undo") {
  Ui u;
  REQUIRE(u.view().panelOf(u.filter) != nullptr);
  u.view().revealDevice(u.filter);
  u.d.tree().layoutNow();
  const std::optional<IRect> knob = u.view().controlRect(u.filter, "attack");  // the Envelope face's attack control
  REQUIRE(knob.has_value());
  const devices::ParamInfo info = u.info("attack");
  const double value = u.shown("attack");
  const double octavePos = devices::toPosition(info, value);
  u.d.click(mid(*knob), mod::kNone, PointerButton::Right);
  Menu* m = u.lastMenu();
  REQUIRE(m != nullptr);
  const MenuItem* curves = nullptr;
  for (const MenuItem& it : m->items())
    if (it.label == "Knob Curve") curves = &it;
  REQUIRE(curves != nullptr);
  std::vector<std::string> labels;
  std::function<void()> chooseLinear;
  for (const MenuItem& it : curves->submenu) {
    labels.push_back(it.label + (it.checked ? " *" : ""));
    if (it.label == "Linear") chooseLinear = it.onChoose;
  }
  CHECK(labels == std::vector<std::string>{"Octave (default) *", "Exponential", "Logarithmic", "Linear"});
  REQUIRE(chooseLinear);
  const size_t h0 = u.history();
  u.d.press("Escape");
  chooseLinear();
  u.d.step();
  CHECK(u.history() == h0 + 1);
  // GU.1: the knob stays where it is; the value follows the new curve.
  const devices::ParamInfo linear = u.info("attack");
  const double lo = devices::fromPosition(linear, 0.0), hi = devices::fromPosition(linear, 1.0);
  CHECK(u.shown("attack") == doctest::Approx(lo + octavePos * (hi - lo)).epsilon(1e-6));
  CHECK(u.shown("attack") != doctest::Approx(value));
  REQUIRE(u.ctx.undo());
  u.d.step();
  CHECK(u.shown("attack") == doctest::Approx(value));
  // A rack's macro has none (no rack here: no menu).
  CHECK_FALSE(knobCurveMenu(u.ctx, u.rack, "macro0").has_value());
  // A meta module's continuous param has one (the Envelope's attack: exp0, listed as Octave, by default; GU.4: it was
  // the Phase accumulator's frequency bar). The VCA (a module now) has no knob of its own law any more: its value
  // block's knob takes the curve menu like any control (its curve is edited in its panel's curve editor too).
  const doc::DeviceId env = u.run(doc::ops::addMetaDevice(*u.ctx.doc(), u.ctx.store().ids(), u.bass, "envelope", 0)).devices[0];
  const std::optional<MenuItem> envMenu = knobCurveMenu(u.ctx, env, "attack");
  REQUIRE(envMenu.has_value());
  CHECK(envMenu->submenu.front().label == "Octave (default)");
  CHECK(knobCurveMenu(u.ctx, env, "sustain").has_value());  // linear by default
  const doc::DeviceId valueBlock =
      u.run(doc::ops::addDevice(*u.ctx.doc(), u.ctx.store().ids(), u.bass, std::string(doc::kValueDevice), doc::DeviceKind::AudioEffect,
                                doc::ops::kOffPath))
          .devices[0];
  CHECK(knobCurveMenu(u.ctx, valueBlock, std::string(doc::kValueParam)).has_value());
  // AQ.4: a plugin's knob and a note device's have none (the command refuses a curve there; the menu offered one, and the
  // project it was saved in did not open again).
  doc::PluginRef ref;
  ref.format = "vst3";
  ref.uid = "0123456789ABCDEF0123456789ABCDEF";
  ref.name = "Gain";
  ref.path = "C:/VST3/Gain.vst3";
  ref.mainIn = ref.mainOut = 2;
  doc::PluginParamRef gain;
  gain.id = 1;
  gain.name = "Gain";
  ref.params.push_back(gain);
  const doc::DeviceId plugin = u.run(doc::ops::addPluginDevice(*u.ctx.doc(), u.ctx.store().ids(), u.bass, ref, false)).devices.at(0);
  CHECK_FALSE(knobCurveMenu(u.ctx, plugin, "p1").has_value());
  const doc::DeviceId arp =
      u.run(doc::ops::addDevice(*u.ctx.doc(), u.ctx.store().ids(), u.bass, "note:arpeggiator", doc::DeviceKind::AudioEffect)).devices.at(0);
  CHECK_FALSE(knobCurveMenu(u.ctx, arp, "rate").has_value());
}

TEST_CASE("render: device-knob-curves matches the golden image") {
  uint32_t w = 0, h = 0;
  viewSceneDefaultSize("device-knob-curves", w, h);
  GpuOptions o;
  o.validation = true;
  auto img = renderViewScene("device-knob-curves", {}, w, h, {}, o, &library());
  REQUIRE_MESSAGE(img.ok(), (img.ok() ? "" : img.error().message));
  const std::string path = std::string(PQ_TEST_DATA_DIR) + "/views/golden/device-knob-curves.png";
  auto ref = readPng(path);
  if (!ref) (void)writePng("device-knob-curves.actual.png", *img);
  REQUIRE_MESSAGE(ref.ok(), (ref.ok() ? "" : ref.error().message));
  ImageDiff diff;
  CHECK(pq::ui::test::matchesGolden("device-knob-curves", *img, *ref, true, &diff));
  MESSAGE("device-knob-curves: " << pq::ui::test::describe(diff));
}

// AR.1 (docs/plans/TU.md "AR.1"): while recording with Automation Arm on, a knob drag is a touch — its values at the
// record tick, the lane overridden while held and playing again on release; the touches committed as the link does
// (doc::ops::commitRecording) write the lane. Esc drops the touch; Automation Arm off (its control-bar button) or not
// recording: an ordinary hand-made change.
TEST_CASE("AR.1 automation recording (views): a knob drag while recording is a touch written into its lane at the "
          "record ticks; release resumes the lane; Esc, Automation Arm off and not recording write nothing") {
  Ui u;
  const doc::ParamRef sustain = doc::ParamRef::device(u.filter, "sustain");  // (a plain control: the attack has a wire)
  u.addLane(sustain, "sustain", {{0.0, 0.1f}, {4.0, 0.9f}});
  u.view().revealDevice(u.filter);
  u.d.tree().layoutNow();
  u.d.step();
  const std::optional<IRect> knob = u.view().controlRect(u.filter, "sustain");
  REQUIRE(knob.has_value());
  const Vec2 c = mid(*knob);
  // A drag of the knob: down at c, moves to the given offsets with the record playhead at the given ticks, then up.
  auto drag = [&](std::vector<std::pair<float, Ticks>> steps, Ticks releaseAt) {
    u.d.tree().layoutNow();
    const std::optional<IRect> k = u.view().controlRect(u.filter, "sustain");  // (the lanes shown may move the view)
    REQUIRE(k.has_value());
    const Vec2 c = mid(*k);
    u.d.move(c);
    u.d.down(c);
    for (const auto& [dy, tick] : steps) {
      u.port.setPlayheadTick(tick);
      u.d.move({c.x, c.y - dy});
    }
    u.port.setPlayheadTick(releaseAt);
    u.d.up({c.x, c.y - steps.back().first});
    u.d.step();
  };
  REQUIRE(u.ctx.doc()->record.automationArm);  // on by default

  // Not recording: an ordinary hand-made change (it overrides the lane), nothing recorded.
  drag({{8.0f, kBar}}, kBar);
  CHECK_FALSE(u.ctx.recordingAutomation());
  CHECK(u.ctx.automationOverridden(sustain));
  u.ctx.reenableAutomation();
  REQUIRE(u.ctx.undo());

  // Recording: the drag's values at the record ticks; held: overridden; released: the lane plays again.
  u.ctx.record();
  REQUIRE(u.port.playhead().recording);
  u.d.move(c);
  u.d.down(c);
  u.port.setPlayheadTick(kBar / 2);
  u.d.move({c.x, c.y - 10.0f});
  CHECK(u.ctx.recordingAutomation());
  CHECK(u.ctx.automationOverridden(sustain));  // the hand's value plays while held
  u.port.setPlayheadTick(kBar);
  u.d.move({c.x, c.y - 30.0f});
  u.port.setPlayheadTick(kBar + kBar / 2);
  u.d.up({c.x, c.y - 30.0f});
  u.d.step();
  CHECK_FALSE(u.ctx.automationOverridden(sustain));  // released: the lane plays again
  const double hand = currentParamValue(*u.ctx.doc(), sustain, &library());

  // Esc during a second drag drops that touch (the first stays).
  u.d.move(c);
  u.d.down(c);
  u.port.setPlayheadTick(2 * kBar);
  u.d.move({c.x, c.y + 20.0f});
  u.d.press("Escape");
  u.d.up({c.x, c.y + 20.0f});
  u.d.step();
  CHECK_FALSE(u.ctx.automationOverridden(sustain));

  std::vector<doc::ops::RecordedAutomation> rec = u.ctx.takeRecordedAutomation(3 * kBar);
  REQUIRE(rec.size() == 1);
  const doc::ops::RecordedAutomation& a = rec[0];
  CHECK(a.param == sustain);
  CHECK(a.paramName == "sustain");
  CHECK(a.tolerance > 0.0);
  REQUIRE(a.touches.size() == 1);
  const doc::ops::RecordedTouch& t = a.touches[0];
  CHECK_FALSE(t.latch);
  REQUIRE(t.samples.size() == 2);
  CHECK(t.samples[0].tick == kBar / 2);
  CHECK(t.samples[1].tick == kBar);
  CHECK(t.samples[1].value > t.samples[0].value);
  CHECK(t.samples[1].value == doctest::Approx(hand).epsilon(1e-6));
  CHECK(t.end == kBar + kBar / 2);

  // Committed as the link does at Stop: the lane holds the drag over [bar 1.5, bar 2.5), the old envelope around it.
  const std::vector<doc::Breakpoint> old = u.lane(sustain)->points;
  doc::ops::RecordingCommit commit;
  commit.automation = std::move(rec);
  u.run(doc::ops::commitRecording(*u.ctx.doc(), u.ctx.store().ids(), commit));
  const doc::AutomationLane* l = u.lane(sustain);
  REQUIRE(l != nullptr);
  CHECK(doc::automationValueAt(l->points, kBar / 4) == doctest::Approx(doc::automationValueAt(old, kBar / 4)));
  CHECK(doc::automationValueAt(l->points, kBar / 2) == doctest::Approx(t.samples[0].value));
  CHECK(doc::automationValueAt(l->points, kBar) == doctest::Approx(t.samples[1].value));
  CHECK(doc::automationValueBefore(l->points, kBar + kBar / 2) == doctest::Approx(t.samples[1].value));
  CHECK(doc::automationValueAt(l->points, 3 * kBar) == doctest::Approx(doc::automationValueAt(old, 3 * kBar)));

  // Automation Arm off (the control bar's button): the same drag is an ordinary change while recording.
  Widget* arm = u.d.find("main/control-bar/automation-arm");
  REQUIRE(arm != nullptr);
  u.d.click(mid(arm->rect()));
  CHECK_FALSE(u.ctx.doc()->record.automationArm);
  const size_t hArm = u.history();
  drag({{-25.0f, 3 * kBar}}, 3 * kBar);  // down (the first drag may have reached the top)
  CHECK(u.history() == hArm + 1);
  CHECK_FALSE(u.ctx.recordingAutomation());
  CHECK(u.ctx.automationOverridden(sustain));
  u.d.click(mid(arm->rect()));
  CHECK(u.ctx.doc()->record.automationArm);
}

// AQ.6: every step of a cable's depth drag and of a breakpoint drag (60 a second) ran the Device view's whole sync: the
// chain, its racks and instrument groups derived again and everything laid out (16 to 30 ms on a track of 2,000 devices).
TEST_CASE("device automation (AQ.6): a depth step and a moved point lay nothing out again; the ring and the knob follow") {
  Ui u;
  const doc::Binding attack = doc::controlBinding(u.filter, "attack");
  const auto width = [&] {
    panel::BlockFrame* f = u.view().panelOf(u.filter);
    REQUIRE(f != nullptr);
    const ui::ModulationRing* r = f->target().modulation(attack);
    return r != nullptr && r->active ? r->hi - r->lo : 0.0f;
  };
  const auto passes = [&] {
    u.d.tree().layoutNow();
    return u.d.tree().stats().layoutPasses;
  };
  u.d.step();  // (the panels laid out by the first frame take their rings at the next)
  const float before = width();
  CHECK(before > 0.2f);
  uint64_t n = passes();
  u.run(doc::ops::setWireAmount(*u.ctx.doc(), u.wire, 0.1));
  CHECK(width() == doctest::Approx(0.2f).epsilon(1e-4));
  CHECK(u.view().syncedFrom() == u.ctx.doc());
  CHECK(passes() == n);
  REQUIRE(u.ctx.store().undo());
  CHECK(width() == doctest::Approx(before).epsilon(1e-6));
  CHECK(passes() == n);
  // A lane (its LED), then its point.
  const doc::ParamRef ref = doc::ParamRef::device(u.filter, "attack");
  u.addLane(ref, "attack", {{0.0, 0.01f}, {2.0, 2.0f}});
  REQUIRE(u.view().automationMarks(u.filter).size() == 1);
  CHECK(u.shown("attack") == doctest::Approx(0.01).epsilon(1e-4));
  const doc::AutomationLane* l = u.lane(ref);
  REQUIRE(l != nullptr);
  doc::Breakpoint b = l->points.at(0);
  b.value = static_cast<float>(u.pos(u.filter, "attack", 0.5));
  REQUIRE(u.ctx.store().dispatch(doc::UpdateBreakpoints{u.keys, l->id, {b}}).ok());
  CHECK(u.view().syncedFrom() == u.ctx.doc());
  CHECK(u.shown("attack") == doctest::Approx(0.5).epsilon(1e-4));
  CHECK(u.view().automationMarks(u.filter).size() == 1);
  // Another track and back, nothing playing: the new panels show the envelope and the ring too (they came with the next
  // edit or poll: a panel has no place yet in the sync that makes it).
  u.ctx.setSelectedTrack(u.bass);
  u.d.advance(0.05);
  u.ctx.setSelectedTrack(u.keys);
  u.d.advance(0.05);
  CHECK(u.shown("attack") == doctest::Approx(0.5).epsilon(1e-4));
  CHECK(width() > 0.2f);
  // The lane gone: its mark too.
  REQUIRE(u.ctx.store().dispatch(doc::RemoveAutomationLane{u.keys, u.lane(ref)->id}).ok());
  CHECK(u.view().automationMarks(u.filter).empty());
}
