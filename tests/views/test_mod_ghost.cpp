// bug-mod-ghost (pq/views/live_modulation.h; element.h "ghost"; meta_face.h Face::paintGhosts): every control that shows
// a param live modulation moves draws a translucent GHOST of itself at the modulated value, the solid control at the
// knob; a response display draws the response there as a silhouette (test_eq_displays.cpp).
//   generic    an element kind registered here, which knows nothing of ghosts, gets its ghost pass (its position() the
//              modulated one) — knobs and sliders too; a stopped source clears every ghost
//   polling    the PanelHost reads the modulation at its frame ticks while it is live and a modulated control is shown
//              (real timers: a new value repaints the ghost with no notify), one source read per frame for every
//              panel; nothing is read with no wire or while the source sleeps
//   meta       every native engine face (MetaFace::paintGhosts) paints its ghost pass when a param has a ghost, nothing
//              otherwise
//   goldens    (2x) panel-mod-ghosts (the panel project's knobs in four pointer styles and its sliders, modulated),
//              eq-mod-ghost (an EQ band's Frequency modulated: the silhouette)
#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <memory>
#include <string>
#include <vector>

#include "../support/blocks.h"
#include "../ui/golden_check.h"
#include "pq/document/devices.h"
#include "pq/document/edit_devices.h"
#include "pq/document/edit_panels.h"
#include "pq/document/edit_tracks.h"
#include "pq/document/modules_eq.h"
#include "pq/document/item_strip.h"
#include "pq/document/panel.h"
#include "pq/meta/registry.h"
#include "pq/ui/image.h"
#include "pq/ui/test_driver.h"
#include "pq/ui/theme.h"
#include "pq/views/device_chain/wiring.h"
#include "pq/views/fake_transport.h"
#include "pq/views/live_modulation.h"
#include "pq/views/meta/meta_face.h"
#include "pq/views/panel/element.h"
#include "pq/views/panel/group_panel_face.h"
#include "pq/views/panel/response_display.h"
#include "pq/views/project_patch/project_patch_view.h"
#include "pq/views/shell/shell.h"
#include "pq/views/view_context.h"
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

// The clock the modulation's once-per-frame read goes by (MetaFace::setClock): the test's.
double gNow = 1000.0;
double testNow() { return gNow; }

// ---- an element kind that knows nothing about ghosts ------------------------------------------------------------------

struct ProbeLog {
  std::vector<double> solid, ghost;  // the position each pass read
};
ProbeLog& probeLog() {
  static ProbeLog l;
  return l;
}

// It declares its value (one Control binding) and draws a disc where it reads it: nothing else.
class Probe final : public panel::Element {
public:
  using Element::Element;
  void paintLive(FacePainter& p, const panel::ElementEnv& env) override {
    const doc::Binding* b = binding();
    if (b == nullptr) return;
    const double v = env.target->position(*b);
    (env.ghost ? probeLog().ghost : probeLog().solid).push_back(v);
    p.disc({desc_.w * static_cast<float>(v), desc_.h * 0.5f}, 3.0f, env.theme->face.value);
  }
};
constexpr std::string_view kProbeSlots[] = {"value"};
void registerProbe() {
  static const bool done = [] {
    panel::ElementSchema s;
    s.kind = "test-ghost-probe";
    s.label = "Ghost Probe";
    s.slots = kProbeSlots;
    return panel::registerElement(s, [](const doc::PanelElement& d) -> std::unique_ptr<panel::Element> {
      return std::make_unique<Probe>(d);
    });
  }();
  REQUIRE(done);
}

// The GU.3 panel project (knobs in four styles, sliders, …) in a PanelHost, with an LFO's cables into Level, Cutoff,
// Drive and Mix, a probe element bound to Level, and a fixed modulation source.
struct Ghosts {
  FakeTransport port;
  ViewContext ctx{port};
  project_patch::PanelProjectIds ids;
  TestDriver d;
  panel::PanelHost* host = nullptr;
  FixedModulationSource src;
  doc::DeviceId lfo;
  const std::string vp{doc::kValueParam};

  explicit Ghosts(float scale = 1.0f, bool wires = true)
      : d(static_cast<uint32_t>(480 * scale), static_cast<uint32_t>(220 * scale), scale) {
    registerProbe();
    probeLog() = {};
    MetaFace::setClock(&testNow);
    ctx.setDeviceLibrary(&devLib());
    doc::DocumentStore& st = ctx.store();
    REQUIRE(project_patch::buildPanelProject(st, &ids).ok());
    if (wires) {
      lfo = test_blocks::addModule(st, ids.keys, "lfo", doc::ops::kOffPath);
      for (const doc::DeviceId t : {ids.level, ids.cutoff, ids.drive, ids.mix})
        run(st, doc::ops::connectWire(*st.current(), st.ids(), lfo, "y", t, vp));
    }
    {  // the probe, bound to Level, along the panel's bottom edge
      const doc::Device* g = doc::findDevice(*st.current(), ids.group).device;
      REQUIRE(g != nullptr);
      REQUIRE(g->hasPanel());
      auto p = std::make_shared<doc::Panel>(*g->panel);
      doc::PanelElement e;
      e.kind = "test-ghost-probe";
      e.x = 250.0f, e.y = 196.0f, e.w = 100.0f, e.h = 18.0f;
      e.bindings.push_back(doc::controlBinding(ids.level, vp));
      e.id = 0;
      for (const doc::PanelElement& x : p->elements) e.id = std::max(e.id, x.id + 1);
      p->elements.push_back(std::move(e));
      run(st, doc::ops::setGroupPanel(*st.current(), ids.group, p));
    }
    ctx.setModulationSource(&src);
    auto face = std::make_unique<panel::GroupPanelFace>(panel::docPanelSource(ctx, ids.group, false),
                                                        panel::makeDocPanelTarget(ctx, ids.group, [this]() -> Widget* { return host; }));
    host = &d.setRoot<panel::PanelHost>("panel", std::move(face));
    d.tree().layoutNow();
    REQUIRE(d.enableGpu().ok());
    d.step();
  }
  ~Ghosts() {
    d.tree().setRoot(std::make_unique<Widget>());
    ctx.setModulationSource(nullptr);
    MetaFace::setClock(nullptr);
  }
  // A frame later: the modulation read now (as a host's frame tick would).
  void read() {
    gNow += 0.02;
    (void)ctx.liveModulation().refresh();
  }
  // `s` seconds of the host's clock and the modulation's.
  void advance(double s) {
    gNow += s;
    d.advance(s);
  }
  panel::GroupPanelFace& face() const { return *host->panelFace(); }
  double knob(doc::DeviceId block) const { return face().target().position(doc::controlBinding(block, vp)); }
  // The source has every modulated param `delta` (knob position) off its knob now.
  void modulate(float delta, bool live = true) {
    for (const doc::DeviceId t : {ids.level, ids.cutoff, ids.drive, ids.mix})
      src.set(t, vp, ModSweep{true, std::max(delta, 0.0f), std::max(-delta, 0.0f), delta});
    src.setLive(live);
  }
  void repaint() {
    host->notifyChanged();
    d.step();
  }
  Image render() {
    REQUIRE(d.enableGpu().ok());
    d.advance(0.1);
    auto img = d.render();
    REQUIRE_MESSAGE(img.ok(), (img.ok() ? "" : img.error().message));
    return std::move(*img);
  }
};

}  // namespace

TEST_CASE("bug-mod-ghost: an element kind that knows nothing of ghosts gets its ghost at the modulated position; knobs and "
          "sliders too; the stopped source clears them") {
  Ghosts g;
  const double level = g.knob(g.ids.level);
  // Idle (the source asleep): no ghost, no read of the source. (SW.P7: the repaint replays the probe's recording from
  // the first paint, made at the same values: the log holds that paint's.)
  g.repaint();
  CHECK(g.face().stats().ghosts == 0);
  CHECK(probeLog().ghost.empty());
  REQUIRE_FALSE(probeLog().solid.empty());
  CHECK(probeLog().solid.back() == doctest::Approx(level));
  // Live: +0.15 of the travel now (the tap's latest value; Level's linear 0 … 1 curve: its units are its travel).
  g.modulate(0.15f);
  g.read();
  probeLog() = {};
  g.repaint();
  REQUIRE_FALSE(probeLog().ghost.empty());
  CHECK(probeLog().ghost.back() == doctest::Approx(std::min(1.0, level + 0.15)).epsilon(1e-5));
  CHECK(probeLog().solid.back() == doctest::Approx(level));  // the solid one at the knob
  // Every element showing a modulated control has its ghost: the four knobs, the two sliders, the probe (the number
  // box, the button and the curve tab's editor show them too: at least 7).
  const panel::GroupPanelFace& f = g.face();
  uint32_t knobs = 0, sliders = 0;
  for (size_t i = 0; i < f.elementCount(); ++i) {
    if (!f.shown(i) || !f.element(i).ghosted(f.target())) continue;
    knobs += f.element(i).desc().kind == "knob";
    sliders += f.element(i).desc().kind == "slider";
  }
  CHECK(knobs >= 4);
  CHECK(sliders == 2);
  CHECK(f.stats().ghosts >= 7);
  // A ghost pass edits nothing (its target's edits do nothing): the document is as it was.
  CHECK(g.knob(g.ids.level) == doctest::Approx(level));
  // Stopped: the next read clears them (the engine's taps read 0 while it sleeps).
  g.modulate(0.15f, false);
  g.read();
  probeLog() = {};
  g.repaint();
  CHECK(g.face().stats().ghosts == 0);
  CHECK(probeLog().ghost.empty());
}

TEST_CASE("bug-mod-ghost polling: while live the panel's frame ticks move its ghosts (no notify), one read per frame; "
          "nothing reads without a wire or while the source sleeps") {
  SUBCASE("live") {
    Ghosts g;
    const double level = g.knob(g.ids.level);
    g.modulate(0.1f);
    g.host->wake();  // (KB.3: kSignal when the engine wakes)
    g.advance(0.05);
    REQUIRE_FALSE(probeLog().ghost.empty());
    CHECK(probeLog().ghost.back() == doctest::Approx(level + 0.1).epsilon(1e-5));
    // A new value arrives: the host's timer reads it and repaints the ghost — no notifyChanged, no document change.
    g.modulate(-0.2f);
    const uint64_t reads = g.ctx.liveModulation().reads();
    probeLog() = {};
    g.advance(0.1);
    REQUIRE_FALSE(probeLog().ghost.empty());
    CHECK(probeLog().ghost.back() == doctest::Approx(std::max(0.0, level - 0.2)).epsilon(1e-5));
    const uint64_t frames = g.ctx.liveModulation().reads() - reads;
    CHECK(frames >= 1);
    CHECK(frames <= 13);  // ≤ one read per 1/120 s whoever asks (here 0.1 s of 60 Hz ticks)
    // Stopped: one more read clears the ghost, then the polling ends.
    g.src.setLive(false);
    g.advance(0.1);
    CHECK(g.face().stats().ghosts == 0);
    const uint64_t after = g.ctx.liveModulation().reads();
    g.advance(0.3);
    CHECK(g.ctx.liveModulation().reads() == after);
  }
  SUBCASE("no wire") {
    Ghosts g(1.0f, false);
    g.modulate(0.1f);  // (values for params no wire drives)
    g.host->wake();
    g.advance(0.3);
    CHECK(g.ctx.liveModulation().reads() == 0);
    CHECK(g.face().stats().ghosts == 0);
    CHECK_FALSE(g.face().ghostsLive());
  }
  SUBCASE("asleep") {
    Ghosts g;
    g.modulate(0.1f, false);
    g.host->wake();
    g.advance(0.3);
    CHECK(g.ctx.liveModulation().reads() == 0);
    CHECK(g.src.nowReads() == 0);
    CHECK_FALSE(g.face().ghostsLive());
  }
}

namespace {
// A meta target with a ghost on one param (its stored values the type's defaults).
class GhostOne final : public MetaTarget {
public:
  GhostOne(const meta::Type& t, int32_t param) : type_(t), param_(param) {}
  double value(size_t i) const override { return i < type_.params.size() ? type_.params[i].def : 0.0; }
  void begin(const char*) override {}
  void set(size_t, double) override {}
  void end() override {}
  void cancel() override {}
  void reset(size_t) override {}
  const meta::Type* targetType() const noexcept override { return &type_; }
  std::optional<double> ghostPosition(size_t i) const override {
    if (static_cast<int32_t>(i) != param_) return std::nullopt;
    const double pos = faceValueToTravel(*this, type_, i, value(i));
    return pos < 0.5 ? pos + 0.3 : pos - 0.3;
  }
  bool modulated(size_t i) const override { return static_cast<int32_t>(i) == param_; }

private:
  const meta::Type& type_;
  int32_t param_;
};
}  // namespace

TEST_CASE("bug-mod-ghost meta faces: every native engine face paints its ghost pass while a param has a ghost, nothing "
          "otherwise") {
  auto theme = loadTheme(defaultThemePath());
  REQUIRE(theme.ok());
  FaceEnv env;
  env.theme = &*theme;
  uint32_t faces = 0;
  for (const meta::Type* t : meta::types()) {
    if (!hasFace(*t) || t->params.empty()) continue;
    CAPTURE(t->id);
    MESSAGE("a native face with params: " << t->id << " (" << t->params.size() << ")");
    ++faces;
    for (int32_t param : {-1, 0, static_cast<int32_t>(t->params.size()) - 1}) {
      CAPTURE(param);
      std::unique_ptr<MetaFace> f = makeFace(*t);
      REQUIRE(f != nullptr);
      f->bind(std::make_unique<GhostOne>(*t, param), nullptr);
      DrawList dl;
      dl.reset(1024, 1024);
      FacePainter p(dl, {{0.0f, 0.0f}, 2.0f});
      f->paintLive(p, env);
      const size_t solid = dl.vertices().size();
      f->paintGhosts(p, env);
      CHECK(f->hasGhost() == (param >= 0));
      if (param < 0) CHECK(dl.vertices().size() == solid);
      else CHECK(dl.vertices().size() > solid);
    }
  }
  // Wavetable, Envelope, Noise (the analysers — Spectrum, Oscilloscope, Spectrogram — have settings, no params: nothing a
  // wire can drive).
  CHECK(faces >= 3);
}

TEST_CASE("render: panel-mod-ghosts (2x) — the panel project's knobs and sliders with their ghosts") {
  Ghosts g(2.0f);
  g.modulate(0.22f);
  g.read();
  g.repaint();
  checkImage("panel-mod-ghosts", g.render());
}

TEST_CASE("render: eq-mod-ghost (2x) — an EQ band's Frequency modulated: its node and curve at the knob, the silhouette "
          "where the modulation has it") {
  FakeTransport port;
  ViewContext ctx{port};
  ctx.setDeviceLibrary(&devLib());
  doc::DocumentStore& st = ctx.store();
  const doc::TrackId track = run(st, doc::ops::createTrack(*st.current(), st.ids(), doc::TrackKind::Audio, {}, "Audio")).tracks.at(0);
  const doc::DeviceId eq = test_blocks::addModule(st, track, "eq");
  const std::optional<doc::EqInfo> e = doc::eqInfo(*st.current(), eq);
  REQUIRE(e.has_value());
  const doc::BandInfo band = e->bands[0][1];  // the 400 Hz bell, +9 dB
  {
    const doc::Device* gd = doc::findDevice(*st.current(), band.gain).device;
    const dsp::Curve* c = gd->curve(doc::kValueParam);
    REQUIRE(c != nullptr);
    run(st, doc::ops::setDeviceParam(*st.current(), band.gain, std::string(doc::kValueParam), dsp::curvePosition(*c, dsp::curveOutput(*c, 9.0), 0.5)));
  }
  const doc::DeviceId lfo = test_blocks::addModule(st, track, "lfo", doc::ops::kOffPath);
  run(st, doc::ops::connectWire(*st.current(), st.ids(), lfo, "y", band.frequency, std::string(doc::kValueParam)));
  const doc::Device* fd = doc::findDevice(*st.current(), band.frequency).device;
  const dsp::Curve fc = *fd->curve(doc::kValueParam);
  const double at400 = dsp::curvePosition(fc, dsp::curveOutput(fc, 400.0), 0.5);
  const double at2k5 = dsp::curvePosition(fc, dsp::curveOutput(fc, 2500.0), 0.5);
  FixedModulationSource src;
  const float d = static_cast<float>(at2k5 - at400);
  // (the tap of an Add wire into a curved control is in knob position: Domain::Position)
  src.set(band.frequency, std::string(doc::kValueParam), ModSweep{true, d, 0.0f, d});
  src.setLive(true);
  ctx.setModulationSource(&src);
  (void)ctx.liveModulation().refresh();
  const doc::Panel* p = doc::findDevice(*st.current(), eq).device->panel.get();
  REQUIRE(p != nullptr);
  constexpr float kScale = 2.0f;
  TestDriver drv(static_cast<uint32_t>(doc::shownWidth(*p) * kScale), static_cast<uint32_t>(p->height * kScale), kScale);
  panel::PanelHost* host = nullptr;
  auto face = std::make_unique<panel::GroupPanelFace>(panel::docPanelSource(ctx, eq, false),
                                                      panel::makeDocPanelTarget(ctx, eq, [&]() -> Widget* { return host; }));
  host = &drv.setRoot<panel::PanelHost>("panel", std::move(face));
  drv.tree().layoutNow();
  REQUIRE(drv.enableGpu().ok());
  drv.step();
  host->notifyChanged();
  drv.advance(0.1);
  // The silhouette peaks at 2.5 kHz, the solid curve at 400 Hz.
  panel::GroupPanelFace& gf = *host->panelFace();
  const panel::Element* r = nullptr;
  for (size_t i = 0; i < gf.elementCount(); ++i)
    if (gf.element(i).desc().kind == "response") r = &gf.element(i);
  REQUIRE(r != nullptr);
  auto peak = [&](bool ghost) {
    float best = -1e9f;
    double hz = 0.0;
    for (uint32_t k = 0; k < panel::test::responsePoints(); ++k) {
      const float x = panel::test::responseX(*r, k);
      const float v = *(ghost ? panel::test::ghostDb(*r, x) : panel::test::drawnDb(*r, x));
      if (v > best) best = v, hz = panel::test::responseHz(k);
    }
    return hz;
  };
  CHECK(peak(false) == doctest::Approx(400.0).epsilon(0.03));
  CHECK(peak(true) == doctest::Approx(2500.0).epsilon(0.03));
  // BR.A (bug report 2026-11-19_19-35-48): the phase area follows the modulation too — a bell's phase is 0° at its
  // centre: the solid curve's at 400 Hz, the silhouette's at 2.5 kHz (≈ −13° there at the knob).
  const std::optional<panel::test::ResponseArea> ph = panel::test::area(*r, 1);
  REQUIRE(ph.has_value());
  REQUIRE(ph->open);
  auto xAt = [&](double hz) {
    uint32_t best = 0;
    for (uint32_t k = 0; k < panel::test::responsePoints(); ++k)
      if (std::fabs(std::log(panel::test::responseHz(k) / hz)) < std::fabs(std::log(panel::test::responseHz(best) / hz))) best = k;
    return panel::test::responseX(*r, best);
  };
  CHECK(std::fabs(panel::test::phaseAt(*r, xAt(400.0))) < 3.0f);
  CHECK(std::fabs(panel::test::phaseAt(*r, xAt(2500.0))) > 6.0f);
  CHECK(std::fabs(panel::test::ghostPhaseAt(*r, xAt(2500.0))) < 3.0f);
  CHECK(std::fabs(panel::test::ghostPhaseAt(*r, xAt(400.0))) > 6.0f);
  auto img = drv.render();
  REQUIRE_MESSAGE(img.ok(), (img.ok() ? "" : img.error().message));
  checkImage("eq-mod-ghost", *img);
  drv.tree().setRoot(std::make_unique<Widget>());
  ctx.setModulationSource(nullptr);
}

TEST_CASE("BR.A: a driven band's curve follows the position its control SHOWS (an automated knob at its envelope's value "
          "while playing), not only the stored one") {
  FakeTransport port;
  ViewContext ctx{port};
  ctx.setDeviceLibrary(&devLib());
  doc::DocumentStore& st = ctx.store();
  const doc::TrackId track = run(st, doc::ops::createTrack(*st.current(), st.ids(), doc::TrackKind::Audio, {}, "Audio")).tracks.at(0);
  const doc::DeviceId eq = test_blocks::addModule(st, track, "eq");
  const std::optional<doc::EqInfo> e = doc::eqInfo(*st.current(), eq);
  REQUIRE(e.has_value());
  const doc::BandInfo band = e->bands[0][1];  // the 400 Hz bell
  {
    const doc::Device* gd = doc::findDevice(*st.current(), band.gain).device;
    const dsp::Curve* c = gd->curve(doc::kValueParam);
    REQUIRE(c != nullptr);
    run(st, doc::ops::setDeviceParam(*st.current(), band.gain, std::string(doc::kValueParam), dsp::curvePosition(*c, dsp::curveOutput(*c, 9.0), 0.5)));
  }
  // A wire makes Frequency a driven control (as a lane does); no modulation source: no ghost.
  const doc::DeviceId lfo = test_blocks::addModule(st, track, "lfo", doc::ops::kOffPath);
  run(st, doc::ops::connectWire(*st.current(), st.ids(), lfo, "y", band.frequency, std::string(doc::kValueParam)));
  const dsp::Curve fc = *doc::findDevice(*st.current(), band.frequency).device->curve(doc::kValueParam);
  const doc::Panel* p = doc::findDevice(*st.current(), eq).device->panel.get();
  REQUIRE(p != nullptr);
  TestDriver drv(static_cast<uint32_t>(p->width), static_cast<uint32_t>(p->height), 1.0f);
  panel::PanelHost* host = nullptr;
  auto face = std::make_unique<panel::GroupPanelFace>(panel::docPanelSource(ctx, eq, false),
                                                      panel::makeDocPanelTarget(ctx, eq, [&]() -> Widget* { return host; }));
  host = &drv.setRoot<panel::PanelHost>("panel", std::move(face));
  drv.tree().layoutNow();
  REQUIRE(drv.enableGpu().ok());
  drv.step();
  panel::GroupPanelFace& gf = *host->panelFace();
  const panel::Element* r = nullptr;
  for (size_t i = 0; i < gf.elementCount(); ++i)
    if (gf.element(i).desc().kind == "response") r = &gf.element(i);
  REQUIRE(r != nullptr);
  auto peak = [&] {
    host->notifyChanged();
    drv.advance(0.1);
    float best = -1e9f;
    double hz = 0.0;
    for (uint32_t k = 0; k < panel::test::responsePoints(); ++k) {
      const float v = *panel::test::drawnDb(*r, panel::test::responseX(*r, k));
      if (v > best) best = v, hz = panel::test::responseHz(k);
    }
    return hz;
  };
  CHECK(peak() == doctest::Approx(400.0).epsilon(0.03));
  doc::Binding freq;
  freq.kind = doc::BindingKind::Control;
  freq.device = band.frequency;
  freq.name = std::string(doc::kValueParam);
  CHECK(gf.target().showPosition(freq, dsp::curvePosition(fc, dsp::curveOutput(fc, 2500.0), 0.5)));
  CHECK(peak() == doctest::Approx(2500.0).epsilon(0.03));
  CHECK(gf.target().showPosition(freq, std::nullopt));  // the stored one again
  CHECK(peak() == doctest::Approx(400.0).epsilon(0.03));
  drv.tree().setRoot(std::make_unique<Widget>());
}

// AQ.6: a panel follows the modulation of its OWN controls. Each compared one serial of the whole song, so an LFO on any
// track made every panel with a modulated control repaint, 60 times a second, all that cannot tell what it shows (engine
// displays, traces, embedded panels).
TEST_CASE("bug-mod-ghost (AQ.6): an LFO elsewhere in the song repaints nothing on a panel; its own does") {
  Ghosts g;
  doc::DocumentStore& st = g.ctx.store();
  const doc::DeviceId util = test_blocks::addModule(st, g.ids.keys, "utility", doc::ops::kOffPath);
  const doc::DeviceId width = test_blocks::member(*st.current(), util, "Width");
  REQUIRE(width.valid());
  run(st, doc::ops::connectWire(*st.current(), st.ids(), g.lfo, "y", width, g.vp));
  g.modulate(0.1f);
  auto elsewhere = [&](float at) { g.src.set(width, g.vp, ModSweep{true, at, 0.0f, at}); };
  elsewhere(0.1f);
  g.repaint();
  for (int i = 0; i < 6; ++i) g.advance(0.05);  // the ghosts shown, the panel's live keys known
  REQUIRE(g.face().stats().ghosts > 0);
  panel::PanelTarget& t = g.face().target();
  // (Another panel shows that control: what nobody shows is not read at all, the next case.)
  ModulationScope other;
  auto otherPanel = [&] { return g.ctx.liveModulation().refresh(other, 0, [&](doc::DeviceId id) { return id == width; }); };
  const uint64_t there = otherPanel();
  const uint64_t frames = g.d.framesDrawn(), reads = g.src.nowReads(), serial = t.modulationSerial(), song = g.ctx.liveModulation().serial();
  for (int i = 1; i <= 10; ++i) {
    elsewhere(0.1f + 0.02f * static_cast<float>(i));
    g.advance(0.05);
    (void)otherPanel();
  }
  CHECK(otherPanel() > there);
  CHECK(g.src.nowReads() > reads);  // (the panel does poll: its own controls are modulated too)
  CHECK(g.ctx.liveModulation().serial() > song);
  CHECK(t.modulationSerial() == serial);
  CHECK(g.d.framesDrawn() == frames);
  g.src.set(g.ids.level, g.vp, ModSweep{true, 0.3f, 0.0f, 0.3f});
  g.advance(0.05);
  CHECK(t.modulationSerial() > serial);
  CHECK(g.d.framesDrawn() > frames);
  // The source goes: every panel's ghosts do.
  g.src.setLive(false);
  const uint64_t f1 = g.d.framesDrawn();
  g.read();
  g.host->wakeVoices();
  g.advance(0.1);
  g.repaint();
  CHECK(g.face().stats().ghosts == 0);
  CHECK(g.d.framesDrawn() > f1);
}

// CP.13a: a track that sleeps plays a recording, and its knobs stand still. So a panel on screen names the tracks whose
// modulated controls it shows: after a glance, while they move, only from its visible part.
TEST_CASE("live modulation (CP.13a): a panel names the track of a control that moves on screen; not one that stands still, is hidden, or lies "
          "outside the visible part") {
  Ghosts g;
  int turn = 0;
  auto play = [&](double seconds, bool moves) {
    for (int i = 0, n = static_cast<int>(std::lround(seconds / 0.05)); i < n; ++i) {
      if (moves) g.modulate(0.1f + 0.05f * static_cast<float>(++turn % 3));
      g.advance(0.05);
    }
  };
  auto named = [&] {
    std::vector<doc::TrackId> v;
    g.ctx.liveTracksShown(v);
    for (const doc::TrackId t : v) CHECK(t == g.ids.keys);
    return !v.empty();
  };
  g.modulate(0.1f);
  CHECK_FALSE(named());
  g.host->wake();
  play(0.15, true);
  CHECK_FALSE(named());  // it may only be scrolling past
  play(0.45, true);
  CHECK(named());
  // The cables bring one value from here on: a slow square may still come, then it is a picture that stands still.
  play(8.0, false);
  CHECK(named());
  play(4.0, false);
  CHECK_FALSE(named());
  play(0.6, true);
  CHECK(named());
  g.host->setVisible(false);
  play(0.7, true);
  CHECK_FALSE(named());
  // The part of the panel that is on screen (the host is hidden: only the test tells): the probe, bound to Level; its border.
  auto tell = [&](const Rect& part) {
    for (int i = 0; i < 8; ++i) {
      g.modulate(0.1f + 0.05f * static_cast<float>(++turn % 3));
      g.read();
      gNow += 0.1;
      g.face().tellShown(part);
    }
  };
  tell({0.0f, 0.0f, 1.0f, 1.0f});
  CHECK_FALSE(named());
  tell({250.0f, 196.0f, 350.0f, 214.0f});
  CHECK(named());
}

// A track that sleeps cannot move its values: what the panel has shown for a while says nothing about a part of it that is scrolled or
// unfolded into view now.
TEST_CASE("live modulation (CP.13a): a control that comes into view late counts from then on, though its value stands still") {
  Ghosts g;
  g.host->setVisible(false);  // (only the test tells what is on screen)
  g.modulate(0.1f);
  auto namedAfter = [&](const Rect& part, double seconds) {
    for (int i = 0, n = static_cast<int>(std::lround(seconds / 0.12)); i < n; ++i) {
      g.read();
      gNow += 0.1;
      g.face().tellShown(part);
    }
    std::vector<doc::TrackId> v;
    g.ctx.liveTracksShown(v);
    return !v.empty();
  };
  const Rect border{0.0f, 0.0f, 1.0f, 1.0f}, probe{250.0f, 196.0f, 350.0f, 214.0f};
  CHECK_FALSE(namedAfter(border, 15.0));
  CHECK(namedAfter(probe, 0.6));
  CHECK(namedAfter(probe, 8.0));
  CHECK_FALSE(namedAfter(probe, 4.0));
  CHECK_FALSE(namedAfter(border, 1.2));
  CHECK(namedAfter(probe, 0.6));  // out of sight and back
}

// AQ.8: the engine computes a knob's live value only while it is asked for, for every voice: a panel on screen asks for its
// own modulated controls, not for the whole song's (it did: one panel open, and every driven knob of 30 tracks was paid for).
TEST_CASE("live modulation (AQ.8): only what a host on screen shows is read; one that appears is read at once, one that goes no more") {
  Ghosts g;
  doc::DocumentStore& st = g.ctx.store();
  const doc::DeviceId util = test_blocks::addModule(st, g.ids.keys, "utility", doc::ops::kOffPath);
  const doc::DeviceId width = test_blocks::member(*st.current(), util, "Width");
  REQUIRE(width.valid());
  run(st, doc::ops::connectWire(*st.current(), st.ids(), g.lfo, "y", width, g.vp));
  g.modulate(0.1f);
  g.src.set(width, g.vp, ModSweep{true, 0.2f, 0.0f, 0.2f});
  g.repaint();
  for (int i = 0; i < 12; ++i) g.advance(0.05);
  LiveModulation& lm = g.ctx.liveModulation();
  REQUIRE(g.face().stats().ghosts > 0);
  const size_t own = lm.shownCount();
  CHECK(own == 4);  // the panel's four driven controls
  CHECK(lm.targetCount() > own);
  CHECK(g.src.nowAsked() == own);
  CHECK(lm.modulated(width, g.vp));  // (known to be driven, its value not read)
  CHECK_FALSE(lm.now(width, g.vp).has_value());
  // A host that shows it appears: its value is there in the same frame, although this frame's read was done.
  ModulationScope other;
  auto otherPanel = [&] { return lm.refresh(other, 0, [&](doc::DeviceId id) { return id == width; }); };
  const uint64_t reads = lm.reads();
  const uint64_t s0 = otherPanel();
  CHECK(lm.reads() == reads + 1);
  CHECK(lm.shownCount() == own + 1);
  REQUIRE(lm.now(width, g.vp).has_value());
  CHECK(lm.now(width, g.vp)->delta == 0.2f);
  CHECK(otherPanel() == s0);
  CHECK(lm.reads() == reads + 1);  // (one read a frame again)
  // It goes: the panel that stays repaints nothing for it, and it is asked for no more.
  const uint64_t frames = g.d.framesDrawn(), serial = g.face().target().modulationSerial();
  for (int i = 0; i < 12; ++i) g.advance(0.05);
  CHECK(lm.shownCount() == own);
  CHECK(g.src.nowAsked() == own);
  CHECK_FALSE(lm.now(width, g.vp).has_value());
  CHECK(g.face().target().modulationSerial() == serial);
  CHECK(g.d.framesDrawn() == frames);
  // Back again, with the value of now.
  g.src.set(width, g.vp, ModSweep{true, 0.0f, 0.3f, -0.3f});
  CHECK(otherPanel() > s0);
  REQUIRE(lm.now(width, g.vp).has_value());
  CHECK(lm.now(width, g.vp)->delta == -0.3f);
}

// AQ.6: a depth drag makes a new wire list at every step; what the views know by the cables' ends (which controls are
// driven, the modulation's targets) stays through it, and moves when a cable does. Only a control's cable is a target.
TEST_CASE("live modulation (AQ.6): the cables' ends index — a depth keeps it, a cable made or removed moves it; inputs are no targets") {
  FakeTransport port;
  ViewContext ctx{port};
  ctx.setDeviceLibrary(&devLib());
  doc::DocumentStore& st = ctx.store();
  const doc::TrackId keys = run(st, doc::ops::createTrack(*st.current(), st.ids(), doc::TrackKind::Midi, {}, "Keys")).tracks.at(0);
  const doc::DeviceId lfo = test_blocks::addModule(st, keys, "lfo", doc::ops::kOffPath);
  const doc::DeviceId reverb = test_blocks::addModule(st, keys, "reverb");
  const std::string vp{doc::kValueParam};
  const doc::DeviceId decay = test_blocks::member(*st.current(), reverb, "Decay");
  REQUIRE(decay.valid());
  size_t named = 0;
  for (const doc::Wire& w : doc::wiresOf(*st.current())) named += w.param.empty() ? 0u : 1u;
  const size_t before = ctx.liveModulation().targetCount();
  CHECK_FALSE(ctx.wireInto(decay, vp));
  run(st, doc::ops::connectDepthWire(*st.current(), st.ids(), lfo, "y", decay, vp, 0.25));
  MESSAGE(named << " cables name an input or a control; " << before << " of the stock modules' drive a control");
  CHECK(ctx.liveModulation().targetCount() == before + 1);
  CHECK(before * 20 < named);
  CHECK(ctx.wireInto(decay, vp));
  CHECK_FALSE(ctx.wireInto(decay, "y"));
  CHECK_FALSE(ctx.wireInto(lfo, vp));
  const doc::WireId w = doc::wiresOf(*st.current()).back().id;
  REQUIRE(doc::findWire(*st.current(), w)->to == decay);
  const uint64_t ends = ctx.wireEnds();
  const doc::Snapshot was = st.current();
  run(st, doc::ops::setWireAmount(*st.current(), w, 0.5));
  run(st, doc::ops::setWirePolarity(*st.current(), w, !doc::findWire(*st.current(), w)->bipolar));
  CHECK(st.current()->wires != was->wires);
  CHECK(doc::sameWireEnds(doc::wiresOf(*was), doc::wiresOf(*st.current())));
  CHECK(ctx.wireEnds() == ends);
  run(st, doc::ops::setWireLaw(*st.current(), w, doc::WireLaw::Raw));
  CHECK(ctx.wireEnds() > ends);
  const uint64_t law = ctx.wireEnds();
  run(st, doc::ops::deleteWires(*st.current(), std::vector<doc::WireId>{w}));
  CHECK(ctx.wireEnds() > law);
  CHECK_FALSE(ctx.wireInto(decay, vp));
  CHECK(ctx.liveModulation().targetCount() == before);
}

// SW.P2: on a closed group's panel in the circuit, a ghost that moves damages only the controls it moved (the panel's
// live keys hold the ghost positions; it was every element's live rect), and that repaint paints only the elements its
// damage reaches.
TEST_CASE("bug-mod-ghost in the circuit (SW.P2): a moved ghost damages and repaints only its controls on the panel") {
  registerProbe();
  probeLog() = {};
  MetaFace::setClock(&testNow);
  FakeTransport port;
  ViewContext ctx{port};
  ctx.setDeviceLibrary(&devLib());
  TestDriver d{1600, 900};
  doc::DocumentStore& st = ctx.store();
  project_patch::PanelProjectIds ids;
  REQUIRE(project_patch::buildPanelProject(st, &ids).ok());
  const std::string vp{doc::kValueParam};
  const doc::DeviceId lfo = test_blocks::addModule(st, ids.keys, "lfo", doc::ops::kOffPath);
  for (const doc::DeviceId t : {ids.level, ids.cutoff, ids.drive, ids.mix})
    run(st, doc::ops::connectWire(*st.current(), st.ids(), lfo, "y", t, vp));
  {  // the probe, bound to Level (it logs where it painted the ghost)
    const doc::Device* g = doc::findDevice(*st.current(), ids.group).device;
    REQUIRE(g != nullptr);
    auto p = std::make_shared<doc::Panel>(*g->panel);
    doc::PanelElement e;
    e.kind = "test-ghost-probe";
    e.x = 250.0f, e.y = 196.0f, e.w = 100.0f, e.h = 18.0f;
    e.bindings.push_back(doc::controlBinding(ids.level, vp));
    e.id = 0;
    for (const doc::PanelElement& x : p->elements) e.id = std::max(e.id, x.id + 1);
    p->elements.push_back(std::move(e));
    run(st, doc::ops::setGroupPanel(*st.current(), ids.group, p));
  }
  FixedModulationSource src;
  ctx.setModulationSource(&src);
  {
    auto shell = Shell::create(d.tree(), ctx);
    REQUIRE(shell.ok());
    d.tree().layoutNow();
    project_patch::ProjectPatchView& v = *findProjectPatch(**shell);
    v.setPushAnimated(false);
    v.setShown(true, false);
    d.tree().layoutNow();
    v.setGroupOpen(ids.group, false);
    d.tree().layoutNow();
    const uint32_t mn = v.patch().nodeOf(ids.group);
    REQUIRE(mn != project_patch::kNone);
    const project_patch::Node n = v.patch().nodes[mn];
    circuit::CircuitCanvas::View cv;
    cv.zoom = 1.0;
    cv.x = n.x - 40.0;
    cv.y = n.y - 40.0;
    v.canvas().setView(cv);
    REQUIRE(d.enableGpu().ok());
    d.step();
    auto* face = dynamic_cast<panel::GroupPanelFace*>(v.canvas().panelOn(v.scene().sceneNode[mn]));
    REQUIRE(face != nullptr);
    auto sweep = [](float delta) { return ModSweep{true, std::max(delta, 0.0f), std::max(-delta, 0.0f), delta}; };
    for (const doc::DeviceId t : {ids.level, ids.cutoff, ids.drive, ids.mix}) src.set(t, vp, sweep(0.1f));
    src.setLive(true);
    for (int i = 0; i < 4; ++i) {  // the ghosts shown, the panel's live keys known
      gNow += 0.05;
      v.canvas().wakeFaces();
      d.advance(0.05);
    }
    REQUIRE(face->stats().ghosts > 0);
    const size_t elements = face->elementCount();
    const int64_t panelArea = static_cast<int64_t>(n.w * cv.zoom) * static_cast<int64_t>(n.h * cv.zoom);
    // Level's ghost alone moves.
    const double level = face->target().position(doc::controlBinding(ids.level, vp));
    src.set(ids.level, vp, sweep(0.3f));
    gNow += 0.05;
    d.tree().damage().clear();
    v.canvas().wakeFaces();
    const Damage& dm = d.tree().damage();
    REQUIRE_FALSE(dm.full());
    REQUIRE_FALSE(dm.rects().empty());
    int64_t area = 0;
    for (const ClipRect& r : dm.rects()) area += static_cast<int64_t>(r.x1 - r.x0) * (r.y1 - r.y0);
    MESSAGE("damaged " << area << " px² of the panel's " << panelArea << " (" << dm.rects().size() << " rects)");
    CHECK(area * 3 < panelArea);
    probeLog() = {};
    d.step();
    REQUIRE_FALSE(probeLog().ghost.empty());
    CHECK(probeLog().ghost.back() == doctest::Approx(std::min(1.0, level + 0.3)).epsilon(1e-5));
    CHECK(face->stats().drawn < elements);  // the elements the damage does not reach are not painted
    // A full repaint paints every element again, with the ghosts.
    v.canvas().markDirty();
    d.step();
    CHECK(face->stats().ghosts > 0);
    // CP.13a: the canvas's own polls name the panel's track, while the panel is in the picture.
    auto namedAfterSecond = [&] {
      for (int i = 0; i < 20; ++i) {
        src.set(ids.level, vp, sweep(i % 2 == 0 ? 0.1f : 0.2f));
        gNow += 0.05;
        d.advance(0.05);
      }
      std::vector<doc::TrackId> named;
      ctx.liveTracksShown(named);
      return std::find(named.begin(), named.end(), ids.keys) != named.end();
    };
    CHECK(namedAfterSecond());
    cv.x = n.x + 20000.0;
    v.canvas().setView(cv);
    CHECK_FALSE(namedAfterSecond());
    d.tree().setRoot(std::make_unique<Widget>());
  }
  ctx.setModulationSource(nullptr);
  MetaFace::setClock(nullptr);
}

// SW.P7: a group panel keeps each element's recorded live layer (and ghost) between polls. Through the real paint path
// (the project patch canvas in a window, its readout poll, a damaged or whole repaint): a poll that moves one control's
// ghost re-records only the elements showing that control — even when the whole panel is repainted — and replays the
// rest; the replay draws what a fresh paint draws (the probe's ghost where it was); a theme switch re-records every one.
TEST_CASE("group panel recordings (SW.P7): a poll that moves one control re-records only its elements; a theme switch "
          "re-records all") {
  registerProbe();
  probeLog() = {};
  MetaFace::setClock(&testNow);
  FakeTransport port;
  ViewContext ctx{port};
  ctx.setDeviceLibrary(&devLib());
  TestDriver d{1600, 900};
  doc::DocumentStore& st = ctx.store();
  project_patch::PanelProjectIds ids;
  REQUIRE(project_patch::buildPanelProject(st, &ids).ok());
  const std::string vp{doc::kValueParam};
  const doc::DeviceId lfo = test_blocks::addModule(st, ids.keys, "lfo", doc::ops::kOffPath);
  for (const doc::DeviceId t : {ids.level, ids.cutoff, ids.drive, ids.mix})
    run(st, doc::ops::connectWire(*st.current(), st.ids(), lfo, "y", t, vp));
  {  // the probe, bound to Level (it logs where it painted the ghost)
    const doc::Device* g = doc::findDevice(*st.current(), ids.group).device;
    REQUIRE(g != nullptr);
    auto p = std::make_shared<doc::Panel>(*g->panel);
    doc::PanelElement e;
    e.kind = "test-ghost-probe";
    e.x = 250.0f, e.y = 196.0f, e.w = 100.0f, e.h = 18.0f;
    e.bindings.push_back(doc::controlBinding(ids.level, vp));
    e.id = 0;
    for (const doc::PanelElement& x : p->elements) e.id = std::max(e.id, x.id + 1);
    p->elements.push_back(std::move(e));
    run(st, doc::ops::setGroupPanel(*st.current(), ids.group, p));
  }
  FixedModulationSource src;
  ctx.setModulationSource(&src);
  {
    auto shell = Shell::create(d.tree(), ctx);
    REQUIRE(shell.ok());
    d.tree().layoutNow();
    project_patch::ProjectPatchView& v = *findProjectPatch(**shell);
    v.setPushAnimated(false);
    v.setShown(true, false);
    d.tree().layoutNow();
    v.setGroupOpen(ids.group, false);
    d.tree().layoutNow();
    const uint32_t mn = v.patch().nodeOf(ids.group);
    REQUIRE(mn != project_patch::kNone);
    const project_patch::Node n = v.patch().nodes[mn];
    circuit::CircuitCanvas::View cv;
    cv.zoom = 1.0;
    cv.x = n.x - 40.0;
    cv.y = n.y - 40.0;
    v.canvas().setView(cv);
    REQUIRE(d.enableGpu().ok());
    d.step();
    auto* face = dynamic_cast<panel::GroupPanelFace*>(v.canvas().panelOn(v.scene().sceneNode[mn]));
    REQUIRE(face != nullptr);
    auto sweep = [](float delta) { return ModSweep{true, std::max(delta, 0.0f), std::max(-delta, 0.0f), delta}; };
    for (const doc::DeviceId t : {ids.level, ids.cutoff, ids.drive, ids.mix}) src.set(t, vp, sweep(0.1f));
    src.setLive(true);
    for (int i = 0; i < 4; ++i) {  // the ghosts shown, every element recorded
      gNow += 0.05;
      v.canvas().wakeFaces();
      d.advance(0.05);
    }
    REQUIRE(face->stats().ghosts > 0);
    // The elements that show Level (its knob and the probe).
    uint32_t showLevel = 0;
    for (size_t i = 0; i < face->elementCount(); ++i)
      for (const doc::Binding& b : face->element(i).desc().bindings)
        if (b.bound() && b.device == ids.level && b.kind == doc::BindingKind::Control) {
          ++showLevel;
          break;
        }
    REQUIRE(showLevel >= 2);
    // A whole repaint with nothing moved: every element drawn, none of the value-keyed ones recorded again (only those
    // that cannot tell what they show — kAnyChange — are drawn afresh, once per frame).
    v.canvas().markDirty();
    d.step();
    const panel::GroupPanelFace::Stats idle = face->stats();
    MESSAGE("whole repaint, nothing moved: " << idle.drawn << " drawn, " << idle.recorded << " recorded, " << idle.replayed
                                             << " replayed");
    REQUIRE(idle.drawn >= 8u);
    CHECK(idle.recorded + idle.replayed == idle.drawn);
    CHECK(idle.replayed >= idle.drawn - 2u);
    // Level's ghost alone moves (a modulation poll): the damaged repaint records only Level's elements.
    const double level = face->target().position(doc::controlBinding(ids.level, vp));
    src.set(ids.level, vp, sweep(0.3f));
    gNow += 0.05;
    v.canvas().wakeFaces();
    probeLog() = {};
    d.step();
    CHECK(face->stats().recorded <= idle.recorded + showLevel);
    CHECK(face->stats().recorded >= showLevel);
    REQUIRE_FALSE(probeLog().ghost.empty());  // the probe painted afresh, its ghost at the new position
    CHECK(probeLog().ghost.back() == doctest::Approx(std::min(1.0, level + 0.3)).epsilon(1e-5));
    // Again, then the whole panel repainted: still only Level's elements recorded; the others replayed (the probe's
    // ghost stays where the last paint put it: it is not painted again when nothing moved).
    src.set(ids.level, vp, sweep(-0.3f));
    gNow += 0.05;
    v.canvas().wakeFaces();
    v.canvas().markDirty();
    probeLog() = {};
    d.step();
    CHECK(face->stats().drawn == idle.drawn);
    CHECK(face->stats().recorded >= showLevel);  // (an element that cannot tell may show Level too)
    CHECK(face->stats().recorded <= idle.recorded + showLevel);
    CHECK(face->stats().ghosts == idle.ghosts);
    REQUIRE_FALSE(probeLog().ghost.empty());
    CHECK(probeLog().ghost.back() == doctest::Approx(std::max(0.0, level - 0.3)).epsilon(1e-5));
    v.canvas().markDirty();
    probeLog() = {};
    d.step();
    CHECK(face->stats().recorded == idle.recorded);
    CHECK(probeLog().ghost.empty());
    // A theme switch (new tokens): every element drawn afresh.
    auto th = std::make_shared<Theme>(*d.resources().theme);
    th->face.value = ui::rgba(250, 120, 40);
    REQUIRE(d.setTheme(th).ok());
    d.step();
    CHECK(face->stats().drawn == idle.drawn);
    CHECK(face->stats().recorded == face->stats().drawn);
    CHECK(face->stats().replayed == 0u);
    // A document edit (another control's value): every element drawn afresh once, then replayed.
    run(st, doc::ops::setDeviceParam(*st.current(), ids.drive, vp, 0.25));
    d.step();
    v.canvas().markDirty();
    d.step();
    CHECK(face->stats().recorded == idle.recorded);
    d.tree().setRoot(std::make_unique<Widget>());
  }
  ctx.setModulationSource(nullptr);
  MetaFace::setClock(nullptr);
}
