// EQ.4 (docs/plans/EQ.md "Displays (EQ.4)"; response_elements.cpp): the `response` display (its magnitude, phase and
// delay areas) and the EQ panel.
//   curve      the total the response display draws is the chain group's GroupResponse (In 0 → Out 0) at its grid
//              points; a drag re-reads the knobs without lowering again, a structural edit lowers once
//   gestures   (real dispatch: the Shell's Device view hosts the EQ's panel) double-click empty space adds a bell there,
//              a node drags frequency + gain (Q for a gainless type), Shift is fine, the wheel turns Q (a run = one
//              step), Alt + wheel steps Stages, double-click a node resets its gain, right-click: Type / Bypass / Solo /
//              Delete, a click selects, Delete removes the selected band, the Mode menu splits through setEqMode (A
//              copied into B) — each one undo step
//   painted    a band an EQ brush made: a small node where its strokes have it at the playhead, playing or stopped, in the Device view
//              and in the circuit, under the user's own; a drag, the wheel and the strip's knobs change all of its strokes together
//              from there (one undo step) and switch no automation off
//   reuse      (EQ.4b) a lone EQ Band's own panel: its response, phase and analyser
//   EQ.4b      the curve after the circuit view opens and closes the EQ (real dispatch); the phase area wrapped by
//              default, unwrapped by its chip; the strip's "Q 0.71" / "×16"; with the app's lowering a structural edit
//              lowers nothing on the UI thread (the curve stays until the compile arrives)
//   EQ.4d      the delay area: a 23-stage Q 5.16 allpass's group delay is the analytic one everywhere (no fold; the
//              unwrapped phase keeps every turn), 0 ms at the floor, a cut's true negative delay below it; the three
//              areas open / close by their title chips (real dispatch), all 8 combinations stacked in order
//   goldens    (2x) eq-default, eq-eight-bands (a 16-stage high pass, a Q 40 bell, a spectrum behind, a band selected),
//              eq-lr-mode (chain B translucent behind A), eq-phase-delay (magnitude and delay open, phase closed),
//              eq-all-views (all three areas: the 23-stage allpass and a cut bell), eq-band-response (a lone band's)
//   perf       a drag on a 31-band EQ re-evaluates and redraws the curve within a frame (< 2 ms, optimised builds); the
//              frame after a 32nd band is added, lowered here (before EQ.4b) and with the app's lowering
#include <doctest/doctest.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <complex>
#include <cstdlib>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <random>
#include <string>
#include <utility>
#include <vector>

#include "../../src/views/src/device_chain/internal.h"
#include "../../src/views/src/panel/eq_plot.h"
#include "../../src/views/src/panel/stroke_reach.h"
#include "../../src/views/src/panel/curve_db.h"
#include "../../src/views/src/visualizer/eq_shape.h"
#include "../support/blocks.h"
#include "../support/item_strip.h"
#include "../support/late_edits.h"
#include "../ui/golden_check.h"
#include "../ui/thread_cpu.h"
#include "pq/document/devices.h"
#include "pq/dsp/svf_design.h"
#include "pq/document/edit_devices.h"
#include "pq/document/edit_eq_brush.h"
#include "pq/document/edit_eq_path.h"
#include "pq/document/edit_modules.h"
#include "pq/document/edit_panels.h"
#include "pq/document/edit_tracks.h"
#include "pq/document/modules_eq.h"
#include "pq/document/group_response.h"
#include "pq/document/lower.h"
#include "pq/document/item_strip.h"
#include "pq/document/panel.h"
#include "pq/ui/image.h"
#include "pq/ui/overlay.h"
#include "pq/ui/test_driver.h"
#include "pq/views/arrangement/automation_follow.h"
#include "pq/views/device_chain/device_chain.h"
#include "pq/views/fake_transport.h"
#include "pq/views/panel/group_panel_face.h"
#include "pq/views/panel/group_responses.h"
#include "pq/views/panel/response_display.h"
#include "pq/views/project_patch/project_patch_view.h"
#include "pq/views/shell/shell.h"
#include "pq/views/view_context.h"
#include "views_test_util.h"

using namespace pq;
using namespace pq::ui;
using namespace pq::views;
using Cx = std::complex<double>;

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

doc::ops::Edit run(doc::DocumentStore& st, const doc::ops::EditResult& e) {
  REQUIRE_MESSAGE(e.ok(), (e.ok() ? std::string() : e.error().message));
  REQUIRE(st.dispatch(e->command).ok());
  return *e;
}

const doc::Device& dev(const doc::Project& p, doc::DeviceId id) {
  const doc::Device* d = doc::findDevice(p, id).device;
  REQUIRE(d != nullptr);
  return *d;
}
double units(const doc::Project& p, doc::DeviceId block) { return doc::valueBlockUnits(dev(p, block)); }
// Sets value block `block` to `v` in its curve's units (one step).
void setUnits(doc::DocumentStore& st, doc::DeviceId block, double v) {
  const doc::Device& d = dev(*st.current(), block);
  const dsp::Curve* c = d.curve(doc::kValueParam);
  REQUIRE(c != nullptr);
  run(st, doc::ops::setDeviceParam(*st.current(), block, std::string(doc::kValueParam), dsp::curvePosition(*c, dsp::curveOutput(*c, v), 0.5)));
}

doc::EqInfo eqOf(const doc::Project& p, doc::DeviceId eq) {
  std::optional<doc::EqInfo> e = doc::eqInfo(p, eq);
  REQUIRE(e.has_value());
  return *e;
}

panel::Element* elementOf(panel::GroupPanelFace& f, std::string_view kind) {
  for (size_t i = 0; i < f.elementCount(); ++i)
    if (f.element(i).desc().kind == kind) return &f.element(i);
  return nullptr;
}

// |H| in dB of `group` (In 0 → Out 0) at `hz`, from its own GroupResponse on a fresh lowering.
std::vector<double> groupDb(const doc::Project& p, doc::DeviceId group, const std::vector<double>& hz, double sr) {
  doc::LowerOptions lo;
  lo.library = &devLib().library();
  lo.devices = &devLib();
  lo.clipSlotOf = [](doc::TrackId) { return 0u; };
  auto low = doc::lower(p, lo);
  REQUIRE(low.ok());
  doc::GroupResponse r;
  const Status st = r.prepare(p, *low, devLib(), group);
  REQUIRE_MESSAGE(st.ok(), (st.ok() ? std::string() : st.error().message));
  std::vector<Cx> h(hz.size() * r.inChannels() * r.outChannels());
  r.evaluate(hz, sr, h);
  std::vector<double> db(hz.size());
  for (size_t k = 0; k < hz.size(); ++k)
    db[k] = 20.0 * std::log10(std::max(std::abs(h[k * r.inChannels() * r.outChannels()]), 1e-9));
  return db;
}

// ---- a panel alone in a tree (goldens, the curve check, perf) --------------------------------------------------------

struct Alone {
  FakeTransport port;
  ViewContext ctx{port};
  doc::TrackId track;
  doc::DeviceId group;
  std::unique_ptr<TestDriver> d;
  panel::PanelHost* host = nullptr;

  explicit Alone(std::string_view module = "eq") {
    ctx.setDeviceLibrary(&devLib());
    doc::DocumentStore& st = ctx.store();
    track = run(st, doc::ops::createTrack(*st.current(), st.ids(), doc::TrackKind::Audio, {}, "Audio")).tracks.at(0);
    group = test_blocks::addModule(st, track, module);
  }
  ~Alone() {
    if (d) d->tree().setRoot(std::make_unique<Widget>());
  }
  doc::DocumentStore& st() { return ctx.store(); }
  doc::EqInfo info() { return eqOf(*ctx.doc(), group); }
  // The panel in a tree of its size at `scale`.
  void show(float scale = 2.0f) {
    const doc::Panel* p = dev(*ctx.doc(), group).panel.get();
    REQUIRE(p != nullptr);
    CHECK(doc::bindingsProblem(doc::findTrackPtr(*ctx.doc(), track)->devices, group, *p) == "");
    d = std::make_unique<TestDriver>(static_cast<uint32_t>(doc::shownWidth(*p) * scale), static_cast<uint32_t>(p->height * scale), scale);
    auto face = std::make_unique<panel::GroupPanelFace>(panel::docPanelSource(ctx, group, false),
                                                        panel::makeDocPanelTarget(ctx, group, [this]() -> Widget* { return host; }));
    host = &d->setRoot<panel::PanelHost>("panel", std::move(face));
    d->tree().layoutNow();
    REQUIRE(d->enableGpu().ok());  // (the theme: a panel paints, and its displays compute their curves, only with one)
    d->step();
  }
  panel::GroupPanelFace& face() { return *host->panelFace(); }
  panel::Element& element(std::string_view kind) {
    (void)face().sync();
    panel::Element* e = elementOf(face(), kind);
    REQUIRE(e != nullptr);
    return *e;
  }
  Image render() {
    REQUIRE(d->enableGpu().ok());
    host->notifyChanged();
    d->advance(0.1);
    auto img = d->render();
    REQUIRE_MESSAGE(img.ok(), (img.ok() ? "" : img.error().message));
    return std::move(*img);
  }
};

// A plausible analyser picture (dB per point of the analyser's log 10 Hz … 22 kHz axis): pink-ish with a low bump.
devices::SpectrumSnapshot fakeSpectrum() {
  devices::SpectrumSnapshot s;
  const uint32_t n = 256;
  for (uint32_t k = 0; k < n; ++k) {
    const double hz = 10.0 * std::pow(2200.0, static_cast<double>(k) / (n - 1));
    const double o = std::log2(std::max(hz, 30.0) / 150.0);
    double db = -30.0 - 4.2 * o + 7.0 * std::exp(-o * o / 0.5) - 2.0 * std::sin(o * 3.1) - (hz < 30.0 ? (30.0 - hz) * 1.5 : 0.0);
    if (hz > 12000.0) db -= (hz - 12000.0) / 600.0;
    s.out.push_back(static_cast<float>(db));
  }
  s.peaks = s.out;
  for (float& v : s.peaks) v += 4.0f;
  return s;
}

// ---- the Device view (gestures through real dispatch) ----------------------------------------------------------------

struct EqUi {
  FakeTransport port;
  ViewContext ctx{port};
  TestDriver d;
  std::unique_ptr<Shell> shell;
  doc::TrackId track;
  doc::DeviceId eq;

  // `window`, `bottom`: the window's size and the body splitter's bottom pane (< 0: the Shell's default).
  explicit EqUi(bool midi = false, Vec2 window = {2600.0f, 900.0f}, float bottom = 300.0f)
      : d{static_cast<uint32_t>(window.x), static_cast<uint32_t>(window.y)} {
    ctx.setDeviceLibrary(&devLib());
    doc::DocumentStore& st = ctx.store();
    track = run(st, doc::ops::createTrack(*st.current(), st.ids(), midi ? doc::TrackKind::Midi : doc::TrackKind::Audio, {}, midi ? "MIDI" : "Audio")).tracks.at(0);
    eq = test_blocks::addModule(st, track, "eq");
    ctx.setShelved(kNothingShelved);  // SV.1: the shared code is reached through the Device view
    auto s = Shell::create(d.tree(), ctx);
    REQUIRE_MESSAGE(s.ok(), (s.ok() ? "" : s.error().message));
    shell = std::move(*s);
    if (bottom >= 0.0f) dynamic_cast<Splitter&>(*d.find("main/body")).setPosition(bottom);
    ctx.setSelectedTrack(track);
    ctx.setDetailVisible(true);
    ctx.setDetailMode(DetailMode::Device);
    d.tree().layoutNow();
    REQUIRE(d.enableGpu().ok());  // (the theme: the displays compute their curves when they paint)
    d.step();
  }
  ~EqUi() { d.tree().setRoot(std::make_unique<Widget>()); }

  doc::DocumentStore& st() { return ctx.store(); }
  const doc::Project& doc() const { return *ctx.doc(); }
  doc::EqInfo info() const { return eqOf(*ctx.doc(), eq); }
  size_t history() const { return ctx.store().history().cursor(); }
  DeviceChainView& view() const {
    DeviceChainView* v = findDeviceChain(*shell);
    REQUIRE(v != nullptr);
    return *v;
  }
  panel::PanelHost& host() {
    d.tree().layoutNow();
    panel::PanelHost* h = view().controlHost(info().output, doc::kValueParam);
    REQUIRE(h != nullptr);
    return *h;
  }
  panel::Element& element(std::string_view kind) {
    panel::GroupPanelFace& f = *host().panelFace();
    (void)f.sync();
    panel::Element* e = elementOf(f, kind);
    REQUIRE(e != nullptr);
    return *e;
  }
  // Element-local `l` of the element of `kind` in device px.
  Vec2 at(std::string_view kind, Vec2 l) {
    const panel::Element& e = element(kind);
    return host().transform().map({e.rect().x0 + l.x, e.rect().y0 + l.y});
  }
  // Where band `band`'s node is drawn now (device px).
  Vec2 node(doc::DeviceId band) {
    d.step();
    const std::optional<Vec2> n = panel::test::nodeOf(element("response"), band);
    REQUIRE(n.has_value());
    return at("response", *n);
  }
  // A point of the response display at `hz` and `db` (device px).
  Vec2 point(double hz, double db) {
    d.step();
    const panel::Element& e = element("response");
    return at("response", {static_cast<float>(panel::test::axisT(hz)) * e.desc().w, *panel::test::yOfDb(e, db)});
  }
  Menu* lastMenu() {
    for (size_t i = shell->overlay().childCount(); i-- > 0;)
      if (auto* m = dynamic_cast<Menu*>(&shell->overlay().child(i))) return m;
    return nullptr;
  }
  int32_t item(Menu& m, std::string_view label) {
    for (size_t i = 0; i < m.items().size(); ++i)
      if (m.items()[i].label == label) return static_cast<int32_t>(i);
    return -1;
  }
  panel::PanelTarget& target() { return host().panelFace()->target(); }
};

}  // namespace

TEST_CASE("EQ.4 response: the drawn total is the chain's GroupResponse; a drag never lowers again, a structural edit once") {
  Alone a;
  const doc::EqInfo e = a.info();
  setUnits(a.st(), e.bands[0][1].gain, 7.5);   // the 400 Hz bell
  setUnits(a.st(), e.bands[0][2].gain, -11.0);  // the 2.5 kHz bell
  setUnits(a.st(), e.bands[0][2].q, 4.0);
  setUnits(a.st(), e.bands[0][3].gain, 4.0);   // the high shelf
  a.show(1.0f);
  panel::Element& r = a.element("response");
  std::vector<double> hz;
  std::vector<uint32_t> ks = {0, 60, 200, 400, 523, 610, 700, panel::test::responsePoints() - 1};
  for (const uint32_t k : ks) hz.push_back(panel::test::responseHz(k));
  const std::vector<double> want = groupDb(*a.ctx.doc(), e.chain[0], hz, a.ctx.sampleRate());
  for (size_t i = 0; i < ks.size(); ++i) {
    CAPTURE(hz[i]);
    const std::optional<float> got = panel::test::drawnDb(r, panel::test::responseX(r, ks[i]));
    REQUIRE(got.has_value());
    CHECK(*got == doctest::Approx(want[i]).epsilon(1e-4).scale(1.0));
  }
  CHECK(std::fabs(want[3]) > 1.0);  // (the points are not all 0 dB)
  CHECK(panel::test::drawsSeries(r));  // (the chain: the product of its bands)
  // A knob change: re-read without a lowering; a band added: one lowering.
  GroupResponses& gr = a.ctx.groupResponses();
  const uint32_t n0 = gr.lowerings();
  setUnits(a.st(), e.bands[0][1].gain, -3.0);
  a.host->notifyChanged();
  a.d->step();
  CHECK(gr.lowerings() == n0);
  const std::vector<double> after = groupDb(*a.ctx.doc(), e.chain[0], hz, a.ctx.sampleRate());
  for (size_t i = 0; i < ks.size(); ++i)
    CHECK(*panel::test::drawnDb(a.element("response"), panel::test::responseX(r, ks[i])) == doctest::Approx(after[i]).epsilon(1e-4).scale(1.0));
  run(a.st(), doc::ops::addBand(*a.ctx.doc(), a.st().ids(), a.group, 0, 4, 5000.0, 6.0));
  a.host->notifyChanged();
  a.d->step();
  CHECK(gr.lowerings() == n0 + 1);
}

// bug-mod-ghost (replaces TX.mod-bands' "the live ring moves the node and the curve"): the solid curve and node stay at
// the knob; the SILHOUETTE (the display's ghost pass) is the same response at the modulated value, exactly the curve the
// knob there would draw.
TEST_CASE("IS.9 response: the document is read again after a change on the EQ's track or to its cables, not after one elsewhere") {
  Alone a;
  a.show();
  doc::DocumentStore& st = a.st();
  const doc::TrackId other = run(st, doc::ops::createTrack(*st.current(), st.ids(), doc::TrackKind::Audio, {}, "Other")).tracks.at(0);
  const doc::DeviceId first = test_blocks::addModule(st, other, "eq"), second = test_blocks::addModule(st, other, "eq");
  const doc::DeviceId away = eqOf(*a.ctx.doc(), first).bands[0].at(1).gain, own = a.info().bands[0].at(1).gain;
  const auto turn = [&](doc::DeviceId d, double p) { REQUIRE(st.dispatch(doc::SetDeviceParam{d, std::string(doc::kValueParam), p}).ok()); };
  // The searches for blocks that a paint makes in the document: reading an EQ makes 29, the panel's controls some after any change.
  const auto paint = [&] {
    const uint64_t before = doc::deviceSearches();
    a.host->notifyChanged();
    a.d->step();
    return doc::deviceSearches() - before;
  };
  (void)paint();
  const uint64_t still = paint();  // (nothing changed)
  turn(away, 0.7);
  const uint64_t elsewhere = paint();
  turn(own, 0.8);
  const uint64_t here = paint();
  (void)run(st, doc::ops::deleteDevices(*st.current(), std::vector<doc::DeviceId>{second}));  // (its cables went)
  const uint64_t others = paint();
  REQUIRE(st.undo());
  const uint64_t back = paint();
  // A cable alone, from the other track into the EQ and out of it: its track is the same, what reaches it is not.
  const auto cable = [&](doc::DeviceId from, doc::DeviceId to, std::string param) {
    doc::Wire w;
    w.from = from, w.to = to, w.param = std::move(param);
    const doc::Track* same = doc::findTrackPtr(*st.current(), a.track);
    (void)run(st, doc::ops::connect(*st.current(), st.ids(), std::move(w)));
    REQUIRE(doc::findTrackPtr(*st.current(), a.track) == same);
    return paint();
  };
  const uint64_t into = cable(first, a.group, ""), out = cable(a.group, second, "");
  REQUIRE(st.undo());
  const uint64_t gone = paint();
  MESSAGE("searches: still " << still << ", elsewhere " << elsewhere << ", here " << here << ", cables elsewhere " << others << ", back " << back
                             << ", into it " << into << ", out of it " << out << ", gone " << gone);
  CHECK(still == 0);
  CHECK(elsewhere + 20 < here);
  for (const uint64_t n : {into, out, gone}) CHECK(elsewhere + 20 < n);
  // (A structural edit has the panel's own searches too: what is left out is the EQ's reading.)
  CHECK(others + 20 < into);
  CHECK(back + 20 < into);
  // … and what is shown is the document's: the own track's change is drawn.
  const float x = panel::test::drawnDb(a.element("response"), 100.0f).value();
  turn(own, 0.2);
  (void)paint();
  CHECK(std::fabs(panel::test::drawnDb(a.element("response"), 100.0f).value() - x) > 0.5f);
}

TEST_CASE("IS.9 response: put off, the display keeps the curve it had; nothing is prepared") {
  Alone a;
  a.show();
  GroupResponses& gr = a.ctx.groupResponses();
  const doc::DeviceId gain = a.info().bands[0].at(1).gain;
  const auto turn = [&](double p) { REQUIRE(a.st().dispatch(doc::SetDeviceParam{gain, std::string(doc::kValueParam), p}).ok()); };
  turn(0.9);
  a.host->notifyChanged();
  a.d->step();
  std::vector<float> was;
  for (float x = 20.0f; x < 300.0f; x += 20.0f) was.push_back(panel::test::drawnDb(a.element("response"), x).value());
  const uint64_t made = gr.preparations();
  (void)test_blocks::addModule(a.st(), a.track, "utility");  // (a structural revision)
  turn(0.2);
  gr.setPace(GroupResponses::Pace::None);
  for (int i = 0; i < 3; ++i) {
    a.host->notifyChanged();
    a.d->step();
  }
  size_t k = 0;
  for (float x = 20.0f; x < 300.0f; x += 20.0f) CHECK(panel::test::drawnDb(a.element("response"), x).value_or(-1000.0f) == was[k++]);
  CHECK(gr.preparations() == made);
  gr.setPace(GroupResponses::Pace::All);
  a.host->notifyChanged();
  a.d->step();
  CHECK(gr.preparations() == made + 1);
  bool moved = false;
  k = 0;
  for (float x = 20.0f; x < 300.0f; x += 20.0f) moved = moved || std::fabs(panel::test::drawnDb(a.element("response"), x).value() - was[k++]) > 1.0f;
  CHECK(moved);
}

TEST_CASE("bug-mod-ghost response: a band whose Frequency an LFO cable drives keeps its curve at the knob; its silhouette "
          "is the response where the modulation has it (no lowering), exactly as the knob there would draw") {
  Alone a;
  const doc::EqInfo e = a.info();
  const doc::BandInfo band = e.bands[0][1];  // the 400 Hz bell
  setUnits(a.st(), band.gain, 9.0);
  const doc::DeviceId lfo = test_blocks::addModule(a.st(), a.track, "lfo", doc::ops::kOffPath);
  run(a.st(), doc::ops::connectWire(*a.ctx.doc(), a.st().ids(), lfo, "y", band.frequency, std::string(doc::kValueParam)));
  a.show(1.0f);
  panel::Element& r = a.element("response");
  const uint32_t n = panel::test::responsePoints();
  auto drawn = [&](bool ghost) {
    std::vector<float> v(n);
    for (uint32_t k = 0; k < n; ++k) {
      const float x = panel::test::responseX(r, k);
      const std::optional<float> got = ghost ? panel::test::ghostDb(a.element("response"), x) : panel::test::drawnDb(a.element("response"), x);
      REQUIRE(got.has_value());
      v[k] = *got;
    }
    return v;
  };
  auto peakHz = [&](const std::vector<float>& v) {
    return panel::test::responseHz(static_cast<uint32_t>(std::max_element(v.begin(), v.end()) - v.begin()));
  };
  // The cable no longer blanks the curve: drawn, at the knob (no live modulation), equal to the band's own response
  // there; no ghost pass.
  const std::vector<float> still = drawn(false);
  for (const float x : still) REQUIRE(std::isfinite(x));
  CHECK(*std::max_element(still.begin(), still.end()) == doctest::Approx(9.0).epsilon(0.02));
  CHECK(peakHz(still) == doctest::Approx(400.0).epsilon(0.03));
  CHECK(a.face().stats().ghosts == 0);
  std::vector<double> hz;
  for (const uint32_t k : {0u, 200u, 400u, 523u, n - 1}) hz.push_back(panel::test::responseHz(k));
  const std::vector<double> want = groupDb(*a.ctx.doc(), e.chain[0], hz, a.ctx.sampleRate());
  for (size_t i = 0; i < hz.size(); ++i) {
    CAPTURE(hz[i]);
    CHECK(*panel::test::drawnDb(r, panel::test::responseX(r, std::array{0u, 200u, 400u, 523u, n - 1}[i])) ==
          doctest::Approx(want[i]).epsilon(1e-4).scale(1.0));
  }
  const float w = r.desc().w;
  CHECK(panel::test::nodeOf(r, band.group)->x == doctest::Approx(panel::test::axisT(400.0) * w).epsilon(0.01));
  // The host's live ring has the modulated Frequency at 2.5 kHz: the silhouette's peak goes there; the solid curve and
  // node stay at the knob's 400 Hz.
  GroupResponses& gr = a.ctx.groupResponses();
  const uint32_t lowerings = gr.lowerings();
  const dsp::Curve fc = *dev(*a.ctx.doc(), band.frequency).curve(doc::kValueParam);
  const auto posOf = [&](double v) { return static_cast<float>(dsp::curvePosition(fc, dsp::curveOutput(fc, v), 0.5)); };
  const doc::Binding fb = doc::controlBinding(band.frequency, std::string(doc::kValueParam));
  ui::ModulationRing ring;
  ring.active = true;
  ring.lo = posOf(150.0);
  ring.hi = posOf(4000.0);
  ring.current = posOf(2500.0);
  CHECK(a.face().target().setModulation(fb, ring));
  a.host->notifyChanged();
  a.d->step();
  CHECK(a.face().stats().ghosts >= 1);
  const std::vector<float> ghost = drawn(true);
  CHECK(peakHz(ghost) == doctest::Approx(2500.0).epsilon(0.03));
  CHECK(*std::max_element(ghost.begin(), ghost.end()) == doctest::Approx(9.0).epsilon(0.02));
  CHECK(peakHz(drawn(false)) == doctest::Approx(400.0).epsilon(0.03));
  CHECK(panel::test::nodeOf(a.element("response"), band.group)->x == doctest::Approx(panel::test::axisT(400.0) * w).epsilon(0.01));
  // It sweeps on: another live position, still no lowering (values only); the solid curve is not evaluated again.
  const uint64_t evals = gr.evaluations();
  ring.current = posOf(800.0);
  CHECK(a.face().target().setModulation(fb, ring));
  a.host->notifyChanged();
  a.d->step();
  CHECK(peakHz(drawn(true)) == doctest::Approx(800.0).epsilon(0.03));
  CHECK(peakHz(drawn(false)) == doctest::Approx(400.0).epsilon(0.03));
  CHECK(gr.lowerings() == lowerings);
  // (the silhouette's band; the solid curve is the cached one. Not — BR.G — its total on the shifted grid as well: the open wrapped
  // phase area's dense spans need its group delay, and a bell's phase turns that fast nowhere)
  CHECK(gr.evaluations() == evals + 1);
  // The silhouette at 800 Hz is exactly the curve with the knob itself at 800 Hz (the ring gone: stopped).
  const std::vector<float> live = drawn(true);
  setUnits(a.st(), band.frequency, 800.0);
  ring.active = false;
  CHECK(a.face().target().setModulation(fb, ring));
  a.host->notifyChanged();
  a.d->step();
  CHECK(a.face().stats().ghosts == 0);
  const std::vector<float> knob = drawn(false);
  for (uint32_t k = 0; k < n; k += 7) CHECK(knob[k] == doctest::Approx(live[k]).epsilon(1e-4).scale(1.0));
}

TEST_CASE("EQ.4b response: the curve stays after the EQ is opened and closed in the circuit view (real dispatch)") {
  bool midi = false;
  SUBCASE("an audio track") {}
  SUBCASE("a MIDI track, after its instrument") { midi = true; }
  CAPTURE(midi);
  EqUi u(midi);
  const doc::EqInfo e = u.info();
  setUnits(u.st(), e.bands[0][1].gain, 7.5);
  setUnits(u.st(), e.bands[0][2].gain, -6.0);
  u.d.step();
  std::vector<double> hz;
  const std::vector<uint32_t> ks = {60, 200, 400, 523, 700};
  for (const uint32_t k : ks) hz.push_back(panel::test::responseHz(k));
  auto checkCurve = [&] {
    u.d.step();
    panel::Element& r = u.element("response");
    const std::vector<double> want = groupDb(u.doc(), e.chain[0], hz, u.ctx.sampleRate());
    for (size_t i = 0; i < ks.size(); ++i) {
      CAPTURE(hz[i]);
      const std::optional<float> got = panel::test::drawnDb(r, panel::test::responseX(r, ks[i]));
      REQUIRE(got.has_value());
      CHECK(*got == doctest::Approx(want[i]).epsilon(1e-4).scale(1.0));
    }
    for (const doc::BandInfo& b : e.bands[0]) CHECK(u.ctx.groupResponses().get(b.group) != nullptr);
  };
  checkCurve();
  // The circuit view, as the app opens it (Open in Circuit View on the device), the EQ opened and closed there by a
  // double-click (its closed block; its title strip), then back to the Device view.
  REQUIRE(u.view().openInCircuitView(u.eq));
  auto* pv = findProjectPatch(*u.shell);
  REQUIRE(pv != nullptr);
  pv->setPushAnimated(false);
  u.d.advance(1.0);
  u.d.tree().layoutNow();
  u.d.step();
  pv->setGroupOpen(u.eq, true);
  u.d.advance(1.0);
  u.d.step();
  pv->setGroupOpen(u.eq, false);
  u.d.advance(1.0);
  u.d.step();
  {  // The closed EQ in the circuit: its panel face draws the same curve.
    const uint32_t mn = pv->patch().nodeOf(u.eq);
    REQUIRE(mn != project_patch::kNone);
    REQUIRE(mn < pv->scene().sceneNode.size());
    auto* f = dynamic_cast<panel::GroupPanelFace*>(pv->canvas().panelOn(pv->scene().sceneNode[mn]));
    REQUIRE(f != nullptr);
    (void)f->sync();
    panel::Element* r = elementOf(*f, "response");
    REQUIRE(r != nullptr);
    u.d.step();
    const std::vector<double> want = groupDb(u.doc(), e.chain[0], hz, u.ctx.sampleRate());
    for (size_t i = 0; i < ks.size(); ++i) {
      const std::optional<float> got = panel::test::drawnDb(*r, panel::test::responseX(*r, ks[i]));
      REQUIRE(got.has_value());
      CHECK(*got == doctest::Approx(want[i]).epsilon(1e-4).scale(1.0));
    }
  }
  pv->setShown(false, false);
  u.d.advance(1.0);
  u.d.tree().layoutNow();
  u.d.step();
  checkCurve();
}

TEST_CASE("EQ.4b phase: wrapped to ±180° by default; WRAP / UNWRAP unwraps (auto-scaled); the delay area apart (EQ.4d)") {
  EqUi u;
  const doc::EqInfo e = u.info();
  // A 16-stage high pass at 60 Hz: thousands of degrees unwrapped.
  run(u.st(), doc::ops::setBandType(u.doc(), e.bands[0][0].group, 1));
  run(u.st(), doc::ops::setBandStages(u.doc(), e.bands[0][0].group, 16));
  setUnits(u.st(), e.bands[0][0].frequency, 60.0);
  setUnits(u.st(), e.bands[0][2].gain, 9.0);
  u.d.step();
  panel::Element& ph = u.element("response");
  panel::PanelTarget& t = u.target();
  using Chip = panel::test::ResponseChip;
  // The chain's H at a few grid points (its own response on a fresh lowering).
  doc::LowerOptions lo;
  lo.library = &devLib().library();
  lo.devices = &devLib();
  lo.clipSlotOf = [](doc::TrackId) { return 0u; };
  auto low = doc::lower(u.doc(), lo);
  REQUIRE(low.ok());
  doc::GroupResponse gr;
  REQUIRE(gr.prepare(u.doc(), *low, devLib(), e.chain[0]).ok());
  const std::vector<uint32_t> ks = {40, 120, 300, 520, 700};
  std::vector<double> hz;
  for (const uint32_t k : ks) hz.push_back(panel::test::responseHz(k));
  std::vector<Cx> h(hz.size() * gr.inChannels() * gr.outChannels());
  gr.evaluate(hz, u.ctx.sampleRate(), h);
  auto xOf = [&](uint32_t k) { return ph.desc().w * static_cast<float>(k) / static_cast<float>(panel::test::responsePoints() - 1); };
  // Wrapped (the default): arg H in degrees, the scale ±180°.
  CHECK(!panel::test::phaseUnwrapped(ph, t));
  CHECK(panel::test::phaseScale(ph) == std::pair<double, double>{-180.0, 180.0});
  for (size_t i = 0; i < ks.size(); ++i) {
    CAPTURE(hz[i]);
    const double want = std::arg(h[i * gr.inChannels() * gr.outChannels()]) * 180.0 / 3.141592653589793;
    const float got = panel::test::phaseAt(ph, xOf(ks[i]));
    CHECK(got >= -180.0f);
    CHECK(got <= 180.0f);
    CHECK(std::fabs(std::remainder(got - want, 360.0)) < 0.01);
  }
  // The WRAP chip (real dispatch): unwrapped, auto-scaled over the cut's thousands of degrees; the same angles mod 360.
  u.d.click(u.at("response", panel::test::chip(ph, Chip::Wrap)));
  u.d.step();
  CHECK(panel::test::phaseUnwrapped(ph, t));
  const auto [lo1, hi1] = panel::test::phaseScale(ph);
  CHECK(hi1 - lo1 > 1000.0);
  for (size_t i = 0; i < ks.size(); ++i) {
    const double want = std::arg(h[i * gr.inChannels() * gr.outChannels()]) * 180.0 / 3.141592653589793;
    CHECK(std::fabs(std::remainder(panel::test::phaseAt(ph, xOf(ks[i])) - want, 360.0)) < 0.01);
  }
  // EQ.4d: the delay area opens beside it (its bar's chip); the phase stays unwrapped, the delay has its own scale.
  u.d.click(u.at("response", panel::test::chip(ph, Chip::Delay)));
  u.d.step();
  CHECK(panel::test::area(ph, 2)->open);
  CHECK(panel::test::phaseUnwrapped(ph, t));
  CHECK(panel::test::delayScale(ph).second > 0.0);
  // The WRAP chip wraps again.
  u.d.click(u.at("response", panel::test::chip(ph, Chip::Wrap)));
  u.d.step();
  CHECK(!panel::test::phaseUnwrapped(ph, t));
}

TEST_CASE("EQ.4c phase: a dotted wrap marker at each wrap of the wrapped curve, at the crossing; none unwrapped") {
  EqUi u;
  const doc::EqInfo e = u.info();
  run(u.st(), doc::ops::setBandType(u.doc(), e.bands[0][0].group, 1));
  run(u.st(), doc::ops::setBandStages(u.doc(), e.bands[0][0].group, 16));
  setUnits(u.st(), e.bands[0][0].frequency, 60.0);
  u.d.step();
  panel::Element& ph = u.element("response");
  panel::PanelTarget& t = u.target();
  REQUIRE(!panel::test::phaseUnwrapped(ph, t));
  // The reference: the chain's own H on a grid 8× finer than the strip's, unwrapped; each crossing of an odd multiple
  // of 180° (linear between samples) is one wrap, at its x on the axis.
  doc::LowerOptions lo;
  lo.library = &devLib().library();
  lo.devices = &devLib();
  lo.clipSlotOf = [](doc::TrackId) { return 0u; };
  auto low = doc::lower(u.doc(), lo);
  REQUIRE(low.ok());
  doc::GroupResponse gr;
  REQUIRE(gr.prepare(u.doc(), *low, devLib(), e.chain[0]).ok());
  const uint32_t n = (panel::test::responsePoints() - 1) * 8 + 1;
  std::vector<double> hz(n);
  for (uint32_t i = 0; i < n; ++i) hz[i] = panel::test::axisHz(static_cast<double>(i) / (n - 1));
  hz[0] = panel::test::responseHz(0);  // (as the strip: not DC itself, where a cut's H is 0)
  const size_t stride = gr.inChannels() * gr.outChannels();
  std::vector<Cx> h(n * stride);
  gr.evaluate(hz, u.ctx.sampleRate(), h);
  constexpr double kPi = 3.141592653589793;
  std::vector<float> want;
  double prev = std::arg(h[0]) * 180.0 / kPi, acc = prev;
  for (uint32_t i = 1; i < n; ++i) {
    const double a = std::arg(h[i * stride]) * 180.0 / kPi;
    const double next = acc + std::remainder(a - prev, 360.0);
    prev = a;
    // Odd multiples of 180° in (acc, next] or [next, acc).
    const double lo2 = std::min(acc, next), hi2 = std::max(acc, next);
    for (double m = std::ceil((lo2 - 180.0) / 360.0) * 360.0 + 180.0; m <= hi2; m += 360.0)
      if (m > lo2)
        want.push_back(ph.desc().w * static_cast<float>((i - 1 + (m - acc) / (next - acc)) / (n - 1)));
    acc = next;
  }
  const std::vector<float> got = panel::test::phaseWraps(ph);
  CAPTURE(want.size());
  REQUIRE(want.size() == 8);  // 16 two-pole stages: 16 × 180° = 2880° from DC to the top, eight wraps
  REQUIRE(got.size() == want.size());
  for (size_t i = 0; i < got.size(); ++i) {
    CAPTURE(i);
    CHECK(std::fabs(got[i] - want[i]) <= 1.0f);
  }
  // Unwrapped: no markers.
  u.d.click(u.at("response", panel::test::chip(ph, panel::test::ResponseChip::Wrap)));
  u.d.step();
  REQUIRE(panel::test::phaseUnwrapped(ph, t));
  CHECK(panel::test::phaseWraps(ph).empty());
}

TEST_CASE("EQ.4b strip and band panel: Q boxes read \"Q 0.71\", Stages boxes \"×16\"; other number boxes keep their readout") {
  Alone a;
  const doc::EqInfo e = a.info();
  run(a.st(), doc::ops::setBandType(*a.ctx.doc(), e.bands[0][0].group, 1));
  run(a.st(), doc::ops::setBandStages(*a.ctx.doc(), e.bands[0][0].group, 16));
  setUnits(a.st(), e.bands[0][1].q, 4.0);
  test_blocks::openStrip(a.st(), a.group);  // EQ.7
  a.show(1.0f);
  panel::GroupPanelFace& f = a.face();
  (void)f.sync();
  panel::PanelTarget& t = f.target();
  auto textOf = [&](doc::DeviceId block) -> std::string {
    for (size_t i = 0; i < f.elementCount(); ++i) {
      const panel::Element& x = f.element(i);
      if (x.desc().kind == "number" && x.binding() != nullptr && x.binding()->device == block) return panel::test::numberText(x, t).value_or("?");
    }
    return "none";
  };
  CHECK(textOf(e.bands[0][0].stages) == "\xC3\x97" "16");
  CHECK(textOf(e.bands[0][0].q) == "Q 0.71");
  CHECK(textOf(e.bands[0][1].q) == "Q 4.00");
  CHECK(textOf(e.bands[0][1].frequency) == "400 Hz");  // (the Frequency box: the control's own readout)
  // The lone band's own panel too.
  Alone b("eq_band");
  const doc::BandInfo bi = *doc::bandInfo(*b.ctx.doc(), b.group);
  run(b.st(), doc::ops::setBandType(*b.ctx.doc(), b.group, 0));
  run(b.st(), doc::ops::setBandStages(*b.ctx.doc(), b.group, 4));
  b.show(1.0f);
  panel::GroupPanelFace& g = b.face();
  (void)g.sync();
  std::vector<std::string> texts;
  for (size_t i = 0; i < g.elementCount(); ++i)
    if (g.element(i).desc().kind == "number") texts.push_back(panel::test::numberText(g.element(i), g.target()).value_or("?"));
  CHECK(std::find(texts.begin(), texts.end(), "Q 0.71") != texts.end());
  CHECK(std::find(texts.begin(), texts.end(), "\xC3\x97" "4") != texts.end());
  (void)bi;
}

TEST_CASE("EQ.4b response: with the app's lowering a structural edit lowers nothing here; the curve stays until the compile arrives") {
  Alone a;
  a.ctx.setLoweringProvided(true);
  // The app's compile (here: a lowering made by the test, handed over as the link does).
  auto compile = [&] {
    doc::LowerOptions lo;
    lo.library = &devLib().library();
    lo.devices = &devLib();
    lo.clipSlotOf = [](doc::TrackId) { return 0u; };
    auto low = doc::lower(*a.ctx.doc(), lo);
    REQUIRE(low.ok());
    a.ctx.setLowering(a.ctx.docSerial(), a.ctx.doc(), std::make_shared<const doc::LoweredProject>(std::move(*low)));
  };
  const doc::EqInfo e = a.info();
  setUnits(a.st(), e.bands[0][1].gain, 6.0);
  a.show(1.0f);
  GroupResponses& gr = a.ctx.groupResponses();
  panel::Element* r = &a.element("response");
  CHECK(gr.waiting());  // (nothing compiled yet: no curve)
  CHECK(std::isnan(*panel::test::drawnDb(*r, panel::test::responseX(*r, 400))));
  compile();
  a.host->notifyChanged();
  a.d->step();
  std::vector<double> hz;
  const std::vector<uint32_t> ks = {100, 300, 400, 523, 700};
  for (const uint32_t k : ks) hz.push_back(panel::test::responseHz(k));
  auto check = [&](const std::vector<double>& want) {
    r = &a.element("response");
    for (size_t i = 0; i < ks.size(); ++i)
      CHECK(*panel::test::drawnDb(*r, panel::test::responseX(*r, ks[i])) == doctest::Approx(want[i]).epsilon(1e-4).scale(1.0));
  };
  const std::vector<double> before = groupDb(*a.ctx.doc(), e.chain[0], hz, a.ctx.sampleRate());
  check(before);
  // A band added (structural): the next frames draw the previous curve (no lowering here) …
  run(a.st(), doc::ops::addBand(*a.ctx.doc(), a.st().ids(), a.group, 0, 4, 5000.0, 9.0));
  a.host->notifyChanged();
  a.d->step();
  CHECK(gr.waiting());
  check(before);
  // … a knob of a band it had still moves it …
  setUnits(a.st(), e.bands[0][1].gain, -4.0);
  a.host->notifyChanged();
  a.d->step();
  CHECK(*panel::test::drawnDb(*r, panel::test::responseX(*r, 400)) < -1.0f);
  // … and the compile of the new structure draws the new band.
  compile();
  a.host->notifyChanged();
  a.d->step();
  CHECK_FALSE(gr.waiting());
  check(groupDb(*a.ctx.doc(), e.chain[0], hz, a.ctx.sampleRate()));
  CHECK(gr.lowerings() == 0);
}

TEST_CASE("EQ.4 response: a node drags frequency and gain (one undo step); Shift is fine; a gainless type's y is Q") {
  EqUi u;
  doc::BandInfo bell = u.info().bands[0][1];  // 400 Hz
  const size_t h0 = u.history();
  // A click selects (nothing recorded).
  u.d.click(u.node(bell.group));
  u.d.step();
  CHECK(u.target().selectedGroup() == bell.group);
  CHECK(u.history() == h0);
  // A drag right and up: higher, louder; one step.
  const Vec2 n = u.node(bell.group);
  u.d.drag(n, {n.x + 60.0f, n.y - 30.0f}, 6);
  u.d.step();
  CHECK(u.history() == h0 + 1);
  const double f1 = units(u.doc(), bell.frequency), g1 = units(u.doc(), bell.gain);
  CHECK(f1 > 450.0);
  CHECK(g1 > 1.0);
  REQUIRE(u.ctx.undo());
  CHECK(units(u.doc(), bell.frequency) == doctest::Approx(400.0).epsilon(1e-3));
  CHECK(units(u.doc(), bell.gain) == doctest::Approx(0.0).scale(1.0).epsilon(1e-3));
  // Shift: the same travel moves it a tenth as far.
  const Vec2 n2 = u.node(bell.group);
  u.d.drag(n2, {n2.x + 60.0f, n2.y - 30.0f}, 6, mod::kShift);
  u.d.step();
  const double f2 = units(u.doc(), bell.frequency), g2 = units(u.doc(), bell.gain);
  CHECK(f2 > 400.0);
  CHECK(std::log(f2 / 400.0) < 0.25 * std::log(f1 / 400.0));
  CHECK(g2 < 0.25 * g1);
  REQUIRE(u.ctx.undo());
  // A High Pass (no gain): y turns Q, the gain stays.
  doc::BandInfo low = u.info().bands[0][0];
  run(u.st(), doc::ops::setBandType(u.doc(), low.group, 1));
  const double q0 = units(u.doc(), low.q), lg0 = units(u.doc(), low.gain);
  const size_t h1 = u.history();
  const Vec2 m = u.node(low.group);
  u.d.drag(m, {m.x, m.y - 40.0f}, 6);
  u.d.step();
  CHECK(u.history() == h1 + 1);
  CHECK(units(u.doc(), low.q) > q0 * 1.2);
  CHECK(units(u.doc(), low.gain) == doctest::Approx(lg0));
}

namespace {
// Two strokes in one band of the EQ on track `t`: one that glides from 300 to 600 Hz (-9 dB), one at 500 Hz (-3 dB).
doc::DeviceId paintTwo(doc::DocumentStore& st, doc::TrackId t, doc::DeviceId eq) {
  constexpr double kBeat = static_cast<double>(kPpq);
  const auto stroke = [&](double beat, double from, double to, double db) {
    doc::BrushMask m(doc::EqBrush{kBeat, 1.0, 1.0, db});
    for (int k = 0; k <= 12; ++k) m.moveTo((beat + k / 3.0) * kBeat, from * std::pow(to / from, k / 12.0));
    run(st, doc::ops::paintStroke(*st.current(), st.ids(), doc::PaintTarget{t, eq}, doc::fitBrush(m)));
  };
  stroke(8.0, 300.0, 600.0, -9.0);
  stroke(24.0, 500.0, 500.0, -3.0);
  const std::vector<doc::PaintedStroke> all = doc::paintedStrokes(*doc::paintEq(*st.current(), {t, eq}));
  REQUIRE(all.size() == 2);
  REQUIRE(all[0].parts.size() == 1);
  REQUIRE(all[1].parts.size() == 1);
  REQUIRE(all[0].parts[0].band == all[1].parts[0].band);
  return all[0].parts[0].band;
}
// What the lane of value block `block` has at tick `at`, in its units; none: no lane.
std::optional<double> laneAt(const EqUi& u, doc::DeviceId block, Ticks at) {
  const doc::ParamRef ref = doc::ParamRef::device(block, std::string(doc::kValueParam));
  for (const doc::LanePtr& l : doc::findTrackPtr(u.doc(), u.track)->lanes)
    if (l->param == ref)
      return dsp::evalCurveUnits(*dev(u.doc(), block).curve(doc::kValueParam),
                                 AutomationFollow::valueAt({ref, std::string(doc::kValueParam), l}, static_cast<double>(at), 0.0));
  return std::nullopt;
}
// The dB of bell `b` at `hz` with what its lanes have at tick `at`.
double groupBell(const EqUi& u, const doc::BandInfo& b, Ticks at, double hz) {
  auto p = std::make_shared<doc::DocumentStore>();
  p->reset(u.ctx.doc());
  setUnits(*p, b.frequency, *laneAt(u, b.frequency, at));
  setUnits(*p, b.gain, *laneAt(u, b.gain, at));
  return groupDb(*p->current(), b.group, {hz}, 48000.0)[0];
}
// The playhead at `at`, the song stopped.
void locate(EqUi& u, Ticks at) {
  u.port.setPlayheadTick(at);
  u.view().applyAutomation();
  u.d.step();
}
// … where the strokes of the band whose gain is `gain` do the most: what their controls show is what turning them goes by.
void locateMost(EqUi& u, doc::DeviceId gain) {
  const doc::ParamRef ref = doc::ParamRef::device(gain, std::string(doc::kValueParam));
  Ticks at = 0;
  double most = 0.0;
  for (const doc::LanePtr& l : doc::findTrackPtr(u.doc(), u.track)->lanes)
    if (l->param == ref)
      for (const auto& x : l->points)
        if (const double db = std::fabs(*laneAt(u, gain, x.tick)); db > most) most = db, at = x.tick;
  REQUIRE(most > 1.0);
  locate(u, at);
}
// (the band and the numbers of every part, too)
bool alike(const std::vector<doc::PaintedStroke>& a, const std::vector<doc::PaintedStroke>& b) {
  return std::equal(a.begin(), a.end(), b.begin(), b.end(), [](const doc::PaintedStroke& x, const doc::PaintedStroke& y) { return x.same(y) && x.parts == y.parts; });
}
}  // namespace

TEST_CASE("EQ panel: an automated band goes where its lanes have it at the playhead, playing and stopped, here and in the circuit") {
  EqUi u;
  const doc::DeviceId band = paintTwo(u.st(), u.track, u.eq);
  const doc::BandInfo painted = *doc::bandInfo(u.doc(), band);
  // … and one of the user's own, its Gain and Frequency drawn by hand: -6 to 9 dB, 2 to 8 kHz over 32 beats.
  const doc::BandInfo own = u.info().bands[0][1];
  for (const auto& [block, from, to] : {std::tuple{own.gain, -6.0, 9.0}, std::tuple{own.frequency, 2000.0, 8000.0}}) {
    const dsp::Curve& c = *dev(u.doc(), block).curve(doc::kValueParam);
    auto l = std::make_shared<doc::AutomationLane>();
    l->id = u.st().ids().lane(), l->param = doc::ParamRef::device(block, std::string(doc::kValueParam)), l->paramName = std::string(doc::kValueParam);
    l->points.push_back({0, static_cast<float>(dsp::curvePosition(c, dsp::curveOutput(c, from), 0.5)), 0.0f, u.st().ids().breakpoint()});
    l->points.push_back({32 * kPpq, static_cast<float>(dsp::curvePosition(c, dsp::curveOutput(c, to), 0.5)), 0.0f, u.st().ids().breakpoint()});
    REQUIRE(u.st().dispatch(doc::AddAutomationLane{u.track, l}).ok());
  }
  REQUIRE(u.ctx.openProjectCircuit(u.track, u.eq));
  u.d.advance(1.0);
  project_patch::ProjectPatchView* circuit = findProjectPatch(*u.shell);
  REQUIRE(circuit != nullptr);
  const auto inCircuit = [&]() -> panel::GroupPanelFace& {
    project_patch::ProjectCanvas& c = circuit->canvas();
    for (size_t i = 0; i < c.panelCount(); ++i)
      if (auto* g = dynamic_cast<panel::GroupPanelFace*>(&c.panelAt(i)); g != nullptr && g->owner() == u.eq && elementOf(*g, "response") != nullptr) return *g;
    FAIL("the EQ's panel is not in the circuit");
    return dynamic_cast<panel::GroupPanelFace&>(c.panelAt(0));
  };
  const auto check = [&](Ticks at) {
    CAPTURE(static_cast<double>(at) / kPpq);
    u.d.step();
    for (const bool there : {false, true}) {
      CAPTURE(there);
      panel::GroupPanelFace& f = there ? inCircuit() : *u.host().panelFace();
      const panel::Element& e = *elementOf(f, "response");
      for (const doc::BandInfo& b : {painted, own}) {
        const double hz = *laneAt(u, b.frequency, at), db = *laneAt(u, b.gain, at);
        const Vec2 want{static_cast<float>(panel::test::axisT(hz)) * e.desc().w, *panel::test::yOfDb(e, db)}, is = *panel::test::nodeOf(e, b.group);
        CHECK(std::fabs(is.x - want.x) < 0.1f);
        CHECK(std::fabs(is.y - want.y) < 0.1f);
        const doc::Binding g = doc::controlBinding(b.gain, std::string(doc::kValueParam));
        CHECK(dsp::evalCurveUnits(f.target().info(g).curve, f.target().position(g)) == doctest::Approx(db).epsilon(1e-4));  // the fader, its number
      }
      // The curve with them: what the two bells and the flat rest of it make.
      const double hz = *laneAt(u, painted.frequency, at), db = *laneAt(u, painted.gain, at) + groupBell(u, own, at, hz);
      CHECK(*panel::test::drawnDb(e, static_cast<float>(panel::test::axisT(hz)) * e.desc().w) == doctest::Approx(db).epsilon(0.02).scale(3.0));
    }
  };
  // Stopped: the start marker's place, in a stroke, between the two, in the other, after them.
  for (const double beat : {0.0, 8.7, 10.0, 11.1, 18.0, 26.0, 40.0}) {
    u.port.setPlayheadTick(static_cast<Ticks>(beat * kPpq));
    u.view().applyAutomation();
    circuit->applyAutomation();
    check(static_cast<Ticks>(beat * kPpq));
  }
  CHECK(std::fabs(*laneAt(u, painted.gain, 18 * kPpq)) < 1e-3);  // (0 dB between them)
  CHECK(*laneAt(u, painted.gain, 10 * kPpq) < -5.0);
  // While it plays, by the views' own timers.
  u.ctx.togglePlay();
  for (const double beat : {8.2, 9.3, 10.4, 25.0}) {
    u.port.setPlayheadTick(static_cast<Ticks>(beat * kPpq));
    u.d.advance(0.1);
    check(u.port.playhead().tick);
  }
  u.ctx.togglePlay();
}

TEST_CASE("EQ panel: a painted band is taken hold of where the playhead has it, and all of its strokes change together") {
  EqUi u;
  const doc::DeviceId band = paintTwo(u.st(), u.track, u.eq);
  const doc::BandInfo b = *doc::bandInfo(u.doc(), band);
  const auto strokes = [&] { return doc::paintedStrokes(*doc::paintEq(u.doc(), {u.track, u.eq})); };
  const std::vector<doc::PaintedStroke> before = strokes();
  // In the rise of the first stroke, in the second one (not where the band does the most), and where they do nothing.
  for (const double beat : {8.8, 26.0, 18.0}) {
    CAPTURE(beat);
    const Ticks at = static_cast<Ticks>(beat * kPpq);
    const float down = beat == 26.0 ? 6.0f : 12.0f;  // (from -3 dB each pixel is three times as much where the band does the most)
    locate(u, at);
    const double hz0 = *laneAt(u, b.frequency, at), db0 = *laneAt(u, b.gain, at);
    const Vec2 n = u.node(band);
    // Taken and moved by a pixel, it is a pixel away, and the strokes are nearly as they were.
    u.d.move(n);
    u.d.down(n);
    u.d.move({n.x + 6.0f, n.y});
    u.d.move({n.x + 1.0f, n.y + 1.0f});
    u.d.step();
    const Vec2 near = u.node(band);
    CHECK(std::fabs(near.x - n.x - 1.0f) < 0.6f);
    CHECK(std::fabs(near.y - n.y - 1.0f) < 0.6f);
    CHECK(strokes()[0].parts[0].hz / before[0].parts[0].hz == doctest::Approx(1.0).epsilon(0.03));
    CHECK(std::fabs(strokes()[0].parts[0].db - before[0].parts[0].db) < (beat == 26.0 ? 2.0 : 1.5));
    // … further, and it stays in the hand; the strokes go as far as it does.
    u.d.move({n.x + 30.0f, n.y + down});
    u.d.step();
    const Vec2 far = u.node(band);
    CHECK(std::fabs(far.x - n.x - 30.0f) < 1.5f);
    CHECK(std::fabs(far.y - n.y - down) < 1.5f);
    u.d.up({n.x + 30.0f, n.y + down});
    u.d.step();
    const std::vector<doc::PaintedStroke> after = strokes();
    REQUIRE(after.size() == 2);
    const double higher = after[0].parts[0].hz / before[0].parts[0].hz, deeper = after[0].parts[0].db / before[0].parts[0].db;
    CHECK(higher > 1.05);
    CHECK(deeper > 1.02);
    CHECK(after[1].parts[0].hz / before[1].parts[0].hz == doctest::Approx(higher).epsilon(1e-3));
    CHECK(after[1].parts[0].db / before[1].parts[0].db == doctest::Approx(deeper).epsilon(1e-3));
    CHECK(*laneAt(u, b.frequency, at) / hz0 == doctest::Approx(higher).epsilon(1e-2));
    // Let go, it is where its strokes have it: in one of them, where it was let go of; where they do nothing, at 0 dB again.
    if (beat == 18.0) CHECK(std::fabs(u.node(band).y - n.y) < 0.6f);
    else {
      CHECK(std::fabs(u.node(band).y - n.y - down) < 1.5f);
      CHECK(*laneAt(u, b.gain, at) / db0 == doctest::Approx(deeper).epsilon(2e-2));
    }
    CHECK(u.ctx.automationOverrides().empty());
    REQUIRE(u.ctx.undo());
    CHECK(alike(strokes(), before));
  }
  // Where a painted band does nothing only its dot is taken hold of: a double click beside it makes a band, as anywhere on the line.
  locate(u, 18 * kPpq);
  const size_t bands = u.info().bands[0].size();
  const Vec2 n = u.node(band);
  u.d.doubleClick({n.x + 9.0f, n.y});
  u.d.step();
  CHECK(u.info().bands[0].size() == bands + 1);
}

TEST_CASE("EQ panel: a painted band's node under the playhead where it does the most; dragged, all of its strokes change together") {
  EqUi u;
  const doc::DeviceId band = paintTwo(u.st(), u.track, u.eq);
  locateMost(u, doc::bandInfo(u.doc(), band)->gain);
  const auto strokes = [&] { return doc::paintedStrokes(*doc::paintEq(u.doc(), {u.track, u.eq})); };
  const std::vector<doc::PaintedStroke> before = strokes();
  const Vec2 n = u.node(band), want = u.point(before[0].parts[0].hz, before[0].parts[0].db);
  CHECK(std::fabs(n.x - want.x) < 1.0f);
  CHECK(std::fabs(n.y - want.y) < 1.0f);
  // Right and down: every stroke higher and deeper by the same, where it was in the song; one step, nothing switched off.
  const size_t h0 = u.history();
  u.d.drag(n, {n.x + 40.0f, n.y + 15.0f}, 6);
  u.d.step();
  CHECK(u.history() == h0 + 1);
  CHECK(u.st().undoLabel() == "Move Band");
  CHECK(u.ctx.automationOverrides().empty());
  CHECK(u.ctx.status() == doc::ops::kStrokesTurned);
  const std::vector<doc::PaintedStroke> after = strokes();
  REQUIRE(after.size() == before.size());
  const double higher = after[0].parts[0].hz / before[0].parts[0].hz, deeper = after[0].parts[0].db / before[0].parts[0].db;
  CHECK(higher > 1.05);
  CHECK(deeper > 1.05);
  for (size_t i = 0; i < after.size(); ++i) {
    CHECK(after[i].same(before[i]));
    CHECK(after[i].parts[0].hz / before[i].parts[0].hz == doctest::Approx(higher).epsilon(1e-3));
    CHECK(after[i].parts[0].db / before[i].parts[0].db == doctest::Approx(deeper).epsilon(1e-3));
  }
  const Vec2 there = u.node(band);
  CHECK(std::fabs(there.x - n.x - 40.0f) < 1.5f);
  CHECK(std::fabs(there.y - n.y - 15.0f) < 1.5f);
  REQUIRE(u.ctx.undo());
  CHECK(alike(strokes(), before));
  // Up through 0 dB and back to where it was in one drag: as it was, exactly.
  const doc::Snapshot start = u.ctx.doc();
  u.d.move(n);
  u.d.down(n);
  u.d.move({n.x, n.y - 200.0f});
  u.d.step();
  CHECK(strokes()[0].parts[0].db > 0.0);
  u.d.move(n);
  u.d.up(n);
  u.d.step();
  CHECK(alike(strokes(), before));
  // The wheel: their Q. A double click changes nothing (0 dB would remove them) and says so.
  const double q = strokes()[1].parts[0].q;
  u.d.move(n);
  u.d.wheel(n, 1.0f);
  u.d.advance(panel::PanelHost::kWheelRunSeconds + 0.1);
  CHECK(strokes()[1].parts[0].q > q);
  const doc::Snapshot now = u.ctx.doc();
  u.d.doubleClick(u.node(band));
  u.d.step();
  CHECK(u.ctx.doc() == now);
  CHECK(u.ctx.status().find("no default") != std::string::npos);
  CHECK(u.ctx.automationOverrides().empty());
  // One of the user's own at the same place is taken first.
  const doc::BandInfo own = u.info().bands[0][1];
  setUnits(u.st(), own.frequency, strokes()[0].parts[0].hz);
  setUnits(u.st(), own.gain, strokes()[0].parts[0].db);
  u.d.step();
  u.d.click(u.node(own.group));
  CHECK(u.target().selectedGroup() == own.group);
}

TEST_CASE("EQ panel: the strip's knobs of a painted band turn all of its strokes; switched off, they are knobs again") {
  EqUi u;
  const doc::DeviceId band = paintTwo(u.st(), u.track, u.eq);
  const doc::BandInfo b = *doc::bandInfo(u.doc(), band);
  const auto strokes = [&] { return doc::paintedStrokes(*doc::paintEq(u.doc(), {u.track, u.eq})); };
  panel::PanelTarget& t = u.target();
  const doc::Binding gain = doc::controlBinding(b.gain, std::string(doc::kValueParam)), hz = doc::controlBinding(b.frequency, std::string(doc::kValueParam));
  const dsp::Curve& db = *dev(u.doc(), b.gain).curve(doc::kValueParam);
  locateMost(u, b.gain);
  CHECK(dsp::evalCurveUnits(db, t.position(gain)) == doctest::Approx(strokes()[0].parts[0].db).epsilon(1e-4));
  // … and what a host shows on it, as on every automated control; where none does, what its strokes do the most.
  const double stands = t.position(gain);
  CHECK(t.showPosition(gain, 0.5));
  CHECK(t.position(gain) == 0.5);
  CHECK(t.showPosition(gain, std::nullopt));
  CHECK(dsp::evalCurveUnits(db, t.position(gain)) == doctest::Approx(strokes()[0].parts[0].db).epsilon(1e-4));
  CHECK(t.showPosition(gain, stands));
  const double first = strokes()[0].parts[0].db, second = strokes()[1].parts[0].db;
  t.begin(gain, "Panel Slider");
  for (const double to : {0.45, 0.55, 0.5 - 6.0 / 48.0}) t.setPosition(gain, to);
  t.end();
  CHECK(strokes()[0].parts[0].db == doctest::Approx(-6.0).epsilon(1e-3));
  CHECK(strokes()[1].parts[0].db == doctest::Approx(second * -6.0 / first).epsilon(0.02));
  CHECK(u.st().undoLabel() == "Change Gain");
  t.setOnce(hz, t.position(hz) + 0.05, "Panel Key");
  CHECK(u.st().undoLabel() == "Change Frequency");
  CHECK(u.ctx.automationOverrides().empty());
  // Its automation switched off (a change that came from elsewhere): the knobs are heard, so the knobs turn.
  run(u.st(), doc::ops::setDeviceParam(u.doc(), b.gain, std::string(doc::kValueParam), 0.6));
  REQUIRE(u.ctx.automationOverrides().size() == 1);
  CHECK(t.position(gain) == doctest::Approx(0.6));
  const std::vector<doc::PaintedStroke> kept = strokes();
  t.setOnce(gain, 0.7, "Panel Key");
  CHECK(alike(strokes(), kept));
  CHECK(dev(u.doc(), b.gain).param(doc::kValueParam)->value == doctest::Approx(0.7));
  u.ctx.reenableAutomation();
  CHECK(dsp::evalCurveUnits(db, t.position(gain)) == doctest::Approx(-6.0).epsilon(1e-3));
}

TEST_CASE("EQ panel: a stroke that is still being worked out turns with the others") {
  EqUi u;
  const doc::DeviceId band = paintTwo(u.st(), u.track, u.eq);
  const doc::BandInfo b = *doc::bandInfo(u.doc(), band);
  const auto strokes = [&] { return doc::paintedStrokes(*doc::paintEq(u.doc(), {u.track, u.eq})); };
  panel::PanelTarget& t = u.target();
  const doc::Binding gain = doc::controlBinding(b.gain, std::string(doc::kValueParam));
  locateMost(u, b.gain);
  test_support::FakeLateEdits late(u.st());
  const auto paintLate = [&](double beat, double db) {  // (never the deepest: that is what the controls say)
    doc::BrushMask m(doc::EqBrush{static_cast<double>(kPpq), 1.0, 1.0, db});
    for (int k = 0; k <= 12; ++k) m.moveTo((beat + k / 3.0) * kPpq, 500.0);
    auto e = doc::ops::paintStroke(u.doc(), u.st().ids(), doc::PaintTarget{u.track, u.eq}, doc::fitBrush(m));
    REQUIRE(e.ok());
    late.add(e->command);
  };
  // Half of what they were, by the wheel (a gesture) and by a key (none): no press has brought the late one in before.
  const auto last = [&](size_t count) {
    const std::vector<doc::PaintedStroke> is = strokes();
    REQUIRE(is.size() == count);
    for (const doc::PaintedStroke& x : is) CHECK(x.parts.at(0).band == band);
    return is.back().parts.at(0).db;
  };
  const double to = 0.5 + 0.5 * (t.position(gain) - 0.5);
  paintLate(40.0, -6.0);
  t.begin(gain, "Panel Wheel");
  t.setPosition(gain, to);
  t.end();
  CHECK(last(3) == doctest::Approx(-3.0).epsilon(0.03));
  paintLate(56.0, -3.0);
  t.setOnce(gain, 0.5 + 0.5 * (t.position(gain) - 0.5), "Panel Key");
  CHECK(last(4) == doctest::Approx(-1.5).epsilon(0.03));
}

TEST_CASE("EQ panel: a control that is hidden follows its lane, and has its own value again when the lane goes") {
  EqUi u;
  const doc::BandInfo b = u.info().bands[0][1];
  const doc::Binding gain = doc::controlBinding(b.gain, std::string(doc::kValueParam));
  const double own = u.target().position(gain);
  auto l = std::make_shared<doc::AutomationLane>();
  l->id = u.st().ids().lane(), l->param = doc::ParamRef::device(b.gain, std::string(doc::kValueParam)), l->paramName = std::string(doc::kValueParam);
  l->points.push_back({0, 0.75f, 0.0f, u.st().ids().breakpoint()});
  REQUIRE(u.st().dispatch(doc::AddAutomationLane{u.track, l}).ok());
  u.d.step();
  CHECK(u.target().position(gain) == doctest::Approx(0.75));
  const auto shows = [&] {
    bool is = false;
    u.host().visitControls([&](const doc::Binding& x, const IRect&) { is = is || x == gain; });
    return is;
  };
  REQUIRE(shows());
  run(u.st(), doc::ops::setBandType(u.doc(), b.group, 0));  // (a pass filter has no gain)
  u.d.step();
  REQUIRE_FALSE(shows());
  CHECK(u.target().position(gain) == doctest::Approx(0.75));  // … but its curve may read it
  REQUIRE(u.st().dispatch(doc::RemoveAutomationLane{u.track, l->id}).ok());
  u.d.step();
  CHECK(u.target().position(gain) == doctest::Approx(own));
}

// VS.27: the Device view finds the automated controls of a frame in one visit, and a painted EQ has fifty. Which controls a panel has,
// and which it shows, turns on what the edits below change: whatever they do, after the next frame every shown control with a
// lane stands on it, every other one at its own value, and every mark is where a fresh lookup of its control finds it.
TEST_CASE("EQ panel: the automated controls are found again after every edit that shows, hides, makes or removes some") {
  uint32_t shown = 0, moves = 0, hidden = 0;
  for (uint32_t seed = 1; seed <= 3; ++seed) {
    EqUi u;
    std::mt19937 rng(seed);
    const auto any = [&](uint32_t n) { return static_cast<uint32_t>(rng() % n); };
    const auto some = [&](double a, double b) { return a + (b - a) * static_cast<double>(any(10001)) / 10000.0; };
    const doc::DeviceId eqs[2] = {u.eq, test_blocks::addModule(u.st(), u.track, "eq")};
    const doc::TrackId other = run(u.st(), doc::ops::createTrack(u.doc(), u.st().ids(), doc::TrackKind::Audio, {}, "Other")).tracks.at(0);
    const auto anyEq = [&] { return eqs[any(2)]; };
    const auto anyBand = [&]() -> std::optional<doc::BandInfo> {
      const doc::EqInfo e = eqOf(u.doc(), anyEq());
      const std::vector<doc::BandInfo>& b = e.bands[any(2)].empty() ? e.bands[0] : e.bands[1];
      return b.empty() ? std::nullopt : std::optional<doc::BandInfo>(b[any(static_cast<uint32_t>(b.size()))]);
    };
    const auto anyBlock = [&]() -> doc::DeviceId {
      const doc::EqInfo e = eqOf(u.doc(), anyEq());
      const std::optional<doc::BandInfo> b = anyBand();
      if (!b || any(8) == 0) return any(2) == 0 ? e.output : e.editChain;
      const doc::DeviceId ids[] = {b->type, b->type, b->frequency, b->q, b->gain, b->stages, b->threshold, b->ratio, b->attack};
      const doc::DeviceId d = ids[any(9)];
      return d.valid() ? d : b->gain;
    };
    const auto put = [&](const doc::ops::EditResult& e) {  // (refused: nothing changes)
      if (e.ok()) (void)u.st().dispatch(e->command);
    };
    // Whether every host of the frames shows what a fresh search of its controls says it has to.
    const auto check = [&](const std::string& after) {
      const Ticks at = u.port.playhead().tick;
      const doc::Track& t = *doc::findTrackPtr(u.doc(), u.track);
      for (const doc::DeviceId eq : eqs) {
        device_chain::FrameBase* f = nullptr;
        const std::function<void(Widget&)> look = [&](Widget& w) {
          if (auto* is = dynamic_cast<device_chain::FrameBase*>(&w); is != nullptr && is->id() == eq) f = is;
          for (size_t i = 0; f == nullptr && i < w.childCount(); ++i) look(w.child(i));
        };
        look(u.view());
        REQUIRE(f != nullptr);
        std::vector<panel::PanelHost*> hosts;
        f->hosts(hosts);
        std::map<std::pair<uint32_t, std::string>, IRect> controls;
        for (panel::PanelHost* h : hosts) {
          std::vector<doc::Binding> bs;
          h->visitControls([&](const doc::Binding& b, const IRect& r) {
            if (b.meta.empty() && controls.emplace(std::pair{b.device.value, b.name}, r).second) bs.push_back(b);
          });
          for (const doc::Binding& b : bs) {
            const doc::ParamRef ref = doc::ParamRef::device(b.device, b.name);
            doc::LanePtr lane;
            for (const doc::LanePtr& l : t.lanes)
              if (l->param == ref) lane = l;
            std::optional<double> want;
            if (lane != nullptr && !u.ctx.automationOverridden(ref)) want = AutomationFollow::valueAt({ref, b.name, lane}, static_cast<double>(at), 0.0);
            CHECK_MESSAGE(!h->panelFace()->target().showPosition(b, want), after << ": a control of block " << b.device.value << (lane != nullptr ? " with a lane" : " without a lane") << " stood elsewhere");
            shown += want.has_value();
          }
        }
        const std::vector<std::optional<IRect>> marks = f->automatedRects();
        REQUIRE(marks.size() == f->automated().size());
        for (size_t i = 0; i < marks.size(); ++i) {
          const auto c = controls.find({f->automated()[i].device.value, f->automated()[i].param});
          CHECK_MESSAGE(marks[i].has_value() == (c != controls.end()), after);
          if (marks[i] && c != controls.end()) CHECK_MESSAGE(*marks[i] == c->second, after);
          hidden += !marks[i].has_value();
        }
      }
    };
    for (uint32_t k = 0; k < 60; ++k) {
      std::string did;
      switch (any(15)) {
        case 0:
        case 1:
        case 2: {
          did = "a lane";
          const doc::DeviceId block = anyBlock();
          const doc::ParamRef ref = doc::ParamRef::device(block, std::string(doc::kValueParam));
          const doc::Track& t = *doc::findTrackPtr(u.doc(), u.track);
          if (std::any_of(t.lanes.begin(), t.lanes.end(), [&](const doc::LanePtr& l) { return l->param == ref; })) break;
          auto l = std::make_shared<doc::AutomationLane>();
          l->id = u.st().ids().lane(), l->param = ref, l->paramName = std::string(doc::kValueParam);
          for (Ticks at = 0; at < 8 * kPpq; at += kPpq) l->points.push_back({at, static_cast<float>(some(0, 1)), 0.0f, u.st().ids().breakpoint()});
          (void)u.st().dispatch(doc::AddAutomationLane{u.track, l});
          break;
        }
        case 3: {
          did = "a lane removed";
          const doc::Track& t = *doc::findTrackPtr(u.doc(), u.track);
          if (!t.lanes.empty()) (void)u.st().dispatch(doc::RemoveAutomationLane{u.track, t.lanes[any(static_cast<uint32_t>(t.lanes.size()))]->id});
          break;
        }
        case 4: did = "a value"; put(doc::ops::setDeviceParam(u.doc(), anyBlock(), std::string(doc::kValueParam), some(0, 1))); break;
        case 5:
          did = "a type";
          if (const auto b = anyBand()) put(doc::ops::setBandType(u.doc(), b->group, any(8)));
          break;
        case 6:
          did = "on or off";
          if (const auto b = anyBand()) put(doc::ops::setBandBypass(u.doc(), b->group, any(2) == 0));
          break;
        case 7:
          did = "dynamic or static";
          if (const auto b = anyBand()) put(doc::ops::setBandDynamic(u.doc(), u.st().ids(), b->group, !b->isDynamic));
          break;
        case 8: did = "the mode"; put(doc::ops::setEqMode(u.doc(), u.st().ids(), anyEq(), static_cast<doc::EqMode>(any(3)))); break;
        case 9: did = "a new band"; put(doc::ops::addBand(u.doc(), u.st().ids(), anyEq(), any(2), any(8), some(40, 12000), some(-12, 12))); break;
        case 10:
          did = "a band removed";
          if (const auto b = anyBand()) put(doc::ops::removeBand(u.doc(), u.st().ids(), b->group));
          break;
        case 11: {
          did = "a stroke";
          doc::BrushMask m(doc::EqBrush{static_cast<double>(kPpq), 0.6, 1.0, any(2) == 0 ? -6.0 : 5.0});
          const double beat = some(2, 40);
          for (int i = 0; i <= 8; ++i) m.moveTo((beat + i / 3.0) * kPpq, some(80, 9000));
          put(doc::ops::paintStroke(u.doc(), u.st().ids(), doc::PaintTarget{u.track, anyEq()}, doc::fitBrush(m)));
          break;
        }
        case 12:
          did = "undo, redo";
          for (uint32_t i = any(4); i-- > 0;) (void)u.ctx.undo();
          for (uint32_t i = any(3); i-- > 0;) (void)u.ctx.redo();
          break;
        case 13:
          did = "another track and back";
          u.ctx.setSelectedTrack(other);
          u.d.advance(0.05);
          u.ctx.setSelectedTrack(u.track);
          u.d.advance(0.05);
          break;
        case 14: did = "re-enabled"; u.ctx.reenableAutomation(); break;
      }
      u.d.advance(0.05);
      check("seed " + std::to_string(seed) + ", step " + std::to_string(k) + ", " + did);
      // The playhead elsewhere, as the timer finds it while the song plays (an automated Type shows and hides others).
      u.port.setPlayheadTick(static_cast<Ticks>(some(0, 45) * kPpq));
      u.view().applyAutomation();
      check("seed " + std::to_string(seed) + ", step " + std::to_string(k) + ", the playhead");
      ++moves;
    }
  }
  CHECK(moves == 180);
  CHECK(shown > 2000);
  CHECK(hidden > 100);
}

TEST_CASE("BR.G device view: at the Shell's default height the EQ's panel shows 1:1 (was ~0.4); a node drags (real dispatch)") {
  // The bug report's window (1920 × 1009) and the Shell's default Device view height.
  EqUi u(false, {1920.0f, 1009.0f}, -1.0f);
  panel::PanelHost& h = u.host();
  const float s = h.transform().scale;
  MESSAGE("EQ panel scale in the Device view: " << s << ", host " << h.rect().w << " x " << h.rect().h);
  CHECK(s >= 0.95f);
  // The response display: at least 440 × 150 device px, and a node a comfortable target.
  const panel::Element& r = u.element("response");
  CHECK(r.desc().w * s >= 440.0f);
  CHECK(r.desc().h * s >= 150.0f);
  doc::BandInfo bell = u.info().bands[0][1];  // 400 Hz
  const size_t h0 = u.history();
  const Vec2 n = u.node(bell.group);
  // Grabbed 4 px off its centre, dragged right and up: higher and louder, one undo step.
  u.d.drag({n.x + 4.0f, n.y + 3.0f}, {n.x + 64.0f, n.y - 27.0f}, 6);
  u.d.step();
  CHECK(u.history() == h0 + 1);
  CHECK(units(u.doc(), bell.frequency) > 450.0);
  CHECK(units(u.doc(), bell.gain) > 1.0);
}

TEST_CASE("AQ.9 device view: behind the clip view the EQ's analyser lets its feeds go and nothing that plays repaints; back "
          "in front it goes on by itself") {
  EqUi u;
  // The panel's signals on feeds the test steps (as the app's hub gives them).
  struct Tap {
    doc::DeviceId device;
    std::string path;
    std::shared_ptr<TapRing> ring;
    std::shared_ptr<devices::SpectrumFeed> feed;
  };
  std::vector<Tap> taps;
  u.ctx.setAnalysisSource([](doc::DeviceId) -> std::shared_ptr<TapRing> { return nullptr; }, 48000.0);
  REQUIRE(u.ctx.analysisHub() != nullptr);
  u.ctx.analysisHub()->setPathSource([&taps](doc::DeviceId d, std::string_view path) -> std::shared_ptr<TapRing> {
    for (const Tap& t : taps)
      if (t.device == d && t.path == path) return t.ring;
    return nullptr;
  });
  for (const doc::PanelTap& t : doc::panelTaps(*dev(u.doc(), u.eq).panel)) {
    if (t.kind != doc::ElementTap::Signal || !t.traces.empty()) continue;
    Tap x{t.device, doc::tapPath(doc::ElementTap::Signal, t.port), std::make_shared<TapRing>(4, 1u << 15, 4096), nullptr};
    x.feed = std::make_shared<devices::SpectrumFeed>(*x.ring, devices::AnalysisHub::config(48000.0), devices::SpectrumFeed::Manual{});
    u.ctx.analysisHub()->adoptPath(x.device, x.path, x.ring, x.feed);
    taps.push_back(std::move(x));
  }
  REQUIRE_FALSE(taps.empty());
  const auto held = [&] {
    uint32_t n = 0;
    for (const Tap& t : taps) n += t.feed->consumers();
    return n;
  };
  uint64_t at = 0;
  double clock = 1.0;
  // `seconds` of a 200 Hz tone whose level moves, 60 frames a second; the frames drawn.
  const auto play = [&](double seconds) {
    const uint64_t f0 = u.d.framesDrawn();
    std::vector<float> x(800);
    const float* ch[4] = {x.data(), x.data(), x.data(), x.data()};
    for (long k = 0, n = std::lround(seconds * 60.0); k < n; ++k, at += 800) {
      for (uint32_t i = 0; i < 800; ++i) {
        const double t = static_cast<double>(at + i) / 48000.0;
        x[i] = static_cast<float>((0.1 + 0.4 * std::fabs(std::sin(12.0 * t))) * std::sin(2.0 * 3.14159265358979 * 200.0 * t));
      }
      for (Tap& t : taps) {
        t.ring->write(ch, 4, 800);
        (void)t.feed->step(clock);
      }
      clock += 1.0 / 60.0;
      u.d.advance(1.0 / 60.0);
    }
    return u.d.framesDrawn() - f0;
  };
  u.host().notifyChanged();  // (painted with a feed there)
  u.d.advance(0.05);
  CHECK(held() >= 1);
  CHECK(play(1.0) >= 15);
  u.ctx.setDetailMode(DetailMode::Clip);
  u.d.advance(0.1);
  CHECK(held() == 0);
  CHECK(play(1.0) == 0);
  u.ctx.setDetailMode(DetailMode::Device);
  u.d.advance(0.05);
  CHECK(held() >= 1);
  CHECK(play(1.0) >= 15);
}

TEST_CASE("EQ.4 response: wheel → Q (a run = one step), Alt + wheel → Stages, double-click a node → 0 dB") {
  EqUi u;
  doc::BandInfo bell = u.info().bands[0][1];
  const double q0 = units(u.doc(), bell.q);
  const size_t h0 = u.history();
  const Vec2 n = u.node(bell.group);
  u.d.move(n);
  u.d.wheel(n, 1.0f);
  u.d.wheel(n, 1.0f);
  CHECK(units(u.doc(), bell.q) > q0);
  u.d.advance(panel::PanelHost::kWheelRunSeconds + 0.1);
  CHECK(u.history() == h0 + 1);
  // Alt + wheel on a High Pass: one more stage per notch (structural: one step each).
  doc::BandInfo low = u.info().bands[0][0];
  run(u.st(), doc::ops::setBandType(u.doc(), low.group, 1));
  const size_t h1 = u.history();
  const Vec2 m = u.node(low.group);
  u.d.move(m);
  u.d.wheel(m, 1.0f, 0.0f, mod::kAlt);
  u.d.step();
  CHECK(units(u.doc(), low.stages) == doctest::Approx(2.0));
  CHECK(u.history() == h1 + 1);
  // Double-click a node: its gain back to 0 dB (one step).
  setUnits(u.st(), bell.gain, 6.0);
  const size_t h2 = u.history();
  u.d.doubleClick(u.node(bell.group));
  u.d.step();
  CHECK(units(u.doc(), bell.gain) == doctest::Approx(0.0).scale(1.0).epsilon(1e-6));
  CHECK(u.history() == h2 + 1);
}

TEST_CASE("EQ.4 response: double-click empty space adds a bell there (selected); Delete removes the selected band") {
  EqUi u;
  const size_t h0 = u.history();
  u.d.doubleClick(u.point(1200.0, -9.0));
  u.d.step();
  CHECK(u.history() == h0 + 1);
  const doc::EqInfo e = u.info();
  REQUIRE(e.bands[0].size() == 5);
  const doc::BandInfo* added = nullptr;
  for (const doc::BandInfo& b : e.bands[0])
    if (std::fabs(units(u.doc(), b.frequency) - 1200.0) < 60.0) added = &b;
  REQUIRE(added != nullptr);
  CHECK(units(u.doc(), added->gain) == doctest::Approx(-9.0).epsilon(0.05));
  CHECK(units(u.doc(), added->type) == doctest::Approx(4.0));  // a bell
  CHECK(u.target().selectedGroup() == added->group);
  // Delete (the display holds the keys after the click on its node).
  const doc::DeviceId g = added->group;
  u.d.click(u.node(g));
  u.d.press("Delete");
  u.d.step();
  CHECK(u.history() == h0 + 2);
  CHECK(u.info().bands[0].size() == 4);
  CHECK(doc::findDevice(u.doc(), g).device == nullptr);
}

TEST_CASE("EQ.4 response: right-click a node — Type, Bypass, Solo, Delete (one step each)") {
  EqUi u;
  doc::BandInfo bell = u.info().bands[0][2];  // 2.5 kHz
  auto menu = [&]() -> Menu& {
    u.d.click(u.node(bell.group), mod::kNone, PointerButton::Right);
    u.d.step();
    Menu* m = u.lastMenu();
    REQUIRE(m != nullptr);
    return *m;
  };
  Menu& m = menu();
  CHECK(u.item(m, "Type") >= 0);
  CHECK(u.item(m, "Stages") < 0);  // (a bell has none)
  CHECK(u.item(m, "Bypass") >= 0);
  CHECK(u.item(m, "Solo") >= 0);
  CHECK(u.item(m, "Delete") >= 0);
  size_t h = u.history();
  m.choose(u.item(m, "Bypass"));
  u.d.step();
  CHECK(!dev(u.doc(), bell.group).active);
  CHECK(u.history() == ++h);
  Menu& m2 = menu();
  m2.choose(u.item(m2, "Bypass"));
  u.d.step();
  CHECK(dev(u.doc(), bell.group).active);
  CHECK(u.history() == ++h);
  Menu& m3 = menu();
  m3.choose(u.item(m3, "Solo"));
  u.d.step();
  CHECK(u.history() == ++h);
  for (const doc::BandInfo& b : u.info().bands[0]) CHECK(dev(u.doc(), b.group).active == (b.group == bell.group));
  REQUIRE(u.ctx.undo());
  --h;
  // Type: the submenu's items (Low Shelf).
  Menu& m4 = menu();
  const int32_t ti = u.item(m4, "Type");
  REQUIRE(ti >= 0);
  const std::vector<MenuItem>& types = m4.items()[static_cast<size_t>(ti)].submenu;
  REQUIRE(types.size() == 8);
  CHECK(types[4].checked);
  types[5].onChoose();
  u.d.press("Escape");  // (a submenu item chosen by its callback: the menu is still open)
  u.d.step();
  CHECK(units(u.doc(), bell.type) == doctest::Approx(5.0));
  CHECK(u.history() == ++h);
  Menu& m5 = menu();
  m5.choose(u.item(m5, "Delete"));
  u.d.step();
  CHECK(u.history() == ++h);
  CHECK(u.info().bands[0].size() == 3);
}

TEST_CASE("EQ.4 EQ panel: the Mode menu splits through setEqMode (chain A copied into B: one step); the chain tabs") {
  EqUi u;
  const doc::EqInfo e0 = u.info();
  CHECK(e0.bands[1].empty());
  // The Mode menu: the menu element bound to the Mode block.
  panel::GroupPanelFace& f = *u.host().panelFace();
  (void)f.sync();
  const panel::Element* mode = nullptr;
  for (size_t i = 0; i < f.elementCount(); ++i)
    if (f.element(i).desc().kind == "menu" && f.element(i).binding() != nullptr && f.element(i).binding()->device == e0.mode) mode = &f.element(i);
  REQUIRE(mode != nullptr);
  const size_t h0 = u.history();
  u.d.click(u.host().transform().map({(mode->rect().x0 + mode->rect().x1) * 0.5f, (mode->rect().y0 + mode->rect().y1) * 0.5f}));
  u.d.step();
  Menu* m = u.lastMenu();
  REQUIRE(m != nullptr);
  m->choose(u.item(*m, "L/R"));
  u.d.step();
  CHECK(u.history() == h0 + 1);
  const doc::EqInfo e1 = u.info();
  CHECK(units(u.doc(), e1.mode) == doctest::Approx(1.0));
  CHECK(e1.bands[1].size() == 4);
  // The response display follows the Edit Chain block: B's nodes now (A's translucent behind).
  setUnits(u.st(), e1.editChain, 1.0);
  u.d.step();
  CHECK(panel::test::nodeOf(u.element("response"), e1.bands[1][0].group).has_value());
  CHECK(!panel::test::nodeOf(u.element("response"), e1.bands[0][0].group).has_value());
}

TEST_CASE("EQ.4b band panel: a lone EQ Band's own panel draws its curve, its phase and its analyser") {
  Alone a("eq_band");
  const doc::BandInfo b = *doc::bandInfo(*a.ctx.doc(), a.group);
  setUnits(a.st(), b.gain, 9.0);
  setUnits(a.st(), b.q, 2.0);
  a.show(2.0f);
  panel::Element& e = a.element("response");
  // Bound to the band: its output (the analyser's tap) and its input (the dimmed input spectrum).
  REQUIRE(e.binding(0) != nullptr);
  CHECK(e.binding(0)->device == a.group);
  REQUIRE(e.binding(1) != nullptr);
  CHECK(e.binding(1)->device == a.group);
  CHECK(e.binding(1)->kind == doc::BindingKind::Signal);
  std::vector<double> hz;
  const std::vector<uint32_t> ks = {100, 380, 450, 520, 700};
  for (const uint32_t k : ks) hz.push_back(panel::test::responseHz(k));
  const std::vector<double> want = groupDb(*a.ctx.doc(), a.group, hz, a.ctx.sampleRate());
  for (size_t i = 0; i < ks.size(); ++i)
    CHECK(*panel::test::drawnDb(e, panel::test::responseX(e, ks[i])) == doctest::Approx(want[i]).epsilon(1e-4).scale(1.0));
  CHECK(panel::test::nodeOf(e, a.group).has_value());  // its one node
  // The phase area draws the band's phase (wrapped); EQ.4d: the delay area opens on it too.
  CHECK(std::isfinite(panel::test::phaseAt(e, e.desc().w * 0.5f)));
  a.face().target().setViewValue(e.id(), "delay", 1.0);
  (void)a.render();
  CHECK(panel::test::area(e, 2)->open);
  CHECK(std::isfinite(panel::test::delayAt(e, e.desc().w * 0.5f)));
  a.face().target().setViewValue(e.id(), "delay", 0.0);
  // The analyser: the display shows a spectrum on its own axis (a golden's, without an engine).
  CHECK(panel::test::showSpectrum(e, fakeSpectrum()));
  checkImage("eq-band-response", a.render());
}

// ---- EQ.4d: the delay area -------------------------------------------------------------------------------------------

namespace {

// The analytic group delay (ms) of an svf design at `hz`: the sum over its sections (as the kernel runs them: float
// coefficients) of −d/dω arg(N / D), N and D quadratics in u = e^jω − 1 with du/dω = j·e^jω. Exact: no differences.
double svfDelayMs(const dsp::SvfParams& sp, double hz, double sr) {
  dsp::SvfSection s[dsp::kSvfMaxStages];
  const uint32_t n = dsp::svfDesign(sp, s);
  const Cx u = dsp::svfEjwMinus1(2.0 * 3.141592653589793 * hz / sr), du = Cx(0.0, 1.0) * (u + 1.0);
  double tau = 0.0;  // samples
  for (uint32_t i = 0; i < n; ++i) {
    const dsp::SvfSectionPoly p = dsp::svfSectionPoly(dsp::svfKernelCoefs(s[i]));
    if (p.e1 == 0.0 && p.e0 == 0.0) continue;
    const Cx num = p.n2 * u * u + p.n1 * u + p.n0, den = u * u + p.e1 * u + p.e0;
    tau += -std::imag((2.0 * p.n2 * u + p.n1) * du / num) + std::imag((2.0 * u + p.e1) * du / den);
  }
  return tau / sr * 1000.0;
}

// A lone EQ Band as the bug report's: an allpass, 23 stages, 1.27 kHz, Q 5.16.
struct Allpass23 {
  Alone a{"eq_band"};
  doc::BandInfo b;
  Allpass23() {
    run(a.st(), doc::ops::setBandType(*a.ctx.doc(), a.group, 7));
    run(a.st(), doc::ops::setBandStages(*a.ctx.doc(), a.group, 23));
    b = *doc::bandInfo(*a.ctx.doc(), a.group);
    setUnits(a.st(), b.frequency, 1270.0);
    setUnits(a.st(), b.q, 5.16);
  }
  dsp::SvfParams params() {
    return dsp::svfParamsFromInputs(static_cast<float>(units(*a.ctx.doc(), b.frequency)), static_cast<float>(units(*a.ctx.doc(), b.q)),
                                    1.0f, 7.0f, 23.0f, 0.0f, a.ctx.sampleRate());
  }
};

}  // namespace

TEST_CASE("EQ.4d delay: a 23-stage Q 5.16 allpass at 1.27 kHz draws its analytic group delay at every point (no fold); 0 ms at the floor") {
  Allpass23 ap;
  Alone& a = ap.a;
  a.show(1.0f);
  panel::Element& r = a.element("response");
  panel::PanelTarget& t = a.face().target();
  t.setViewValue(r.id(), "delay", 1.0);
  t.setViewValue(r.id(), "unwrap", 1.0);
  (void)a.render();
  REQUIRE(panel::test::area(r, 2)->open);
  const dsp::SvfParams sp = ap.params();
  const double sr = a.ctx.sampleRate();
  const uint32_t n = panel::test::responsePoints();
  auto xOf = [&](uint32_t k) { return r.desc().w * static_cast<float>(k) / static_cast<float>(n - 1); };
  // Every grid point: the drawn delay is the analytic one within 0.1 % + 1e-4 ms, and never negative (an allpass's
  // group delay is positive everywhere). The old neighbouring-point difference drew −36 ms at the 59.6 ms peak.
  double peak = 0.0, worstErr = 0.0;
  uint32_t bad = 0, negative = 0;
  for (uint32_t k = 0; k < n; ++k) {
    const double want = svfDelayMs(sp, panel::test::responseHz(k), sr);
    const float got = panel::test::delayAt(r, xOf(k));
    const double err = std::fabs(got - want), tol = 1e-3 * std::fabs(want) + 1e-4;
    peak = std::max(peak, want);
    worstErr = std::max(worstErr, err / tol);
    if (!(err <= tol)) {
      if (bad++ < 5) MESSAGE("point " << k << " (" << panel::test::responseHz(k) << " Hz): drawn " << got << " ms, analytic " << want << " ms");
    }
    if (got < 0.0f) ++negative;
  }
  MESSAGE("peak " << peak << " ms; worst error " << worstErr << " of the tolerance");
  CHECK(peak > 50.0);  // (23 stages at Q 5.16: ≈ 60 ms at the cutoff)
  CHECK(bad == 0);
  CHECK(negative == 0);
  // The axis: 0 at the floor (the area's bottom inset), the peak inside the top with a little headroom.
  const panel::test::ResponseArea A = *panel::test::area(r, 2);
  const auto [lo, hi] = panel::test::delayScale(r);
  CHECK(lo == 0.0);
  CHECK(hi >= peak);
  CHECK(hi <= peak * 1.6);
  CHECK(panel::test::delayY(r, 0.0) == doctest::Approx(A.y1 - 4.0f));
  CHECK(panel::test::delayY(r, hi) == doctest::Approx(A.y0 + 4.0f));
  // The unwrapped phase keeps every turn (it took the principal step between neighbours before, losing a turn wherever
  // the phase moved more than 180° per point): a fine-grid unwrap of the same design, 171 points per strip point.
  const uint32_t sub = 171, m = (n - 1) * sub + 1;
  double prev = 0.0, acc = 0.0;
  uint32_t phaseBad = 0;
  for (uint32_t i = 0; i < m; ++i) {
    const double hz = i == 0 ? panel::test::responseHz(0) : panel::test::axisHz(static_cast<double>(i) / (m - 1));
    const double ph = std::arg(dsp::svfResponse(sp, 2.0 * 3.141592653589793 * hz / sr));
    acc = i == 0 ? ph : acc + std::remainder(ph - prev, 2.0 * 3.141592653589793);
    prev = ph;
    if (i % sub != 0) continue;
    const uint32_t k = i / sub;
    const double want = acc * 180.0 / 3.141592653589793;
    const float got = panel::test::phaseAt(r, xOf(k));
    if (!(std::fabs(got - want) <= 0.5) && phaseBad++ < 5) MESSAGE("phase at point " << k << ": drawn " << got << "°, reference " << want << "°");
  }
  CHECK(phaseBad == 0);
  CHECK(acc * 180.0 / 3.141592653589793 < -22.0 * 360.0);  // (23 turns from DC to Nyquist: almost all of them by 20 kHz)
}

TEST_CASE("BR.G phase: wrapped, where a 23-stage allpass turns faster than once per 8 units the curve is a dense span (no segments, no wrap markers); unwrapped none") {
  Allpass23 ap;
  Alone& a = ap.a;
  a.show(1.0f);
  panel::Element& r = a.element("response");
  panel::PanelTarget& t = a.face().target();
  (void)a.render();
  REQUIRE(!panel::test::phaseUnwrapped(r, t));
  const auto spans = panel::test::phaseDenseSpans(r);
  REQUIRE(!spans.empty());
  const float w = r.desc().w;
  auto inSpan = [&](float x) {
    for (const auto& [x0, x1] : spans)
      if (x > x0 && x < x1) return true;
    return false;
  };
  // Every point whose analytic phase step (2π·Δf·τ) is well past the limit (a turn per 8 units) lies in a span; the
  // centre (1.27 kHz) is one.
  const dsp::SvfParams sp = ap.params();
  const double sr = a.ctx.sampleRate();
  const uint32_t n = panel::test::responsePoints();
  const double dx = w / static_cast<double>(n - 1), limit = 2.0 * 3.141592653589793 * dx / 8.0;
  uint32_t fast = 0, missed = 0;
  for (uint32_t k = 1; k + 1 < n; ++k) {
    const double f0 = panel::test::responseHz(k - 1), f1 = panel::test::responseHz(k);
    const double step = 2.0 * 3.141592653589793 * (f1 - f0) * 0.5 * (svfDelayMs(sp, f0, sr) + svfDelayMs(sp, f1, sr)) * 1e-3;
    if (step > 1.5 * limit) {
      ++fast;
      if (!inSpan(w * (static_cast<float>(k) - 0.5f) / static_cast<float>(n - 1))) ++missed;
    }
  }
  CHECK(fast > 10);
  CHECK(missed == 0);
  CHECK(inSpan(static_cast<float>(panel::test::axisT(1270.0)) * w));
  // No wrap marker inside a span; outside them neighbouring markers are at least 4 units apart (the thicket was one
  // every unit or two).
  std::vector<float> wraps = panel::test::phaseWraps(r);
  CHECK(!wraps.empty());
  std::sort(wraps.begin(), wraps.end());
  for (size_t i = 0; i < wraps.size(); ++i) {
    CAPTURE(wraps[i]);
    CHECK(!inSpan(wraps[i]));
    if (i > 0 && !inSpan(0.5f * (wraps[i - 1] + wraps[i]))) CHECK(wraps[i] - wraps[i - 1] >= 4.0f);
  }
  // Unwrapped: every turn drawn, no span.
  t.setViewValue(r.id(), "unwrap", 1.0);
  (void)a.render();
  CHECK(panel::test::phaseDenseSpans(r).empty());
}

TEST_CASE("EQ.4d delay: a cut bell's true negative group delay is drawn below the 0 ms floor, in at most a quarter of the area") {
  Alone a("eq_band");
  const doc::BandInfo b = *doc::bandInfo(*a.ctx.doc(), a.group);
  setUnits(a.st(), b.gain, -12.0);
  setUnits(a.st(), b.q, 2.0);
  a.show(1.0f);
  panel::Element& r = a.element("response");
  a.face().target().setViewValue(r.id(), "delay", 1.0);
  (void)a.render();
  // The reference: the band's own response (a fresh lowering), a central difference over ±10⁻⁴ of the grid step.
  doc::LowerOptions lo;
  lo.library = &devLib().library();
  lo.devices = &devLib();
  lo.clipSlotOf = [](doc::TrackId) { return 0u; };
  auto low = doc::lower(*a.ctx.doc(), lo);
  REQUIRE(low.ok());
  doc::GroupResponse gr;
  REQUIRE(gr.prepare(*a.ctx.doc(), *low, devLib(), a.group).ok());
  const uint32_t n = panel::test::responsePoints();
  std::vector<double> hz(2 * n);
  std::vector<double> eps(n);
  for (uint32_t k = 0; k < n; ++k) {
    const double f = panel::test::responseHz(k), step = panel::test::responseHz(std::min(k + 1, n - 1)) - panel::test::responseHz(k == n - 1 ? k - 1 : k);
    eps[k] = 1e-4 * std::fabs(step);
    hz[2 * k] = f - eps[k];
    hz[2 * k + 1] = f + eps[k];
  }
  const size_t stride = gr.inChannels() * gr.outChannels();
  std::vector<Cx> h(hz.size() * stride);
  gr.evaluate(hz, a.ctx.sampleRate(), h);
  double minWant = 0.0;
  float minGot = 0.0f;
  uint32_t bad = 0;
  for (uint32_t k = 1; k < n; ++k) {
    const double want = -std::arg(h[(2 * k + 1) * stride] * std::conj(h[2 * k * stride])) / (2.0 * 3.141592653589793 * 2.0 * eps[k]) * 1000.0;
    const float got = panel::test::delayAt(r, r.desc().w * static_cast<float>(k) / static_cast<float>(n - 1));
    if (!(std::fabs(got - want) <= 2e-3 * std::fabs(want) + 1e-4) && bad++ < 5) MESSAGE("point " << k << ": drawn " << got << ", reference " << want);
    minWant = std::min(minWant, want);
    minGot = std::min(minGot, got);
  }
  CHECK(bad == 0);
  MESSAGE("most negative delay: reference " << minWant << " ms, drawn " << minGot << " ms");
  REQUIRE(minWant < -0.01);  // (a real negative delay: a minimum-phase cut near its centre)
  CHECK(minGot < 0.0f);
  // The floor rises to make room for it: the most negative value at the bottom, 0 at most a quarter of the area up.
  const panel::test::ResponseArea A = *panel::test::area(r, 2);
  const auto [lo2, hi2] = panel::test::delayScale(r);
  CHECK(lo2 == doctest::Approx(minGot));
  CHECK(hi2 > 0.0);
  const float floorY = panel::test::delayY(r, 0.0), bottom = A.y1 - 4.0f;
  CHECK(floorY < bottom);
  CHECK(bottom - floorY <= 0.25f * (A.y1 - A.y0 - 8.0f) + 1e-3f);
  CHECK(panel::test::delayY(r, lo2) == doctest::Approx(bottom));
}

TEST_CASE("EQ.4d views: magnitude, phase and delay open and close by their title chips (real dispatch); all 8 stack in order") {
  EqUi u;
  panel::Element& r = u.element("response");
  using Chip = panel::test::ResponseChip;
  const Chip title[3] = {Chip::Magnitude, Chip::Phase, Chip::Delay};
  u.d.step();
  const size_t h0 = u.history();
  // The default: magnitude and phase open, delay a bar under them.
  CHECK(panel::test::area(r, 0)->open);
  CHECK(panel::test::area(r, 1)->open);
  CHECK(!panel::test::area(r, 2)->open);
  const float h = r.desc().h;
  for (uint32_t m = 0; m < 8; ++m) {
    CAPTURE(m);
    for (int32_t a = 0; a < 3; ++a) {
      const bool want = ((m >> a) & 1u) != 0;
      if (panel::test::area(r, a)->open != want) {
        u.d.click(u.at("response", panel::test::chip(r, title[a])));
        u.d.step();
      }
      REQUIRE(panel::test::area(r, a)->open == want);
    }
    // Top to bottom, no overlap; a closed area a 15-unit bar; the open ones fill the rest (the element keeps its size).
    float y = 0.0f;
    bool anyOpen = false;
    for (int32_t a = 0; a < 3; ++a) {
      const panel::test::ResponseArea ar = *panel::test::area(r, a);
      CHECK(ar.open == (((m >> a) & 1u) != 0));
      CHECK(ar.y0 >= y - 1e-3f);
      CHECK(ar.y1 > ar.y0);
      if (!ar.open) CHECK(ar.y1 - ar.y0 == doctest::Approx(15.0f));
      else CHECK(ar.y1 - ar.y0 > 15.0f);
      anyOpen = anyOpen || ar.open;
      y = ar.y1;
    }
    CHECK(y <= h + 1e-3f);
    if (anyOpen) CHECK(y == doctest::Approx(h));
  }
  // A click on a closed bar anywhere along it opens it (the delay's, at its right end).
  REQUIRE(panel::test::area(r, 2)->open);
  u.d.click(u.at("response", panel::test::chip(r, Chip::Delay)));
  u.d.step();
  REQUIRE(!panel::test::area(r, 2)->open);
  const panel::test::ResponseArea bar = *panel::test::area(r, 2);
  u.d.click(u.at("response", {r.desc().w - 20.0f, (bar.y0 + bar.y1) * 0.5f}));
  u.d.step();
  CHECK(panel::test::area(r, 2)->open);
  CHECK(u.history() == h0);  // (view state: no document edit)
}

TEST_CASE("render: eq-default, eq-eight-bands, eq-lr-mode, eq-phase-delay, eq-all-views (EQ.4, 2x)") {
  {
    Alone a;
    a.show();
    checkImage("eq-default", a.render());
  }
  {  // (its strip opened, EQ.7) Eight varied bands: a 16-stage high pass, a Q 40 bell, a notch, a 2-stage low pass; a spectrum behind; one selected.
    Alone a;
    doc::DocumentStore& st = a.st();
    for (const auto& [type, hz, db] : std::vector<std::tuple<uint32_t, double, double>>{{1, 40.0, 0.0}, {4, 1200.0, 8.0}, {3, 3200.0, 0.0}, {0, 17000.0, 0.0}})
      run(st, doc::ops::addBand(*a.ctx.doc(), st.ids(), a.group, 0, type, hz, db));
    const doc::EqInfo e = a.info();
    REQUIRE(e.bands[0].size() == 8);
    auto bandAt = [&](double hz) {
      for (const doc::BandInfo& b : e.bands[0])
        if (std::fabs(units(*a.ctx.doc(), b.frequency) - hz) < 1.0) return b;
      FAIL("no band at " << hz);
      return doc::BandInfo{};
    };
    run(st, doc::ops::setBandStages(*a.ctx.doc(), bandAt(40.0).group, 16));
    setUnits(st, bandAt(1200.0).q, 40.0);
    setUnits(st, bandAt(100.0).gain, 3.0);
    setUnits(st, bandAt(400.0).gain, -4.5);
    setUnits(st, bandAt(400.0).q, 1.0);
    setUnits(st, bandAt(2500.0).gain, 2.5);
    setUnits(st, bandAt(8000.0).gain, -3.0);
    setUnits(st, bandAt(3200.0).q, 3.0);
    run(st, doc::ops::setBandStages(*a.ctx.doc(), bandAt(17000.0).group, 2));
    test_blocks::openStrip(st, a.group);
    a.show();
    a.face().target().selectGroup(bandAt(1200.0).group);
    CHECK(panel::test::showSpectrum(a.element("response"), fakeSpectrum()));
    checkImage("eq-eight-bands", a.render());
  }
  {  // L/R: chain B (a copy with other gains) translucent behind chain A.
    Alone a;
    doc::DocumentStore& st = a.st();
    run(st, doc::ops::setEqMode(*a.ctx.doc(), st.ids(), a.group, doc::EqMode::LeftRight));
    const doc::EqInfo e = a.info();
    REQUIRE(e.bands[1].size() == 4);
    setUnits(st, e.bands[0][1].gain, 6.0);
    setUnits(st, e.bands[0][3].gain, -4.0);
    setUnits(st, e.bands[1][1].gain, -7.0);
    setUnits(st, e.bands[1][2].gain, 5.0);
    a.show();
    checkImage("eq-lr-mode", a.render());
  }
  {  // The delay area open, the phase closed (a 16-stage high pass: its delay peak), the bell selected.
    Alone a;
    doc::DocumentStore& st = a.st();
    const doc::EqInfo e = a.info();
    run(st, doc::ops::setBandType(*a.ctx.doc(), e.bands[0][0].group, 1));
    run(st, doc::ops::setBandStages(*a.ctx.doc(), e.bands[0][0].group, 16));
    setUnits(st, e.bands[0][0].frequency, 60.0);
    setUnits(st, e.bands[0][2].gain, 9.0);
    setUnits(st, e.bands[0][2].q, 3.0);
    a.show();
    panel::Element& r = a.element("response");
    a.face().target().setViewValue(r.id(), "delay", 1.0);
    a.face().target().setViewValue(r.id(), "phase", 0.0);
    a.face().target().selectGroup(e.bands[0][2].group);
    checkImage("eq-phase-delay", a.render());
  }
  {  // EQ.4d: all three areas: the bug report's 23-stage Q 5.16 allpass at 1.27 kHz (a tall delay peak, no fold) and a
     // cut bell (its true negative delay below the floor), the allpass selected.
    Alone a;
    doc::DocumentStore& st = a.st();
    const doc::EqInfo e = a.info();
    run(st, doc::ops::setBandType(*a.ctx.doc(), e.bands[0][2].group, 7));
    run(st, doc::ops::setBandStages(*a.ctx.doc(), e.bands[0][2].group, 23));
    setUnits(st, e.bands[0][2].frequency, 1270.0);
    setUnits(st, e.bands[0][2].q, 5.16);
    setUnits(st, e.bands[0][1].gain, -12.0);
    setUnits(st, e.bands[0][1].q, 2.0);
    a.show();
    panel::Element& r = a.element("response");
    a.face().target().setViewValue(r.id(), "delay", 1.0);
    a.face().target().selectGroup(e.bands[0][2].group);
    checkImage("eq-all-views", a.render());
  }
}

TEST_CASE("EQ.4 perf: a drag on a 32-band EQ re-evaluates and draws the curve within a frame" * doctest::test_suite("perf")) {
  Alone a;
  doc::DocumentStore& st = a.st();
  for (int i = 0; i < 27; ++i)
    run(st, doc::ops::addBand(*a.ctx.doc(), st.ids(), a.group, 0, static_cast<uint32_t>(i % 8), 30.0 * std::pow(1.2, i), (i % 5) - 2.0));
  REQUIRE(a.info().bands[0].size() == 31);
  using Clock = std::chrono::steady_clock;
  const auto t0 = Clock::now();
  a.show(1.0f);  // (the lowering and the preparation of the chain and its 32 bands)
  const double prepareMs = std::chrono::duration<double, std::milli>(Clock::now() - t0).count();
  panel::Element& r = a.element("response");
  panel::PanelTarget& t = a.face().target();
  const doc::BandInfo b = a.info().bands[0][16];
  const doc::Binding fb = doc::controlBinding(b.frequency, std::string(doc::kValueParam));
  DrawList dl;
  dl.reset(4096, 4096);
  FacePainter p(dl, {{0.0f, 0.0f}, 1.0f});
  panel::ElementEnv env;
  env.theme = a.d->resources().theme;
  REQUIRE(env.theme != nullptr);
  env.target = &t;
  r.paintLive(p, env);  // warm
  CHECK(panel::test::drawsSeries(r));
  t.begin(fb, "Drag");
  double worst = 0.0, sum = 0.0;
  const int n = 40;
  for (int i = 0; i < n; ++i) {
    t.setPosition(fb, 0.3 + 0.01 * i);  // one drag step: a param write …
    dl.reset(4096, 4096);
    const double s = pq::test::threadCpuUs();  // SW.P4: CPU time (not time preempted)
    r.paintLive(p, env);  // … then the display's frame: the curves re-read, re-evaluated, drawn
    const double ms = (pq::test::threadCpuUs() - s) / 1000.0;
    worst = std::max(worst, ms);
    sum += ms;
  }
  t.end();
  // EQ.4d: the same drag with all three areas open (the delay area's second evaluation, on the shifted grid).
  t.setViewValue(r.id(), "delay", 1.0);
  r.paintLive(p, env);  // warm
  t.begin(fb, "Drag");
  double worstAll = 0.0, sumAll = 0.0;
  for (int i = 0; i < n; ++i) {
    t.setPosition(fb, 0.3 + 0.01 * i);
    dl.reset(4096, 4096);
    const double s = pq::test::threadCpuUs();
    r.paintLive(p, env);
    const double ms = (pq::test::threadCpuUs() - s) / 1000.0;
    worstAll = std::max(worstAll, ms);
    sumAll += ms;
  }
  t.end();
  t.setViewValue(r.id(), "delay", 0.0);
  // EQ.4b: the frame after a structural edit (a 32nd band added). Before: the display lowered the project on the UI
  // thread and prepared every group again in that frame. After: the app's compile lowers; the frame after the edit
  // draws the curve it has (the new band waits), the frame its lowering arrives in prepares the groups.
  auto frame = [&] {
    (void)a.face().sync();
    panel::Element& rr = a.element("response");
    dl.reset(4096, 4096);
    const auto s0 = Clock::now();
    rr.paintLive(p, env);
    return std::chrono::duration<double, std::milli>(Clock::now() - s0).count();
  };
  auto addOne = [&] { run(st, doc::ops::addBand(*a.ctx.doc(), st.ids(), a.group, 0, 4, 9000.0, 3.0)); };
  addOne();
  const double beforeMs = frame();  // (no app: lowered here)
  REQUIRE(a.ctx.undo());
  (void)frame();
  a.ctx.setLoweringProvided(true);
  auto compile = [&] {
    doc::LowerOptions lo;
    lo.library = &devLib().library();
    lo.devices = &devLib();
    lo.clipSlotOf = [](doc::TrackId) { return 0u; };
    const auto l0 = Clock::now();
    auto low = doc::lower(*a.ctx.doc(), lo);
    REQUIRE(low.ok());
    a.ctx.setLowering(a.ctx.docSerial(), a.ctx.doc(), std::make_shared<const doc::LoweredProject>(std::move(*low)));
    return std::chrono::duration<double, std::milli>(Clock::now() - l0).count();
  };
  (void)compile();
  (void)frame();
  const uint32_t lowerings = a.ctx.groupResponses().lowerings();
  addOne();
  const double afterMs = frame();  // (the app's compile not here yet: the curve as it was)
  CHECK(a.ctx.groupResponses().waiting());
  const double lowerMs = compile();  // (the app's compile thread)
  const double arrivalMs = frame();
  CHECK(a.ctx.groupResponses().lowerings() == lowerings);
  MESSAGE("32-band EQ: first paint " << prepareMs << " ms; a drag frame: mean " << sum / n << " ms, worst " << worst
          << " ms (all three areas open: mean " << sumAll / n << " ms, worst " << worstAll << " ms)"
          << "; the frame after addBand: before (lowered on the UI thread) " << beforeMs << " ms, after (the app's compile) "
          << afterMs << " ms, the frame its lowering arrives in " << arrivalMs << " ms (the lowering, off the UI thread: " << lowerMs << " ms)");
#if defined(PQ_OPTIMIZED)
  // SW.P4: 2.0 … 3.2 ms means (wall) on a shared machine, ~half of it the 32 stereo bands' matrix product; diagonal
  // members (independent channels) now multiply only their diagonals: 0.7 … 1.2 ms of CPU.
  CHECK(sum / n < 2.0);
  CHECK(sumAll / n < 2.0);
#endif
}

TEST_CASE("VS.53 response: a band whose response is not known is left out of the total; the others are drawn, Approximate") {
  EqUi u;
  const doc::EqInfo e = u.info();
  const doc::BandInfo known = e.bands[0][1], other = e.bands[0][2];
  setUnits(u.st(), known.gain, 9.0);
  setUnits(u.st(), other.gain, -6.0);
  const std::vector<uint32_t> ks = {60, 200, 330, 400, 523, 700};
  std::vector<double> hz;
  for (const uint32_t k : ks) hz.push_back(panel::test::responseHz(k));
  const auto check = [&](const std::vector<double>& want) {
    u.host().notifyChanged();
    u.d.step();
    const panel::Element& r = u.element("response");
    for (size_t i = 0; i < ks.size(); ++i) {
      CAPTURE(hz[i]);
      CHECK(*panel::test::drawnDb(r, panel::test::responseX(r, ks[i])) == doctest::Approx(want[i]).epsilon(1e-4).scale(1.0));
    }
  };
  const auto kind = [&] {
    std::vector<doc::DeviceId> all;
    for (const doc::BandInfo& b : u.info().bands[0]) all.push_back(b.group);
    const auto* c = u.ctx.groupResponses().series(u.info().chain[0], all, std::vector<uint8_t>(all.size(), 0), hz, 53);
    return c == nullptr ? graph::ResponseKind::Unavailable : c->kind;
  };
  check(groupDb(u.doc(), e.chain[0], hz, u.ctx.sampleRate()));
  CHECK(kind() == graph::ResponseKind::Exact);
  // |x| in the wire to the band's Out: no response rule has it.
  const auto without = [&](const doc::BandInfo& b) {
    doc::DocumentStore p;
    p.reset(u.ctx.doc());
    setUnits(p, b.gain, 0.0);
    return groupDb(*p.current(), e.chain[0], hz, u.ctx.sampleRate());
  };
  const std::vector<double> want = without(other), none = without(known);
  const auto breakBand = [&](const doc::BandInfo& b) {
    const doc::DeviceId mag = run(u.st(), doc::ops::addDevice(u.doc(), u.st().ids(), u.track, "atom:abs", doc::DeviceKind::AudioEffect, doc::ops::kOffPath)).devices.at(0);
    doc::WireId out;
    for (const doc::Wire& w : doc::wiresOf(u.doc()))
      if (w.to == b.group && w.param == doc::kGroupOutPort) out = w.id;
    REQUIRE(out.valid());
    run(u.st(), doc::ops::spliceIntoWire(u.doc(), u.st().ids(), &devLib(), mag, out));
  };
  breakBand(other);
  check(want);
  CHECK(std::fabs(want[2] - none[2]) > 0.5);  // (it is the known band's bell that is drawn)
  CHECK(kind() == graph::ResponseKind::Approximate);
  REQUIRE(u.st().undo());
  REQUIRE(u.st().undo());
  check(groupDb(u.doc(), e.chain[0], hz, u.ctx.sampleRate()));
  CHECK(kind() == graph::ResponseKind::Exact);
}

namespace {
// The dB of the shown chain at `hz` with every control where its lane has it at tick `at`; a dynamic band at its Gain.
std::vector<double> chainAt(const EqUi& u, Ticks at, const std::vector<double>& hz) {
  doc::DocumentStore p;
  p.reset(u.ctx.doc());
  if (doc::findTrackPtr(u.doc(), u.track)->frozen) REQUIRE(p.dispatch(doc::SetTrackFrozen{u.track, false}).ok());  // (its values cannot be set else)
  const doc::EqInfo e = u.info();
  for (const doc::BandInfo& b : e.bands[0])
    for (const doc::DeviceId d : {b.frequency, b.q, b.gain})
      if (d.valid())
        if (const std::optional<double> v = laneAt(u, d, at)) setUnits(p, d, *v);
  return groupDb(*p.current(), e.chain[0], hz, u.ctx.sampleRate());
}
}  // namespace

TEST_CASE("VS.53 EQ panel: strokes, a drawn filter and a dynamic band have their curve: just painted, stopped, playing, undone, redone, reopened") {
  EqUi u;
  constexpr double kBeat = static_cast<double>(kPpq);
  const std::vector<uint32_t> ks = {60, 200, 330, 400, 523, 700};
  std::vector<double> hz;
  for (const uint32_t k : ks) hz.push_back(panel::test::responseHz(k));
  const auto open = [&] {
    u.ctx.setSelectedTrack(u.track);
    u.ctx.setDetailVisible(true);
    u.ctx.setDetailMode(DetailMode::Device);
    REQUIRE(u.ctx.openProjectCircuit(u.track, u.eq));
    u.d.advance(1.0);
  };
  const auto inCircuit = [&]() -> const panel::Element& {
    project_patch::ProjectPatchView* v = findProjectPatch(*u.shell);
    REQUIRE(v != nullptr);
    v->applyAutomation();
    u.d.step();
    for (size_t i = 0; i < v->canvas().panelCount(); ++i)
      if (auto* g = dynamic_cast<panel::GroupPanelFace*>(&v->canvas().panelAt(i)); g != nullptr && g->owner() == u.eq)
        if (const panel::Element* e = elementOf(*g, "response")) return *e;
    FAIL("the EQ's panel is not in the circuit");
    return u.element("response");
  };
  const auto check = [&](const char* when, Ticks at) {
    CAPTURE(when);
    CAPTURE(static_cast<double>(at) / kPpq);
    const std::vector<double> want = chainAt(u, at, hz);
    u.view().applyAutomation();
    u.d.step();
    for (const bool there : {false, true}) {
      CAPTURE(there);
      const panel::Element& e = there ? inCircuit() : u.element("response");
      for (size_t i = 0; i < ks.size(); ++i) {
        CAPTURE(hz[i]);
        CHECK(*panel::test::drawnDb(e, panel::test::responseX(e, ks[i])) == doctest::Approx(want[i]).epsilon(0.02).scale(3.0));
      }
    }
  };
  const auto stopped = [&](const char* when) {
    for (const double beat : {0.0, 10.0, 18.0, 26.0, 34.0}) {
      u.port.setPlayheadTick(static_cast<Ticks>(beat * kPpq));
      check(when, static_cast<Ticks>(beat * kPpq));
    }
  };
  open();
  u.port.setPlayheadTick(10 * kPpq);
  (void)paintTwo(u.st(), u.track, u.eq);
  check("strokes painted", 10 * kPpq);
  doc::EqPath line;
  line.type = 0;  // Low Pass
  line.pieces = {{{8.0 * kBeat, 8000.0}, {12.0 * kBeat, 900.0}, {28.0 * kBeat, 4000.0}}};
  run(u.st(), doc::ops::paintPath(u.doc(), u.st().ids(), doc::PaintTarget{u.track, u.eq}, line));
  check("a filter drawn", 10 * kPpq);
  const doc::DeviceId own = u.info().bands[0][1].group;
  setUnits(u.st(), doc::bandInfo(u.doc(), own)->gain, 6.0);
  run(u.st(), doc::ops::setBandDynamic(u.doc(), u.st().ids(), own, true, -30.0));
  check("a band made dynamic", 10 * kPpq);
  stopped("stopped");
  u.ctx.togglePlay();
  for (const double beat : {8.5, 11.0, 25.0}) {
    u.port.setPlayheadTick(static_cast<Ticks>(beat * kPpq));
    u.d.advance(0.1);
    check("playing", u.port.playhead().tick);
  }
  u.ctx.togglePlay();
  u.port.setPlayheadTick(10 * kPpq);
  for (int k = 0; k < 3; ++k) REQUIRE(u.st().undo());  // (the dynamics, the gain, the filter)
  check("undone", 10 * kPpq);
  for (int k = 0; k < 3; ++k) REQUIRE(u.st().redo());
  check("redone", 10 * kPpq);
  const std::filesystem::path dir = std::filesystem::temp_directory_path() / "pq_test_vs53_reopen";
  std::filesystem::create_directories(dir);
  REQUIRE(u.ctx.saveProjectAs(dir.string()).ok());
  u.ctx.newProject();
  REQUIRE(u.ctx.openProject(dir.string()).ok());
  open();
  stopped("reopened");
}

namespace {
// VS.53: the app's part for an EqUi: its compiles, in which a frozen track plays its render, and what it says when it is asked for such
// a track by itself. The test says when each of them comes.
struct AppPart {
  EqUi& u;
  std::vector<std::pair<doc::Snapshot, doc::TrackId>> asked;
  explicit AppPart(EqUi& ui) : u(ui) {
    u.ctx.setLoweringProvided(true);
    responses().setAskTrack([this](const doc::Snapshot& of, doc::TrackId t) { asked.emplace_back(of, t); });
  }
  ~AppPart() { responses().setAskTrack({}); }
  GroupResponses& responses() { return u.ctx.groupResponses(); }
  void compile() {
    doc::LowerOptions lo;
    lo.library = &devLib().library();
    lo.devices = &devLib();
    lo.clipSlotOf = [](doc::TrackId) { return 0u; };
    lo.frozenSlotOf = [](doc::TrackId) { return 9u; };
    auto low = doc::lower(u.doc(), lo);
    REQUIRE(low.ok());
    u.ctx.setLowering(u.ctx.docSerial(), u.ctx.doc(), std::make_shared<const doc::LoweredProject>(std::move(*low)));
  }
  void answer() {
    for (const auto& [of, t] : std::exchange(asked, {})) {
      auto low = doc::lowerTrackAlone(*of, t, devLib());
      REQUIRE_MESSAGE(low.ok(), (low.ok() ? std::string() : low.error().message));
      responses().setTrackLowering(of, t, std::make_shared<const doc::LoweredProject>(std::move(*low)));
    }
  }
  void freeze(doc::TrackId t) { REQUIRE(u.st().dispatch(doc::SetTrackFrozen{t, true}).ok()); }
};

// The curve the EQ's panel draws with the playhead at `beat`, against the song's own values there.
void checkAt(EqUi& u, double beat) {
  const std::vector<uint32_t> ks = {60, 200, 330, 400, 523, 700};
  std::vector<double> hz;
  for (const uint32_t k : ks) hz.push_back(panel::test::responseHz(k));
  CAPTURE(beat);
  locate(u, static_cast<Ticks>(beat * kPpq));
  const std::vector<double> want = chainAt(u, static_cast<Ticks>(beat * kPpq), hz);
  const panel::Element& e = u.element("response");
  for (size_t i = 0; i < ks.size(); ++i) {
    CAPTURE(hz[i]);
    CHECK(*panel::test::drawnDb(e, panel::test::responseX(e, ks[i])) == doctest::Approx(want[i]).epsilon(0.02).scale(3.0));
  }
}
void addLane(EqUi& u, doc::DeviceId block, float from, float to) {
  auto l = std::make_shared<doc::AutomationLane>();
  l->id = u.st().ids().lane(), l->param = doc::ParamRef::device(block, std::string(doc::kValueParam)), l->paramName = std::string(doc::kValueParam);
  l->points.push_back({0, from, 0.0f, u.st().ids().breakpoint()});
  l->points.push_back({64 * kPpq, to, 0.0f, u.st().ids().breakpoint()});
  REQUIRE(u.st().dispatch(doc::AddAutomationLane{u.track, l}).ok());
}
}  // namespace

TEST_CASE("VS.53 frozen: strokes and a drawn filter first looked at after the freeze follow the playhead") {
  EqUi u;
  AppPart app(u);
  (void)paintTwo(u.st(), u.track, u.eq);
  constexpr double kBeat = static_cast<double>(kPpq);
  doc::EqPath line;
  line.type = 0;  // Low Pass
  line.pieces = {{{8.0 * kBeat, 8000.0}, {12.0 * kBeat, 900.0}, {28.0 * kBeat, 4000.0}}};
  run(u.st(), doc::ops::paintPath(u.doc(), u.st().ids(), doc::PaintTarget{u.track, u.eq}, line));
  app.freeze(u.track);
  app.compile();  // (the first one that has them: they are not in it)
  u.d.step();
  REQUIRE(app.asked.size() == 1);
  CHECK(app.responses().waiting());
  app.answer();
  CHECK_FALSE(app.responses().waiting());
  for (const double beat : {10.0, 11.5, 26.0, 40.0}) checkAt(u, beat);
  const std::vector<double> hz = {500.0};
  CHECK(chainAt(u, 10 * kPpq, hz)[0] < chainAt(u, 40 * kPpq, hz)[0] - 3.0);  // (there is something to follow)
  CHECK(app.asked.empty());
}

TEST_CASE("VS.53 frozen: what was prepared before the freeze stays only when it is of the structure that was frozen") {
  EqUi u;
  AppPart app(u);
  const doc::BandInfo band = u.info().bands[0][1];
  setUnits(u.st(), band.gain, 9.0);
  app.compile();
  checkAt(u, 0.0);
  GroupResponses& gr = app.responses();
  const auto settle = [&] {
    app.compile();
    u.d.step();
    app.answer();
    REQUIRE_FALSE(gr.waiting());
  };
  SUBCASE("nothing changed: it stays, and nobody is asked") {
    app.freeze(u.track);
    app.compile();
    checkAt(u, 0.0);
    CHECK(app.asked.empty());
  }
  SUBCASE("the band's type turned and drawn, frozen before the compile is here") {
    REQUIRE(band.type.valid());
    setUnits(u.st(), band.type, 0.0);  // (a bell until now: a low pass)
    (void)gr.curve(band.group, std::vector<double>{100.0}, 1);
    CHECK(gr.waiting());
    app.freeze(u.track);
    settle();
    checkAt(u, 0.0);
  }
  SUBCASE("its Gain automated, frozen before anything is drawn") {
    addLane(u, band.gain, 0.2f, 0.9f);
    app.freeze(u.track);
    settle();
    for (const double beat : {0.0, 30.0, 60.0}) checkAt(u, beat);
  }
}

TEST_CASE("VS.53 frozen: a band the answer does not know either is left out, and the total says so") {
  EqUi u;
  AppPart app(u);
  const doc::BandInfo band = u.info().bands[0][1];
  setUnits(u.st(), band.gain, 9.0);
  const std::vector<double> hz = {200.0, 1000.0};
  const std::vector<doc::DeviceId> members = {band.group, band.gain};  // (a value block is no group: nobody has its response)
  const auto total = [&] { return app.responses().series(u.eq, members, std::vector<uint8_t>(2, 0), hz, 53); };
  app.compile();
  REQUIRE(total() != nullptr);
  CHECK(total()->kind == graph::ResponseKind::Approximate);
  app.freeze(u.track);
  app.compile();
  REQUIRE(total() != nullptr);  // (the band's own is still there)
  REQUIRE(app.asked.size() == 1);
  app.answer();
  REQUIRE(total() != nullptr);
  CHECK_FALSE(app.responses().waiting());
  CHECK(total()->kind == graph::ResponseKind::Approximate);
  CHECK(app.asked.empty());
}

TEST_CASE("VS.53 perf: five frozen tracks, the 32-band EQs of three of them looked at; what an edit on another track costs their responses" * doctest::test_suite("perf")) {
  EqUi u;
  AppPart app(u);
  doc::DocumentStore& st = u.st();
  std::vector<doc::TrackId> tracks = {u.track};
  std::vector<doc::DeviceId> eqs = {u.eq};
  const auto track = [&](const char* name) { return run(st, doc::ops::createTrack(u.doc(), st.ids(), doc::TrackKind::Audio, {}, name)).tracks.at(0); };
  for (int k = 0; k < 4; ++k) {
    tracks.push_back(track("Frozen"));
    eqs.push_back(test_blocks::addModule(st, tracks.back(), "eq"));
  }
  std::vector<doc::DeviceId> groups;
  for (size_t k = 0; k < eqs.size(); ++k) {
    while (eqOf(u.doc(), eqs[k]).bands[0].size() < 32)
      run(st, doc::ops::addBand(u.doc(), st.ids(), eqs[k], 0, 4, 60.0 * std::pow(1.2, static_cast<double>(eqOf(u.doc(), eqs[k]).bands[0].size())), 3.0));
    if (k >= 3) continue;
    const doc::EqInfo e = eqOf(u.doc(), eqs[k]);
    groups.push_back(e.chain[0]);
    for (const doc::BandInfo& b : e.bands[0]) groups.push_back(b.group);
  }
  const doc::TrackId other = track("Other");
  for (const doc::TrackId t : tracks) app.freeze(t);
  app.compile();
  GroupResponses& gr = app.responses();
  gr.want(groups);
  CHECK(app.asked.size() == 3);
  app.answer();
  gr.want(groups);
  REQUIRE_FALSE(gr.waiting());
  for (const doc::DeviceId g : groups) REQUIRE(gr.get(g) != nullptr);
  double ms[3] = {};
  for (double& m : ms) {
    (void)test_blocks::addModule(st, other, "utility");  // (blocks and cables)
    app.compile();
    const double t0 = pq::test::threadCpuUs();
    gr.want(groups);
    m = (pq::test::threadCpuUs() - t0) / 1000.0;
  }
  CHECK(app.asked.empty());
  for (const doc::DeviceId g : groups) CHECK(gr.get(g) != nullptr);
  MESSAGE(groups.size() << " groups kept, " << doc::wiresOf(u.doc()).size() << " cables: " << ms[0] << ", " << ms[1] << ", " << ms[2] << " ms (thread CPU) an edit");
#if defined(PQ_OPTIMIZED)
  CHECK(std::min({ms[0], ms[1], ms[2]}) < 1.0);
#endif
}

TEST_CASE("VS.53 perf: a frame of an EQ whose bands all move under the playhead, 3 and 32 of them; nothing is computed while nothing moves" * doctest::test_suite("perf")) {
  for (const size_t count : {size_t{3}, size_t{32}}) {
    EqUi u;
    while (u.info().bands[0].size() < count)
      run(u.st(), doc::ops::addBand(u.doc(), u.st().ids(), u.eq, 0, 4, 60.0 * std::pow(1.2, static_cast<double>(u.info().bands[0].size())), 3.0));
    for (size_t i = 0; i < count; ++i) {
      const doc::DeviceId gain = u.info().bands[0][i].gain;
      auto l = std::make_shared<doc::AutomationLane>();
      l->id = u.st().ids().lane(), l->param = doc::ParamRef::device(gain, std::string(doc::kValueParam)), l->paramName = std::string(doc::kValueParam);
      l->points.push_back({0, 0.2f, 0.0f, u.st().ids().breakpoint()});
      l->points.push_back({64 * kPpq, 0.8f, 0.0f, u.st().ids().breakpoint()});
      REQUIRE(u.st().dispatch(doc::AddAutomationLane{u.track, l}).ok());
    }
    (void)u.element("response");
    u.d.step();
    const auto frame = [&](Ticks at) {
      u.port.setPlayheadTick(at);
      const double t0 = pq::test::threadCpuUs();
      u.view().applyAutomation();
      u.d.step();
      return (pq::test::threadCpuUs() - t0) / 1000.0;
    };
    (void)frame(kPpq);
    double sum = 0.0;
    constexpr int kFrames = 200;
    const uint64_t e0 = u.ctx.groupResponses().evaluations();
    for (int k = 0; k < kFrames; ++k) sum += frame(2 * kPpq + k * (kPpq / 8));
    const uint64_t e1 = u.ctx.groupResponses().evaluations();
    CHECK(e1 > e0);
    const Ticks rest = u.port.playhead().tick;
    double still = 0.0;
    for (int k = 0; k < kFrames; ++k) still += frame(rest);
    CHECK(u.ctx.groupResponses().evaluations() == e1);
    MESSAGE(count << " moving bands: " << sum / kFrames << " ms a frame (thread CPU), " << static_cast<double>(e1 - e0) / kFrames << " evaluations; at rest " << still / kFrames << " ms, none");
  }
}

namespace {
// VS.53: painted on the EQ of `u`: a stroke from beat to beat and Hz to Hz.
void strokeOn(EqUi& u, double beat0, double beat1, double hz0, double hz1, double db, double radius = 1.0) {
  constexpr double kBeat = static_cast<double>(kPpq);
  doc::BrushMask m(doc::EqBrush{0.25 * kBeat, radius, 1.0, db});
  for (int k = 0; k <= 12; ++k) m.moveTo((beat0 + (beat1 - beat0) * k / 12.0) * kBeat, hz0 * std::pow(hz1 / hz0, k / 12.0));
  run(u.st(), doc::ops::paintStroke(u.doc(), u.st().ids(), doc::PaintTarget{u.track, u.eq}, doc::fitBrush(m)));
}
// The frames until the area is worked out; how many.
int settleReach(EqUi& u) {
  int n = 0;
  do {
    u.d.advance(1.0 / 60.0);
    u.d.step();
    REQUIRE(++n < 2000);
  } while (panel::test::reachBusy(u.element("response")));
  return n;
}
std::optional<panel::test::Reach> reachAt(EqUi& u, uint32_t k) {
  const panel::Element& e = u.element("response");
  return panel::test::reach(e, panel::test::responseX(e, k));
}
// Where to look, and what the whole EQ has there at each 1/64 beat from 0 to `beats`: the least and the most.
const std::vector<uint32_t> kReachPlaces = {60, 150, 200, 260, 330, 365, 400, 440, 523, 600, 700};
std::vector<std::pair<double, double>> wholeOver(const EqUi& u, double beats) {
  std::vector<double> hz;
  for (const uint32_t k : kReachPlaces) hz.push_back(panel::test::responseHz(k));
  const std::optional<doc::PaintEq> eq = doc::paintEq(u.doc(), {u.track, u.eq});
  REQUIRE(eq.has_value());
  std::vector<std::pair<double, double>> out(hz.size(), {1e9, -1e9});
  for (int i = 0; i <= static_cast<int>(beats * 64.0); ++i) {
    std::vector<std::complex<double>> h(hz.size(), 1.0);
    for (const doc::PaintBand& b : eq->bands) visualizer::timesBandAt(b, i * static_cast<double>(kPpq) / 64.0, u.ctx.sampleRate(), hz, h.data());
    for (size_t k = 0; k < hz.size(); ++k) {
      const double db = 10.0 * std::log10(std::max(std::norm(h[k]), 1e-18));
      out[k] = {std::min(out[k].first, db), std::max(out[k].second, db)};
    }
  }
  return out;
}
}  // namespace

TEST_CASE("VS.53 reach: the area behind an EQ's curve is what the whole EQ goes through over the song") {
  EqUi u;
  setUnits(u.st(), u.info().bands[0][0].gain, 5.0);  // (a band that stands)
  strokeOn(u, 4.0, 8.0, 300.0, 900.0, -10.0);
  strokeOn(u, 6.0, 12.0, 700.0, 500.0, 6.0);  // (together with the first for a while)
  strokeOn(u, 20.0, 21.0, 5000.0, 200.0, -12.0);  // (fast over the range)
  doc::EqPath line;
  line.type = 0;  // Low Pass
  constexpr double kBeat = static_cast<double>(kPpq);
  line.pieces = {{{24.0 * kBeat, 9000.0}, {28.0 * kBeat, 1500.0}, {30.0 * kBeat, 6000.0}}};
  run(u.st(), doc::ops::paintPath(u.doc(), u.st().ids(), doc::PaintTarget{u.track, u.eq}, line));
  (void)settleReach(u);
  const std::vector<std::pair<double, double>> whole = wholeOver(u, 34.0);
  for (size_t i = 0; i < kReachPlaces.size(); ++i) {
    CAPTURE(panel::test::responseHz(kReachPlaces[i]));
    const auto r = reachAt(u, kReachPlaces[i]);
    REQUIRE(r.has_value());
    CHECK(static_cast<double>(r->low) == doctest::Approx(whole[i].first).epsilon(0.02).scale(15.0));
    CHECK(static_cast<double>(r->high) == doctest::Approx(whole[i].second).epsilon(0.02).scale(15.0));
  }
  // The curve is in it wherever the song stands.
  for (const double beat : {0.0, 5.0, 7.0, 10.0, 20.5, 27.0, 29.0, 33.0}) {
    CAPTURE(beat);
    locate(u, static_cast<Ticks>(beat * kPpq));
    const panel::Element& e = u.element("response");
    for (const uint32_t k : kReachPlaces) {
      CAPTURE(panel::test::responseHz(k));
      const float now = *panel::test::drawnDb(e, panel::test::responseX(e, k));
      const auto r = reachAt(u, k);
      CHECK(now > r->low - 0.3f);
      CHECK(now < r->high + 0.3f);
    }
  }
}

TEST_CASE("VS.53 reach: a deep stroke that goes over the range has a smooth edge, not one tip for each moment that was looked at") {
  EqUi u;
  strokeOn(u, 6.0, 12.0, 400.0, 1600.0, -22.0);
  strokeOn(u, 20.0, 26.0, 6000.0, 3000.0, 15.0);
  (void)settleReach(u);
  const auto ripple = [&](double from, double to, auto&& of) {  // most that a place is off the line between those three on either side of it
    double most = 0.0;
    for (uint32_t k = 0; k < 1000; ++k) {
      if (panel::test::responseHz(k) < from || panel::test::responseHz(k) > to) continue;
      REQUIRE(reachAt(u, k).has_value());
      most = std::max(most, std::fabs(static_cast<double>(of(*reachAt(u, k)) - 0.5f * (of(*reachAt(u, k - 6)) + of(*reachAt(u, k + 6))))));
    }
    return most;
  };
  CHECK(ripple(500.0, 1300.0, [](const panel::test::Reach& r) { return r.low; }) < 0.3);
  CHECK(ripple(3400.0, 5300.0, [](const panel::test::Reach& r) { return r.high; }) < 0.3);
}

TEST_CASE("VS.53 reach: nothing is missed between two moments: against the EQ at 4,000 moments of each stroke, at every place") {
  struct Stroke { double beat0, beat1, hz0, hz1, db, radius; };
  struct Case { std::string what; std::vector<Stroke> strokes; };
  const Case cases[] = {{"two strokes, as in the picture", {{4.0, 8.0, 100.0, 100.0, -20.0, 1.0}, {6.0, 12.0, 500.0, 900.0, -22.0, 1.0}}},
                        {"a cut, narrow and steep: five octaves in half a beat", {{4.0, 4.5, 200.0, 6400.0, -24.0, 0.15}}},
                        {"a boost, narrow and slow", {{4.0, 12.0, 300.0, 3000.0, 18.0, 0.15}}},
                        {"one across the other", {{4.0, 8.0, 300.0, 3000.0, -15.0, 0.5}, {4.5, 7.5, 2500.0, 400.0, 12.0, 0.5}}}};
  constexpr uint32_t kN = panel::StrokeReach::kPlaces;
  std::vector<double> hz(kN);
  for (uint32_t k = 0; k < kN; ++k) hz[k] = panel::hzOfT(static_cast<double>(k) / (kN - 1));
  for (const Case& c : cases) {
    CAPTURE(c.what);
    EqUi u;
    for (const Stroke& s : c.strokes) strokeOn(u, s.beat0, s.beat1, s.hz0, s.hz1, s.db, s.radius);
    const doc::PaintEq eq = *doc::paintEq(u.doc(), {u.track, u.eq});
    const double rate = u.ctx.sampleRate();
    panel::StrokeReach r;
    REQUIRE(r.set(std::make_shared<const doc::PaintEq>(eq), rate));
    while (r.busy()) (void)r.work(1e6);
    REQUIRE(r.low().size() == kN);
    std::vector<std::complex<double>> turns, h(kN);
    visualizer::turnsOf(hz, rate, turns);
    std::vector<double> least(kN, 1e18), most(kN, 0.0);
    double q = 0.0;
    for (const Stroke& s : c.strokes) {
      constexpr int kMoments = 4000;
      const double from = (s.beat0 - 0.5) * kPpq, to = (s.beat1 + 0.5) * kPpq;
      for (int i = 0; i <= kMoments; ++i) {
        const double tick = from + (to - from) * i / kMoments;
        std::fill(h.begin(), h.end(), 1.0);
        for (const doc::PaintBand& b : eq.bands) {
          visualizer::timesBandAt(b, tick, rate, turns, h.data());
          if (b.gain.lane && std::fabs(b.gain.at(tick)) > 1.0) q = std::max(q, b.q.at(tick));
        }
        for (uint32_t k = 1; k < kN; ++k) least[k] = std::min(least[k], std::norm(h[k])), most[k] = std::max(most[k], std::norm(h[k]));
      }
    }
    double worst = 0.0, at = 0.0;
    for (uint32_t k = 1; k < kN; ++k) {
      for (const double off : {r.low()[k] - 10.0 * std::log10(least[k]), r.high()[k] - 10.0 * std::log10(most[k])})
        if (std::fabs(off) > std::fabs(worst)) worst = off, at = hz[k];
    }
    // Whether the EQ itself, played as it is painted, has bumps along the way: a place against the line between those half a sixth of an octave beside it.
    double bump = 0.0;
    const Stroke& way = c.strokes.back();
    for (uint32_t k = 8; k + 8 < kN; ++k)
      if (hz[k - 4] > std::min(way.hz0, way.hz1) * 1.15 && hz[k + 4] < std::max(way.hz0, way.hz1) / 1.15) {
        const std::vector<double>& e = way.db < 0.0 ? least : most;
        bump = std::max(bump, std::fabs(10.0 * std::log10(e[k]) - 5.0 * (std::log10(e[k - 4]) + std::log10(e[k + 4]))));
      }
    MESSAGE(c.what << ": " << r.moments() << " moments, Q up to " << q << "; most it is off: " << worst << " dB at " << at << " Hz; bumps of the EQ itself along the last stroke: " << bump << " dB");
    CHECK(std::fabs(worst) <= 0.3);
  }
}

namespace {

// One band whose lanes are set here, over 8 beats; the reach of it against itself at `kMoments` moments, dB; what is under -36 dB counts as that (a
// filter's far side). Where a Notch comes by nothing is left: no number of moments would show that.
struct Bent {
  uint32_t type = 4, stages = 1;
  double hz[2] = {300.0, 2400.0}, q[2] = {2.0, 2.0}, db[2] = {-20.0, -20.0};
  float curve[3] = {0.0f, 0.0f, 0.0f};  // of the Frequency, the Q and the Gain
  bool jump = false;                    // half way, at once
};
doc::PaintEq bentEq(const doc::PaintEq& like, const Bent& c) {
  doc::PaintEq eq = like;
  eq.bands.resize(1);
  doc::PaintBand& b = eq.bands[0];
  b.type = c.type, b.stages = c.stages;
  const double* ends[3] = {c.hz, c.q, c.db};
  int k = 0;
  for (doc::PaintParam* p : {&b.frequency, &b.q, &b.gain}) {
    const double* v = ends[k];
    const auto a = static_cast<float>(dsp::curvePosition(p->curve, dsp::curveOutput(p->curve, v[0]))), z = static_cast<float>(dsp::curvePosition(p->curve, dsp::curveOutput(p->curve, v[1])));
    const float curve = c.curve[k++];
    p->position = a;
    if (v[0] == v[1]) continue;
    auto l = std::make_shared<doc::AutomationLane>();
    if (c.jump) l->points = {{0, a, 0.0f, {}}, {4 * kPpq, a, 0.0f, {}}, {4 * kPpq, z, 0.0f, {}}, {8 * kPpq, z, 0.0f, {}}};
    else l->points = {{0, a, curve, {}}, {8 * kPpq, z, 0.0f, {}}};
    p->lane = std::move(l);
  }
  return eq;
}
struct Miss {
  double db = 0.0, hz = 0.0;
  uint64_t moments = 0;
};
Miss missOf(const doc::PaintEq& eq, double rate, uint32_t every = 3) {
  constexpr uint32_t kN = panel::StrokeReach::kPlaces;
  constexpr int kMoments = 6000;
  panel::StrokeReach r;
  REQUIRE(r.set(std::make_shared<const doc::PaintEq>(eq), rate));
  while (r.busy()) (void)r.work(1e6);
  REQUIRE(r.low().size() == kN);
  std::vector<double> hz;
  for (uint32_t k = 1; k < kN; k += every) hz.push_back(panel::hzOfT(static_cast<double>(k) / (kN - 1)));
  std::vector<std::complex<double>> turns, h(hz.size());
  visualizer::turnsOf(hz, rate, turns);
  std::vector<double> least(hz.size(), 1e18), most(hz.size(), 0.0);
  for (int i = 0; i <= kMoments; ++i) {
    std::fill(h.begin(), h.end(), 1.0);
    visualizer::timesBandAt(eq.bands[0], 8.0 * kPpq * i / kMoments, rate, turns, h.data());
    for (size_t k = 0; k < hz.size(); ++k) {
      const double p = h[k].real() * h[k].real() + h[k].imag() * h[k].imag();
      least[k] = p < least[k] ? p : least[k], most[k] = p > most[k] ? p : most[k];
    }
  }
  if (eq.bands[0].type == 3)
    for (size_t k = 0; k < hz.size(); ++k) {
      const doc::PaintParam& f = eq.bands[0].frequency;
      if (const auto [a, b] = std::minmax({f.at(0.0), f.at(8.0 * kPpq)}); hz[k] >= a && hz[k] <= b) least[k] = 0.0;
    }
  Miss m;
  m.moments = r.moments();
  const auto seen = [](double db) { return std::max(db, -36.0); };
  for (size_t k = 0; k < hz.size(); ++k)
    for (const double off : {seen(r.low()[1 + k * every]) - seen(10.0 * std::log10(least[k])), seen(r.high()[1 + k * every]) - seen(10.0 * std::log10(most[k]))})
      if (std::fabs(off) > std::fabs(m.db)) m.db = off, m.hz = hz[k];
  return m;
}

}  // namespace

TEST_CASE("VS.53 reach: nothing is missed between two moments where a lane's segment is bent, a knob uneven, a filter sharp; a jump has nothing in between") {
  EqUi u;
  const doc::PaintEq like = *doc::paintEq(u.doc(), {u.track, u.eq});
  const double rate = u.ctx.sampleRate();
  const std::pair<const char*, Bent> cases[] = {
      {"the frequency, slow first", {.q = {3.7, 3.7}, .curve = {1.0f, 0.0f, 0.0f}}},
      {"the frequency, fast first", {.q = {3.7, 3.7}, .curve = {-1.0f, 0.0f, 0.0f}}},
      {"the frequency, a little", {.q = {3.7, 3.7}, .curve = {0.25f, 0.0f, 0.0f}}},
      {"all three, each its own way", {.q = {0.7, 5.0}, .db = {-3.0, -22.0}, .curve = {0.6f, -1.0f, 1.0f}}},
      {"straight, through the lowest octaves", {.hz = {2.0, 500.0}}},
      {"a Low Pass with a resonance", {.type = 0, .hz = {200.0, 8000.0}, .q = {10.0, 10.0}, .curve = {0.5f, 0.0f, 0.0f}}},
      {"a shelf whose gain alone moves (its corner goes with it)", {.type = 5, .hz = {175.0, 175.0}, .q = {12.0, 12.0}, .db = {-18.0, 0.0}}},
      {"a shelf with a resonance, across", {.type = 6, .hz = {200.0, 8000.0}, .q = {10.0, 10.0}, .db = {15.0, 15.0}, .curve = {-0.5f, 0.0f, 0.0f}}},
      {"a Band Pass of four stages", {.type = 2, .stages = 4, .hz = {8000.0, 200.0}, .q = {10.0, 10.0}}},
      {"the sharpest Notch, over ten octaves", {.type = 3, .hz = {15.0, 15000.0}, .q = {40.0, 40.0}, .curve = {-1.0f, 0.0f, 0.0f}}},
      {"a High Pass of four stages, with one", {.type = 1, .stages = 4, .hz = {40.0, 600.0}, .q = {2.0, 2.0}}}};
  for (const auto& k : cases) {
    const std::string what = k.first;
    CAPTURE(what);
    const Miss m = missOf(bentEq(like, k.second), rate);
    MESSAGE(what << ": " << m.moments << " moments; most it is off: " << m.db << " dB at " << m.hz << " Hz");
    CHECK(std::fabs(m.db) <= 0.3);
  }
  const Miss m = missOf(bentEq(like, {.hz = {100.0, 6400.0}, .q = {8.0, 8.0}, .jump = true}), rate);
  CHECK(std::fabs(m.db) <= 0.01);
  CHECK(m.moments <= 4);
}

// Within 0.3 dB, but 1 dB for a shelf with a Q over 4: a very sharp section of a shelf is not one that goes along evenly in the EQ itself (its zeros
// are fitted at 16 frequencies, svf_design.cpp shelfFit: as the corner moves they jump), so that no even step finds all it does.
TEST_CASE("VS.53 reach: nothing is missed between two moments: every type, sharp and flat, along every bend a segment can have" * doctest::test_suite("slow")) {
  EqUi u;
  const doc::PaintEq like = *doc::paintEq(u.doc(), {u.track, u.eq});
  const double rate = u.ctx.sampleRate();
  for (uint32_t type = 0; type < 7; ++type) {  // (7, an All Pass, is as loud everywhere: it has no reach)
    const bool shelf = type == static_cast<uint32_t>(dsp::SvfMode::LowShelf) || type == static_cast<uint32_t>(dsp::SvfMode::HighShelf);
    std::string most;
    uint64_t moments = 0, count = 0;
    for (const uint32_t stages : {1u, 4u}) {
      if (stages > 1 && !doc::bandTypeHasStages(type)) continue;
      for (const double q : {0.3, 0.71, 4.0, 12.0}) {
        double worst = 0.0;
        for (const float curve : {-1.0f, -0.75f, -0.5f, -0.25f, 0.0f, 0.25f, 0.5f, 0.75f, 1.0f})
          for (const int which : {0, 1, 2, 3}) {  // the frequency, the Q, the gain bent, all of them
            Bent c{.type = type, .stages = stages, .hz = {150.0, 5000.0}, .q = {q, q}, .db = {18.0, 18.0}};
            if (which == 1 || which == 3) c.q[1] = q > 1.0 ? 0.5 * q : 3.0 * q;
            if (which == 2 || which == 3) c.db[0] = -6.0;
            if (which == 1 || which == 2) c.hz[0] = 1000.0;
            if (which == 2 && !doc::bandTypeHasGain(type)) continue;
            for (int k = 0; k < 3; ++k) c.curve[k] = which == 3 && k == 1 ? -curve : curve;
            const Miss m = missOf(bentEq(like, c), rate, 7);
            const std::string what = "type " + std::to_string(type) + ", " + std::to_string(stages) + " stages, Q " + std::to_string(q) + ", bent " + std::to_string(curve) + " (" + std::to_string(which) + "): " +
                                     std::to_string(m.moments) + " moments, at " + std::to_string(m.hz) + " Hz";
            CAPTURE(what);
            CHECK(std::fabs(m.db) <= (shelf && q > 4.0 ? 1.0 : 0.3));
            worst = std::max(worst, std::fabs(m.db)), moments += m.moments, ++count;
          }
        char b[80];
        std::snprintf(b, sizeof b, "%s%u x Q %g: %.3f", most.empty() ? "" : ", ", stages, q, worst);
        most += b;
      }
    }
    MESSAGE("type " << type << ": " << count << " bands, " << moments / count << " moments each; most it is off, dB: " << most);
  }
}

TEST_CASE("VS.53 reach: only of an EQ that something moves in; worked out when a stroke or a knob changes, not when the playhead does") {
  EqUi u;
  const auto moments = [&] { return panel::test::reachMoments(u.element("response")); };
  (void)settleReach(u);
  CHECK_FALSE(reachAt(u, 330).has_value());
  CHECK(moments() == 0);
  (void)paintTwo(u.st(), u.track, u.eq);
  (void)settleReach(u);
  REQUIRE(reachAt(u, 330).has_value());
  const uint64_t m0 = moments();
  CHECK(m0 > 0);
  for (const double beat : {0.0, 9.0, 11.0, 26.0}) locate(u, static_cast<Ticks>(beat * kPpq));
  (void)settleReach(u);
  CHECK(moments() == m0);
  // A knob of a band that stands: all of it moves by what that one does.
  const panel::test::Reach was = *reachAt(u, 150);
  setUnits(u.st(), u.info().bands[0][0].gain, 6.0);
  (void)settleReach(u);
  CHECK(moments() > m0);
  CHECK(reachAt(u, 150)->low > was.low + 1.0f);
  CHECK(reachAt(u, 150)->high > was.high + 1.0f);
  // What has nothing to do with this EQ changes nothing; a cable alone (no block, no lane) that moves a painted band does: its own
  // response is not told then, so there is no area.
  const uint64_t m1 = moments();
  REQUIRE(u.st().dispatch(doc::SetTrackVolume{u.track, -4.0f}).ok());
  (void)settleReach(u);
  CHECK(moments() == m1);
  CHECK(reachAt(u, 330).has_value());
  const doc::DeviceId lfo = test_blocks::addModule(u.st(), u.track, "lfo", doc::ops::kOffPath);
  (void)settleReach(u);
  REQUIRE(reachAt(u, 330).has_value());
  run(u.st(), doc::ops::connectWire(u.doc(), u.st().ids(), lfo, "y", u.info().bands[0][0].gain, std::string(doc::kValueParam)));
  (void)settleReach(u);
  CHECK_FALSE(reachAt(u, 330).has_value());
  REQUIRE(u.st().undo());
  (void)settleReach(u);
  CHECK(reachAt(u, 330).has_value());
  REQUIRE(u.st().undo());  // (the LFO)
  REQUIRE(u.st().undo());  // (the fader)
  // The automation of its Gain overridden: it stands at its knob.
  const std::optional<doc::PaintEq> eq = doc::paintEq(u.doc(), {u.track, u.eq});
  for (const doc::PaintBand& b : eq->bands)
    if (b.gain.lane)
      for (const doc::PaintParam* p : {&b.frequency, &b.q, &b.gain}) u.ctx.overrideAutomation(doc::ParamRef::device(p->block, std::string(doc::kValueParam)));
  (void)settleReach(u);
  CHECK_FALSE(reachAt(u, 330).has_value());
  u.ctx.reenableAutomation();
  (void)settleReach(u);
  CHECK(reachAt(u, 330).has_value());
  for (int k = 0; k < 3; ++k) REQUIRE(u.st().undo());  // (the knob, the strokes)
  (void)settleReach(u);
  CHECK_FALSE(reachAt(u, 330).has_value());
}

TEST_CASE("VS.53 reach: what is beyond the display's range is cut at its frame, not scaled down") {
  EqUi u;
  locate(u, 40 * kPpq);  // (where no stroke is: the curves are the same with and without them)
  (void)settleReach(u);
  const auto picture = [&] {
    auto r = u.d.render();
    REQUIRE(r.ok());
    return std::move(*r);
  };
  const Image before = picture();
  for (int k = 0; k < 3; ++k) strokeOn(u, 4.0, 8.0, 1000.0, 1000.0, -24.0);
  (void)settleReach(u);
  const panel::Element& e = u.element("response");
  const auto r = panel::test::reach(e, static_cast<float>(panel::test::axisT(1000.0)) * e.desc().w);
  REQUIRE(r.has_value());
  CHECK(r->low < -40.0f);  // (the display goes to -24)
  const panel::test::ResponseArea mag = *panel::test::area(e, 0), phase = *panel::test::area(e, 1);
  CHECK(*panel::test::yOfDb(e, static_cast<double>(r->low)) > mag.y1 + 5.0f);
  const Image after = picture();
  const auto differs = [&](float y0, float y1) {
    const Vec2 a = u.at("response", {1.0f, y0}), b = u.at("response", {e.desc().w - 1.0f, y1});
    size_t n = 0;
    for (auto y = static_cast<uint32_t>(std::ceil(a.y)); y < static_cast<uint32_t>(b.y); ++y)
      for (auto x = static_cast<uint32_t>(std::ceil(a.x)); x < static_cast<uint32_t>(b.x); ++x)
        n += std::equal(before.pixel(x, y), before.pixel(x, y) + 3, after.pixel(x, y)) ? 0u : 1u;
    return n;
  };
  CHECK(differs(mag.y0 + 1.0f, mag.y1 - 1.0f) > 500);
  CHECK(differs(mag.y1 + 1.0f, phase.y1) == 0);
}

TEST_CASE("VS.53 reach: gone while the EQ is split; what it shows after that is of the strokes there are then, not of those before") {
  const auto others = [](EqUi& u) {
    for (int k = 0; k < 6; ++k) strokeOn(u, 1.0 + 2.0 * k, 2.5 + 2.0 * k, 60.0 * (1 << k), 66.0 * (1 << k), k % 2 == 0 ? -20.0 : 20.0, 0.8);
    (void)settleReach(u);
  };
  EqUi u, fresh;
  strokeOn(u, 4.0, 8.0, 1000.0, 1000.0, -6.0);
  (void)settleReach(u);
  REQUIRE(reachAt(u, 330).has_value());
  const float one = reachAt(u, 330)->fill;
  run(u.st(), doc::ops::setEqMode(u.doc(), u.st().ids(), u.eq, doc::EqMode::LeftRight));
  (void)settleReach(u);
  CHECK_FALSE(reachAt(u, 330).has_value());
  REQUIRE(u.st().undo());  // (the mode)
  REQUIRE(u.st().undo());  // (the stroke)
  others(u);
  others(fresh);
  REQUIRE(reachAt(u, 330).has_value());
  REQUIRE(reachAt(fresh, 330).has_value());
  CHECK(reachAt(fresh, 330)->fill < one - 0.1f);
  CHECK(reachAt(u, 330)->fill == reachAt(fresh, 330)->fill);  // (worked out with the points that are drawn)
}

TEST_CASE("VS.53 reach: the more of the display the area covers, the fainter its fill, a little with each stroke; pictures") {
  EqUi u;
  float was = 1.0f;
  for (int k = 0; k < 20; ++k) {
    CAPTURE(k);
    const double hz = 40.0 * std::pow(300.0, k / 19.0);
    strokeOn(u, 1.0 + 2.0 * k, 2.5 + 2.0 * k, hz, hz * 1.1, k % 2 == 0 ? -20.0 : 20.0, 0.8);
    (void)settleReach(u);
    const auto r = reachAt(u, 330);
    REQUIRE(r.has_value());
    CHECK(r->fill <= was + 0.02f);
    CHECK(r->fill >= was - 0.15f);
    CHECK(r->fill > 0.0f);
    was = r->fill;
  }
  MESSAGE("20 strokes all over: the fill has " << was << " of what it has at most");
  CHECK(was < 0.6f);
  if (const char* dir = std::getenv("PQ_REACH_PICTURES"); dir != nullptr) {
    const auto shot = [&](EqUi& x, const std::string& name) {
      CHECK(panel::test::showSpectrum(x.element("response"), fakeSpectrum()));
      auto r = x.d.render();
      REQUIRE(r.ok());
      CHECK(writePng((std::filesystem::path(dir) / (name + ".png")).string(), *r).ok());
    };
    locate(u, static_cast<Ticks>(9.75 * kPpq));
    shot(u, "reach_all_over");
    EqUi x;
    strokeOn(x, 4.0, 8.0, 100.0, 100.0, -20.0);
    strokeOn(x, 6.0, 12.0, 500.0, 900.0, -22.0);
    (void)settleReach(x);
    locate(x, static_cast<Ticks>(7.0 * kPpq));
    shot(x, "reach_two_strokes_spectrum");
  }
}

TEST_CASE("VS.53 reach perf: 1, 20 and 200 strokes: until the area is there, the longest frame of it, a frame while the song plays" * doctest::test_suite("perf")) {
  for (const int count : {0, 1, 20, 200}) {
    EqUi u;
    for (int k = 0; k < count; ++k) {
      const double hz = 60.0 * std::pow(150.0, (k * 7 % 20) / 19.0);
      strokeOn(u, 1.0 + 2.0 * k, 2.5 + 2.0 * k, hz, hz * (k % 3 == 0 ? 2.0 : 1.05), k % 2 == 0 ? -9.0 : 6.0, 0.6);
    }
    (void)settleReach(u);
    const auto cpu = [&](auto&& f) {
      const double t0 = pq::test::threadCpuUs();
      f();
      return pq::test::threadCpuUs() - t0;
    };
    // Each time a knob of a band that stands is turned: all of it anew.
    double all = 0.0, longest = 0.0;
    int frames = 0;
    const uint64_t m0 = panel::test::reachMoments(u.element("response"));
    constexpr int kTimes = 10;
    for (int k = 0; k < kTimes; ++k) {
      setUnits(u.st(), u.info().bands[0][0].gain, 1.0 + 0.1 * k);
      do {
        const double us = cpu([&] { u.d.advance(1.0 / 60.0), u.d.step(); });
        all += us, longest = std::max(longest, us), ++frames;
      } while (panel::test::reachBusy(u.element("response")));
    }
    const uint64_t m1 = panel::test::reachMoments(u.element("response"));
    double playing = 0.0;
    for (int k = 0; k < 200; ++k)
      playing += cpu([&] {
        u.port.setPlayheadTick(2 * kPpq + k * (kPpq / 8));
        u.view().applyAutomation();
        u.d.step();
      });
    MESSAGE(count << " strokes, " << (m1 - m0) / kTimes << " moments: " << frames / kTimes << " frames of " << all / frames << " us (the longest " << longest << " us); a frame while the playhead moves "
                  << playing / 200 << " us");
    CHECK(panel::test::reachMoments(u.element("response")) == m1);
  }
}

TEST_CASE("VS.53 curve dB: eight at a time, within 0.0005 dB of the logarithm (0.05 would do on a screen); a singular point keeps the value before it") {
  std::mt19937 rng(53);
  std::uniform_real_distribution<double> db(-170.0, 170.0), turn(0.0, 6.283185307179586);
  for (const size_t stride : {size_t{1}, size_t{4}}) {
    constexpr uint32_t n = 4099;  // (not a multiple of eight)
    std::vector<Cx> h(n * stride, Cx(3.0, 4.0));
    std::vector<double> want(n);
    for (uint32_t k = 0; k < n; ++k) {
      want[k] = k < 1024 ? -48.0 + 96.0 * k / 1023.0 : db(rng);  // (what a display can show, closely; then all of it)
      h[k * stride] = std::polar(std::pow(10.0, want[k] / 20.0), turn(rng));
    }
    std::vector<float> got(n);
    panel::curveDb(h.data(), stride, n, got.data());
    double worst = 0.0;
    for (uint32_t k = 0; k < n; ++k) worst = std::max(worst, std::fabs(static_cast<double>(got[k]) - want[k]));
    MESSAGE("stride " << stride << ": at most " << worst << " dB off");
    CHECK(worst < 0.0005);
    const double inf = std::numeric_limits<double>::infinity(), nan = std::numeric_limits<double>::quiet_NaN();
    h[0] = {nan, 0.0}, h[17 * stride] = {inf, 0.0}, h[18 * stride] = {0.0, nan}, h[4098 * stride] = {inf, inf}, h[40 * stride] = {0.0, 0.0};
    const float before = got[16], last = got[4097];
    panel::curveDb(h.data(), stride, n, got.data());
    CHECK(got[0] == 0.0f);
    CHECK(got[17] == before);
    CHECK(got[18] == before);
    CHECK(got[4098] == last);
    CHECK(got[40] == doctest::Approx(panel::kCurveFloorDb).epsilon(0.001));
  }
}

TEST_CASE("VS.53 curve points: zoomed in, where the points lie 1.5 px and more apart, a sharp tip stays round: the picture of all of them, to the pixel") {
  const auto differ = [](const Image& x, const Image& y) {
    REQUIRE(x.width == y.width);
    REQUIRE(x.height == y.height);
    size_t n = 0;
    for (uint32_t j = 0; j < x.height; ++j)
      for (uint32_t i = 0; i < x.width; ++i) n += std::equal(x.pixel(i, j), x.pixel(i, j) + 4, y.pixel(i, j)) ? 0u : 1u;
    return n;
  };
  // At 2 px a unit the curve's 768 points lie 1.2 px apart and are thinned, the area's 384 2.4 px and are not; at 1, both are.
  for (const float scale : {1.0f, 2.0f, 2.6f, 4.0f}) {
    CAPTURE(scale);
    Alone a;
    const doc::EqInfo e = a.info();
    setUnits(a.st(), e.bands[0][1].frequency, 700.0);
    setUnits(a.st(), e.bands[0][1].gain, 18.0);
    setUnits(a.st(), e.bands[0][1].q, 30.0);
    setUnits(a.st(), e.bands[0][2].gain, -15.0);
    setUnits(a.st(), e.bands[0][2].q, 12.0);
    (void)paintTwo(a.st(), a.track, a.group);
    a.show(scale);
    do {
      a.d->advance(1.0 / 60.0);
      a.d->step();
    } while (panel::test::reachBusy(a.element("response")));
    REQUIRE(panel::test::reach(a.element("response"), panel::test::responseX(a.element("response"), 365)).has_value());
    const Image drawn = a.render();
    panel::test::drawAllPoints(a.element("response"), true);
    const Image all = a.render();
    const float apart = panel::test::responseX(a.element("response"), 1) * scale;
    const size_t px = differ(drawn, all);
    MESSAGE(scale << " px a unit, points " << apart << " px apart: " << px << " px differ from the picture of all points");
    CHECK((px == 0) == (apart >= 1.5f));
    if (const char* dir = std::getenv("PQ_REACH_PICTURES"); dir != nullptr) CHECK(writePng((std::filesystem::path(dir) / ("curve_points_" + std::to_string(static_cast<int>(10.0f * scale)) + ".png")).string(), drawn).ok());
  }
}

TEST_CASE("PL.2 curve points: drawn small, a display has fewer of them, more where a band is sharp; the picture is that of all of them") {
  // Between the pictures: the largest step of a colour (of 255), the mean one, and how many pixels are more than a tenth off.
  const auto differ = [](const Image& x, const Image& y) {
    REQUIRE(x.width == y.width);
    REQUIRE(x.height == y.height);
    struct {
      int most = 0;
      double mean = 0.0;
      int seen = 0;
    } r;
    for (uint32_t j = 0; j < x.height; ++j)
      for (uint32_t i = 0; i < x.width; ++i) {
        int here = 0;
        for (int c = 0; c < 3; ++c) {
          const int d = std::abs(int{x.pixel(i, j)[c]} - int{y.pixel(i, j)[c]});
          here = std::max(here, d);
          r.mean += d / (3.0 * x.width * x.height);
        }
        r.most = std::max(r.most, here);
        r.seen += here > 25 ? 1 : 0;
      }
    return r;
  };
  const uint32_t all = panel::test::responsePoints();
  struct Case {
    float px;  // how wide the display is drawn
    double q, stages;
    uint32_t points;
  };
  for (const Case c : {Case{40.0f, 0.71, 1.0, all / 4}, Case{60.0f, 4.0, 1.0, all / 4}, Case{100.0f, 0.71, 1.0, all / 2}, Case{60.0f, 8.0, 1.0, all / 2}, Case{16.0f, 8.0, 1.0, all / 2},
                       Case{60.0f, 2.0, 16.0, all / 2}, Case{60.0f, 9.0, 1.0, all}, Case{140.0f, 0.71, 1.0, all}}) {
    int most = 0, seen = 0;
    double mean = 0.0;
    for (const double hz : {97.0, 211.0, 700.0, 733.0, 1490.0, 5210.0}) {
      CAPTURE(c.px);
      CAPTURE(c.q);
      CAPTURE(hz);
      Alone a;
      test_blocks::openStrip(a.st(), a.group);  // EQ.7: the picture `mean` is of has every band's column, as when its bound was set
      const doc::EqInfo e = a.info();
      setUnits(a.st(), e.bands[0][1].frequency, hz);
      setUnits(a.st(), e.bands[0][1].gain, 18.0);
      setUnits(a.st(), e.bands[0][1].q, c.q);
      setUnits(a.st(), e.bands[0][2].gain, -15.0);
      if (c.stages > 1.0) setUnits(a.st(), e.bands[0][2].stages, c.stages), setUnits(a.st(), e.bands[0][2].q, c.q);
      a.show(1.0f);
      const float scale = c.px / a.element("response").desc().w;
      a.d.reset();
      a.show(scale);
      const Image drawn = a.render();
      CHECK(panel::test::responsePoints(a.element("response")) == c.points);
      panel::test::evaluateAllPoints(a.element("response"), true);
      const Image full = a.render();
      CHECK(panel::test::responsePoints(a.element("response")) == all);
      const auto d = differ(drawn, full);
      most = std::max(most, d.most), mean = std::max(mean, d.mean), seen = std::max(seen, d.seen);
      if (const char* dir = std::getenv("PQ_REACH_PICTURES"); dir != nullptr) {
        const std::string name = "few_" + std::to_string(static_cast<int>(c.px)) + "_" + std::to_string(static_cast<int>(c.q)) + "_" + std::to_string(static_cast<int>(hz));
        CHECK(writePng((std::filesystem::path(dir) / (name + "_a.png")).string(), drawn).ok());
        CHECK(writePng((std::filesystem::path(dir) / (name + "_b.png")).string(), full).ok());
      }
    }
    MESSAGE(c.px << " px wide, Q " << c.q << " x " << c.stages << ": " << c.points << " points; at most " << most << " of 255 off in a pixel, " << mean << " on average, " << seen << " pixels more than a tenth");
    // A pixel or two at a band's tip, a quarter as bright at most. (Thinning, which both have, moves one by up to 35.)
    CHECK(seen <= 2);
    CHECK(most <= 64);
    CHECK(mean <= 0.2);
    if (c.points == all) CHECK(most == 0);
  }
}

TEST_CASE("VS.53 recordings: what is drawn anew each frame anyway keeps none, and is the same picture drawn whole, in one part and in two; what rests is right clipped and moved") {
  EqUi u;
  (void)paintTwo(u.st(), u.track, u.eq);
  const panel::GroupPanelFace& face = *u.host().panelFace();
  const auto picture = [&] {
    auto r = u.d.render();
    REQUIRE(r.ok());
    return std::move(*r);
  };
  const auto whole = [&] {
    u.d.tree().damage().addAll();
    return picture();
  };
  const auto differ = [](const Image& a, const Image& b, const ClipRect& r) {
    size_t n = 0;
    for (int32_t y = r.y0; y < r.y1; ++y)
      for (int32_t x = r.x0; x < r.x1; ++x)
        n += std::equal(a.pixel(static_cast<uint32_t>(x), static_cast<uint32_t>(y)), a.pixel(static_cast<uint32_t>(x), static_cast<uint32_t>(y)) + 4,
                        b.pixel(static_cast<uint32_t>(x), static_cast<uint32_t>(y))) ? 0u : 1u;
    return n;
  };
  const auto rectOf = [&](std::string_view kind, float x0, float y0, float x1, float y1) {  // parts of the element
    const panel::Element& e = u.element(kind);
    const Vec2 a = u.at(kind, {x0 * e.desc().w, y0 * e.desc().h}), b = u.at(kind, {x1 * e.desc().w, y1 * e.desc().h});
    return ClipRect{static_cast<int32_t>(std::lround(a.x)), static_cast<int32_t>(std::lround(a.y)), static_cast<int32_t>(std::lround(b.x)), static_cast<int32_t>(std::lround(b.y))};
  };
  for (const double beat : {9.0, 9.5, 10.0}) locate(u, static_cast<Ticks>(beat * kPpq));
  CHECK(face.stats().straight >= 1u);
  CHECK(face.stats().recorded >= face.stats().straight);
  const ClipRect left = rectOf("response", 0.1f, 0.05f, 0.35f, 0.4f), right = rectOf("response", 0.6f, 0.1f, 0.9f, 0.5f), strip = rectOf("bandtype", 0.1f, 0.1f, 0.6f, 0.9f);
  for (const double beat : {10.0, 11.0, 24.0, 40.0}) {
    CAPTURE(beat);
    locate(u, static_cast<Ticks>(beat * kPpq));
    const Image all = whole();
    // One part of it; two parts in one frame, and again (now it is recorded for the second one at once); one again; what rests, clipped.
    for (const std::vector<ClipRect>& parts : std::vector<std::vector<ClipRect>>{{left}, {left, right}, {left, right}, {right}, {right}, {strip}}) {
      u.d.tree().damage().clear();
      for (const ClipRect& r : parts) u.d.tree().damage().addPixels(r);
      REQUIRE_FALSE(u.d.tree().damage().full());
      REQUIRE(u.d.tree().damage().rects().size() == parts.size());
      const Image some = picture();
      for (const ClipRect& r : parts) CHECK(differ(all, some, r) == 0);
    }
  }
  // Moved by some pixels: as if everything were drawn anew there.
  dynamic_cast<Splitter&>(*u.d.find("main/body")).setPosition(287.0f);
  u.d.tree().layoutNow();
  const Image moved = whole();
  REQUIRE(u.d.setTheme(std::make_shared<Theme>(*u.d.resources().theme)).ok());
  const Image anew = whole();
  CHECK(differ(moved, anew, {0, 0, static_cast<int32_t>(moved.width), static_cast<int32_t>(moved.height)}) == 0);
}
