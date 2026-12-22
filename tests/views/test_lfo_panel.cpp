// LF.1 (pq/document/modules.h "LFO"; plot_element.cpp; elements.cpp tabs look icons, knob items): the LFO's panel.
//   plot       draws the Wave group's static curve: Offset + Depth · shape(x + Phase); a Random shape has none (the dot
//              sweeps instead)
//   icons      a click on a shape icon (through the window's events) sets Shape, and the plot follows
//   golden     (2x) lfo-panel-live: Triangle, synced at 1/4D, Depth 80 %, Phase 1/4, Jitter 20 %, a live dot
#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "../support/blocks.h"
#include "../ui/golden_check.h"
#include "pq/document/devices.h"
#include "pq/document/edit_devices.h"
#include "pq/document/edit_tracks.h"
#include "pq/document/modules_effects.h"
#include "pq/document/modules_eq.h"
#include "pq/document/panel.h"
#include "pq/ui/image.h"
#include "pq/ui/test_driver.h"
#include "pq/views/fake_transport.h"
#include "pq/views/meta/meta_face.h"
#include "pq/views/panel/group_panel_face.h"
#include "pq/views/panel/plot_display.h"
#include "pq/views/view_context.h"

using namespace pq;
using namespace pq::ui;
using namespace pq::views;

namespace {

constexpr double kTwoPi = 6.283185307179586;
constexpr float kScale = 2.0f;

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

// An LFO off the path of a MIDI track, its panel alone at 2x.
struct Scene {
  FakeTransport port;
  ViewContext ctx{port};
  doc::TrackId track;
  doc::DeviceId lfo;
  std::unique_ptr<TestDriver> d;
  panel::PanelHost* host = nullptr;

  Scene() {
    ctx.setDeviceLibrary(&devLib());
    auto t = doc::ops::createTrack(*ctx.doc(), st().ids(), doc::TrackKind::Midi, {}, "Keys");
    REQUIRE(t.ok());
    REQUIRE(st().dispatch(t->command).ok());
    track = t->tracks.at(0);
    lfo = test_blocks::addModule(st(), track, "lfo", doc::ops::kOffPath);
  }
  ~Scene() {
    if (d) d->tree().setRoot(std::make_unique<Widget>());
  }
  doc::DocumentStore& st() { return ctx.store(); }
  doc::DeviceId member(std::string_view name) {
    const doc::DeviceId v = test_blocks::member(*ctx.doc(), lfo, name);
    REQUIRE_MESSAGE(v.valid(), std::string(name));
    return v;
  }
  void set(std::string_view name, double units) {
    const doc::DeviceId v = member(name);
    const dsp::Curve& c = *doc::findDevice(*ctx.doc(), v).device->curve(doc::kValueParam);
    REQUIRE(st().dispatch(doc::SetDeviceParam{v, std::string(doc::kValueParam), dsp::curvePosition(c, dsp::curveOutput(c, units), 0.0)}).ok());
  }
  double units(std::string_view name) { return doc::valueBlockUnits(*doc::findDevice(*ctx.doc(), member(name)).device); }
  void show() {
    const doc::Panel* p = doc::findDevice(*ctx.doc(), lfo).device->panel.get();
    REQUIRE(p != nullptr);
    CHECK(doc::bindingsProblem(doc::findTrackPtr(*ctx.doc(), track)->devices, lfo, *p) == "");
    d = std::make_unique<TestDriver>(static_cast<uint32_t>(p->width * kScale), static_cast<uint32_t>(p->height * kScale), kScale);
    auto face = std::make_unique<panel::GroupPanelFace>(panel::docPanelSource(ctx, lfo, false),
                                                        panel::makeDocPanelTarget(ctx, lfo, [this]() -> Widget* { return host; }));
    host = &d->setRoot<panel::PanelHost>("panel", std::move(face));
    d->tree().layoutNow();
    REQUIRE(d->enableGpu().ok());
    d->step();
  }
  panel::Element& element(uint32_t id) {
    panel::GroupPanelFace& f = *host->panelFace();
    (void)f.sync();
    for (size_t i = 0; i < f.elementCount(); ++i)
      if (f.element(i).desc().id == id) return f.element(i);
    FAIL("no element " << id);
    return f.element(0);
  }
  void repaint() {  // (a structural edit: the face rebuilds its elements, then the new plot paints its curve)
    for (int i = 0; i < 3; ++i) {
      host->notifyChanged();
      d->step();
    }
  }
  Image render() {
    host->notifyChanged();
    d->advance(0.1);
    auto img = d->render();
    REQUIRE_MESSAGE(img.ok(), (img.ok() ? "" : img.error().message));
    return std::move(*img);
  }
};

double frac(double x) { return x - std::floor(x); }

}  // namespace

TEST_CASE("LF.1 LFO panel: the plot draws Wave's curve (Depth, Offset, Phase); a shape icon clicked sets Shape; Random sweeps") {
  Scene s;
  s.set("Depth", 0.5);
  s.set("Offset", 0.25);
  s.set("Phase", 0.125);
  s.show();
  const panel::Element& plot = s.element(doc::kLfoPlotId);
  for (const double x : {0.0, 0.1, 0.37, 0.5, 0.81, 1.0}) {
    CAPTURE(x);
    const std::optional<double> y = panel::test::plotDrawn(plot, x);
    REQUIRE(y.has_value());
    CHECK(*y == doctest::Approx(0.25 + 0.5 * std::sin(kTwoPi * (x + 0.125))).epsilon(1e-3));
  }
  // Saw Up, the third icon, clicked through the window (its cell: 7 across the element's 168 units, 2 apart).
  const doc::PanelElement& icons = s.element(doc::kLfoShapesId).desc();
  const float w = (icons.w - 2.0f * 6.0f) / 7.0f;
  s.d->click({(icons.x + 2.0f * (w + 2.0f) + 0.5f * w) * kScale, (icons.y + 0.5f * icons.h) * kScale});
  CHECK(s.units("Shape") == doctest::Approx(2.0));
  s.repaint();
  for (const double x : {0.05, 0.2, 0.6, 0.9}) {
    CAPTURE(x);
    const std::optional<double> y = panel::test::plotDrawn(s.element(doc::kLfoPlotId), x);
    REQUIRE(y.has_value());
    CHECK(*y == doctest::Approx(0.25 + 0.5 * (2.0 * frac(x + 0.125 + 0.5) - 1.0)).epsilon(1e-2));
  }
  // Random has state between In and Out: no static curve; the dot sweeps.
  s.set("Shape", 5.0);
  s.repaint();
  panel::Element& random = s.element(doc::kLfoPlotId);
  CHECK_FALSE(panel::test::plotDrawn(random, 0.5).has_value());
  CHECK(panel::test::showPlotDot(random, 0.3, 0.4));
}

TEST_CASE("LF.3 LFO panel: the plot draws the output as it leaves (off the curve: what the dot swept); Audio sets the "
          "Hz range and swaps the Rate knob") {
  Scene s;
  s.set("Shape", 1.0);  // Triangle
  s.set("Smooth", 0.5);
  s.show();
  panel::Element& plot = s.element(doc::kLfoPlotId);
  auto tri = [](double x) { return 4.0 * std::fabs(frac(x + 0.75) - 0.5) - 1.0; };
  auto drawn = [&](double x) {
    const std::optional<double> y = panel::test::plotDrawn(plot, x);
    REQUIRE(y.has_value());
    return *y;
  };
  constexpr double kStep = 1.0 / 512.0;
  // An output on the curve: the curve.
  for (double x = 0.0; x < 1.0; x += kStep) REQUIRE(panel::test::showPlotDot(plot, x, tri(x)));
  CHECK(drawn(0.3) == doctest::Approx(tri(0.3)).epsilon(1e-2));
  // A smoothed output (lower, later) over half a cycle: drawn where the dot passed, the rest as it was.
  const auto smooth = [&](double x) { return 0.8 * tri(x - 0.05); };
  for (double x = 0.0; x < 0.5; x += kStep) panel::test::showPlotDot(plot, x, smooth(x));
  CHECK(std::fabs(drawn(0.2) - smooth(0.2)) < 0.03);
  CHECK(std::fabs(drawn(0.2) - tri(0.2)) > 0.1);  // (0.48 against 0.8)
  CHECK(std::fabs(drawn(0.75) - tri(0.75)) < 0.03);
  // A whole cycle back on the curve: the curve again.
  for (double x = 0.0; x < 1.0; x += kStep) panel::test::showPlotDot(plot, x, tri(x));
  CHECK(drawn(0.3) == doctest::Approx(tri(0.3)).epsilon(1e-2));
  // Audio (clicked through the window): the Range switch, the Rate knob swapped for Audio Rate; hidden when synced.
  panel::GroupPanelFace& f = *s.host->panelFace();
  const int32_t audio = f.indexOf(18), rate = f.indexOf(5), audioRate = f.indexOf(19);
  REQUIRE(audio >= 0);
  REQUIRE(rate >= 0);
  REQUIRE(audioRate >= 0);
  CHECK(f.shown(static_cast<size_t>(rate)));
  CHECK_FALSE(f.shown(static_cast<size_t>(audioRate)));
  const doc::PanelElement& b = f.element(static_cast<size_t>(audio)).desc();
  s.d->click({(b.x + 0.5f * b.w) * kScale, (b.y + 0.5f * b.h) * kScale});
  CHECK(s.units("Range") == doctest::Approx(1.0));
  s.repaint();
  panel::GroupPanelFace& g = *s.host->panelFace();
  CHECK_FALSE(g.shown(static_cast<size_t>(g.indexOf(5))));
  CHECK(g.shown(static_cast<size_t>(g.indexOf(19))));
  s.set("Sync", 1.0);
  s.repaint();
  panel::GroupPanelFace& h = *s.host->panelFace();
  CHECK_FALSE(h.shown(static_cast<size_t>(h.indexOf(18))));
  CHECK_FALSE(h.shown(static_cast<size_t>(h.indexOf(19))));
}

// BR21.D (ticket 2026-12-21_07-53-32): in an instrument the LFO's x and y run per voice; the plot reads their voice
// taps (here a host's readers, as the app's FaceVoiceHub gives them) and draws one trace per voice — never their sum —
// each inside ±1, the newest solid; a voice that ends takes its trace with it.
namespace {
struct FakeVoices final : VoiceTapReader {
  std::vector<FaceVoice> voices;
  uint64_t n = 0;
  uint32_t read(std::span<FaceVoice> out) override {
    const auto k = static_cast<uint32_t>(std::min(out.size(), voices.size()));
    for (uint32_t i = 0; i < k; ++i) out[i] = voices[i];
    for (FaceVoice& v : voices) v.sampleCount = 0;  // (the samples are news once)
    return k;
  }
  uint64_t serial() const noexcept override { return n; }
  bool live() const noexcept override { return !voices.empty(); }
  void set(uint32_t slot, std::initializer_list<float> samples) {
    FaceVoice* v = nullptr;
    for (FaceVoice& w : voices)
      if (w.slot == slot) v = &w;
    if (v == nullptr) v = &voices.emplace_back();
    v->slot = slot;
    v->sampleCount = 0;
    for (const float s : samples) v->samples[v->sampleCount++] = s;
    v->phase = v->samples[v->sampleCount - 1];
    ++n;
  }
  void drop(uint32_t slot) {
    voices.erase(std::remove_if(voices.begin(), voices.end(), [&](const FaceVoice& v) { return v.slot == slot; }), voices.end());
    ++n;
  }
};
}  // namespace

TEST_CASE("BR21.D LFO panel: per voice, one trace each (never the sum), inside the y range, the newest solid") {
  FakeVoices xs, ys;  // (before the scene: they outlive its panel)
  Scene s;
  doc::Binding bx, by;
  {
    const doc::Panel* p = doc::findDevice(*s.ctx.doc(), s.lfo).device->panel.get();
    for (const doc::PanelElement& e : p->elements)
      if (e.id == doc::kLfoPlotId) bx = *e.binding(0), by = *e.binding(1);
  }
  REQUIRE(bx.device.valid());
  REQUIRE(by.device.valid());
  s.ctx.setFaceVoices([&](doc::DeviceId d, std::string_view path) -> VoiceTapReader* {
    if (d == bx.device && path == doc::tapPath(doc::ElementTap::Voice, bx.name)) return &xs;
    if (d == by.device && path == doc::tapPath(doc::ElementTap::Voice, by.name)) return &ys;
    return nullptr;
  });
  s.show();
  // Two voices at the top of the wave together: their sum (1.8) would leave the plot; each is drawn as it is.
  xs.set(0, {0.20f, 0.22f, 0.24f, 0.26f});
  ys.set(0, {0.90f, 0.92f, 0.94f, 0.95f});
  s.d->advance(0.2);
  xs.set(5, {0.60f, 0.62f, 0.64f});
  ys.set(5, {-0.30f, -0.35f, -0.40f});
  xs.set(0, {0.27f, 0.28f});
  ys.set(0, {0.96f, 0.97f});
  s.render();
  s.d->advance(0.2);
  const panel::Element& plot = s.element(doc::kLfoPlotId);
  CHECK(panel::test::plotVoices(plot) == 2);
  CHECK(panel::test::plotNewestVoice(plot) == 5);
  REQUIRE(panel::test::plotVoiceDrawn(plot, 0, 0.24).has_value());
  CHECK(*panel::test::plotVoiceDrawn(plot, 0, 0.24) == doctest::Approx(0.94).epsilon(1e-3));
  CHECK(*panel::test::plotVoiceDrawn(plot, 0, 0.28) == doctest::Approx(0.97).epsilon(1e-3));
  CHECK(*panel::test::plotVoiceDrawn(plot, 5, 0.62) == doctest::Approx(-0.35).epsilon(1e-3));
  CHECK_FALSE(panel::test::plotVoiceDrawn(plot, 5, 0.24).has_value());  // a voice's trace is its own
  for (const uint32_t slot : {0u, 5u})
    for (double x = 0.0; x <= 1.0; x += 1.0 / 64.0)
      if (const std::optional<double> y = panel::test::plotVoiceDrawn(plot, slot, x)) CHECK(std::fabs(*y) <= 1.0);
  // A voice past the plot's range is held at its edge (the LFO's plot: ±1.15).
  ys.set(0, {3.0f});
  xs.set(0, {0.5f});
  s.d->advance(0.2);
  REQUIRE(panel::test::plotVoiceDrawn(s.element(doc::kLfoPlotId), 0, 0.5).has_value());
  CHECK(*panel::test::plotVoiceDrawn(s.element(doc::kLfoPlotId), 0, 0.5) <= 1.15 + 1e-9);
  // Voice 5 ends: its trace goes; voice 0 is the newest now.
  xs.drop(5);
  ys.drop(5);
  s.d->advance(0.2);
  CHECK(panel::test::plotVoices(s.element(doc::kLfoPlotId)) == 1);
  CHECK(panel::test::plotNewestVoice(s.element(doc::kLfoPlotId)) == 0);
  // No voice: the plot draws its curve again (a global LFO's plot: unchanged).
  xs.drop(0);
  ys.drop(0);
  s.d->advance(0.2);
  CHECK(panel::test::plotVoices(s.element(doc::kLfoPlotId)) == 0);
  CHECK(panel::test::plotDrawn(s.element(doc::kLfoPlotId), 0.25).has_value());
}

TEST_CASE("render: lfo-panel-live (LF.1, 2x): Triangle, synced 1/4D, Depth 80 %, Phase 1/4, Jitter 20 %, the dot at 0.3") {
  Scene s;
  s.set("Shape", 1.0);
  s.set("Sync", 1.0);
  s.set("Sync Rate", 13.0);  // 1/4D
  s.set("Depth", 0.8);
  s.set("Phase", 0.25);
  s.set("Jitter", 0.2);
  s.show();
  const double x = 0.3, tri = 4.0 * std::fabs(frac(x + 0.25 + 0.75) - 0.5) - 1.0;
  REQUIRE(panel::test::showPlotDot(s.element(doc::kLfoPlotId), x, 0.8 * tri + 0.05));
  checkImage("lfo-panel-live", s.render());
}
