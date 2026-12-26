// MX.7a (docs/plans/MX.md "MX.7a"; pq/document/panel.h "Trace taps"; pq/views/devices/analysis.h "wide tap"): the
// reader side of a trace tap with more than three signals.
//   feed    a tap of 28 channels (the clock + 27 signals): the scope history keeps every channel, the same frames in
//           each; not held reads NaN in the clock and 0 in a signal; sound in ANY signal keeps it awake
//   scopes  a generic panel of 8 scopes bound to the same 8 signals, each with style `slot` = i: one consumer of the
//           one feed (a shared window), and scope i shows signal i (its auto range follows that signal's amplitude)
#include <doctest/doctest.h>

#include <algorithm>
#include <bit>
#include <cmath>
#include <memory>
#include <numbers>
#include <string>
#include <vector>

#include "../../src/views/src/panel/band_gain.h"  // OPT C1: how far back the elements read
#include "../../src/views/src/panel/elements_internal.h"
#include "pq/core/tap_ring.h"
#include "pq/document/devices.h"
#include "pq/document/edit_devices.h"
#include "pq/document/edit_tracks.h"
#include "pq/document/panel.h"
#include "pq/dsp/scope.h"
#include "pq/ui/test_driver.h"
#include "pq/views/devices/analysis.h"
#include "pq/views/fake_transport.h"
#include "pq/views/panel/element.h"
#include "pq/views/panel/group_panel_face.h"
#include "pq/views/panel/trace_scope.h"
#include "views_test_util.h"

using namespace pq;
using namespace pq::ui;
using namespace pq::views;

namespace {

constexpr double kSr = 48000.0;

const doc::DeviceLibrary& devLib() {
  static std::unique_ptr<doc::DeviceLibrary> lib = [] {
    auto r = doc::loadDeviceLibrary(std::string(PQ_TEST_DATA_DIR) + "/../stdlib");
    REQUIRE_MESSAGE(r.ok(), (r.ok() ? std::string() : r.error().message));
    return std::move(*r);
  }();
  return *lib;
}

// The panel target with the trace scopes' feed (as the app's lowering tap gives one).
class FeedTarget : public panel::PanelTarget {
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
  devices::SpectrumFeed* traceFeed(const doc::PanelElement& e) override { return doc::elementTraces(e).empty() ? nullptr : feed_; }

private:
  std::unique_ptr<panel::PanelTarget> in_;
  devices::SpectrumFeed* feed_;
};
// OPT C1: every Signal is this feed's.
class SignalTarget final : public FeedTarget {
public:
  explicit SignalTarget(devices::SpectrumFeed* feed) : FeedTarget(nullptr, feed), signal_(feed) {}
  devices::SpectrumFeed* signalFeed(const doc::Binding&) override { return signal_; }

private:
  devices::SpectrumFeed* signal_;
};

struct Clock {
  static double& now() {
    static double c = 100.0;
    return c;
  }
};

// Signal i of the stream: amplitude 2 + i (past the scopes' default ±1, so each scope's range tells which it shows).
float signalAt(uint32_t i, uint64_t frame) {
  const double t = static_cast<double>(frame) / kSr;
  return static_cast<float>((2.0 + i) * std::sin(2.0 * std::numbers::pi * 110.0 * t + 0.4 * i));
}

}  // namespace

TEST_CASE("MX.7a wide feed: a 28-channel tap's history keeps every channel, the same frames; none = NaN clock / 0 signal; "
          "sound in any signal keeps it awake") {
  constexpr uint32_t kCh = 28;
  TapRing tap(kCh, 32768, 4096);
  devices::SpectrumFeed feed(tap, devices::AnalysisHub::config(kSr), devices::SpectrumFeed::Manual{});
  CHECK(feed.scopeChannels() == kCh);
  CHECK(feed.scopeFrames() == devices::SpectrumFeed::kWideScopeFrames);
  feed.acquire(devices::kWantScope);
  CHECK(tap.wanted());
  // 4800 frames: the clock in channel 0, signal i in channel 1 + i.
  constexpr uint32_t kN = 4800;
  std::vector<std::vector<float>> x(kCh, std::vector<float>(kN));
  std::vector<const float*> in(kCh);
  for (uint32_t c = 0; c < kCh; ++c) {
    for (uint32_t f = 0; f < kN; ++f) x[c][f] = c == 0 ? static_cast<float>(f) : signalAt(c - 1, f);
    in[c] = x[c].data();
  }
  for (uint32_t done = 0; done < kN; done += 2400) {
    std::vector<const float*> at(kCh);
    for (uint32_t c = 0; c < kCh; ++c) at[c] = in[c] + done;
    tap.write(at.data(), kCh, 2400);
    feed.step(1.0 + done / kSr);
  }
  bool settled = true;
  REQUIRE(feed.scopeEnd(settled) == kN);
  CHECK_FALSE(settled);
  CHECK(feed.hopsAnalysed() == 0);  // a scope-only consumer: no spectrum
  std::vector<std::vector<float>> got(kCh, std::vector<float>(kN + 16));
  std::vector<float*> out(devices::SpectrumFeed::kMaxScopeChannels, nullptr);
  for (uint32_t c = 0; c < kCh; ++c) out[c] = got[c].data();
  CHECK(feed.scopeRead(0, kN + 16, out.data()) == kN);
  for (uint32_t c = 0; c < kCh; ++c) {
    CAPTURE(c);
    CHECK(std::equal(x[c].begin(), x[c].end(), got[c].begin()));
    if (c == 0) CHECK(std::isnan(got[c][kN + 3]));  // not held: no clock
    else CHECK(got[c][kN + 3] == 0.0f);             // … and a signal reads 0
  }
  // Sound only in the LAST signal: still not settled after 3 s (a 4-channel feed would look at channels 2 and 3 only).
  std::vector<float> zero(2400, 0.0f), tone(2400);
  double now = 2.0;
  uint64_t at = kN;
  for (int k = 0; k < 60; ++k) {
    for (uint32_t f = 0; f < 2400; ++f) tone[f] = signalAt(0, at + f);
    std::vector<const float*> ch(kCh, zero.data());
    ch[kCh - 1] = tone.data();
    tap.write(ch.data(), kCh, 2400);
    at += 2400;
    feed.step(now += 0.05);
  }
  (void)feed.scopeEnd(settled);
  CHECK_FALSE(settled);
  // Silence everywhere: it settles.
  for (int k = 0; k < 80; ++k) {
    std::vector<const float*> ch(kCh, zero.data());
    tap.write(ch.data(), kCh, 2400);
    feed.step(now += 0.05);
  }
  (void)feed.scopeEnd(settled);
  CHECK(settled);
  feed.release(devices::kWantScope);
  CHECK_FALSE(tap.wanted());
}

TEST_CASE("MX.7a trace scopes: 8 scopes bound to the same 8 signals, style slot = i — one consumer of the one feed, and "
          "scope i shows signal i") {
  constexpr uint32_t kSignals = 8;
  MetaFace::setClock(+[]() -> double { return Clock::now(); });
  FakeTransport port;
  ViewContext ctx{port};
  ctx.setDeviceLibrary(&devLib());
  doc::DocumentStore& st = ctx.store();
  auto run = [&](const pq::Result<doc::ops::Edit>& e) {
    REQUIRE_MESSAGE(e.ok(), (e.ok() ? std::string() : e.error().message));
    REQUIRE(st.dispatch(e->command).ok());
    return *e;
  };
  const doc::TrackId track = run(doc::ops::createTrack(*ctx.doc(), st.ids(), doc::TrackKind::Audio, {}, "Audio")).tracks.at(0);
  const doc::DeviceId group =
      run(doc::ops::addDevice(*ctx.doc(), st.ids(), track, std::string(doc::kGroupDevice), doc::DeviceKind::AudioEffect)).devices.at(0);
  std::vector<doc::DeviceId> signals;
  for (uint32_t i = 0; i < kSignals; ++i) {
    const doc::DeviceId b = run(doc::ops::addDevice(*ctx.doc(), st.ids(), track, std::string(doc::kValueDevice),
                                                    doc::DeviceKind::AudioEffect, doc::ops::kOffPath)).devices.at(0);
    REQUIRE(st.dispatch(doc::SetDeviceGroup{b, group}).ok());
    signals.push_back(b);
  }
  doc::Panel p;
  p.width = 160.0f;
  p.height = 30.0f * kSignals;
  for (uint32_t i = 0; i < kSignals; ++i) {
    doc::PanelElement e;
    e.id = i + 1;
    e.kind = "scope";
    e.x = 0.0f;
    e.y = 30.0f * static_cast<float>(i);
    e.w = 160.0f;
    e.h = 30.0f;
    for (const doc::DeviceId s : signals) e.bindings.push_back(doc::signalBinding(s, std::string(doc::kValueOutput)));
    e.setField(doc::styleNumber("slot", static_cast<double>(i)));
    p.elements.push_back(std::move(e));
  }
  REQUIRE(st.dispatch(doc::SetGroupPanel{group, std::make_shared<const doc::Panel>(std::move(p))}).ok());
  const doc::Panel& panel = *doc::findDevice(*ctx.doc(), group).device->panel;
  REQUIRE(doc::panelTaps(panel).size() == 1);
  REQUIRE(doc::panelTaps(panel)[0].traces.size() == kSignals - 1);

  TapRing tap(kSignals + 1, 1u << 16, 4096);
  devices::SpectrumFeed feed(tap, devices::AnalysisHub::config(kSr), devices::SpectrumFeed::Manual{});
  {
    TestDriver d(static_cast<uint32_t>(panel.width), static_cast<uint32_t>(panel.height), 1.0f);
    panel::PanelHost* host = nullptr;
    auto f = std::make_unique<panel::GroupPanelFace>(
        panel::docPanelSource(ctx, group, false),
        std::make_unique<FeedTarget>(panel::makeDocPanelTarget(ctx, group, [&host]() -> Widget* { return host; }), &feed));
    panel::GroupPanelFace* face = f.get();
    host = &d.setRoot<panel::PanelHost>("panel", std::move(f));
    d.tree().layoutNow();
    REQUIRE(d.enableGpu().ok());
    CHECK(feed.consumers() == 0);  // not painted yet: nothing acquired
    d.advance(0.05);
    REQUIRE(d.render().ok());
    CHECK(feed.consumers() == 1);  // the eight scopes share one window
    std::vector<const panel::Element*> scopes;
    for (size_t i = 0; i < face->elementCount(); ++i)
      if (panel::test::traceRange(face->element(i))) scopes.push_back(&face->element(i));
    REQUIRE(scopes.size() == kSignals);
    // 3 s of the signals in 50 ms steps, the face polled and painted at each.
    constexpr uint32_t kStep = 2400;
    std::vector<std::vector<float>> x(kSignals + 1, std::vector<float>(kStep));
    std::vector<const float*> ch(kSignals + 1);
    for (uint32_t c = 0; c <= kSignals; ++c) ch[c] = x[c].data();
    uint64_t at = 0;
    double clock = 1.0;
    for (int step = 0; step < 60; ++step) {
      for (uint32_t j = 0; j < kStep; ++j) {
        x[0][j] = static_cast<float>(static_cast<double>(at + j) / kSr * 2.0);
        for (uint32_t i = 0; i < kSignals; ++i) x[1 + i][j] = signalAt(i, at + j);
      }
      tap.write(ch.data(), kSignals + 1, kStep);
      at += kStep;
      (void)feed.step(clock += 0.05);
      Clock::now() += 0.05;
      (void)face->pollVoices();
      d.advance(0.05);
      REQUIRE(d.render().ok());
    }
    for (uint32_t i = 0; i < kSignals; ++i) {
      CAPTURE(i);
      const auto r = *panel::test::traceRange(*scopes[i]);
      const float amp = 2.0f + static_cast<float>(i);  // signal i's
      CHECK(r.second == doctest::Approx(amp).epsilon(0.03));
      CHECK(r.first == doctest::Approx(-amp).epsilon(0.03));
    }
    CHECK(feed.consumers() == 1);
    d.tree().setRoot(std::make_unique<Widget>());
  }
  CHECK(feed.consumers() == 0);
  MetaFace::setClock(nullptr);
}

// SW.P8: a trace window runs its tracker only when its window can have changed: every update while a signal moves,
// none while every slot has held one value for the whole window (a knob's value, a held gate) and the tracker is at
// rest; a moving signal again analyses at once. (The window reads only the new frames: the trace still matches.)
TEST_CASE("SW.P8 trace scopes: no tracker frames while the traced signals hold a constant; at once when they move") {
  MetaFace::setClock(+[]() -> double { return Clock::now(); });
  FakeTransport port;
  ViewContext ctx{port};
  ctx.setDeviceLibrary(&devLib());
  doc::DocumentStore& st = ctx.store();
  auto run = [&](const pq::Result<doc::ops::Edit>& e) {
    REQUIRE_MESSAGE(e.ok(), (e.ok() ? std::string() : e.error().message));
    REQUIRE(st.dispatch(e->command).ok());
    return *e;
  };
  const doc::TrackId track = run(doc::ops::createTrack(*ctx.doc(), st.ids(), doc::TrackKind::Audio, {}, "Audio")).tracks.at(0);
  const doc::DeviceId group =
      run(doc::ops::addDevice(*ctx.doc(), st.ids(), track, std::string(doc::kGroupDevice), doc::DeviceKind::AudioEffect)).devices.at(0);
  std::vector<doc::DeviceId> signals;
  for (uint32_t i = 0; i < 2; ++i) {
    const doc::DeviceId b = run(doc::ops::addDevice(*ctx.doc(), st.ids(), track, std::string(doc::kValueDevice),
                                                    doc::DeviceKind::AudioEffect, doc::ops::kOffPath)).devices.at(0);
    REQUIRE(st.dispatch(doc::SetDeviceGroup{b, group}).ok());
    signals.push_back(b);
  }
  doc::Panel p;
  p.width = 160.0f;
  p.height = 60.0f;
  doc::PanelElement e;
  e.id = 1;
  e.kind = "scope";
  e.w = 160.0f;
  e.h = 60.0f;
  for (const doc::DeviceId s : signals) e.bindings.push_back(doc::signalBinding(s, std::string(doc::kValueOutput)));
  e.setField(doc::styleText("trace", "all"));
  p.elements.push_back(std::move(e));
  REQUIRE(st.dispatch(doc::SetGroupPanel{group, std::make_shared<const doc::Panel>(std::move(p))}).ok());
  const doc::Panel& panel = *doc::findDevice(*ctx.doc(), group).device->panel;
  REQUIRE(doc::panelTaps(panel).size() == 1);

  TapRing tap(3, 1u << 16, 4096);
  devices::SpectrumFeed feed(tap, devices::AnalysisHub::config(kSr), devices::SpectrumFeed::Manual{});
  TestDriver d(160, 60, 1.0f);
  panel::PanelHost* host = nullptr;
  auto f = std::make_unique<panel::GroupPanelFace>(
      panel::docPanelSource(ctx, group, false),
      std::make_unique<FeedTarget>(panel::makeDocPanelTarget(ctx, group, [&host]() -> Widget* { return host; }), &feed));
  panel::GroupPanelFace* face = f.get();
  host = &d.setRoot<panel::PanelHost>("panel", std::move(f));
  d.tree().layoutNow();
  REQUIRE(d.enableGpu().ok());
  d.advance(0.05);
  REQUIRE(d.render().ok());
  REQUIRE(feed.consumers() == 1);
  const panel::Element* scope = nullptr;
  for (size_t i = 0; i < face->elementCount(); ++i)
    if (panel::test::traceRange(face->element(i))) scope = &face->element(i);
  REQUIRE(scope != nullptr);
  constexpr uint32_t kStep = 800;  // a 60 Hz frame
  std::vector<std::vector<float>> x(3, std::vector<float>(kStep));
  const float* ch[3] = {x[0].data(), x[1].data(), x[2].data()};
  uint64_t at = 0;
  double clock = 1.0;
  // `frames` displayed frames of the signals (constant: both hold 0.5 and −0.25); the tracker frames run over them.
  auto play = [&](int frames, bool constant) {
    const uint64_t before = *panel::test::traceFramesAnalysed(*scope);
    for (int k = 0; k < frames; ++k) {
      for (uint32_t j = 0; j < kStep; ++j) {
        x[0][j] = static_cast<float>(static_cast<double>(at + j) / kSr * 2.0);
        x[1][j] = constant ? 0.5f : signalAt(0, at + j);
        x[2][j] = constant ? -0.25f : signalAt(1, at + j);
      }
      tap.write(ch, 3, kStep);
      at += kStep;
      (void)feed.step(clock += 1.0 / 60.0);
      Clock::now() += 1.0 / 60.0;
      (void)face->pollVoices();
      d.advance(1.0 / 60.0);
      if (k % 8 == 0) REQUIRE(d.render().ok());  // painted: held
    }
    return *panel::test::traceFramesAnalysed(*scope) - before;
  };
  CHECK(play(30, false) >= 29);  // moving: every frame
  CHECK(play(60, true) > 0);     // the window fills with the constant; the pitch hold runs out
  CHECK(play(60, true) == 0);    // constant over the whole window, at rest: none
  CHECK(feed.consumers() == 1);
  CHECK(play(1, false) == 1);    // moving again: at once
  d.tree().setRoot(std::make_unique<Widget>());
  MetaFace::setClock(nullptr);
}

namespace {

// OPT C1: a feed at rate `sr` whose channel 2 holds the number of its frame, channel 3 that of the frame, negative.
struct Counted {
  double sr;
  TapRing tap{4, 1u << 16, 4096};
  devices::SpectrumFeed feed;
  uint64_t at = 0;
  double now = 1.0;
  explicit Counted(double rate) : sr(rate), feed(tap, devices::AnalysisHub::config(rate), devices::SpectrumFeed::Manual{}) {}
  void write(uint32_t n) {
    std::vector<float> x[4];
    for (auto& v : x) v.assign(4096, 0.0f);
    while (n > 0) {
      const uint32_t k = std::min(n, 4096u);
      for (uint32_t j = 0; j < k; ++j) x[2][j] = static_cast<float>(at + j), x[3][j] = -x[2][j];
      const float* ch[4] = {x[0].data(), x[1].data(), x[2].data(), x[3].data()};
      tap.write(ch, 4, k);
      at += k, n -= k;
      feed.step(now += k / sr);
    }
  }
  // How many of the frames [from, from + n) read as they were written.
  uint32_t right(uint64_t from, uint32_t n) const {
    std::vector<float> l(n), r(n);
    float* out[4] = {nullptr, nullptr, l.data(), r.data()};
    (void)feed.scopeRead(from, n, out);
    uint32_t is = 0;
    for (uint32_t j = 0; j < n; ++j) is += l[j] == static_cast<float>(from + j) && r[j] == -l[j] ? 1u : 0u;
    return is;
  }
};

constexpr size_t kFullHistory = 4 * size_t{devices::SpectrumFeed::kScopeFrames} * sizeof(float);

}  // namespace

TEST_CASE("OPT C1: a scope history holds all its reader reads, at 48, 96 and 192 kHz, whatever comes in while it reads") {
  for (const double sr : {48000.0, 96000.0, 192000.0})
    for (const uint32_t frames : {1u, panel::SignalWindow::kFrames, panel::kPlotFrames, panel::kTraceFrames, static_cast<uint32_t>(dsp::ScopeTracker::kMaxWindow / 2),
                                  1u << 16, static_cast<uint32_t>(sr), 1u << 17}) {
      CAPTURE(sr);
      CAPTURE(frames);
      Counted x(sr);
      x.feed.acquire(devices::kWantScope, frames);
      x.write(frames + 100000);
      bool settled = true;
      const uint64_t end = x.feed.scopeEnd(settled);
      REQUIRE(end == x.at);
      CHECK(x.right(end - frames, frames) == frames);
      const auto slack = static_cast<uint32_t>(sr / 8.0);
      x.write(slack);
      CHECK(x.right(end - frames, frames) == frames);  // (end: as it was asked before that came)
      const size_t want = std::min<size_t>(std::bit_ceil(size_t{frames} + slack), devices::SpectrumFeed::kScopeFrames);
      CHECK(x.feed.historyBytes() == 4 * want * sizeof(float));
      x.feed.release(devices::kWantScope);
    }
}

TEST_CASE("OPT C1: a reader that reads further back makes the history longer, what is held stays; a nearer one leaves it") {
  Counted x(48000.0);
  x.feed.acquire(devices::kWantScope, 1);
  x.write(30001);
  const size_t few = x.feed.historyBytes();
  CHECK(few <= kFullHistory / 32);
  const auto held = static_cast<uint32_t>(few / (4 * sizeof(float)));
  x.feed.acquire(devices::kWantScope);
  CHECK(x.feed.historyBytes() == kFullHistory);
  CHECK(x.right(x.at - held, held) == held);
  CHECK(x.right(x.at - held - 500, 500) == 0);  // (it was gone)
  x.write(200000);
  CHECK(x.right(30001 - held, held + 200000) == held + 200000);
  x.feed.release(devices::kWantScope);
  x.feed.acquire(devices::kWantScope, 1);
  CHECK(x.feed.historyBytes() == kFullHistory);
  x.feed.release(devices::kWantScope);
  x.feed.release(devices::kWantScope);
  CHECK(x.feed.trim(1e12, 0.0));
  x.feed.acquire(devices::kWantScope, 1);
  CHECK(x.feed.historyBytes() == few);
  x.write(5000);
  CHECK(x.right(x.at - 1, 1) == 1);
  x.feed.release(devices::kWantScope);
}

TEST_CASE("OPT C1: the silence after a stream comes in pieces longer than a short history, and it ends in it") {
  Counted x(48000.0);
  x.feed.acquire(devices::kWantScope, 1);
  x.write(20000);
  const size_t cap = x.feed.historyBytes() / (4 * sizeof(float));
  x.feed.step(x.now += 0.5);  // nothing came for longer than it waits: silence from here on
  bool settled = false;
  const uint64_t before = x.feed.scopeEnd(settled);
  x.feed.step(x.now += 1.0);
  const uint64_t end = x.feed.scopeEnd(settled);
  REQUIRE(end - before > cap);
  std::vector<float> l(cap, 1.0f);
  float* out[4] = {nullptr, nullptr, l.data(), nullptr};
  CHECK(x.feed.scopeRead(end - cap, static_cast<uint32_t>(cap), out) == cap);
  CHECK(std::ranges::all_of(l, [](float v) { return v == 0.0f; }));
  x.feed.release(devices::kWantScope);
}

TEST_CASE("OPT C1: a meter's window and a band's share read what was written, from a history of their own size") {
  const doc::Binding b = doc::signalBinding(doc::DeviceId{7}, "out");
  for (const double sr : {48000.0, 192000.0}) {
    CAPTURE(sr);
    Counted x(sr);
    SignalTarget t(&x.feed);
    {
      panel::SignalWindow w;
      w.acquire(t, &b);
      REQUIRE(w.acquired());
      x.write(50000);
      REQUIRE(w.poll(t, &b));
      REQUIRE(w.channel(0).size() == panel::SignalWindow::kFrames);
      uint32_t is = 0;
      for (uint32_t j = 0; j < panel::SignalWindow::kFrames; ++j) is += w.channel(0)[j] == static_cast<float>(x.at - panel::SignalWindow::kFrames + j) ? 1u : 0u;
      CHECK(is == panel::SignalWindow::kFrames);
      CHECK(x.feed.historyBytes() <= kFullHistory / 8);
    }
    CHECK(x.feed.trim(1e12, 0.0));
    panel::BandShare share;
    (void)share.poll(t, b);
    x.write(3000);
    CHECK(share.poll(t, b));
    CHECK(share.now() == static_cast<float>(x.at - 1));
    CHECK(x.feed.historyBytes() <= kFullHistory / 8);
  }
}
