// AQ.9: a display works only while somebody can see it, and works again as soon as somebody can.
//   - A PANEL NOBODY SEES (a hidden parent, as the Device view behind the clip view; a minimised window; scrolled out of a
//     view) neither polls nor paints nor asks for frames, whatever the app and the document tell it, and holds no analysis
//     feed (a feed is a worker thread analysing); seen again it goes on by itself. Sound that starts while it is hidden
//     wakes nothing.
//   - A DISPLAY nobody sees on a panel that is seen (scrolled out of the view, in a folded section) lets go of its own feed;
//     the others go on.
//   - A display that STANDS STILL is not a hidden one: nothing is repainted for it, its feed is kept, and it follows at once
//     when its signal moves again (an LFO's plot froze after half a second of a steady output).
//   - The displays of a panel keep their panel polled BY THEMSELVES while their feed streams (EQ, Multiband Split,
//     Compressor: they stood still unless something else on screen moved), rest once it has settled, and are woken by the
//     next sound.
//   - A loudness meter MEASURES: hidden, it keeps its feed (its integrated value covers what played meanwhile).
//   - The HUB frees the feeds of displays whose taps are gone.
#include <doctest/doctest.h>

#include <chrono>
#include <cmath>
#include <functional>
#include <map>
#include <memory>
#include <numbers>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "../support/blocks.h"
#include "pq/core/tap_ring.h"
#include "pq/document/devices.h"
#include "pq/document/edit_devices.h"
#include "pq/document/edit_tracks.h"
#include "pq/document/modules.h"
#include "pq/document/panel.h"
#include "pq/dsp/curve.h"
#include "pq/ui/test_driver.h"
#include "pq/views/devices/analysis.h"
#include "pq/views/fake_transport.h"
#include "pq/views/meta/meta_face.h"
#include "pq/views/panel/element.h"
#include "pq/views/panel/group_panel_face.h"
#include "pq/views/panel/plot_display.h"
#include "pq/views/view_context.h"

using namespace pq;
using namespace pq::ui;
using namespace pq::views;

namespace {

constexpr double kSr = 48000.0;
constexpr double kPi = std::numbers::pi;
constexpr uint32_t kFrame = 800;  // samples of a displayed frame (60 a second)

const doc::DeviceLibrary& devLib() {
  static std::unique_ptr<doc::DeviceLibrary> lib = [] {
    auto r = doc::loadDeviceLibrary(std::string(PQ_TEST_DATA_DIR) + "/../stdlib");
    REQUIRE_MESSAGE(r.ok(), (r.ok() ? std::string() : r.error().message));
    return std::move(*r);
  }();
  return *lib;
}

// A view over its one child: the child at its own size, `offset` from the top left, clipped to the view.
class Pane final : public Widget {
public:
  Pane() : Widget("pane") {
    setLayout(LayoutKind::Custom);
    setClipChildren(true);
  }
  Vec2 offset{}, size{};
  void put(Vec2 at) {
    offset = at;
    invalidateArrange();
  }
  void arrange(LayoutPass& pass) override {
    if (childCount() > 0 && child(0).visible())
      pass.place(child(0), {rect().x + static_cast<int32_t>(offset.x), rect().y + static_cast<int32_t>(offset.y),
                            static_cast<int32_t>(size.x), static_cast<int32_t>(size.y)});
  }
};

// One signal a display reads: a ring written by the test, and its feed stepped by the test (no worker thread).
struct Tap {
  doc::DeviceId device;
  std::string path;  // "": the device's own analysis tap
  std::shared_ptr<TapRing> ring;
  std::shared_ptr<devices::SpectrumFeed> feed;
  bool woken = false;
};

using SignalFn = std::function<float(const Tap&, uint32_t channel, double t)>;

// (A period of 64 samples: every analysis window sees the same part of it, so a steady one is steady on every display.)
float tone(double t, double amp) { return static_cast<float>(amp * std::sin(2.0 * kPi * 750.0 * t)); }
float moving(const Tap&, uint32_t, double t) { return tone(t, 0.1 + 0.4 * std::fabs(std::sin(2.0 * kPi * 2.0 * t))); }
float steady(const Tap&, uint32_t, double t) { return tone(t, 0.3); }
float silence(const Tap&, uint32_t, double) { return 0.0f; }

// A panel in a Pane (the view) in the window, at 1 device px per unit. The MetaFace clock is the driver's.
struct Rig {
  FakeTransport port;
  ViewContext ctx{port};
  doc::TrackId track;
  doc::DeviceId group;
  std::vector<std::unique_ptr<Tap>> taps;
  TestDriver d{600, 500, 1.0f};
  Pane* pane = nullptr;
  panel::PanelHost* host = nullptr;
  uint64_t at = 0;
  double clock = 1.0;

  static TestDriver*& driver() {
    static TestDriver* p = nullptr;
    return p;
  }

  Rig() {
    ctx.setDeviceLibrary(&devLib());
    doc::DocumentStore& st = ctx.store();
    auto t = doc::ops::createTrack(*st.current(), st.ids(), doc::TrackKind::Audio, {}, "Audio");
    REQUIRE(t.ok());
    REQUIRE(st.dispatch(t->command).ok());
    track = t->tracks.at(0);
    ctx.setAnalysisSource([this](doc::DeviceId dev) { return ringOf(dev, ""); }, kSr);
    REQUIRE(ctx.analysisHub() != nullptr);
    ctx.analysisHub()->setPathSource([this](doc::DeviceId dev, std::string_view path) { return ringOf(dev, path); });
    driver() = &d;
    MetaFace::setClock(+[]() -> double { return 100.0 + driver()->now(); });
  }
  ~Rig() {
    d.tree().setRoot(std::make_unique<Widget>());
    MetaFace::setClock(nullptr);
  }
  std::shared_ptr<TapRing> ringOf(doc::DeviceId dev, std::string_view path) const {
    for (const auto& t : taps)
      if (t->device == dev && t->path == path) return t->ring;
    return nullptr;
  }
  Tap& tap(doc::DeviceId dev, std::string path, uint32_t channels) {
    auto t = std::make_unique<Tap>();
    t->device = dev;
    t->path = std::move(path);
    t->ring = std::make_shared<TapRing>(channels, 1u << 15, 4096);
    t->feed = std::make_shared<devices::SpectrumFeed>(*t->ring, devices::AnalysisHub::config(kSr), devices::SpectrumFeed::Manual{});
    t->feed->setWatch(true);
    t->feed->setWakePost([p = t.get()] { p->woken = true; });
    if (t->path.empty()) ctx.analysisHub()->adopt(dev, t->ring, t->feed);
    else ctx.analysisHub()->adoptPath(dev, t->path, t->ring, t->feed);
    taps.push_back(std::move(t));
    return *taps.back();
  }
  Tap& signal(std::string_view output) { return tap(group, doc::tapPath(doc::ElementTap::Signal, output), 2); }

  // A module's own panel; a tap for each signal its displays read, and one for each engine among its blocks.
  void showModule(std::string_view key, uint32_t slot = doc::kAppend) {
    group = test_blocks::addModule(ctx.store(), track, key, slot);
    const doc::PanelPtr p = doc::findDevice(*ctx.doc(), group).device->panel;
    REQUIRE(p != nullptr);
    for (const doc::PanelTap& t : doc::panelTaps(*p)) {
      if (t.kind != doc::ElementTap::Signal) continue;
      const size_t signals = t.traces.size() + 1;
      if (t.traces.empty()) (void)tap(t.device, doc::tapPath(doc::ElementTap::Signal, t.port), 4);
      else (void)tap(t.device, doc::traceTapPath(t), static_cast<uint32_t>(signals <= 3 ? 4 : 1 + signals));
    }
    for (const doc::PanelElement& e : p->elements)
      for (const doc::Binding& b : e.bindings)
        if (b.kind == doc::BindingKind::Data && ringOf(b.device, "") == nullptr) (void)tap(b.device, "", 4);
    show(panel::docPanelSource(ctx, group, false), p->width, p->height);
  }
  // A panel of the test's own elements.
  void showPanel(const doc::PanelPtr& p) {
    if (!group.valid()) group = test_blocks::addModule(ctx.store(), track, "utility");
    show(panel::GroupPanelFace::Source([p] { return p; }), p->width, p->height);
  }
  void show(panel::GroupPanelFace::Source source, float w, float h) {
    Pane& window = d.setRoot<Pane>();
    window.size = {600.0f, 500.0f};
    pane = &window.add<Pane>();
    pane->size = {w, h};
    host = &pane->add<panel::PanelHost>(
        "panel", std::make_unique<panel::GroupPanelFace>(std::move(source),
                                                         panel::makeDocPanelTarget(ctx, group, [this]() -> Widget* { return host; })));
    REQUIRE(d.enableGpu().ok());  // (the theme: a panel paints only with one)
    d.tree().layoutNow();
    d.step();
  }
  const panel::Element& element(std::string_view kind) const {
    panel::GroupPanelFace& f = *host->panelFace();
    for (size_t i = 0; i < f.elementCount(); ++i)
      if (f.element(i).desc().kind == kind) return f.element(i);
    FAIL("no element of kind " << kind);
    return f.element(0);
  }

  // `seconds` of displayed frames, each tap written and its feed stepped before every one. Nothing else touches the panel.
  // Returns the frames that were drawn.
  uint64_t play(double seconds, const SignalFn& x) {
    const uint64_t f0 = d.framesDrawn();
    std::vector<std::vector<float>> buf(32, std::vector<float>(kFrame));
    std::vector<const float*> ch(buf.size());
    for (size_t c = 0; c < buf.size(); ++c) ch[c] = buf[c].data();
    for (long k = 0, n = std::lround(seconds * 60.0); k < n; ++k) {
      for (const auto& t : taps) {
        for (uint32_t c = 0; c < t->ring->channels(); ++c)
          for (uint32_t i = 0; i < kFrame; ++i) buf[c][i] = x(*t, c, static_cast<double>(at + i) / kSr);
        t->ring->write(ch.data(), t->ring->channels(), kFrame);
        (void)t->feed->step(clock);
        if (std::exchange(t->woken, false)) t->feed->runWakers();
      }
      at += kFrame;
      clock += 1.0 / 60.0;
      d.advance(1.0 / 60.0);
    }
    return d.framesDrawn() - f0;
  }
  // The window's loop would sleep until the next event: no frame asked for, no timer pending.
  bool asleep() { return !d.tree().needsFrame() && std::isinf(d.tree().nextWakeTime()); }
};

doc::PanelElement el(uint32_t id, const char* kind, float x, float y, float w, float h, std::vector<doc::Binding> b) {
  doc::PanelElement e;
  e.id = id;
  e.kind = kind;
  e.x = x, e.y = y, e.w = w, e.h = h;
  e.bindings = std::move(b);
  return e;
}

// Two meters, "a" at the top and "b" 300 units below it.
doc::PanelPtr twoMeters(doc::DeviceId group) {
  auto p = std::make_shared<doc::Panel>();
  p->width = 60.0f;
  p->height = 400.0f;
  p->elements = {el(1, "meter", 18, 12, 24, 76, {doc::signalBinding(group, "a")}),
                 el(2, "meter", 18, 312, 24, 76, {doc::signalBinding(group, "b")})};
  return p;
}

}  // namespace

TEST_CASE("AQ.9: a panel nobody can see neither polls nor paints and lets its feeds go; seen again it goes on by itself") {
  enum class How { Parent, Minimised, Scrolled };
  for (const How how : {How::Parent, How::Minimised, How::Scrolled}) {
    CAPTURE(static_cast<int>(how));
    Rig r;
    r.group = test_blocks::addModule(r.ctx.store(), r.track, "utility");
    Tap& a = r.signal("a");
    Tap& b = r.signal("b");
    r.showPanel(twoMeters(r.group));
    const auto away = [&](bool on) {
      if (how == How::Parent) r.pane->setVisible(!on);
      if (how == How::Minimised) r.d.tree().setPresented(!on);
      if (how == How::Scrolled) r.pane->put({0.0f, on ? -4000.0f : 0.0f});
      r.d.tree().layoutNow();
    };
    CHECK(r.play(0.5, moving) >= 5);
    CHECK(a.feed->consumers() == 1);
    CHECK(b.feed->consumers() == 1);
    away(true);
    r.d.advance(0.1);  // (its next poll finds out)
    CHECK(a.feed->consumers() == 0);
    CHECK(b.feed->consumers() == 0);
    CHECK_FALSE(a.ring->wanted());  // (the engine need not write it)
    // Whatever the app and the document tell the panel meanwhile, while its signals play on.
    uint64_t frames = 0;
    for (int k = 0; k < 5; ++k) {
      r.host->wakeVoices();
      r.host->wake();
      r.host->wakePoll();
      r.host->transportChanged();
      r.host->notifyModulated();
      r.host->notifyChanged();
      frames += r.play(0.1, moving);
    }
    CHECK(frames == 0);
    CHECK(r.asleep());
    CHECK(a.feed->consumers() == 0);
    // Seen again: painted, and polled from there without anybody's help.
    away(false);
    r.d.advance(0.05);
    CHECK(a.feed->consumers() == 1);
    CHECK(r.play(0.5, moving) >= 5);
  }
}

TEST_CASE("AQ.9: sound that starts while a resting panel is hidden wakes nothing; its feed goes") {
  Rig r;
  r.group = test_blocks::addModule(r.ctx.store(), r.track, "utility");
  Tap& a = r.signal("a");
  (void)r.signal("b");
  r.showPanel(twoMeters(r.group));
  (void)r.play(0.2, moving);
  (void)r.play(4.0, silence);  // settled: the panel rests, the feed still held (it is on screen)
  CHECK(r.asleep());
  CHECK(a.feed->consumers() == 1);
  r.pane->setVisible(false);
  r.d.advance(0.1);
  CHECK(r.play(0.5, moving) == 0);
  CHECK(a.feed->consumers() == 0);
  CHECK(r.asleep());
  r.pane->setVisible(true);
  r.d.advance(0.05);
  CHECK(r.play(0.5, moving) >= 5);
}

TEST_CASE("AQ.9: a display scrolled out of a panel that is not lets go of its feed; the other goes on; scrolled back it is "
          "taken again") {
  Rig r;
  r.group = test_blocks::addModule(r.ctx.store(), r.track, "utility");
  Tap& a = r.signal("a");
  Tap& b = r.signal("b");
  r.showPanel(twoMeters(r.group));
  // The window shows the panel's first 200 units: a, not b.
  r.d.resize(600, 200);
  r.d.advance(0.05);
  CHECK(r.play(1.0, moving) >= 10);
  CHECK(a.feed->consumers() == 1);
  CHECK(b.feed->consumers() == 0);
  r.pane->put({0.0f, -250.0f});  // b, not a
  CHECK(r.play(1.0, moving) >= 10);
  CHECK(a.feed->consumers() == 0);
  CHECK(b.feed->consumers() == 1);
}

TEST_CASE("AQ.9: a display in a folded section lets go of its feed; the one in the open section goes on; unfolded it is "
          "taken again") {
  Rig r;
  r.group = test_blocks::addModule(r.ctx.store(), r.track, "utility");
  Tap& a = r.signal("a");
  Tap& b = r.signal("b");
  auto p = std::make_shared<doc::Panel>();
  p->width = 120.0f;
  p->height = 240.0f;
  p->fit = true;
  const auto fold = [](uint32_t id, float y) {
    doc::PanelElement f = el(id, std::string(doc::kFoldKind).c_str(), 8, y, 104, 12, {});
    f.setField(doc::styleNumber("open", 1.0));
    return f;
  };
  p->elements = {fold(1, 4), el(2, "meter", 18, 20, 24, 90, {doc::signalBinding(r.group, "a")}), fold(3, 120),
                 el(4, "meter", 18, 136, 24, 90, {doc::signalBinding(r.group, "b")})};
  r.showPanel(p);
  CHECK(r.play(0.5, moving) >= 5);
  REQUIRE(a.feed->consumers() == 1);
  REQUIRE(b.feed->consumers() == 1);
  r.host->panelFace()->target().setFoldOpen(1, false);
  r.host->notifyChanged();
  CHECK(r.play(1.0, moving) >= 10);
  CHECK(a.feed->consumers() == 0);
  CHECK(b.feed->consumers() == 1);
  r.host->panelFace()->target().setFoldOpen(1, true);
  r.host->notifyChanged();
  CHECK(r.play(0.5, moving) >= 5);
  CHECK(a.feed->consumers() == 1);
}

TEST_CASE("AQ.9: a steady signal repaints no display and frees no feed; when it moves again so do they") {
  // (`rest`: how long the ballistics, the averages and the peaks need — a spectrum's peak line falls 60 dB and more, from
  // the moving tone's sidebands.)
  for (const auto& [name, rest] : {std::pair{"level_meter", 3.0}, std::pair{"spectrum", 9.0}, std::pair{"compressor", 3.0}}) {
    const std::string module = name;
    CAPTURE(module);
    Rig r;
    r.showModule(module);
    REQUIRE_FALSE(r.taps.empty());
    CHECK(r.play(0.5, moving) >= 5);
    (void)r.play(rest, steady);
    const uint64_t still = r.play(3.0, steady);
    MESSAGE(module << ": " << still << " frames in 3 s of a steady tone");
    CHECK(still <= 2);  // (a repaint every half second, to find out whether anybody looks: 5 or 6)
    for (const auto& t : r.taps) CHECK(t->feed->consumers() >= 1);
    CHECK(r.play(0.5, moving) >= 5);
  }
}

TEST_CASE("AQ.9: a panel's displays keep it polled while their signals stream, rest when they have settled, and are woken by "
          "the next sound") {
  for (const std::string module : {"eq", "multiband_split", "multiband_compressor", "compressor"}) {
    CAPTURE(module);
    Rig r;
    r.showModule(module);
    REQUIRE_FALSE(r.taps.empty());
    const uint64_t playing = r.play(1.0, moving);
    (void)r.play(6.0, silence);
    const uint64_t resting = r.play(1.0, silence);
    MESSAGE(module << ", 1 s each: " << playing << " frames while its signals move, " << resting << " once they are silent");
    CHECK(playing >= 15);
    CHECK(resting == 0);
    CHECK(r.asleep());
    CHECK(r.play(1.0, moving) >= 15);
  }
}

TEST_CASE("AQ.9: an LFO's plot follows its output again after it stood still for two seconds") {
  Rig r;
  r.showModule("lfo", doc::ops::kOffPath);
  // Random has no curve of its own: the plot shows where the output was.
  const doc::DeviceId shape = test_blocks::member(*r.ctx.doc(), r.group, "Shape");
  REQUIRE(shape.valid());
  const dsp::Curve& c = *doc::findDevice(*r.ctx.doc(), shape).device->curve(doc::kValueParam);
  REQUIRE(r.ctx.store()
              .dispatch(doc::SetDeviceParam{shape, std::string(doc::kValueParam), dsp::curvePosition(c, dsp::curveOutput(c, 5.0), 0.0)})
              .ok());
  for (int i = 0; i < 3; ++i) {
    r.host->notifyChanged();
    r.d.step();
  }
  double x = 0.5, y = 0.4;
  const SignalFn out = [&](const Tap&, uint32_t channel, double t) {
    return channel == 0 ? static_cast<float>(t * 2.0) : static_cast<float>(channel == 1 ? x : y);
  };
  (void)r.play(0.2, out);
  REQUIRE(panel::test::plotDrawn(r.element("plot"), 0.5).has_value());
  CHECK(*panel::test::plotDrawn(r.element("plot"), 0.5) == doctest::Approx(0.4).epsilon(0.02));
  const uint64_t still = r.play(2.0, out);
  MESSAGE("LFO plot: " << still << " frames in 2 s of a standing output");
  x = 0.25, y = -0.6;
  (void)r.play(0.2, out);
  REQUIRE(panel::test::plotDrawn(r.element("plot"), 0.25).has_value());
  CHECK(*panel::test::plotDrawn(r.element("plot"), 0.25) == doctest::Approx(-0.6).epsilon(0.02));
}

TEST_CASE("AQ.9: a LUFS Meter keeps measuring while its panel is hidden, and is followed again when it is back") {
  Rig r;
  r.showModule("lufs_meter");
  REQUIRE(r.taps.size() == 1);
  Tap& t = *r.taps[0];
  CHECK(r.play(1.0, moving) >= 5);
  REQUIRE(t.feed->consumers() == 1);
  dsp::LoudnessReadings before, after;
  bool settled = false;
  (void)t.feed->loudnessRead(before, settled);
  r.pane->setVisible(false);
  r.d.advance(0.1);
  CHECK(r.play(2.0, moving) == 0);
  CHECK(t.feed->consumers() == 1);
  (void)t.feed->loudnessRead(after, settled);
  CHECK(after.points > before.points + 10);  // (what played meanwhile is in the measurement)
  r.pane->setVisible(true);
  r.d.advance(0.05);
  CHECK(r.play(0.5, moving) >= 5);
}

TEST_CASE("AQ.9: the analysis hub frees the feeds of displays whose taps are gone, not one a display still holds") {
  std::vector<std::pair<std::string, std::shared_ptr<TapRing>>> taps;
  devices::AnalysisHub hub({}, kSr, {});
  hub.setPathSource([&](doc::DeviceId, std::string_view path) -> std::shared_ptr<TapRing> {
    for (const auto& [p, ring] : taps)
      if (p == path) return ring;
    return nullptr;
  });
  const auto ring = [] { return std::make_shared<TapRing>(2, 4096, 1024); };
  for (int i = 0; i < 6; ++i) {
    taps.emplace_back("#signal:" + std::to_string(i), ring());
    devices::SpectrumFeed* f = hub.feed(doc::DeviceId{1}, taps.back().first);
    REQUIRE(f != nullptr);
    f->acquire(devices::kWantScope);
    f->release(devices::kWantScope);
  }
  CHECK(hub.pathFeeds() == 6);
  devices::SpectrumFeed* held = hub.feed(doc::DeviceId{1}, "#signal:0");
  held->acquire(devices::kWantScope);
  const std::weak_ptr<TapRing> gone = taps[3].second;
  taps.clear();  // the devices were deleted, or their project closed
  taps.emplace_back("#signal:new", ring());
  REQUIRE(hub.feed(doc::DeviceId{2}, "#signal:new") != nullptr);
  CHECK(hub.pathFeeds() == 2);  // the new one, and the one a display still holds
  CHECK_FALSE(gone.expired());  // (not at once: the poll that asked a moment ago may still read it)
  std::this_thread::sleep_for(std::chrono::milliseconds(1100));
  REQUIRE(hub.feed(doc::DeviceId{2}, "#signal:new") != nullptr);
  CHECK(gone.expired());
  held->release(devices::kWantScope);
  taps.emplace_back("#signal:newer", ring());
  REQUIRE(hub.feed(doc::DeviceId{2}, "#signal:newer") != nullptr);
  CHECK(hub.pathFeeds() == 2);  // the two that have a tap
}

// TB.4 (project tabs): on the feeds' own threads.
TEST_CASE("TB.4: the analysis hub of a project in the background: no feed's worker wakes, watched, shown or made meanwhile; "
          "back again they go on") {
  std::map<uint32_t, std::shared_ptr<TapRing>> rings;
  for (uint32_t id : {1u, 2u}) rings[id] = std::make_shared<TapRing>(4u, 1u << 15, 4096);
  devices::AnalysisHub hub([&](doc::DeviceId d) { return rings.at(d.value); }, kSr, {});
  devices::SpectrumFeed* one = hub.feed(doc::DeviceId{1});
  REQUIRE(one != nullptr);
  one->acquire();
  auto wakes = [](devices::SpectrumFeed* f, uint64_t from) {  // within 5 s
    for (int i = 0; i < 500 && f->wakeups() <= from; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(10));
    return f->wakeups() > from;
  };
  REQUIRE(wakes(one, one->wakeups() + 2));  // it looks at its tap all the time
  hub.setPaused(true);
  devices::SpectrumFeed* two = hub.feed(doc::DeviceId{2});
  REQUIRE(two != nullptr);
  two->acquire();
  std::this_thread::sleep_for(std::chrono::milliseconds(150));  // (a turn under way ends)
  const uint64_t w1 = one->wakeups(), w2 = two->wakeups();
  std::this_thread::sleep_for(std::chrono::milliseconds(400));
  CHECK(one->wakeups() == w1);
  CHECK(two->wakeups() == w2);
  CHECK(w2 == 0);
  hub.setPaused(false);
  CHECK(wakes(one, w1));
  CHECK(wakes(two, w2));
  one->release();
  two->release();
}

TEST_CASE("a panel's own state (an unbound tab) goes from a face to the one made in its place") {
  Rig r;
  auto p = std::make_shared<doc::Panel>();
  p->width = 200.0f;
  p->height = 40.0f;
  doc::PanelElement tabs = el(3, "tabs", 8, 8, 120, 16, {});
  tabs.setField(doc::styleText("items", "Osc|Env|Amp"));
  p->elements = {el(1, "label", 140, 8, 50, 16, {}), tabs};
  r.showPanel(p);
  panel::GroupPanelFace& a = *r.host->panelFace();
  a.element(1).setLocalSelection(2.0);
  std::vector<std::pair<uint32_t, double>> kept;
  a.saveLocal(kept);
  REQUIRE(kept.size() == 1);
  CHECK(kept[0] == std::pair<uint32_t, double>{3u, 2.0});
  panel::GroupPanelFace b([&] { return doc::PanelPtr(p); }, panel::makeDocPanelTarget(r.ctx, r.group, {}));
  (void)b.sync();
  CHECK(b.element(1).selection(b.target()).value_or(-1.0) == 0.0);
  b.restoreLocal(kept);
  CHECK(b.element(1).selection(b.target()).value_or(-1.0) == 2.0);
}

// A hidden display's feed kept its thread and buffers for as long as its tap lived: hundreds of them in a big circuit.
TEST_CASE("the analysis hub: a feed's thread and buffers end once nobody has shown it for a while, not while a second display does; "
          "shown again it delivers") {
  const auto ring = std::make_shared<TapRing>(4u, 1u << 15, 4096);
  const auto write = [&](float v) {
    const std::vector<float> x(4096, v);
    const float* ch[4] = {x.data(), x.data(), x.data(), x.data()};
    ring->write(ch, 4, 4096);
  };
  const auto within5s = [](const std::function<bool()>& ok) {
    for (int i = 0; i < 500 && !ok(); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(10));
    return ok();
  };
  devices::AnalysisHub hub({}, kSr, {});
  hub.setPathSource([&](doc::DeviceId, std::string_view) { return ring; });
  hub.setEndAfter(0.3);
  const auto feed = [&] { return hub.feed(doc::DeviceId{1}, "#signal:out"); };
  devices::SpectrumFeed* f = feed();
  REQUIRE(f != nullptr);
  CHECK(hub.workers() == 0);  // (asked for, not shown yet)
  devices::SpectrumTuning tuned = f->tuning();
  tuned.fMin = 40.0f;
  f->setTuning(tuned);
  constexpr uint32_t kBoth = devices::kWantScope | devices::kWantOutput;
  f->acquire(kBoth);
  f->acquire(kBoth);  // two displays
  CHECK(hub.workers() == 1);
  bool settled = false;
  devices::SpectrumSnapshot s;
  const auto delivers = [&](float v) {  // the history's newest frames read v, and a new spectrum is on the tuned axis
    const uint64_t from = f->scopeEnd(settled), seq = f->snapshot(0, s, settled);
    return within5s([&] {
      write(v);
      const uint64_t end = f->scopeEnd(settled);
      float x[4] = {};
      float* ch[4] = {&x[0], &x[1], &x[2], &x[3]};
      return end > from && f->scopeRead(end - 1, 1, ch) == 1 && x[2] == v && f->snapshot(seq, s, settled) > seq &&
             s.axis.fMin() == 40.0f;
    });
  };
  CHECK(delivers(0.25f));
  CHECK(f->historyBytes() > 0);

  f->release(kBoth);
  std::this_thread::sleep_for(std::chrono::milliseconds(900));
  CHECK(hub.workers() == 1);  // the second display still shows it
  CHECK(delivers(0.5f));

  f->release(kBoth);
  CHECK(within5s([&] { return hub.workers() == 0; }));
  CHECK(f->historyBytes() == 0);
  CHECK_FALSE(f->analysersMade());
  CHECK_FALSE(ring->wanted());  // the audio thread's side: the tap is there and writes for nobody
  write(0.1f);
  CHECK(feed() == f);  // (the same feed for a display that kept its address)
  CHECK(f->pointHz(0) > 0.0f);

  f->acquire(kBoth);
  CHECK(hub.workers() == 1);
  CHECK(delivers(0.75f));
  f->release(kBoth);
}

TEST_CASE("an analysis feed hidden for a moment keeps its thread and its history") {
  const auto ring = std::make_shared<TapRing>(4u, 1u << 15, 4096);
  devices::AnalysisHub hub([&](doc::DeviceId) { return ring; }, kSr, {});
  devices::SpectrumFeed* f = hub.feed(doc::DeviceId{1});
  REQUIRE(f != nullptr);
  f->acquire(devices::kWantScope);
  const size_t held = f->historyBytes();
  for (int i = 0; i < 5; ++i) {  // scrolled out of the view and back
    f->release(devices::kWantScope);
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    CHECK(f->running());
    CHECK(f->historyBytes() == held);
    f->acquire(devices::kWantScope);
  }
  f->release(devices::kWantScope);
}
