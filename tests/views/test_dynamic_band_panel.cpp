// VS.11 (band_gain.h, response_elements.cpp; pq/document/modules_eq.h "DYNAMIC BAND"): dynamic EQ bands on the EQ's panel, by real
// dispatch (the Shell's Device view hosts it):
//   switch     the strip's Dyn chip and the node's menu turn a band dynamic and back, one undo step each; its column shows
//              Threshold, Ratio, Attack, Release, the sidechain picker and the gain now; the Type menu to a type without a gain
//              takes them back
//   stages     one while it is dynamic: the box, the menu, Alt and the wheel say why there are no more
//   response   with a share off its tap (a ring written by hand): the band's curve is 1 + s (H - 1) and the total moves with it;
//              the full curve (drawnDb) and the node stay at Gain
//   visualizer the button that opens it on the EQ: there with a port only, on an EQ only, and only where there is room
//   golden     (2x) eq-dynamic: two dynamic bands among static ones, one at work
#include <doctest/doctest.h>

#include <chrono>
#include <cmath>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "../support/blocks.h"
#include "../support/item_strip.h"
#include "../ui/golden_check.h"
#include "pq/core/tap_ring.h"
#include "pq/document/devices.h"
#include "pq/document/edit_modules.h"
#include "pq/document/edit_tracks.h"
#include "pq/document/modules_eq.h"
#include "pq/document/item_strip.h"
#include "pq/document/panel.h"
#include "pq/dsp/band_dynamics.h"
#include "pq/dsp/print_store.h"
#include "pq/ui/image.h"
#include "pq/ui/overlay.h"
#include "pq/ui/test_driver.h"
#include "pq/views/device_chain/device_chain.h"
#include "pq/views/fake_transport.h"
#include "pq/views/panel/group_panel_face.h"
#include "pq/views/panel/response_display.h"
#include "pq/views/shell/shell.h"
#include "pq/views/view_context.h"
#include "pq/views/visualizer.h"
#include "pq/views/visualizer_port.h"
#include "views_test_util.h"

using namespace pq;
using namespace pq::ui;
using namespace pq::views;

namespace {

const doc::DeviceLibrary& devLib() {
  static std::unique_ptr<doc::DeviceLibrary> lib = [] {
    auto r = doc::loadDeviceLibrary(std::string(PQ_TEST_DATA_DIR) + "/../stdlib");
    REQUIRE_MESSAGE(r.ok(), (r.ok() ? std::string() : r.error().message));
    return std::move(*r);
  }();
  return *lib;
}
doc::ops::Edit run(doc::DocumentStore& st, const doc::ops::EditResult& e) {
  REQUIRE_MESSAGE(e.ok(), (e.ok() ? std::string() : e.error().message));
  REQUIRE(st.dispatch(e->command).ok());
  return *e;
}
void setUnits(doc::DocumentStore& st, doc::DeviceId block, double v) {
  const dsp::Curve& c = *doc::findDevice(*st.current(), block).device->curve(doc::kValueParam);
  REQUIRE(st.dispatch(doc::SetDeviceParam{block, std::string(doc::kValueParam), dsp::curvePosition(c, dsp::curveOutput(c, v), 0.5)}).ok());
}

struct NoPrints final : VisualizerPort {  // (a Visualizer that can be opened and has nothing in it)
  dsp::PrintStore store;
  void look(bool) override {}
  std::span<const VisualizerSource> sources() override { return {}; }
  dsp::PrintStore& prints() override { return store; }
  const dsp::SourceColumn* newest(uint32_t) override { return nullptr; }
};

struct EqUi {
  FakeTransport port;
  ViewContext ctx{port};
  TestDriver d{2600, 900};
  std::unique_ptr<Shell> shell;
  doc::TrackId track;
  doc::DeviceId eq;
  explicit EqUi(std::string_view module = "eq") {
    ctx.setDeviceLibrary(&devLib());
    track = run(st(), doc::ops::createTrack(*st().current(), st().ids(), doc::TrackKind::Audio, {}, "Audio")).tracks.at(0);
    eq = test_blocks::addModule(st(), track, module);
    if (doc::eqInfo(*st().current(), eq)) test_blocks::openStrip(st(), eq);  // EQ.7: every band's column
    ctx.setShelved(kNothingShelved);  // SV.1: the shared code is reached through the Device view
    auto s = Shell::create(d.tree(), ctx);
    REQUIRE_MESSAGE(s.ok(), (s.ok() ? "" : s.error().message));
    shell = std::move(*s);
    dynamic_cast<Splitter&>(*d.find("main/body")).setPosition(330.0f);
    ctx.setSelectedTrack(track);
    ctx.setDetailVisible(true);
    ctx.setDetailMode(DetailMode::Device);
    d.tree().layoutNow();
    REQUIRE(d.enableGpu().ok());
    d.step();
  }
  ~EqUi() { d.tree().setRoot(std::make_unique<Widget>()); }
  doc::DocumentStore& st() { return ctx.store(); }
  doc::EqInfo info() const { return *doc::eqInfo(*ctx.doc(), eq); }
  doc::BandInfo band(size_t i) const { return info().bands[0].at(i); }
  size_t history() const { return ctx.store().history().cursor(); }
  panel::PanelHost& host() {
    d.tree().layoutNow();
    const std::optional<doc::BandInfo> lone = doc::bandInfo(*ctx.doc(), eq);
    panel::PanelHost* h = findDeviceChain(*shell)->controlHost(lone ? lone->gain : info().output, doc::kValueParam);
    REQUIRE(h != nullptr);
    return *h;
  }
  // The element of `kind` whose slot 0 names `device` (invalid: the first of the kind); null: not on the panel.
  panel::Element* element(std::string_view kind, doc::DeviceId device = {}) {
    panel::GroupPanelFace& f = *host().panelFace();
    (void)f.sync();
    for (size_t i = 0; i < f.elementCount(); ++i)
      if (f.element(i).desc().kind == kind && (!device.valid() || (f.element(i).binding() != nullptr && f.element(i).binding()->device == device)))
        return &f.element(i);
    return nullptr;
  }
  Vec2 at(const panel::Element& e, Vec2 l) { return host().transform().map({e.rect().x0 + l.x, e.rect().y0 + l.y}); }
  Vec2 middle(const panel::Element& e) { return at(e, {e.desc().w * 0.5f, e.desc().h * 0.5f}); }
  Vec2 node(doc::DeviceId b) {
    d.step();
    panel::Element* r = element("response");
    REQUIRE(r != nullptr);
    const std::optional<Vec2> n = panel::test::nodeOf(*r, b);
    REQUIRE(n.has_value());
    return at(*r, *n);
  }
  Menu& menu() {
    for (size_t i = shell->overlay().childCount(); i-- > 0;)
      if (auto* m = dynamic_cast<Menu*>(&shell->overlay().child(i))) return *m;
    FAIL("no menu");
    std::abort();
  }
  void choose(std::string_view label) {
    Menu& m = menu();
    for (size_t i = 0; i < m.items().size(); ++i)
      if (m.items()[i].label == label) {
        m.choose(static_cast<int32_t>(i));
        d.step();
        return;
      }
    FAIL("no item " << label);
  }
};

float at(double hz, const panel::Element& e) { return static_cast<float>(panel::test::axisT(hz)) * e.desc().w; }

}  // namespace

TEST_CASE("VS.11 panel: the strip's chip and the node's menu make a band dynamic and back (one undo step each); its column has its controls") {
  EqUi u;
  const doc::DeviceId b = u.band(1).group;
  CHECK(u.element("bandgain") == nullptr);
  panel::Element* chip = u.element("banddynamic", b);
  REQUIRE(chip != nullptr);
  size_t h = u.history();
  u.d.click(u.middle(*chip));
  u.d.step();
  CHECK(u.history() == ++h);
  const doc::BandInfo on = u.band(1);
  CHECK(on.isDynamic);
  for (const doc::DeviceId v : {on.threshold, on.ratio, on.attack, on.release}) CHECK(u.element("number", v) != nullptr);
  CHECK(u.element("cablesource", on.sidechain) != nullptr);
  CHECK(u.element("bandgain", on.dynamics) != nullptr);
  // Its threshold is a number box like any: a drag up raises it, one step.
  panel::Element* t = u.element("number", on.threshold);
  const double was = doc::valueBlockUnits(*doc::findDevice(*u.ctx.doc(), on.threshold).device);
  const Vec2 m = u.middle(*t);
  u.d.drag(m, {m.x, m.y - 30.0f}, 5);
  u.d.step();
  CHECK(u.history() == ++h);
  CHECK(doc::valueBlockUnits(*doc::findDevice(*u.ctx.doc(), on.threshold).device) > was + 1.0);
  // The node's menu takes it back.
  u.d.click(u.node(b), mod::kNone, PointerButton::Right);
  u.d.step();
  u.choose("Dynamic");
  CHECK(u.history() == ++h);
  CHECK_FALSE(u.band(1).isDynamic);
  CHECK(u.element("bandgain") == nullptr);
  REQUIRE(u.ctx.undo());
  u.d.step();
  CHECK(u.band(1).isDynamic);
  // The strip's Type menu: a Notch has no gain, and none of this.
  panel::Element* type = u.element("bandtype", on.type);
  REQUIRE(type != nullptr);
  u.d.click(u.middle(*type));
  u.d.step();
  u.choose("Notch");
  CHECK_FALSE(u.band(1).isDynamic);
  CHECK(u.element("bandgain") == nullptr);
  CHECK(doc::findDevice(*u.ctx.doc(), u.eq).device->setting(doc::kStereoInputSetting) == nullptr);
}

TEST_CASE("VS.11 panel: a dynamic band has one stage: the box, the menu, Alt and the wheel say why there are no more") {
  EqUi u;
  const doc::DeviceId b = u.band(1).group, s = u.band(1).stages;
  const auto stages = [&] { return doc::valueBlockUnits(*doc::findDevice(*u.ctx.doc(), s).device); };
  // What the node's menu offers under Stages: what can be chosen, and what is only told.
  const auto offered = [&] {
    u.d.click(u.node(b), mod::kNone, PointerButton::Right);
    u.d.step();
    std::pair<size_t, size_t> n(0, 0);
    for (const MenuItem& m : u.menu().items()) {
      if (m.label != "Stages") continue;
      for (const MenuItem& i : m.submenu) ++(i.enabled ? n.first : n.second);
      CHECK((m.info == doc::kBandOneStage) == (n.second == 1));
    }
    u.d.press("Escape");
    u.d.step();
    return n;
  };
  run(u.st(), doc::ops::setBandType(*u.ctx.doc(), b, 5));  // (a Bell has no Stages)
  run(u.st(), doc::ops::setBandStages(*u.ctx.doc(), b, 4));
  u.d.step();
  CHECK(offered() == std::pair<size_t, size_t>(12, 0));
  CHECK(u.element("number", s) != nullptr);
  CHECK(u.element("bandstages", s) == nullptr);
  // The strip's chip: one step, and one undone brings the four back.
  size_t h = u.history();
  u.d.click(u.middle(*u.element("banddynamic", b)));
  u.d.step();
  CHECK(u.history() == ++h);
  CHECK(stages() == 1.0);
  REQUIRE(u.ctx.undo());
  u.d.step();
  CHECK(stages() == 4.0);
  CHECK(u.element("number", s) != nullptr);
  REQUIRE(u.ctx.redo());
  u.d.step();
  CHECK(stages() == 1.0);
  CHECK(offered() == std::pair<size_t, size_t>(1, 1));
  // Each way up: nothing is done, and why.
  CHECK(u.element("number", s) == nullptr);
  // (the one that is shown: a strip has a wide one for the types without a gain)
  const panel::GroupPanelFace& f = *u.host().panelFace();
  std::optional<size_t> box;
  for (size_t i = 0; i < f.elementCount(); ++i)
    if (f.element(i).desc().kind == "bandstages" && f.element(i).binding()->device == s && f.shown(i)) box = i;
  REQUIRE(box.has_value());
  std::string title, body;
  f.describe(static_cast<int32_t>(*box), title, body);
  CHECK(title == "Stages");
  CHECK(body.find(doc::kBandOneStage) == 0);
  const Vec2 at = u.middle(f.element(*box)), node = u.node(b);
  const std::pair<const char*, std::function<void()>> ways[] = {
      {"a click on the box", [&] { u.d.click(at); }},
      {"a drag on it", [&] { u.d.drag(at, {at.x, at.y - 40.0f}, 4); }},
      {"the wheel over it", [&] { u.d.wheel(at, 1.0f); }},
      {"Alt and the wheel over the node", [&] { u.d.wheel(node, 1.0f, 0.0f, mod::kAlt); }},
  };
  for (const auto& [name, way] : ways) {
    CAPTURE(name);
    u.ctx.setStatus("");
    way();
    u.d.step();
    CHECK(u.ctx.status() == doc::kBandOneStage);
    CHECK(stages() == 1.0);
    CHECK(u.history() == h);
  }
  // Down from one: nothing to say.
  u.ctx.setStatus("");
  u.d.wheel(node, -1.0f, 0.0f, mod::kAlt);
  u.d.step();
  CHECK(u.ctx.status().empty());
  CHECK(u.history() == h);
  // Static again it goes up as before.
  u.d.click(u.middle(*u.element("banddynamic", b)));
  u.d.step();
  u.d.wheel(u.node(b), 1.0f, 0.0f, mod::kAlt);
  u.d.step();
  CHECK(stages() == 2.0);
  CHECK(u.history() == h + 2);
}

TEST_CASE("VS.11 response: what a band does now is read off its tap: 1 + s (H - 1), in the total too; the full curve and the node stay") {
  EqUi u;
  const doc::BandInfo b = u.band(2);  // 2.5 kHz
  setUnits(u.st(), b.gain, -12.0);
  setUnits(u.st(), u.band(0).gain, 4.0);  // (a static low band)
  auto ring = std::make_shared<TapRing>(4, 32768, 4096);
  run(u.st(), doc::ops::setBandDynamic(*u.ctx.doc(), u.st().ids(), b.group, true));
  const doc::DeviceId share = u.band(2).dynamics;
  u.ctx.setAnalysisSource([](doc::DeviceId) -> std::shared_ptr<TapRing> { return nullptr; }, 48000.0);
  u.ctx.setSignalTapSource([ring, share](doc::DeviceId d, std::string_view path) -> std::shared_ptr<TapRing> {
    return d == share && path == doc::tapPath(doc::ElementTap::Signal, doc::kBandShareOutput) ? ring : nullptr;
  });
  const double hz = doc::valueBlockUnits(*doc::findDevice(*u.ctx.doc(), b.frequency).device);
  auto play = [&](float s) {
    const std::vector<float> beat(480, 0.0f), x(480, s);
    const float* ch[4] = {beat.data(), beat.data(), x.data(), x.data()};
    for (int i = 0; i < 40; ++i) {
      ring->write(ch, 4, 480);
      std::this_thread::sleep_for(std::chrono::milliseconds(2));
      u.host().wakeVoices();
      u.d.advance(0.02);
    }
    return u.element("response");
  };
  panel::Element* e = play(0.0f);
  REQUIRE(e != nullptr);
  const float x = at(hz, *e), low = at(60.0, *e);
  const float full = *panel::test::drawnDb(*e, x);
  CHECK(full == doctest::Approx(-12.0f).epsilon(0.03));
  CHECK(std::fabs(*panel::test::nowDb(*e, x)) < 0.2f);  // (it does nothing; the static band's skirt)
  const Vec2 node = u.node(b.group);
  for (const float s : {0.3f, 0.8f, 1.0f}) {
    CAPTURE(s);
    e = play(s);
    CHECK(*panel::test::nowDb(*e, x) == doctest::Approx(dsp::bandDynamicsGainDb(s, -12.0)).epsilon(0.03));
    CHECK(*panel::test::nowDb(*e, low) == doctest::Approx(*panel::test::drawnDb(*e, low)).epsilon(0.02));  // (the static band)
    CHECK(*panel::test::drawnDb(*e, x) == full);
    CHECK(u.node(b.group).y == node.y);
  }
  // Static again: one curve.
  run(u.st(), doc::ops::setBandDynamic(*u.ctx.doc(), u.st().ids(), b.group, false));
  u.d.advance(0.1);
  CHECK(std::isnan(*panel::test::nowDb(*u.element("response"), x)));
  CHECK(panel::test::drawsSeries(*u.element("response")));
}

TEST_CASE("VS.11 panel: the button that opens the Visualizer on an EQ: with a port only, not on a band's own panel") {
  NoPrints prints;
  {
    EqUi u;
    panel::Element* e = u.element("response");
    REQUIRE(e != nullptr);
    const Vec2 open = panel::test::chip(*e, panel::test::ResponseChip::Open);
    u.d.click(u.at(*e, open));  // (no port: no button; a press on the plot)
    u.d.step();
    CHECK_FALSE(visualizerOpen(u.shell->overlay()));
    u.ctx.setVisualizerPort(&prints);
    u.d.step();
    const size_t h = u.history();
    u.d.click(u.at(*u.element("response"), open));
    u.d.step();
    CHECK(visualizerOpen(u.shell->overlay()));
    CHECK(u.history() == h);
    u.ctx.setVisualizerPort(nullptr);
  }
  EqUi lone("eq_band");
  lone.ctx.setVisualizerPort(&prints);
  lone.d.step();
  panel::Element* e = lone.element("response");
  REQUIRE(e != nullptr);
  lone.d.click(lone.at(*e, panel::test::chip(*e, panel::test::ResponseChip::Open)));
  lone.d.step();
  CHECK_FALSE(visualizerOpen(lone.shell->overlay()));
  lone.ctx.setVisualizerPort(nullptr);
}

namespace {
// The panel of `module` alone at 2x: `prepare` edits it, `share` is what band `band` applies.
void renderPanel(const std::string& name, std::string_view module, const std::function<void(ViewContext&, doc::DeviceId)>& prepare,
                 const std::function<float(doc::DeviceId band)>& share) {
  FakeTransport port;
  ViewContext ctx{port};
  ctx.setDeviceLibrary(&devLib());
  doc::DocumentStore& st = ctx.store();
  const doc::TrackId track = run(st, doc::ops::createTrack(*st.current(), st.ids(), doc::TrackKind::Audio, {}, "Audio")).tracks.at(0);
  const doc::DeviceId group = test_blocks::addModule(st, track, module);
  prepare(ctx, group);
  NoPrints prints;
  ctx.setVisualizerPort(&prints);
  const doc::Panel& p = *doc::findDevice(*ctx.doc(), group).device->panel;
  CHECK(doc::bindingsProblem(doc::findTrackPtr(*ctx.doc(), track)->devices, group, p) == "");
  TestDriver d(static_cast<uint32_t>(doc::shownWidth(p) * 2.0f), static_cast<uint32_t>(p.height * 2.0f), 2.0f);
  panel::PanelHost* host = nullptr;
  host = &d.setRoot<panel::PanelHost>("panel", std::make_unique<panel::GroupPanelFace>(panel::docPanelSource(ctx, group, false),
                                                                                         panel::makeDocPanelTarget(ctx, group, [&host]() -> Widget* { return host; })));
  d.tree().layoutNow();
  REQUIRE(d.enableGpu().ok());
  d.step();
  panel::GroupPanelFace& f = *host->panelFace();
  (void)f.sync();
  std::vector<doc::BandInfo> bands;
  if (const std::optional<doc::EqInfo> e = doc::eqInfo(*ctx.doc(), group)) bands = e->bands[0];
  else bands = {*doc::bandInfo(*ctx.doc(), group)};
  for (const doc::BandInfo& b : bands)
    for (size_t i = 0; b.isDynamic && i < f.elementCount(); ++i) {
      if (f.element(i).desc().kind == "response") CHECK(panel::test::showShare(f.element(i), b.group, share(b.group)));
      if (f.element(i).desc().kind == "bandgain" && f.element(i).binding()->device == b.dynamics)
        CHECK(panel::test::showBandShare(f.element(i), share(b.group)));
    }
  host->notifyChanged();
  d.advance(0.1);
  auto img = d.render();
  REQUIRE_MESSAGE(img.ok(), (img.ok() ? "" : img.error().message));
  if (auto ref = readPng(std::string(PQ_TEST_DATA_DIR) + "/views/golden/" + name + ".png")) {
    ImageDiff diff;
    CHECK(pq::ui::test::matchesGolden(name, *img, *ref, true, &diff));
    MESSAGE(name << ": " << pq::ui::test::describe(diff));
  } else {
    (void)writePng(name + ".actual.png", *img);
    FAIL_CHECK("no golden " << name << ": wrote " << name << ".actual.png");
  }
  d.tree().setRoot(std::make_unique<Widget>());
}
}  // namespace

TEST_CASE("render: eq-dynamic, eq-band-dynamic (VS.11, 2x)") {
  doc::DeviceId working;
  renderPanel("eq-dynamic", "eq", [&](ViewContext& ctx, doc::DeviceId eq) {
    doc::DocumentStore& st = ctx.store();
    const std::vector<doc::BandInfo> b = doc::eqInfo(*ctx.doc(), eq)->bands[0];
    const double gains[4] = {5.0, -9.0, 7.0, -3.0};
    for (size_t i = 0; i < 4; ++i) setUnits(st, b[i].gain, gains[i]);
    run(st, doc::ops::setBandDynamic(*ctx.doc(), st.ids(), b[1].group, true, -36.0));
    run(st, doc::ops::setBandDynamic(*ctx.doc(), st.ids(), b[2].group, true, -24.0));
    working = b[1].group;
    test_blocks::openStrip(st, eq);  // EQ.7
  }, [&](doc::DeviceId band) { return band == working ? 0.6f : 0.0f; });
  renderPanel("eq-band-dynamic", "eq_band", [](ViewContext& ctx, doc::DeviceId band) {
    setUnits(ctx.store(), doc::bandInfo(*ctx.doc(), band)->gain, 9.0);
    run(ctx.store(), doc::ops::setBandDynamic(*ctx.doc(), ctx.store().ids(), band, true, -36.0));
  }, [](doc::DeviceId) { return 0.5f; });
}
