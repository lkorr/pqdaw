// EQ.4b: the EQ's response displays in the app's wiring (a ViewContext on the ProjectLink, the Shell, the Device view
// and the project circuit view).
//   circuit    the drawn total stays the chain's GroupResponse after the EQ is opened and closed in the circuit view
//   lowering   the displays draw from the link's own lowering: no lowering on the UI thread; after a band is added the
//              curve is the one it had until the link's compile of the new structure, then includes the band
//   gestures   VS.53: a gesture that adds something and then turns knobs (an EQ line drawn on the Visualizer and moved, a
//              group's Mix pulled for the first time): an EQ first looked at after it has its curves, in the Device view and
//              in the circuit; so it has after the undo, the redo, an Esc
#include <doctest/doctest.h>

#include <array>
#include <cmath>
#include <complex>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "../../src/views/src/visualizer/visualizer_window.h"
#include "../support/blocks.h"
#include "../views/visualizer_fixture.h"
#include "pq/app/project_link.h"
#include "pq/document/edit_devices.h"
#include "pq/document/edit_modules.h"
#include "pq/document/edit_panels.h"
#include "pq/document/edit_tracks.h"
#include "pq/document/modules_eq.h"
#include "pq/document/group_response.h"
#include "pq/document/lower.h"
#include "pq/document/paint_eq.h"
#include "pq/ui/test_driver.h"
#include "pq/views/device_chain/device_chain.h"
#include "pq/views/panel/group_panel_face.h"
#include "pq/views/panel/group_responses.h"
#include "pq/views/panel/response_display.h"
#include "pq/views/project_patch/project_patch_view.h"
#include "pq/views/shell/shell.h"
#include "pq/views/view_context.h"
#include "pq/views/visualizer.h"

using namespace pq;
using Cx = std::complex<double>;

namespace {

void run(doc::DocumentStore& st, const doc::ops::EditResult& e) {
  REQUIRE_MESSAGE(e.ok(), (e.ok() ? std::string() : e.error().message));
  REQUIRE(st.dispatch(e->command).ok());
}

struct EqApp {
  views::vtest::TestVisualizerPort prints;  // (VS.53: what the Visualizer shows; the context goes before it)
  std::unique_ptr<app::ProjectLink> link;
  std::unique_ptr<views::ViewContext> ctx;
  ui::TestDriver d{2600, 900};
  std::unique_ptr<views::Shell> shell;
  doc::TrackId track;
  doc::DeviceId eq;

  // `shown`: with an EQ, in the Device view from the start; else an empty track, nothing shown below.
  explicit EqApp(bool shown = true) {
    app::LinkConfig c;
    c.compileThread = false;
    c.sleepAfterMs = 0.0f;
    doc::IdSource ids;
    auto l = app::ProjectLink::create(c, doc::makeDefaultProject(ids));
    REQUIRE_MESSAGE(l.ok(), (l.ok() ? std::string() : l.error().message));
    link = std::move(*l);
    ctx = std::make_unique<views::ViewContext>(*link);
    link->attach(*ctx);
    ctx->setDeviceLibrary(&link->devices());
    doc::DocumentStore& st = ctx->store();
    auto t = doc::ops::createTrack(*ctx->doc(), st.ids(), doc::TrackKind::Audio, {}, "Audio");
    REQUIRE(t.ok());
    REQUIRE(st.dispatch(t->command).ok());
    track = t->tracks[0];
    if (shown) eq = test_blocks::addModule(st, track, "eq");
    ctx->setVisualizerPort(&prints);
    link->flush();
    ctx->setShelved(views::kNothingShelved);  // SV.1: the shared code is reached through the Device view
    auto s = views::Shell::create(d.tree(), *ctx);
    REQUIRE_MESSAGE(s.ok(), (s.ok() ? "" : s.error().message));
    shell = std::move(*s);
    dynamic_cast<ui::Splitter&>(*d.find("main/body")).setPosition(300.0f);
    ctx->setSelectedTrack(track);
    ctx->setDetailVisible(shown);
    if (shown) ctx->setDetailMode(views::DetailMode::Device);
    d.tree().layoutNow();
    REQUIRE(d.enableGpu().ok());
    d.step();
  }
  ~EqApp() {
    d.tree().setRoot(std::make_unique<ui::Widget>());
    shell.reset();
    link->detach();
    ctx.reset();
    link.reset();
  }
  doc::EqInfo info() const { return *doc::eqInfo(*ctx->doc(), eq); }
  void frame() {
    link->flush();
    d.advance(0.5);
    d.tree().layoutNow();
    d.step();
  }
  views::panel::Element* response() {
    views::DeviceChainView* v = views::findDeviceChain(*shell);
    REQUIRE(v != nullptr);
    d.tree().layoutNow();
    views::panel::PanelHost* h = v->controlHost(info().output, doc::kValueParam);
    REQUIRE(h != nullptr);
    views::panel::GroupPanelFace& f = *h->panelFace();
    (void)f.sync();
    for (size_t i = 0; i < f.elementCount(); ++i)
      if (f.element(i).desc().kind == "response") return &f.element(i);
    return nullptr;
  }
  // |H| (dB) of the active chain on a fresh lowering of the current document.
  std::vector<double> want(const std::vector<double>& hz) {
    doc::LowerOptions lo;
    lo.library = &link->devices().library();
    lo.devices = &link->devices();
    lo.clipSlotOf = [](doc::TrackId) { return 0u; };
    auto low = doc::lower(*ctx->doc(), lo);
    REQUIRE(low.ok());
    doc::GroupResponse r;
    REQUIRE(r.prepare(*ctx->doc(), *low, link->devices(), info().chain[0]).ok());
    std::vector<Cx> h(hz.size() * r.inChannels() * r.outChannels());
    r.evaluate(hz, ctx->sampleRate(), h);
    std::vector<double> db(hz.size());
    for (size_t k = 0; k < hz.size(); ++k) db[k] = 20.0 * std::log10(std::max(std::abs(h[k * r.inChannels() * r.outChannels()]), 1e-9));
    return db;
  }
  void checkCurve() {
    frame();
    checkCurve(response());
  }
  void checkCurve(const views::panel::Element* r) {
    REQUIRE(r != nullptr);
    std::vector<double> hz;
    const std::vector<uint32_t> ks = {60, 200, 400, 523, 700};
    for (const uint32_t k : ks) hz.push_back(views::panel::test::responseHz(k));
    const std::vector<double> w = want(hz);
    for (size_t i = 0; i < ks.size(); ++i) {
      CAPTURE(hz[i]);
      const std::optional<float> got = views::panel::test::drawnDb(*r, views::panel::test::responseX(*r, ks[i]));
      REQUIRE(got.has_value());
      CHECK(*got == doctest::Approx(w[i]).epsilon(1e-4).scale(1.0));
    }
  }
  // VS.53: the EQ looked at: in the Device view, then in the circuit.
  void look() {
    ctx->setSelectedTrack(track);
    ctx->setDetailVisible(true);
    ctx->setDetailMode(views::DetailMode::Device);
    checkCurve();
    REQUIRE(ctx->openProjectCircuit(track, eq));
    d.advance(1.0);
    frame();
    checkCurve(inCircuit());
  }
  const views::panel::Element* inCircuit() {
    views::project_patch::ProjectPatchView* v = views::findProjectPatch(*shell);
    REQUIRE(v != nullptr);
    for (size_t i = 0; i < v->canvas().panelCount(); ++i)
      if (auto* g = dynamic_cast<views::panel::GroupPanelFace*>(&v->canvas().panelAt(i)); g != nullptr && g->owner() == eq)
        for (size_t k = 0; k < g->elementCount(); ++k)
          if (g->element(k).desc().kind == "response") return &g->element(k);
    return nullptr;
  }
};

void setUnits(doc::DocumentStore& st, doc::DeviceId block, double v) {
  const doc::Device* d = doc::findDevice(*st.current(), block).device;
  REQUIRE(d != nullptr);
  const dsp::Curve* c = d->curve(doc::kValueParam);
  REQUIRE(c != nullptr);
  run(st, doc::ops::setDeviceParam(*st.current(), block, std::string(doc::kValueParam), dsp::curvePosition(*c, dsp::curveOutput(*c, v), 0.5)));
}

}  // namespace

TEST_CASE("EQ.4b app: the EQ's curve stays after the circuit view opens and closes it") {
  EqApp a;
  const doc::EqInfo e = a.info();
  setUnits(a.ctx->store(), e.bands[0][1].gain, 7.5);
  setUnits(a.ctx->store(), e.bands[0][2].gain, -6.0);
  a.checkCurve();
  views::DeviceChainView* dv = views::findDeviceChain(*a.shell);
  REQUIRE(dv != nullptr);
  REQUIRE(dv->openInCircuitView(a.eq));
  auto* pv = views::findProjectPatch(*a.shell);
  REQUIRE(pv != nullptr);
  a.frame();
  a.frame();
  pv->setDeviceExpanded(a.eq, true);
  a.frame();
  a.frame();
  pv->setDeviceExpanded(a.eq, false);
  a.frame();
  a.frame();
  pv->setShown(false, false);
  a.frame();
  a.checkCurve();
}

TEST_CASE("EQ.4b app: the response displays draw from the link's lowering (none on the UI thread); a structural edit waits for it") {
  EqApp a;
  a.checkCurve();
  views::GroupResponses& gr = a.ctx->groupResponses();
  CHECK(a.ctx->loweringProvided());
  const uint32_t n0 = gr.lowerings();
  CHECK(n0 == 0);
  // A band added: until the link compiles, the curve it had (a structural compile waits for flush here).
  const std::vector<double> hz = {views::panel::test::responseHz(600)};
  const std::vector<double> before = a.want(hz);
  run(a.ctx->store(), doc::ops::addBand(*a.ctx->doc(), a.ctx->store().ids(), a.eq, 0, 4, 5000.0, 9.0));
  a.d.advance(0.1);
  a.d.step();
  CHECK(gr.waiting());
  views::panel::Element* r = a.response();
  REQUIRE(r != nullptr);
  const float x = views::panel::test::responseX(*r, 600);
  CHECK(*views::panel::test::drawnDb(*r, x) == doctest::Approx(before[0]).epsilon(1e-4).scale(1.0));
  // The compile: its lowering is handed over; the band is drawn.
  a.checkCurve();
  CHECK_FALSE(gr.waiting());
  CHECK(*views::panel::test::drawnDb(*a.response(), x) > before[0] + 3.0);
  CHECK(gr.lowerings() == n0);
}

TEST_CASE("VS.53 app: an EQ line drawn on the Visualizer and moved before it is let go: the new EQ's panel has its curve") {
  EqApp a(false);
  // The track is on the Visualizer, alone.
  views::VisualizerSource s;
  s.source = 0, s.track = a.track, s.name = "Pad", s.rgb = 0x8499F0;
  s.paint = std::make_shared<const views::PaintLog>(views::PaintLog{{1, {}}});
  a.prints.list.push_back(s);
  views::vtest::print(a.prints.store, 0, 1, "Pad", 0.0, 16.0);
  views::toggleVisualizer(*a.d.tree().root(), *a.ctx);
  views::visualizer::VisualizerWindow* w = views::visualizer::findVisualizer(*a.d.tree().root());
  REQUIRE(w != nullptr);
  a.d.tree().layoutNow();
  w->print().setTimeView(0.0, w->print().plotRect().w / (16.0 * kPpq));
  const auto centre = [](const ui::IRect& r) { return ui::Vec2{static_cast<float>(r.x) + 0.5f * static_cast<float>(r.w), static_cast<float>(r.y) + 0.5f * static_cast<float>(r.h)}; };
  const auto at = [&](double hz) { return ui::Vec2{centre(w->print().plotRect()).x, w->print().yOfRow(dsp::sourceRowOf(static_cast<float>(hz)))}; };
  if (!w->tools().find("eq-line")->enabled()) a.d.click(centre(w->legend().itemRect(0)));
  a.d.advance(0.1);
  a.d.click(centre(w->tools().find("eq-line")->rect()));
  const size_t steps = a.ctx->store().history().cursor();
  // Pressed: the EQ and a bell are made. Moved: knobs turn. Let go: one step. The link compiles between them, as it does in the app.
  a.d.move(at(2000.0));
  a.d.down(at(2000.0));
  REQUIRE(a.ctx->store().inGesture());
  a.link->flush();
  for (const double hz : {1700.0, 1300.0, 1000.0}) {
    a.d.move(at(hz));
    a.d.advance(1.0 / 60.0);
  }
  a.d.up(at(1000.0));
  REQUIRE_FALSE(a.ctx->store().inGesture());
  CHECK(a.ctx->store().history().cursor() == steps + 1);
  const std::optional<doc::PaintEq> made = doc::paintEq(*a.ctx->doc(), {a.track});
  REQUIRE(made.has_value());
  REQUIRE(made->bands.size() == 1);
  CHECK(std::fabs(made->bands[0].frequency.at(0.0) / 1000.0 - 1.0) < 0.05);
  a.eq = made->id;
  views::toggleVisualizer(*a.d.tree().root(), *a.ctx);
  // Nothing of it was looked at before: its curves are made now.
  a.look();
  CHECK_FALSE(a.ctx->groupResponses().waiting());
  CHECK(a.ctx->groupResponses().lowerings() == 0);
}

TEST_CASE("VS.53 app: a group's Mix pulled for the first time (its block, then its knob): an EQ first looked at after it has its curve") {
  EqApp a(false);
  doc::DocumentStore& st = a.ctx->store();
  a.eq = test_blocks::addModule(st, a.track, "eq");
  setUnits(st, a.info().bands[0][1].gain, 7.5);
  const auto other = doc::ops::createTrack(*st.current(), st.ids(), doc::TrackKind::Audio, {}, "Other");
  run(st, other);
  const doc::DeviceId util = test_blocks::addModule(st, other->tracks.at(0), "utility");
  const doc::ops::EditResult grouped = doc::ops::groupInCircuit(st.current(), st.ids(), a.link->devices(), std::array{util});
  run(st, grouped);
  const doc::DeviceId own = grouped->devices.at(0);  // (a group of the user's own is offered a Mix, its block is made by the first pull)
  a.link->flush();
  const auto mixes = [&] {
    size_t n = 0;
    const doc::DeviceLoc l = doc::findDevice(*a.ctx->doc(), own);
    for (const doc::DevicePtr& x : l.list())
      if (x->group == own && x->setting(doc::kGroupMixSetting) != nullptr) ++n;
    return n;
  };
  REQUIRE(mixes() == 0);
  {
    const auto target = views::panel::makeDocPanelTarget(*a.ctx, own, {});
    doc::Binding mix;
    mix.kind = doc::BindingKind::Setting;
    mix.device = own;
    mix.name = std::string(doc::kGroupMixSetting);
    target->begin(mix, "Mix");
    for (const double x : {0.9, 0.7, 0.5}) target->setPosition(mix, x);
    target->end();
  }
  REQUIRE(mixes() == 1);
  a.look();
}

TEST_CASE("VS.53 app: a gesture's commit starts no revision; its steps, its cancel, its undo and redo do, and the link compiles there") {
  EqApp a(false);
  doc::DocumentStore& st = a.ctx->store();
  a.eq = test_blocks::addModule(st, a.track, "eq");
  a.link->flush();
  const auto current = [&] { return a.ctx->currentLowering() != nullptr; };
  const auto compiles = [&] { return a.link->stats().compiles; };
  REQUIRE(current());
  // A band is added, then its Gain turned.
  const auto steps = [&] {
    REQUIRE(st.beginGesture("Band").ok());
    const uint64_t r0 = a.ctx->structuralRevision(), n0 = compiles();
    run(st, doc::ops::addBand(*st.current(), st.ids(), a.eq, 0, 4, 5000.0, 9.0));
    CHECK(a.ctx->structuralRevision() == r0 + 1);
    CHECK_FALSE(current());  // (it waits for the link)
    a.link->flush();
    CHECK(compiles() == n0 + 1);
    CHECK(current());
    for (const double db : {6.0, 3.0}) setUnits(st, a.info().bands[0].back().gain, db);
    CHECK(a.ctx->structuralRevision() == r0 + 1);
    CHECK(current());
  };
  // `act` changes the structure: a revision, and one compile that ends the wait for it.
  const auto starts = [&](auto&& act) {
    const uint64_t r0 = a.ctx->structuralRevision(), n0 = compiles();
    act();
    CHECK(a.ctx->structuralRevision() == r0 + 1);
    CHECK_FALSE(current());
    a.link->flush();
    CHECK(compiles() == n0 + 1);
    CHECK(current());
  };
  steps();
  {
    const uint64_t r0 = a.ctx->structuralRevision(), n0 = compiles();
    REQUIRE(st.commitGesture().ok());
    CHECK(a.ctx->structuralRevision() == r0);
    a.link->flush();
    CHECK(compiles() == n0);
    CHECK(current());
  }
  a.look();
  starts([&] { REQUIRE(st.undo()); });
  a.checkCurve();
  starts([&] { REQUIRE(st.redo()); });
  a.checkCurve();
  steps();
  starts([&] { REQUIRE(st.cancelGesture().ok()); });
  a.checkCurve();
}
