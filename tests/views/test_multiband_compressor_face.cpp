// MC.1 (views level_strip_element.cpp, pq/document/modules_eq.h "the Multiband Compressor"): the Multiband Compressor's face,
// through real window dispatch.
//   golden    multiband-compressor-face (OTT's thresholds and ratios, a level in every strip)
//   strip     a block's edge dragged along x moves its threshold (one undo step; Shift fine; held in -80 … 0 dB), a drag inside a
//             block its ratio, a double-click either's default; between the blocks a press is not the strip's
//   bands     the × of a row takes that band away (one undo step), nothing at two bands
//   ratios    how a slope reads
#include <doctest/doctest.h>

#include <memory>
#include <string>
#include <vector>

#include "../ui/golden_check.h"
#include "pq/document/devices.h"
#include "pq/document/edit_devices.h"
#include "pq/document/edit_modules.h"
#include "pq/document/edit_tracks.h"
#include "pq/document/modules.h"
#include "pq/document/modules_eq.h"
#include "pq/document/panel.h"
#include "pq/dsp/curve.h"
#include "pq/ui/image.h"
#include "pq/ui/test_driver.h"
#include "pq/views/fake_transport.h"
#include "pq/views/panel/element.h"
#include "pq/views/panel/group_panel_face.h"
#include "pq/views/panel/level_strip.h"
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

struct Rig {
  FakeTransport port;
  ViewContext ctx{port};
  doc::TrackId track;
  doc::DeviceId group;
  std::unique_ptr<TestDriver> d;
  panel::GroupPanelFace* face = nullptr;
  Rig() {
    ctx.setDeviceLibrary(&devLib());
    doc::DocumentStore& st = ctx.store();
    track = run(doc::ops::createTrack(*st.current(), st.ids(), doc::TrackKind::Audio, {}, "Bus")).tracks.at(0);
    group = run(doc::ops::addDevice(*st.current(), st.ids(), track, std::string(doc::kModuleItemPrefix) + "multiband_compressor",
                                    doc::DeviceKind::AudioEffect)).devices.at(0);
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
    const dsp::Curve* c = doc::findDevice(*ctx.doc(), block).device->curve(doc::kValueParam);
    REQUIRE(c != nullptr);
    REQUIRE(ctx.store().dispatch(doc::SetDeviceParam{block, std::string(doc::kValueParam), dsp::curvePosition(*c, dsp::curveOutput(*c, v), 0.5)}).ok());
  }
  panel::Element& element(std::string_view kind, int nth = 0) {
    (void)face->sync();
    for (size_t i = 0; i < face->elementCount(); ++i)
      if (face->element(i).desc().kind == kind && nth-- == 0) return face->element(i);
    FAIL("no element " << std::string(kind));
    return face->element(0);
  }
  static Vec2 px(const panel::Element& e, Vec2 l) { return {(e.desc().x + l.x) * kScale, (e.desc().y + l.y) * kScale}; }
};

}  // namespace

TEST_CASE("MC.1 render: multiband-compressor-face (OTT's thresholds, a level in every strip)") {
  Rig r;
  const doc::MultibandInfo i = r.info();
  const double above[] = {-33.75, -30.25, -35.5}, below[] = {-40.75, -41.75, -40.75}, up[] = {-0.985, -0.985, -1.0};
  for (uint32_t b = 0; b < 3; ++b) {
    r.setUnits(i.band[b].above, above[b]);
    r.setUnits(i.band[b].aboveRatio, up[b]);
    r.setUnits(i.band[b].below, below[b]);
    r.setUnits(i.band[b].belowRatio, 0.76);
    r.setUnits(i.band[b].gain, b == 1 ? 5.7 : 10.3);
  }
  (void)r.image();
  CHECK(panel::test::showLevelStrip(r.element("levelstrip", 0), 0.1f, -13.0f));   // −20 dB, turned down
  CHECK(panel::test::showLevelStrip(r.element("levelstrip", 1), 0.0018f, 10.0f)); // −55 dB, lifted
  CHECK(panel::test::showLevelStrip(r.element("levelstrip", 2), 0.0f, 0.0f));     // silence
  checkImage("multiband-compressor-face", r.image());
}

TEST_CASE("MC.1 gestures: a block's edge is its threshold, its inside its ratio; one undo step each") {
  Rig r;
  (void)r.image();
  const doc::MultibandBand mid = r.info().band[1];
  auto strip = [&]() -> panel::Element& { return r.element("levelstrip", 1); };
  auto x = [&](double db) { return *panel::test::levelStripX(strip(), db); };
  REQUIRE(r.units(mid.above) == doctest::Approx(-20.0));
  REQUIRE(r.units(mid.below) == doctest::Approx(-40.0));
  // The upper block's edge 8 dB to the left.
  r.d->drag(Rig::px(strip(), {x(-20.0), 12.0f}), Rig::px(strip(), {x(-28.0), 12.0f}), 6);
  (void)r.image();
  CHECK(r.units(mid.above) == doctest::Approx(-28.0).epsilon(0.01));
  CHECK(r.units(mid.below) == doctest::Approx(-40.0));
  CHECK(r.units(mid.aboveRatio) == doctest::Approx(0.0));
  REQUIRE(r.ctx.undo());
  CHECK(r.units(mid.above) == doctest::Approx(-20.0));
  // The lower block's edge, Shift: a tenth of 20 dB.
  (void)r.image();
  r.d->drag(Rig::px(strip(), {x(-40.0), 12.0f}), Rig::px(strip(), {x(-60.0), 12.0f}), 6, mod::kShift);
  (void)r.image();
  CHECK(r.units(mid.below) == doctest::Approx(-42.0).epsilon(0.01));
  // Far past the end: −80 dB.
  r.d->drag(Rig::px(strip(), {x(-42.0), 12.0f}), Rig::px(strip(), {x(-42.0) - 400.0f, 12.0f}), 6);
  (void)r.image();
  CHECK(r.units(mid.below) == doctest::Approx(-80.0));
  REQUIRE(r.ctx.undo());
  // Inside the upper block 30 units down: half a dB less gain per dB over it (2:1). Inside the lower one 30 up: 1:2.
  (void)r.image();
  r.d->drag(Rig::px(strip(), {x(-8.0), 12.0f}), Rig::px(strip(), {x(-8.0), 42.0f}), 6);
  (void)r.image();
  CHECK(r.units(mid.aboveRatio) == doctest::Approx(-0.5).epsilon(0.02));
  CHECK(r.units(mid.above) == doctest::Approx(-20.0));
  r.d->drag(Rig::px(strip(), {x(-65.0), 12.0f}), Rig::px(strip(), {x(-65.0), -18.0f}), 6);
  (void)r.image();
  CHECK(r.units(mid.belowRatio) == doctest::Approx(0.5).epsilon(0.02));
  // A double-click: the default again.
  r.d->doubleClick(Rig::px(strip(), {x(-8.0), 12.0f}));
  (void)r.image();
  CHECK(r.units(mid.aboveRatio) == doctest::Approx(0.0));
  CHECK(r.units(mid.belowRatio) == doctest::Approx(0.5).epsilon(0.02));
  // Between the blocks: nothing.
  const doc::Snapshot before = r.ctx.store().current();
  r.d->drag(Rig::px(strip(), {x(-30.0), 12.0f}), Rig::px(strip(), {x(-25.0), 20.0f}), 4);
  CHECK((r.ctx.store().current() == before));
}

TEST_CASE("MC.1 gestures: a row's x takes its band away, one undo step; two bands stay") {
  Rig r;
  (void)r.image();
  const doc::MultibandInfo was = r.info();
  auto press = [&](int row) {
    panel::Element& x = r.element("bandremove", row);
    r.d->click(Rig::px(x, {x.desc().w * 0.5f, x.desc().h * 0.5f}));
    (void)r.image();
  };
  press(0);
  CHECK(r.info().bands == 2);
  CHECK(r.info().band[0].group == was.band[1].group);
  CHECK(r.info().crossover[0] == was.crossover[1]);
  press(1);
  CHECK(r.info().bands == 2);
  REQUIRE(r.ctx.undo());
  (void)r.image();
  CHECK(r.info().bands == 3);
}

TEST_CASE("MC.1 ratios: how a slope reads") {
  using panel::levelRatioText;
  CHECK(levelRatioText(0.0, true) == "1:1");
  CHECK(levelRatioText(-0.5, true) == "2.0:1");
  CHECK(levelRatioText(-0.985, true) == "67:1");
  CHECK(levelRatioText(-1.0, true) == "\xE2\x88\x9E:1");
  CHECK(levelRatioText(0.5, true) == "1:1.5");
  CHECK(levelRatioText(0.76, false) == "1:4.2");
  CHECK(levelRatioText(1.0, false) == "1:\xE2\x88\x9E");
  CHECK(levelRatioText(-2.0, false) == "1:3.0");
}
