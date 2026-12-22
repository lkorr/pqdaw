// TD.2 (docs/plans/TD.md "TD.2"; pq/document/modules.h "the Transient Detector", views trace_element.cpp "scroll",
// "ticks", "level"): the Transient Detector's face and the Envelope's Mode chips, through real window dispatch.
//   goldens   transient-detector-panel (the default face: the empty scrolling scope with the Threshold line, the knobs,
//             Amount / Bang, Lookahead 2 ms, the Sidechain section folded: PU.3), transient-detector-ticks (2.5 s of bursts fed to
//             its tap: the level in grey, Amount in the accent colour, a tick at each bang); the Envelope's own golden
//             with its Mode chips (208 × 146 now) is test_engine_elements.cpp's module-envelope-panel (moved on purpose)
//   scroll    the newest frames at the right edge, the oldest leave at the left; a bang between polls still ticks
//   threshold a drag of the line on the scope sets Threshold (relative: the line does not jump to the press), one undo
//             step; Shift is fine; a press away from the line is not the scope's (the block moves)
//   mode      a click on Trigger sets the Envelope engine's Mode setting to 1 (one undo step)
#include <doctest/doctest.h>

#include <cmath>
#include <memory>
#include <string>
#include <vector>

#include "../ui/golden_check.h"
#include "pq/core/tap_ring.h"
#include "pq/document/devices.h"
#include "pq/document/edit_devices.h"
#include "pq/document/edit_tracks.h"
#include "pq/document/modules.h"
#include "pq/document/modules_eq.h"
#include "pq/document/panel.h"
#include "pq/ui/image.h"
#include "pq/ui/test_driver.h"
#include "pq/views/devices/analysis.h"
#include "pq/views/fake_transport.h"
#include "pq/views/panel/element.h"
#include "pq/views/panel/group_panel_face.h"
#include "pq/views/view_context.h"

using namespace pq;
using namespace pq::ui;
using namespace pq::views;

namespace {

constexpr double kSr = 48000.0;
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

struct Clock {
  static double& now() {
    static double c = 100.0;
    return c;
  }
};

// The doc target with a trace feed for the trace scopes (as the app's lowering tap gives one).
class FeedTarget final : public panel::PanelTarget {
public:
  FeedTarget(std::unique_ptr<panel::PanelTarget> inner, devices::SpectrumFeed* feed) : in_(std::move(inner)), feed_(feed) {}
  const panel::BoundInfo& info(const doc::Binding& b) const override { return in_->info(b); }
  double position(const doc::Binding& b) const override { return in_->position(b); }
  std::string format(const doc::Binding& b, double p) const override { return in_->format(b, p); }
  std::optional<double> parse(const doc::Binding& b, std::string_view t) const override { return in_->parse(b, t); }
  void begin(const doc::Binding& b, const char* l) override { in_->begin(b, l); }
  void setPosition(const doc::Binding& b, double p) override { in_->setPosition(b, p); }
  void setCurve(const doc::Binding& b, const dsp::Curve& c) override { in_->setCurve(b, c); }
  void end() override { in_->end(); }
  void cancel() override { in_->cancel(); }
  void setOnce(const doc::Binding& b, double p, const char* l) override { in_->setOnce(b, p, l); }
  void reset(const doc::Binding& b) override { in_->reset(b); }
  uint64_t revision() const override { return in_->revision(); }
  const doc::Project* project() const override { return in_->project(); }
  devices::SpectrumFeed* traceFeed(const doc::PanelElement& e) override {
    return feed_ != nullptr && !doc::elementTraces(e).empty() ? feed_ : in_->traceFeed(e);
  }

private:
  std::unique_ptr<panel::PanelTarget> in_;
  devices::SpectrumFeed* feed_;
};

// A module on an audio track's path, its panel in a PanelHost at 2x (with `feed` for its trace scope, if any).
struct Rig {
  FakeTransport port;
  ViewContext ctx{port};
  doc::TrackId track;
  doc::DeviceId group;
  std::unique_ptr<TestDriver> d;
  panel::GroupPanelFace* face = nullptr;
  const doc::Panel* panel = nullptr;
  Rig(std::string_view key, devices::SpectrumFeed* feed = nullptr) {
    MetaFace::setClock(+[]() -> double { return Clock::now(); });
    ctx.setDeviceLibrary(&devLib());
    doc::DocumentStore& st = ctx.store();
    track = run(doc::ops::createTrack(*st.current(), st.ids(), doc::TrackKind::Audio, {}, "Drums")).tracks.at(0);
    group = run(doc::ops::addDevice(*st.current(), st.ids(), track, std::string(doc::kModuleItemPrefix) + std::string(key),
                                    doc::DeviceKind::AudioEffect)).devices.at(0);
    panel = doc::findDevice(*ctx.doc(), group).device->panel.get();
    REQUIRE(panel != nullptr);
    CHECK(doc::bindingsProblem(doc::findTrackPtr(*ctx.doc(), track)->devices, group, *panel) == "");
    d = std::make_unique<TestDriver>(static_cast<uint32_t>(panel->width * kScale), static_cast<uint32_t>(panel->height * kScale), kScale);
    panel::PanelHost* host = nullptr;
    auto f = std::make_unique<panel::GroupPanelFace>(
        panel::docPanelSource(ctx, group, false),
        std::make_unique<FeedTarget>(panel::makeDocPanelTarget(ctx, group, [&host]() -> Widget* { return host; }), feed));
    face = f.get();
    host = &d->setRoot<panel::PanelHost>("panel", std::move(f));
    d->tree().layoutNow();
    // PU.3: the shown size (fit: the folded Sidechain section taken out).
    face->sync();
    const Vec2 s = face->worldSize();
    d->resize(static_cast<uint32_t>(std::lround(s.x * kScale)), static_cast<uint32_t>(std::lround(s.y * kScale)), kScale);
    d->tree().layoutNow();
    REQUIRE(d->enableGpu().ok());
    d->advance(0.1);
  }
  ~Rig() {
    d->tree().setRoot(std::make_unique<Widget>());
    MetaFace::setClock(nullptr);
  }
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
  double units(std::string_view name) const {
    for (const doc::Device* m : doc::groupMembersDeep(doc::findTrackPtr(*ctx.doc(), track)->devices, group))
      if (m->name == name && doc::isValueDevice(*m)) return doc::valueBlockUnits(*m);
    FAIL("no value block " << std::string(name));
    return 0.0;
  }
  // A panel point (units) in device px.
  static Vec2 px(float x, float y) { return {x * kScale, y * kScale}; }
};

// The face's scope element (kind "scope").
const doc::PanelElement& scopeOf(const doc::Panel& p) {
  for (const doc::PanelElement& e : p.elements)
    if (e.kind == "scope") return e;
  FAIL("no scope");
  return p.elements.front();
}

// The y (panel units) of value v on a gate-scaled scope (the plot inset 3 units; 0 at the bottom, 1 at the top).
float gateY(const doc::PanelElement& e, double v) {
  const float y0 = e.y + 3.0f, y1 = e.y + e.h - 3.0f;
  return y1 - static_cast<float>(v) * (y1 - y0);
}

}  // namespace

TEST_CASE("TD.2 render: transient-detector-panel (the default face, 2x)") {
  Rig r("transient_detector");
  const doc::PanelElement& s = scopeOf(*r.panel);
  REQUIRE(doc::elementTraces(s).size() == 2);  // level (slot 0), Amount, the bangs; then the Threshold's line
  CHECK(s.binding(3)->kind == doc::BindingKind::Control);
  checkImage("transient-detector-panel", r.image());
}

TEST_CASE("TD.2 render: transient-detector-ticks — 2.5 s of bursts scrolling: the level grey, Amount, a tick per bang") {
  TapRing tap(4, 1u << 16, 4096);
  devices::SpectrumFeed feed(tap, devices::AnalysisHub::config(kSr), devices::SpectrumFeed::Manual{});
  Rig r("transient_detector", &feed);
  (void)r.image();  // the first paint acquires the feed
  CHECK(feed.consumers() == 1);
  constexpr uint32_t kStep = 2400;  // 50 ms per poll
  std::vector<std::vector<float>> x(4, std::vector<float>(kStep));
  const float* ch[4] = {x[0].data(), x[1].data(), x[2].data(), x[3].data()};
  uint64_t at = 0;
  double clock = 1.0;
  for (int step = 0; step < 50; ++step) {
    for (uint32_t j = 0; j < kStep; ++j) {
      const uint64_t f = at + j;
      const double t = static_cast<double>(f) / kSr;
      const double since = std::fmod(t, 0.4);  // a hit every 400 ms
      x[0][j] = static_cast<float>(t * 2.0);  // the clock (beats)
      const double env = std::exp(-since / 0.06);
      x[1][j] = static_cast<float>(0.15 + 0.7 * env * std::fabs(std::sin(2.0 * 3.14159265 * 180.0 * t)));  // level
      x[2][j] = static_cast<float>(std::max(0.0, 0.95 * std::exp(-since / 0.03) - 0.05 * since));             // Amount
      x[3][j] = (f % 19200) == 40 ? 1.0f : 0.0f;  // one-sample bangs, 40 samples after each hit
    }
    tap.write(ch, 4, kStep);
    at += kStep;
    (void)feed.step(clock += 0.05);
    Clock::now() += 0.05;
    (void)r.face->pollVoices();
    (void)r.image();
  }
  checkImage("transient-detector-ticks", r.image());
}

TEST_CASE("TD.2 threshold line: a drag on the scope sets Threshold (relative, one undo step); Shift is fine; elsewhere is the block's") {
  Rig r("transient_detector");
  (void)r.image();
  const doc::PanelElement& s = scopeOf(*r.panel);
  const double t0 = r.units("Threshold");
  CHECK(t0 == doctest::Approx(0.5));
  const float y = gateY(s, t0), x = s.x + s.w * 0.4f;
  const float plotH = s.h - 6.0f;
  // 0.2 of the plot's height up: + 0.2 (grabbed 1 unit below the line: the value follows the pointer's travel).
  r.d->drag(Rig::px(x, y + 1.0f), Rig::px(x, y + 1.0f - 0.2f * plotH), 6);
  (void)r.image();
  const double t1 = r.units("Threshold");
  MESSAGE("Threshold after the drag: " << t1);
  CHECK(t1 == doctest::Approx(0.7).epsilon(0.01));
  REQUIRE(r.ctx.undo());
  CHECK(r.units("Threshold") == doctest::Approx(0.5));
  // Shift: a tenth of the travel.
  (void)r.image();
  r.d->drag(Rig::px(x, y), Rig::px(x, y + 0.5f * plotH), 6, mod::kShift);
  (void)r.image();
  CHECK(r.units("Threshold") == doctest::Approx(0.45).epsilon(0.01));
  // A press on the scope away from the line does not change it.
  (void)r.image();
  const double before = r.units("Threshold");
  r.d->drag(Rig::px(x, s.y + s.h - 6.0f), Rig::px(x, s.y + 6.0f), 6);
  (void)r.image();
  CHECK(r.units("Threshold") == before);
}

TEST_CASE("TD.2 Envelope Mode chips: a click on Trigger sets the engine's Mode (one undo step)") {
  Rig r("envelope");
  (void)r.image();
  doc::DeviceId engine;
  for (const doc::Device* m : doc::groupMembersDeep(doc::findTrackPtr(*r.ctx.doc(), r.track)->devices, r.group))
    if (doc::isMetaDevice(*m) && doc::metaDeviceType(*m) == "envelope") engine = m->id;
  REQUIRE(engine.valid());
  auto mode = [&] {
    const doc::Device* e = doc::findDevice(*r.ctx.doc(), engine).device;
    const doc::DeviceValue* v = e->setting("mode");
    return v != nullptr ? v->value : 0.0;
  };
  CHECK(mode() == 0.0);
  const doc::PanelElement* tabs = nullptr;
  for (const doc::PanelElement& e : r.panel->elements)
    if (e.kind == "tabs") tabs = &e;
  REQUIRE(tabs != nullptr);
  r.d->click(Rig::px(tabs->x + tabs->w * 0.75f, tabs->y + tabs->h * 0.5f));  // "Trigger", the right half
  (void)r.image();
  CHECK(mode() == 1.0);
  REQUIRE(r.ctx.undo());
  CHECK(mode() == 0.0);
}
