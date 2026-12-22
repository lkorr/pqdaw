// MB.2 (docs/plans/TD.md "MB.2"; views crossover_element.cpp, pq/document/modules.h "the Multiband Split"): the
// Multiband Split's face, through real window dispatch.
//   goldens   multiband-split-face (3 bands, the defaults, an input spectrum behind), multiband-split-face-5 (5 bands,
//             some gains, a muted band), multiband-split-face-solo (3 bands, Mid soloed: the others dimmed)
//   curves    the kernel's analytic magnitude: at 24 and 12 dB/oct a band is −6.02 dB at its crossovers, at 6 dB −3.01;
//             the bands at 0 dB sum to a flat total (an allpass); a band's gain lifts its curve; a solo leaves only it
//   gestures  a crossover handle dragged along x moves its frequency (one undo step; Shift fine; held 1/6 octave
//             inside its neighbours), a double-click resets it; a band's dot dragged up raises its Gain (one undo step);
//             a click on S solos the band; a click on the Bands chip's 5 makes five bands
#include <doctest/doctest.h>

#include <cmath>
#include <memory>
#include <string>
#include <vector>

#include "../ui/golden_check.h"
#include "pq/document/devices.h"
#include "pq/document/edit_devices.h"
#include "pq/document/edit_modules.h"
#include "pq/document/edit_panels.h"
#include "pq/document/edit_tracks.h"
#include "pq/document/modules.h"
#include "pq/document/modules_eq.h"
#include "pq/document/panel.h"
#include "pq/dsp/crossover.h"
#include "pq/dsp/curve.h"
#include "pq/ui/image.h"
#include "pq/ui/test_driver.h"
#include "pq/views/devices/analysis.h"
#include "pq/views/fake_transport.h"
#include "pq/views/panel/crossover_display.h"
#include "pq/views/panel/element.h"
#include "pq/views/panel/group_panel_face.h"
#include "pq/views/view_context.h"

using namespace pq;
using namespace pq::ui;
using namespace pq::views;

namespace {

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

// A pink-ish input spectrum (the EQ goldens' shape) on the analyser's default axis.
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
  return s;
}

// A Multiband Split on an audio track (`bands` of them), its panel in a PanelHost at 2x.
struct Rig {
  FakeTransport port;
  ViewContext ctx{port};
  doc::TrackId track;
  doc::DeviceId group;
  std::unique_ptr<TestDriver> d;
  panel::GroupPanelFace* face = nullptr;
  explicit Rig(uint32_t bands = 3) {
    ctx.setDeviceLibrary(&devLib());
    doc::DocumentStore& st = ctx.store();
    track = run(doc::ops::createTrack(*st.current(), st.ids(), doc::TrackKind::Audio, {}, "Bus")).tracks.at(0);
    group = run(doc::ops::addDevice(*st.current(), st.ids(), track, std::string(doc::kModuleItemPrefix) + "multiband_split",
                                    doc::DeviceKind::AudioEffect)).devices.at(0);
    if (bands != 3) (void)run(doc::ops::setMultibandBands(*st.current(), st.ids(), group, bands));
    const doc::Panel* panel = doc::findDevice(*ctx.doc(), group).device->panel.get();
    REQUIRE(panel != nullptr);
    CHECK(doc::bindingsProblem(doc::findTrackPtr(*ctx.doc(), track)->devices, group, *panel) == "");
    d = std::make_unique<TestDriver>(static_cast<uint32_t>(panel->width * kScale), static_cast<uint32_t>(panel->height * kScale), kScale);
    panel::PanelHost* host = nullptr;
    auto f = std::make_unique<panel::GroupPanelFace>(panel::docPanelSource(ctx, group, false),
                                                     panel::makeDocPanelTarget(ctx, group, [&host]() -> Widget* { return host; }));
    face = f.get();
    host = &d->setRoot<panel::PanelHost>("panel", std::move(f));
    d->tree().layoutNow();
    REQUIRE(d->enableGpu().ok());
    d->advance(0.1);
  }
  ~Rig() { d->tree().setRoot(std::make_unique<Widget>()); }
  doc::ops::Edit run(const doc::ops::EditResult& e) {
    REQUIRE_MESSAGE(e.ok(), (e.ok() ? std::string() : e.error().message));
    REQUIRE(ctx.store().dispatch(e->command).ok());
    return *e;
  }
  Image image() {
    d->advance(0.05);
    auto img = d->render();
    REQUIRE_MESSAGE(img.ok(), (img.ok() ? "" : img.error().message));
    return std::move(*img);
  }
  doc::MultibandInfo info() const {
    std::optional<doc::MultibandInfo> i = doc::multibandInfo(*ctx.doc(), group);
    REQUIRE(i.has_value());
    return *i;
  }
  double units(doc::DeviceId block) const { return doc::valueBlockUnits(*doc::findDevice(*ctx.doc(), block).device); }
  void setUnits(doc::DeviceId block, double v) {
    const doc::Device& dv = *doc::findDevice(*ctx.doc(), block).device;
    const dsp::Curve* c = dv.curve(doc::kValueParam);
    REQUIRE(c != nullptr);
    (void)run(doc::ops::setDeviceParam(*ctx.doc(), block, std::string(doc::kValueParam), dsp::curvePosition(*c, dsp::curveOutput(*c, v), 0.5)));
  }
  panel::Element& element(std::string_view kind, int nth = 0) {
    (void)face->sync();
    for (size_t i = 0; i < face->elementCount(); ++i)
      if (face->element(i).desc().kind == kind && nth-- == 0) return face->element(i);
    FAIL("no element " << std::string(kind));
    return face->element(0);
  }
  panel::Element& display() { return element("crossover"); }
  // An element-local point of `e` in device px.
  static Vec2 px(const panel::Element& e, Vec2 l) { return {(e.desc().x + l.x) * kScale, (e.desc().y + l.y) * kScale}; }
};

}  // namespace

TEST_CASE("MB.2 render: multiband-split-face (3 bands default, an input spectrum behind)") {
  Rig r;
  (void)r.image();
  panel::Element& e = r.display();
  CHECK(panel::test::crossoverBands(e) == 3);
  CHECK(panel::test::showCrossoverSpectrum(e, fakeSpectrum()));
  checkImage("multiband-split-face", r.image());
}

TEST_CASE("MB.2 render: multiband-split-face-5 (5 bands, gains, a muted band)") {
  Rig r(5);
  const doc::MultibandInfo i = r.info();
  REQUIRE(i.bands == 5);
  r.setUnits(i.band[0].gain, 4.5);
  r.setUnits(i.band[2].gain, -9.0);
  r.setUnits(i.band[4].gain, 3.0);
  r.setUnits(i.band[3].mute, 1.0);
  (void)r.image();
  CHECK(panel::test::crossoverBands(r.display()) == 5);
  checkImage("multiband-split-face-5", r.image());
}

TEST_CASE("MB.2 render: multiband-split-face-solo (Mid soloed: the others dimmed, the total its band)") {
  Rig r;
  const doc::MultibandInfo i = r.info();
  r.setUnits(i.band[1].solo, 1.0);
  (void)r.image();
  panel::Element& e = r.display();
  // Out is the Mid band alone: the total follows its curve.
  for (const double hz : {100.0, 630.0, 5000.0})
    CHECK(*panel::test::crossoverTotalDb(e, hz) == doctest::Approx(*panel::test::crossoverBandDb(e, 1, hz)).epsilon(1e-3).scale(1.0));
  checkImage("multiband-split-face-solo", r.image());
}

TEST_CASE("MB.2 curves: the kernel's magnitude — crossover points, a flat total, gains") {
  Rig r;
  (void)r.image();
  const doc::MultibandInfo i = r.info();
  auto e = [&]() -> panel::Element& { return r.display(); };
  // 24 dB (the default): LR4, −6.02 dB at each crossover for both bands that meet there.
  CHECK(*panel::test::crossoverBandDb(e(), 0, 200.0) == doctest::Approx(-6.02).epsilon(0.01));
  CHECK(*panel::test::crossoverBandDb(e(), 1, 200.0) == doctest::Approx(-6.02).epsilon(0.01));
  CHECK(*panel::test::crossoverBandDb(e(), 1, 2000.0) == doctest::Approx(-6.02).epsilon(0.01));
  CHECK(*panel::test::crossoverBandDb(e(), 2, 2000.0) == doctest::Approx(-6.02).epsilon(0.01));
  CHECK(*panel::test::crossoverBandDb(e(), 0, 2000.0) < -40.0);  // a decade above: far down
  for (const double hz : {30.0, 200.0, 700.0, 2000.0, 12000.0})
    CHECK(*panel::test::crossoverTotalDb(e(), hz) == doctest::Approx(0.0).scale(1.0).epsilon(1e-3));
  // 12 dB: LR2, −6.02 dB too; 6 dB: one-pole, −3.01 dB; the total stays flat at both.
  for (const auto& [slope, at] : {std::pair{12.0, -6.02}, std::pair{6.0, -3.01}}) {
    r.setUnits(i.slope, slope);
    (void)r.image();
    // (Band 0 also passes Crossover 2's low pass and band 1 its low pass too — the tree — so at 200 Hz both sit a
    // little under the textbook value, by the same amount: LR2 −0.09 dB a decade below 2 kHz.)
    CHECK(*panel::test::crossoverBandDb(e(), 0, 200.0) == doctest::Approx(at).epsilon(0.03));
    CHECK(*panel::test::crossoverBandDb(e(), 0, 200.0) == doctest::Approx(*panel::test::crossoverBandDb(e(), 1, 200.0)).epsilon(1e-3));
    // At 2 kHz the High band met Crossover 1 only as its allpass (|1|): exactly the textbook value; Mid also passes
    // Crossover 1's high pass, a decade above it.
    CHECK(*panel::test::crossoverBandDb(e(), 2, 2000.0) == doctest::Approx(at).epsilon(0.005));
    CHECK(*panel::test::crossoverBandDb(e(), 1, 2000.0) == doctest::Approx(at).epsilon(0.03));
    for (const double hz : {30.0, 200.0, 2000.0, 12000.0})
      CHECK(*panel::test::crossoverTotalDb(e(), hz) == doctest::Approx(0.0).scale(1.0).epsilon(1e-3));
  }
  // A band's gain lifts its curve by that much (and the total where it dominates).
  const double before = *panel::test::crossoverBandDb(e(), 1, 630.0);
  r.setUnits(i.band[1].gain, 6.0);
  (void)r.image();
  CHECK(*panel::test::crossoverBandDb(e(), 1, 630.0) - before == doctest::Approx(6.0).epsilon(0.01));
  CHECK(*panel::test::crossoverTotalDb(e(), 630.0) > 4.0);
}

TEST_CASE("MB.2 gestures: a crossover handle drags its frequency (one undo step, Shift fine, held by its neighbours), a double-click resets") {
  Rig r;
  (void)r.image();
  const doc::MultibandInfo i = r.info();
  panel::Element& e = r.display();
  const float y = e.desc().h - 16.0f;  // on the line, above the axis labels (the grab knob)
  const float x0 = *panel::test::crossoverHandleX(e, 0);
  CHECK(r.units(i.crossover[0]) == doctest::Approx(200.0).epsilon(0.01));
  // One octave right on the axis.
  const float octave = panel::test::crossoverX(e, 400.0) - panel::test::crossoverX(e, 200.0);
  r.d->drag(Rig::px(e, {x0, y}), Rig::px(e, {x0 + octave, y}), 6);
  (void)r.image();
  MESSAGE("Crossover 1 after the drag: " << r.units(i.crossover[0]));
  CHECK(r.units(i.crossover[0]) == doctest::Approx(400.0).epsilon(0.02));
  CHECK(r.units(i.crossover[1]) == doctest::Approx(2000.0).epsilon(0.01));  // the other one stays
  REQUIRE(r.ctx.undo());
  CHECK(r.units(i.crossover[0]) == doctest::Approx(200.0).epsilon(0.01));
  // Shift: a tenth (an octave of travel moves it a tenth of an octave).
  (void)r.image();
  r.d->drag(Rig::px(r.display(), {x0, y}), Rig::px(r.display(), {x0 + octave, y}), 6, mod::kShift);
  (void)r.image();
  CHECK(r.units(i.crossover[0]) == doctest::Approx(200.0 * std::pow(2.0, 0.1)).epsilon(0.02));
  // Dragged far past its upper neighbour: held 1/6 octave below it.
  (void)r.image();
  const float x1 = *panel::test::crossoverHandleX(r.display(), 0);
  r.d->drag(Rig::px(r.display(), {x1, y}), Rig::px(r.display(), {x1 + 6.0f * octave, y}), 8);
  (void)r.image();
  CHECK(r.units(i.crossover[0]) == doctest::Approx(2000.0 / dsp::kCrossoverSpacing).epsilon(0.02));
  // A double-click: its default again.
  (void)r.image();
  const float x2 = *panel::test::crossoverHandleX(r.display(), 0);
  r.d->doubleClick(Rig::px(r.display(), {x2, y}));
  (void)r.image();
  CHECK(r.units(i.crossover[0]) == doctest::Approx(200.0).epsilon(0.01));
}

TEST_CASE("MB.2 gestures: a band's dot dragged up raises its Gain (one undo step); a double-click is 0 dB") {
  Rig r;
  (void)r.image();
  const doc::MultibandInfo i = r.info();
  panel::Element& e = r.display();
  const Vec2 dot = *panel::test::crossoverDot(e, 1);
  const float dy = panel::test::crossoverY(e, 0.0) - panel::test::crossoverY(e, 6.0);  // 6 dB of the axis
  r.d->drag(Rig::px(e, dot), Rig::px(e, {dot.x, dot.y - dy}), 6);
  (void)r.image();
  MESSAGE("Mid gain after the drag: " << r.units(i.band[1].gain));
  CHECK(r.units(i.band[1].gain) == doctest::Approx(6.0).epsilon(0.05));
  CHECK(r.units(i.band[0].gain) == doctest::Approx(0.0).scale(1.0));
  // The dot rode up with it.
  CHECK(panel::test::crossoverDot(r.display(), 1)->y < dot.y - dy * 0.8f);
  REQUIRE(r.ctx.undo());
  CHECK(r.units(i.band[1].gain) == doctest::Approx(0.0).scale(1.0));
  r.setUnits(i.band[1].gain, -5.0);
  (void)r.image();
  r.d->doubleClick(Rig::px(r.display(), *panel::test::crossoverDot(r.display(), 1)));
  (void)r.image();
  CHECK(r.units(i.band[1].gain) == doctest::Approx(0.0).scale(1.0));
}

TEST_CASE("MB.2 gestures: S solos its band; the Bands chip's 5 makes five bands (one undo step each)") {
  Rig r;
  (void)r.image();
  const doc::MultibandInfo i = r.info();
  // The second row's S (the toggles in row order: S, M per band).
  panel::Element& s = r.element("toggle", 2);
  CHECK(s.binding()->device == i.band[1].solo);
  r.d->click(Rig::px(s, {s.desc().w * 0.5f, s.desc().h * 0.5f}));
  (void)r.image();
  CHECK(r.units(i.band[1].solo) == 1.0);
  // Out is that band alone now.
  CHECK(*panel::test::crossoverTotalDb(r.display(), 100.0) < -20.0);
  REQUIRE(r.ctx.undo());
  CHECK(r.units(i.band[1].solo) == 0.0);
  // The Bands chip: 2 | 3 | 4 | 5 — its last cell.
  (void)r.image();
  panel::Element& chip = r.element("bandcount");
  r.d->click(Rig::px(chip, {chip.desc().w - 6.0f, chip.desc().h * 0.5f}));
  (void)r.image();
  CHECK(r.info().bands == 5);
  CHECK(panel::test::crossoverBands(r.display()) == 5);
  REQUIRE(r.ctx.undo());
  (void)r.image();
  CHECK(r.info().bands == 3);
}
