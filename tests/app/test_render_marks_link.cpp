// AF.5: what the playback link tells the views of each track's render (ViewContext::renders), through the real service:
// queued, being rendered, there, heard, stale through an edit, cancelled, failed. "Playing" is held against the program's own
// phase at every tick.
#include <doctest/doctest.h>

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <functional>
#include <memory>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "../../src/app/src/sleep_reasons.h"
#include "../support/blocks.h"
#include "playback_fixture.h"
#include "pq/app/project_link.h"
#include "pq/core/denormal_guard.h"
#include "pq/document/edit_devices.h"
#include "pq/views/track_renders.h"
#include "pq/views/view_context.h"

using namespace pq;
using namespace pq::doc;
namespace fs = std::filesystem;
using R = views::TrackRender;

namespace {

constexpr uint32_t kBlock = 64;
constexpr double kSr = 48000.0;
double gClock = 0.0;

struct Rig final : views::TrackRenders::Listener {
  playback_fixture::Fixture f;
  fs::path dir;
  std::unique_ptr<app::ProjectLink> link;
  std::unique_ptr<views::ViewContext> ctx;
  int64_t time = 0;
  int told = 0;
  bool armed = false;  // the link asked for a pollSleep
  std::vector<R> log;  // Lead's, each one that differs from the last
  bool together = false;  // one was rendered while another waited
  std::vector<float> l = std::vector<float>(kBlock), r = std::vector<float>(kBlock);

  // No UI poster: that a render's file has loaded is found by the link's own poll too, not only by the loader's post.
  explicit Rig(const std::string& name, const std::function<void(playback_fixture::Fixture&)>& setup = {}) : dir(fs::temp_directory_path() / ("pq_test_marks_" + name)) {
    fs::remove_all(dir);
    fs::create_directories(dir);
    gClock = 0.0;
    f.store.setDeviceLibrary(&playback_fixture::unitsLibrary());
    if (setup) setup(f);
    app::LinkConfig c;
    c.compileThread = false;
    c.sleepAfterMs = 0.0f;
    c.jit = false;
    c.freeze = true;
    c.blockFrames = kBlock;
    c.projectDir = dir.string();
    c.sleepDir = (dir / "renders").string();
    c.policyClock = [] { return gClock; };
    auto made = app::ProjectLink::create(c, f.snap());
    REQUIRE_MESSAGE(made.ok(), (made.ok() ? std::string() : made.error().message));
    link = std::move(made.value());
    ctx = std::make_unique<views::ViewContext>(*link);
    ctx->setDeviceLibrary(&playback_fixture::unitsLibrary());
    ctx->store().reset(f.snap());
    link->attach(*ctx);
    link->setSleepPollTimer([this](double) { armed = true; });
    ctx->renders()->listen(this);
  }
  ~Rig() {
    ctx->renders()->drop(this);
    link->detach();
    ctx.reset();
    link.reset();
    std::error_code ec;
    fs::remove_all(dir, ec);
  }
  void rendersChanged() override {
    ++told;
    const R& now = of(f.lead);
    if (log.empty() || !(log.back() == now)) log.push_back(now);
    const R::State a = now.state, b = of(f.mos).state;
    together = together || (a == R::State::Rendering && b == R::State::Waiting) || (b == R::State::Rendering && a == R::State::Waiting);
  }
  const R& of(TrackId t) const { return ctx->renders()->of(t); }
  R::State state() const { return of(f.lead).state; }
  engine::SleepPhase phase() const {
    const engine::ProjectProgram& p = *link->engine().program();
    return p.sleepInfo(p.layout().busProducer[link->trackOutBus(f.lead)]).phase;
  }
  // Audio, and the tick an open window makes.
  void run(double seconds) {
    for (uint32_t k = 0, n = static_cast<uint32_t>(seconds * kSr / kBlock) + 1; k < n; ++k) {
      float* out[2] = {l.data(), r.data()};
      engine::AudioBlock b;
      b.out = out;
      b.numOut = 2;
      b.frames = kBlock;
      b.frameTime = time;
      {
        DenormalGuard dg;
        link->engine().process(b);
      }
      time += kBlock;
      gClock += kBlock / kSr;
      if (k % 8 != 7) continue;
      (void)link->playhead();
      if (state() == R::State::Playing) {  // the promise: never while the circuit is heard
        const engine::SleepPhase p = phase();
        REQUIRE((p == engine::SleepPhase::Asleep || p == engine::SleepPhase::Hidden));
      }
    }
  }
  // The transport stands and no view shows anything: the link's own timer. Wall time.
  bool poll(R::State s, double seconds = 60.0) {
    const auto until = std::chrono::steady_clock::now() + std::chrono::duration<double>(seconds);
    while (state() != s && std::chrono::steady_clock::now() < until) {
      if (std::exchange(armed, false)) link->pollSleep();
      link->flush();
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return state() == s;
  }
  bool until(R::State s, double seconds) {
    for (double at = 0.0; at < seconds && state() != s; at += 0.05) run(0.05);
    return state() == s;
  }
  void edit() {  // of what every track plays
    REQUIRE(ctx->store().dispatch(SetTempoMap{{TempoPoint{0, 100.0}}}).ok());
  }
  size_t at(R::State s) const {
    return static_cast<size_t>(std::find_if(log.begin(), log.end(), [&](const R& x) { return x.state == s; }) - log.begin());
  }
};

}  // namespace

TEST_CASE("AF.5 link: queued, rendered, there, heard; Stop and an edit take it back at once") {
  Rig r("way");
  r.link->setLoop({0, 2 * kTicksPerWhole, true});
  r.run(0.1);
  CHECK(r.state() == R::State::None);
  r.link->holdBackgroundRenders(true);
  REQUIRE(r.link->requestSleep(r.f.lead));
  CHECK(r.poll(R::State::Waiting));
  std::this_thread::sleep_for(std::chrono::milliseconds(50));
  r.link->pollSleep();
  CHECK(r.state() == R::State::Waiting);  // held: not "being rendered"
  r.link->holdBackgroundRenders(false);
  REQUIRE_MESSAGE(r.poll(R::State::Ready), r.link->trackSleep(r.f.lead).why);  // (without one playhead() or icon)
  REQUIRE(r.at(R::State::Rendering) < r.log.size());
  CHECK(r.at(R::State::Waiting) < r.at(R::State::Rendering));
  CHECK(r.at(R::State::Rendering) < r.at(R::State::Ready));
  CHECK(r.log[r.at(R::State::Rendering)].percent == R::kUnknown);  // a loop
  CHECK(r.at(R::State::Playing) == r.log.size());
  r.link->play(0);
  REQUIRE(r.until(R::State::Playing, 40.0));
  const int told = r.told;
  r.run(2.0);
  CHECK(r.told == told);  // nothing changed: nobody was told
  SUBCASE("stop: rendered, but not heard") {
    r.link->stop();
    CHECK(r.state() == R::State::Ready);  // before any tick
    r.run(0.5);
    CHECK(r.state() == R::State::Ready);
    r.link->play(0);
    CHECK(r.until(R::State::Playing, 40.0));
  }
  SUBCASE("an edit: live, and nothing is shown") {
    r.edit();
    CHECK(r.state() == R::State::None);
    r.run(1.0);
    CHECK(r.state() == R::State::None);
  }
  SUBCASE("another loop: live, and a new render is due") {
    r.link->setLoop({0, kTicksPerWhole, true});
    CHECK(r.state() == R::State::Waiting);  // (that render is of no use any more)
    r.run(0.5);  // (the way back to live: renders are held meanwhile)
    r.link->stop();
    CHECK(r.poll(R::State::Ready));
  }
  SUBCASE("woken calmly: heard until the live side takes over") {
    r.link->requestWake(r.f.lead, false);
    CHECK(r.until(R::State::None, 40.0));  // (run() holds it against the phase on the way)
    CHECK(r.link->trackSleep(r.f.lead).state == app::ProjectLink::TrackSleepState::Live);
  }
  SUBCASE("a calm wake, then Stop: live at once") {
    r.link->requestWake(r.f.lead, false);
    CHECK(r.state() == R::State::Playing);
    r.link->stop();
    CHECK(r.state() == R::State::None);  // before any tick
    r.run(0.5);
    CHECK(r.state() == R::State::None);
    CHECK(r.link->trackSleep(r.f.lead).state == app::ProjectLink::TrackSleepState::Live);
  }
  SUBCASE("another project") {
    r.ctx->store().reset(std::make_shared<const Project>(*r.f.snap()));
    r.run(0.1);
    CHECK(r.state() == R::State::None);
  }
}

TEST_CASE("AF.5 link: a whole song's render tells how far it is; an edit cancels it") {
  Rig r("song");
  REQUIRE(r.ctx->store().dispatch(AddClip{r.f.lead, playback_fixture::clip(r.ctx->store().ids(), 40 * kTicksPerWhole, kTicksPerWhole,
                                                                          {playback_fixture::note(r.ctx->store().ids(), 0, kPpq, 0)}, "late")}).ok());
  r.link->flush();
  REQUIRE(r.link->requestSleep(r.f.lead));
  REQUIRE(r.poll(R::State::Rendering));
  CHECK(r.of(r.f.lead).percent <= 100);
  SUBCASE("to its end") {
    REQUIRE(r.poll(R::State::Ready));
    std::vector<int> seen;
    for (const R& x : r.log)
      if (x.state == R::State::Rendering) seen.push_back(x.percent);
    CHECK(seen.size() >= 3);
    CHECK(std::is_sorted(seen.begin(), seen.end()));
  }
  SUBCASE("cancelled") {
    r.edit();
    CHECK(r.state() == R::State::None);
    REQUIRE(r.link->waitForFreeze(60.0));
    r.run(0.1);
    CHECK(r.state() == R::State::None);
  }
}

TEST_CASE("AF.5 link: a render that fails says why; asked again it waits; the setting off, nothing shows") {
  Rig r("fail");
  r.link->setLoop({0, 2 * kTicksPerWhole, true});
  std::ofstream(r.dir / "renders") << "a file where the folder should be";
  REQUIRE(r.link->requestSleep(r.f.lead));
  REQUIRE(r.poll(R::State::Failed));
  CHECK_FALSE(r.of(r.f.lead).why.empty());
  CHECK(r.of(r.f.lead).why == r.link->trackSleep(r.f.lead).why);
  r.run(0.5);
  CHECK(r.state() == R::State::Failed);
  SUBCASE("again") {
    r.link->holdBackgroundRenders(true);
    (void)r.link->requestSleep(r.f.lead);
    CHECK(r.poll(R::State::Waiting));
  }
  SUBCASE("off") {
    r.link->setAutoSleep({.on = true, .trackPercent = 50.0f, .projectPercent = 95.0f});
    CHECK(r.state() == R::State::Failed);
    r.link->setAutoSleep({});
    CHECK(r.state() == R::State::None);
  }
}

TEST_CASE("AF.5 link: by themselves: while one heavy track is rendered the next one waits") {
  Rig r("policy");
  r.link->setLoop({0, 2 * kTicksPerWhole, true});
  r.link->setAutoSleep({.on = true, .trackPercent = 0.001f, .projectPercent = 95.0f});  // (any cost is over it)
  r.link->play(0);
  r.run(6.0);
  gClock += 130.0;
  for (int k = 0; k < 400 && !r.together; ++k) {
    r.run(0.05);
    REQUIRE(r.link->waitForFreeze(60.0));
  }
  CHECK(r.together);
}

TEST_CASE("AF.5 link: what waits when the song stops is rendered then, one after the other, whatever is on screen") {
  Rig r("stopped");
  r.link->setLoop({0, 2 * kTicksPerWhole, true});
  r.link->setAutoSleep({.on = true, .trackPercent = 0.001f, .projectPercent = 95.0f});
  r.link->play(0);
  r.run(6.0);
  const auto quiet = [&] { return r.state() == R::State::None && r.of(r.f.mos).state == R::State::None; };
  CHECK(quiet());
  gClock += 130.0;
  for (int k = 0; k < 400 && quiet(); ++k) r.run(0.01);
  REQUIRE_FALSE(quiet());  // the first one is asked for
  r.link->stop();
  r.run(0.5);
  const auto both = [&] { return r.state() == R::State::Ready && r.of(r.f.mos).state == R::State::Ready; };
  CHECK_FALSE(both());
  CHECK(r.armed);
  const auto asked = [&] {
    int n = 0;
    for (const TrackId t : {r.f.lead, r.f.mos, r.f.muted}) n += r.link->trackSleep(t).asked ? 1 : 0;
    return n;
  };
  const int before = asked();
  CHECK(before < 3);
  for (int k = 0; k < 50; ++k) {  // an icon only reads
    gClock += 1.0;
    r.ctx->renders()->refresh(&r);
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  CHECK(asked() == before);
  const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(60);
  while (r.armed && std::chrono::steady_clock::now() < end) {
    gClock += 1.0;
    r.armed = false;
    r.link->pollSleep();
    r.link->flush();
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  CHECK(r.state() == R::State::Ready);
  CHECK(r.of(r.f.mos).state == R::State::Ready);
  CHECK_FALSE(r.armed);  // nothing is under way: no timer
  gClock += 10.0;
  (void)r.link->playhead();
  CHECK_FALSE(r.armed);
}

TEST_CASE("AF.5 link: a heavy track that can never be flattened says why, in plain words, while the setting is on") {
  for (uint32_t k = 0; k < static_cast<uint32_t>(app::StayLive::Count); ++k) {
    CAPTURE(k);
    CHECK(app::whyNever(1u << k).empty() == ((app::kLastingReasons >> k & 1u) == 0));
  }
  Rig r("never", [](playback_fixture::Fixture& f) {  // a cable from Mos into Lead
    Wire w;
    w.from = test_blocks::appendAfter(f.store, f.mos, "atom:tanh");
    w.to = test_blocks::appendAfter(f.store, f.lead, "atom:sub");
    w.param = "b";
    test_blocks::dispatchEdit(f.store, ops::connect(*f.snap(), f.store.ids(), w));
  });
  r.link->play(0);
  r.run(5.0);
  CHECK(r.state() == R::State::None);  // the setting is off
  // (Any cost is seven times this one, from where on it is said: the song has ended, the track idles.)
  r.link->setAutoSleep({.on = true, .trackPercent = 0.0001f, .projectPercent = 95.0f});
  r.run(6.0);
  CHECK(r.state() == R::State::Never);
  CHECK(r.of(r.f.lead).why == "a cable or a sidechain from another track goes into it");
  CHECK(r.of(r.f.mos).why == "a cable or a sidechain goes from it into another track");
  r.link->setAutoSleep({.on = true, .trackPercent = 50.0f, .projectPercent = 95.0f});
  r.run(1.5);
  CHECK(r.state() == R::State::None);  // not heavy
  r.link->setAutoSleep({.on = true, .trackPercent = 0.0001f, .projectPercent = 95.0f});
  r.run(1.5);
  CHECK(r.state() == R::State::Never);
  r.link->setAutoSleep({});
  CHECK(r.state() == R::State::None);
}
