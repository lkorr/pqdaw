// EQ.4b: the EQ's response displays in the app's wiring (a ViewContext on the ProjectLink, the Shell, the Device view
// and the project circuit view).
//   circuit    the drawn total stays the chain's GroupResponse after the EQ is opened and closed in the circuit view
//   lowering   the displays draw from the link's own lowering: no lowering on the UI thread; after a band is added the
//              curve is the one it had until the link's compile of the new structure, then includes the band
//   gestures   VS.53: a gesture that adds something and then turns knobs (an EQ line drawn on the Visualizer and moved, a
//              group's Mix pulled for the first time): an EQ first looked at after it has its curves, in the Device view and
//              in the circuit; so it has after the undo, the redo, an Esc
//   frozen     VS.53: strokes painted on the waterfall, the track frozen, the EQ looked at only then, and before
//   circuit 2  VS.53: opened after values changed (a fader, a knob, a send) it draws by the link's lowering and makes none itself
#include <doctest/doctest.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <complex>
#include <filesystem>
#include <functional>
#include <mutex>
#include <thread>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "../../src/views/src/visualizer/eq_brush_tool.h"
#include "../../src/views/src/visualizer/turn_view.h"
#include "../../src/views/src/visualizer/visualizer_window.h"
#include "../support/blocks.h"
#include "../views/led_to.h"
#include "../views/visualizer_fixture.h"
#include "pq/app/project_link.h"
#include "pq/document/edit_devices.h"
#include "pq/document/edit_eq_brush.h"
#include "pq/document/edit_modules.h"
#include "pq/document/edit_panels.h"
#include "pq/document/edit_tracks.h"
#include "pq/document/modules_eq.h"
#include "pq/document/group_response.h"
#include "pq/document/lower.h"
#include "pq/document/paint_eq.h"
#include "pq/ui/controls.h"
#include "pq/ui/image.h"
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
  // `freeze`: tracks can be frozen, into that folder. `thread`: the link compiles on its worker, its answers come at frame().
  explicit EqApp(bool shown = true, const std::string& freeze = {}, bool thread = false) {
    app::LinkConfig c;
    c.compileThread = thread;
    c.freeze = !freeze.empty();
    c.projectDir = freeze;
    c.sleepAfterMs = 0.0f;
    doc::IdSource ids;
    auto l = app::ProjectLink::create(c, doc::makeDefaultProject(ids));
    REQUIRE_MESSAGE(l.ok(), (l.ok() ? std::string() : l.error().message));
    link = std::move(*l);
    if (thread)
      link->setUiPoster([this](std::function<void()> f) {
        std::lock_guard lock(postsMutex);
        posts.push_back(std::move(f));
      });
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
  std::mutex postsMutex;
  std::vector<std::function<void()>> posts;  // (thread)
  void takePosts() {
    std::vector<std::function<void()>> now;
    {
      std::lock_guard lock(postsMutex);
      now.swap(posts);
    }
    for (auto& f : now) f();
  }
  void frame() {
    link->flush();
    takePosts();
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
  std::vector<double> want(const std::vector<double>& hz) { return want(*ctx->doc(), hz); }
  std::vector<double> want(const doc::Project& of, const std::vector<double>& hz) {
    doc::LowerOptions lo;
    lo.library = &link->devices().library();
    lo.devices = &link->devices();
    lo.clipSlotOf = [](doc::TrackId) { return 0u; };
    auto low = doc::lower(of, lo);
    REQUIRE(low.ok());
    doc::GroupResponse r;
    REQUIRE(r.prepare(of, *low, link->devices(), info().chain[0]).ok());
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
  void checkCurve(const views::panel::Element* r) { checkCurve(r, want(places()), 1e-4); }
  static constexpr std::array<uint32_t, 6> kPlaces = {60, 200, 330, 400, 523, 700};
  static std::vector<double> places() {
    std::vector<double> hz;
    for (const uint32_t k : kPlaces) hz.push_back(views::panel::test::responseHz(k));
    return hz;
  }
  void checkCurve(const views::panel::Element* r, const std::vector<double>& w, double epsilon) {
    REQUIRE(r != nullptr);
    const std::vector<double> hz = places();
    for (size_t i = 0; i < hz.size(); ++i) {
      CAPTURE(hz[i]);
      const std::optional<float> got = views::panel::test::drawnDb(*r, views::panel::test::responseX(*r, kPlaces[i]));
      REQUIRE(got.has_value());
      CHECK(*got == doctest::Approx(w[i]).epsilon(epsilon).scale(1.0));
    }
  }
  // VS.53: |H| (dB) of a painted EQ with what its lanes have at `tick`: of a copy with these values.
  std::vector<double> wantAt(Ticks tick, const std::vector<double>& hz) {
    const std::optional<doc::PaintEq> e = doc::paintEq(*ctx->doc(), {track, eq});
    REQUIRE(e.has_value());
    doc::DocumentStore copy;
    copy.reset(ctx->doc());
    if (doc::findTrackPtr(*ctx->doc(), track)->frozen) REQUIRE(copy.dispatch(doc::SetTrackFrozen{track, false}).ok());
    for (const doc::PaintBand& b : e->bands)
      for (const doc::PaintParam* p : {&b.frequency, &b.q, &b.gain})
        if (p->lane) run(copy, doc::ops::setDeviceParam(*copy.current(), p->block, std::string(doc::kValueParam), p->positionAt(static_cast<double>(tick))));
    return want(*copy.current(), hz);
  }
  // The playhead put there; the curve in the Device view, or in the circuit.
  void checkAt(Ticks tick, bool circuit) {
    CAPTURE(tick);
    CAPTURE(circuit);
    ctx->placeStart(tick);
    frame();
    checkCurve(circuit ? inCircuit() : response(), wantAt(tick, places()), 0.02);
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

// VS.53: the Visualizer with the track alone in it, as one has it while drawing on its picture.
struct Drawing {
  EqApp& a;
  views::visualizer::VisualizerWindow* w = nullptr;
  explicit Drawing(EqApp& app) : a(app) {
    if (a.prints.list.empty()) {
      views::VisualizerSource s;
      s.source = 0, s.track = a.track, s.name = "Pad", s.rgb = 0x8499F0;
      s.paint = std::make_shared<const views::PaintLog>(views::PaintLog{{1, {}}});
      a.prints.list.push_back(s);
      views::vtest::print(a.prints.store, 0, 1, "Pad", 0.0, 16.0);
    }
    views::toggleVisualizer(*a.d.tree().root(), *a.ctx);
    w = views::visualizer::findVisualizer(*a.d.tree().root());
    REQUIRE(w != nullptr);
    a.d.tree().layoutNow();
    w->print().setTimeView(0.0, w->print().plotRect().w / (16.0 * kPpq));
    if (!w->tools().find("eq-line")->enabled()) a.d.click(centre(w->legend().itemRect(0)));
    a.d.advance(0.1);
  }
  static ui::Vec2 centre(const ui::IRect& r) { return {static_cast<float>(r.x) + 0.5f * static_cast<float>(r.w), static_cast<float>(r.y) + 0.5f * static_cast<float>(r.h)}; }
  void take(const char* tool) { a.d.click(centre(w->tools().find(tool)->rect())); }
  ui::Vec2 at(double hz) const { return {centre(w->print().plotRect()).x, w->print().yOfRow(dsp::sourceRowOf(static_cast<float>(hz)))}; }
  void close() { views::toggleVisualizer(*a.d.tree().root(), *a.ctx); }
  void settle() {
    a.d.advance(0.8);
    for (int i = 0; i < 4; ++i) {  // (what is spread over frames)
      REQUIRE(a.d.render().ok());
      a.d.advance(0.02);
    }
  }
  // The waterfall over all of the window, 16 beats of it behind the playhead, the brush in hand.
  void waterfall() {
    a.ctx->placeStart(16 * kPpq);
    auto* stereo = dynamic_cast<ui::Toggle*>(w->find("show-stereo"));
    REQUIRE(stereo != nullptr);
    if (stereo->on()) a.d.click(centre(stereo->rect()));
    settle();
    REQUIRE(w->find("turned") != nullptr);
    if (!w->turn().covers()) a.d.click(centre(w->find("turned")->rect()));
    settle();
    REQUIRE(w->turn().covers());
    if (w->tools().mode() != views::visualizer::PlotMode::EqBrush) take("eq-brush");
    settle();
  }
  // Nothing of the land stands before that place: a pointer there is on it.
  bool inSight(double beat, double hz) const {
    const auto at = w->turn().spotAt(w->turn().onLand(beat * static_cast<double>(kPpq), hz));
    return at && std::fabs(at->tick / static_cast<double>(kPpq) - beat) < 0.1 && std::fabs(std::log2(at->hz / hz)) < 0.03;
  }
  // One stroke over the land from about beat to beat, let go; it is in the document.
  void stroke(double from, double to, double hz, double db) {
    views::visualizer::PaintSettings p = w->tools().settings();
    p.strength = std::fabs(db), p.boost = db > 0.0, p.size = 24.0, p.softness = 0.3, p.dynamic = false;
    w->tools().setSettings(p);
    const views::visualizer::TurnView& t = w->turn();
    CAPTURE(t.window().t0 / kPpq);
    CAPTURE(t.window().t1 / kPpq);
    CAPTURE(t.window().now / kPpq);
    double begin = -1.0, row = hz;  // (pressed where the land is seen: near there)
    for (double b = from; b < from + 1.0 && begin < 0.0; b += 0.05)
      for (int k = 0; k < 20 && begin < 0.0; ++k)
        if (const double f = hz * std::exp2((k % 2 != 0 ? 1.0 : -1.0) * k / 48.0); inSight(b, f)) begin = b, row = f;
    if (begin < 0.0)
      if (auto img = a.d.render(); img.ok()) (void)ui::writePng("stroke_not_in_sight.png", *img);
    REQUIRE(begin >= 0.0);
    const ui::Vec2 press = t.onLand(begin * static_cast<double>(kPpq), row);
    const auto place = t.ground().under(press);
    REQUIRE(place.has_value());
    const size_t steps = a.ctx->store().history().cursor();
    a.d.move(press);
    a.d.down(press);
    ui::Vec2 hand = press;
    for (int i = 1; i <= 12; ++i) {
      hand = views::vtest::ledTo(t, press, *place, (begin + (to - begin) * i / 12.0) * static_cast<double>(kPpq), row);
      a.d.move(hand);
      a.d.advance(1.0 / 60.0);
    }
    a.d.up(hand);
    for (int i = 0; i < 100000 && w->brush().waiting() != 0; ++i) a.takePosts(), a.d.advance(0.016);
    REQUIRE(w->brush().waiting() == 0);
    CHECK(a.ctx->store().history().cursor() == steps + 1);
    settle();
  }
};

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
  Drawing v(a);
  v.take("eq-line");
  const size_t steps = a.ctx->store().history().cursor();
  // Pressed: the EQ and a bell are made. Moved: knobs turn. Let go: one step. The link compiles between them, as it does in the app.
  a.d.move(v.at(2000.0));
  a.d.down(v.at(2000.0));
  REQUIRE(a.ctx->store().inGesture());
  a.link->flush();
  for (const double hz : {1700.0, 1300.0, 1000.0}) {
    a.d.move(v.at(hz));
    a.d.advance(1.0 / 60.0);
  }
  a.d.up(v.at(1000.0));
  REQUIRE_FALSE(a.ctx->store().inGesture());
  CHECK(a.ctx->store().history().cursor() == steps + 1);
  const std::optional<doc::PaintEq> made = doc::paintEq(*a.ctx->doc(), {a.track});
  REQUIRE(made.has_value());
  REQUIRE(made->bands.size() == 1);
  CHECK(std::fabs(made->bands[0].frequency.at(0.0) / 1000.0 - 1.0) < 0.05);
  a.eq = made->id;
  v.close();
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

namespace {
std::string freezeDir(const std::string& name) {
  const std::filesystem::path d = std::filesystem::temp_directory_path() / ("pq_test_eq_link_" + name);
  std::filesystem::create_directories(d);
  return d.string();
}
void setFrozen(EqApp& a, bool on) {
  REQUIRE(a.ctx->store().dispatch(doc::SetTrackFrozen{a.track, on}).ok());
  a.link->flush();
  if (on) {
    REQUIRE(a.link->waitForFreeze());
    a.link->flush();
    REQUIRE_MESSAGE(a.link->freezeStatus(a.track).state == app::FreezeState::Ready, a.link->freezeStatus(a.track).error);
    REQUIRE(a.link->frozenSlot(a.track) != app::ProjectLink::kNoSlot);
  }
  a.takePosts();
}
}  // namespace

namespace {
// Two strokes over the waterfall: a cut and a boost. Where to look: in each of them, and between them.
std::vector<Ticks> paintTwoStrokes(EqApp& a) {
  Drawing v(a);
  v.waterfall();
  v.stroke(4.0, 7.0, 600.0, -12.0);
  v.stroke(10.0, 13.0, 2500.0, 9.0);
  v.close();
  const std::optional<doc::PaintEq> e = doc::paintEq(*a.ctx->doc(), {a.track});
  REQUIRE(e.has_value());
  a.eq = e->id;
  const std::vector<doc::PaintedStroke> s = doc::paintedStrokes(*e);
  REQUIRE(s.size() == 2);
  REQUIRE(s[0].to < s[1].from);
  const std::vector<Ticks> at = {(s[0].from + s[0].to) / 2, (s[0].to + s[1].from) / 2, (s[1].from + s[1].to) / 2};
  // (They do something, each at its time and where it was painted: there is something to follow.)
  const auto strongest = [](const doc::PaintedStroke& x) {
    return std::max_element(x.parts.begin(), x.parts.end(), [](const auto& m, const auto& n) { return std::fabs(m.db) < std::fabs(n.db); })->hz;
  };
  const std::vector<double> hz = {strongest(s[0]), strongest(s[1])};
  CHECK(std::fabs(std::log2(hz[0] / 600.0)) < 0.5);
  CHECK(std::fabs(std::log2(hz[1] / 2500.0)) < 0.5);
  CHECK(a.wantAt(at[0], hz)[0] < a.wantAt(at[1], hz)[0] - 3.0);
  CHECK(a.wantAt(at[2], hz)[1] > a.wantAt(at[1], hz)[1] + 3.0);
  return at;
}
void lookAt(EqApp& a, bool circuit) {
  a.ctx->setSelectedTrack(a.track);
  if (circuit) {
    REQUIRE(a.ctx->openProjectCircuit(a.track, a.eq));
    a.d.advance(1.0);
  } else {
    a.ctx->setDetailVisible(true);
    a.ctx->setDetailMode(views::DetailMode::Device);
  }
  a.frame();
}
// What was asked for is here: at the next flush, or when the link's worker has it.
void answered(EqApp& a) {
  for (int k = 0; k < 5000 && a.ctx->groupResponses().waiting(); ++k) {
    a.link->flush();
    a.takePosts();
    if (a.ctx->groupResponses().waiting()) std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  REQUIRE_FALSE(a.ctx->groupResponses().waiting());
}
}  // namespace

TEST_CASE("VS.53 app: strokes painted on the waterfall, the track frozen, its EQ looked at for the first time after that: its curve is there and follows the playhead") {
  bool worker = false, circuit = false;
  SUBCASE("compiled at flush, in the Device view") {}
  SUBCASE("compiled at flush, in the circuit") { circuit = true; }
  SUBCASE("compiled by the link's worker, in the Device view") { worker = true; }
  SUBCASE("compiled by the link's worker, in the circuit") { worker = true, circuit = true; }
  EqApp a(false, freezeDir(std::string(worker ? "worker" : "flush") + (circuit ? "_circuit" : "_device")), worker);
  const std::vector<Ticks> at = paintTwoStrokes(a);
  setFrozen(a, true);
  lookAt(a, circuit);
  if (!circuit) CHECK(a.ctx->groupResponses().waiting());  // (nobody had looked at it: the link was asked; in the circuit it may have answered by now)
  answered(a);
  for (const Ticks t : at) a.checkAt(t, circuit);
  CHECK_FALSE(a.ctx->groupResponses().waiting());
  CHECK(a.ctx->groupResponses().lowerings() == 0);
}

TEST_CASE("VS.53 app: an EQ that was looked at before its track was frozen keeps its curves; unfrozen, painted on and frozen again it has the new strokes") {
  EqApp a(false, freezeDir("before"));
  doc::DocumentStore& st = a.ctx->store();
  views::GroupResponses& gr = a.ctx->groupResponses();
  const std::vector<Ticks> at = paintTwoStrokes(a);
  const auto both = [&](const std::vector<Ticks>& there) {
    for (const bool circuit : {false, true})
      for (const Ticks t : there) a.checkAt(t, circuit);
  };
  lookAt(a, false);
  lookAt(a, true);
  both(at);
  setFrozen(a, true);
  a.frame();
  CHECK_FALSE(gr.waiting());  // (nothing is asked for)
  both(at);
  // A structure on another track: nor now.
  const auto other = doc::ops::createTrack(*st.current(), st.ids(), doc::TrackKind::Audio, {}, "Other");
  run(st, other);
  (void)test_blocks::addModule(st, other->tracks.at(0), "eq");
  a.frame();
  CHECK_FALSE(gr.waiting());
  both(at);
  // One stroke more, and frozen before the link has compiled it.
  setFrozen(a, false);
  a.frame();
  {
    Drawing v(a);
    v.waterfall();
    v.stroke(8.0, 9.5, 5000.0, -15.0);
    v.close();
  }
  const std::vector<doc::PaintedStroke> now = doc::paintedStrokes(*doc::paintEq(*st.current(), {a.track, a.eq}));
  REQUIRE(now.size() == 3);
  setFrozen(a, true);
  lookAt(a, false);
  lookAt(a, true);
  answered(a);
  std::vector<Ticks> there = at;
  for (const doc::PaintedStroke& x : now) there.push_back((x.from + x.to) / 2);
  both(there);
  CHECK(gr.lowerings() == 0);
}

TEST_CASE("VS.53 app: the circuit opened after a fader, a knob or a send was moved draws by the link's lowering; a send that comes into the graph, and it makes its own") {
  EqApp a(true, freezeDir("circuit"));
  doc::DocumentStore& st = a.ctx->store();
  const auto returns = [&](const char* name) {
    const auto r = doc::ops::createTrack(*st.current(), st.ids(), doc::TrackKind::Return, {}, name);
    run(st, r);
    return r->tracks.at(0);
  };
  const doc::TrackId r1 = returns("R1"), r2 = returns("R2");
  const doc::EqInfo e = a.info();
  a.frame();
  views::project_patch::ProjectPatchView* v = views::findProjectPatch(*a.shell);
  REQUIRE(v != nullptr);
  // Opened: whose lowering it is, and that the model is the one a lowering made for this very document gives.
  const auto opened = [&](bool shared) {
    const uint64_t n = v->stats().sharedLowerings;
    v->setShown(true, false);
    a.d.tree().layoutNow();
    CHECK(v->stats().sharedLowerings == n + (shared ? 1 : 0));
    CHECK((v->stats().lastLowerMs == 0.0) == shared);
    doc::LowerOptions as = doc::viewLowerOptions(&a.link->devices());
    as.frozenSlotOf = a.ctx->frozenSlotOf();
    const auto fresh = doc::lower(*a.ctx->doc(), as);
    REQUIRE(fresh.ok());
    CHECK(views::project_patch::checkAgainstGraph(v->patch(), *a.ctx->doc(), *fresh) == "");
    size_t cables = 0;
    for (const views::project_patch::Edge& c : v->patch().edges) {
      if (!c.wire.valid()) continue;
      const auto it = std::find_if(fresh->wires.begin(), fresh->wires.end(), [&](const doc::WireState& w) { return w.id == c.wire; });
      REQUIRE(it != fresh->wires.end());
      CHECK(c.status == it->status);
      ++cables;
    }
    CHECK(cables > 0);
    v->setShown(false, false);
  };
  const auto change = [&](const auto& command) { REQUIRE(st.dispatch(command).ok()); };
  opened(true);  // (the link's of this very document)
  change(doc::SetTrackVolume{a.track, -7.0f});
  opened(true);
  setUnits(st, e.bands[0][1].gain, 5.0);
  opened(true);
  change(doc::SetSendLevel{a.track, r1, -12.0f});  // (a track's send to a return is always in the graph)
  opened(true);
  REQUIRE(st.undo());
  opened(true);
  // A return's send to another return is lowered only while it is up. The link compiles it at its next flush.
  change(doc::SetSendLevel{r1, r2, -6.0f});
  opened(false);
  a.frame();
  const uint64_t taken = v->stats().sharedLowerings;
  v->setShown(true, false);  // (of the same document again: the one it made for it stays, and none is asked for)
  a.d.tree().layoutNow();
  CHECK(v->stats().sharedLowerings == taken);
  v->setShown(false, false);
  change(doc::SetTrackVolume{a.track, -3.0f});
  opened(true);
  // A structure: until the link has compiled it, it is made here.
  run(st, doc::ops::addBand(*a.ctx->doc(), st.ids(), a.eq, 0, 4, 5000.0, 9.0));
  opened(false);
  a.frame();
  change(doc::SetTrackVolume{a.track, 0.0f});
  opened(true);
  // Frozen: the link's lowering has the track's render in place of its blocks; they are drawn as such.
  setFrozen(a, true);
  (void)a.ctx->pollFreeze();
  REQUIRE(a.ctx->frozenSlotOf());
  change(doc::SetTrackVolume{a.track, -1.0f});
  opened(true);
  CHECK(std::any_of(v->patch().nodes.begin(), v->patch().nodes.end(), [&](const views::project_patch::Node& n) { return n.device == a.eq && n.frozen; }));
}
