// VS.19: a solo that is only listened to (views::ViewContext::listen) through what goes on in the project meanwhile. The measure is a
// second link that gets the same project with the solos as they are heard, as edits (Heard): random edits, undo and deleted tracks,
// with a sidechain, a return in a group and a deactivated track; frozen tracks, and one that is frozen, or put to sleep by itself,
// while others are listened to; the autosave and the crash copy.
#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <memory>
#include <optional>
#include <random>
#include <string>
#include <utility>
#include <vector>

#include "../support/blocks.h"
#include "playback_fixture.h"
#include "pq/app/autosave.h"
#include "pq/app/freeze_service.h"
#include "pq/app/project_link.h"
#include "pq/core/denormal_guard.h"
#include "pq/core/rt_scope.h"
#include "pq/document/edit_devices.h"
#include "pq/document/edit_modules.h"
#include "pq/document/edit_tracks.h"
#include "pq/document/modules_eq.h"
#include "pq/views/view_context.h"

using namespace pq;
using namespace pq::doc;
namespace fs = std::filesystem;

namespace {

constexpr uint32_t kBlock = 64;
constexpr double kSr = 48000.0;
using Tracks = std::vector<TrackId>;
using State = app::ProjectLink::TrackSleepState;
double gSeconds = 0.0;  // the sleep policy's clock

std::string bytesOf(const fs::path& p) {
  std::ifstream in(p, std::ios::binary);
  return std::string(std::istreambuf_iterator<char>(in), {});
}
std::string utf8(const fs::path& p) {
  const std::u8string u = p.u8string();
  return std::string(u.begin(), u.end());
}

// Lead's EQ has a band that Mos moves; Echo goes into Grp and hears Mos, too; Muted sounds; Off is deactivated.
void song(playback_fixture::Fixture& f) {
  DocumentStore& s = f.store;
  const auto run = [&](const ops::EditResult& e) {
    REQUIRE_MESSAGE(e.ok(), (e.ok() ? std::string() : e.error().message));
    REQUIRE(s.dispatch(e->command).ok());
    return *e;
  };
  const DeviceId eq = test_blocks::addModule(s, f.lead, "eq");
  const DeviceId band = run(ops::addBand(*s.current(), s.ids(), eq, 0, 4, 300.0, -18.0)).devices.at(0);
  run(ops::setBandDynamic(*s.current(), s.ids(), band, true, -50.0));
  const DeviceId in = bandInfo(*s.current(), band)->sidechain;
  const std::vector<ops::CableSource> all = ops::cableSources(*s.current(), f.lead, in);
  const auto c = std::find_if(all.begin(), all.end(), [&](const ops::CableSource& x) { return x.track == f.mos; });
  REQUIRE(c != all.end());
  run(ops::setCableSource(*s.current(), s.ids(), &playback_fixture::unitsLibrary(), in, std::string(kMainPort), c->ends));
  REQUIRE(s.dispatch(SetTrackOutput{f.echo, Output{OutputKind::Track, f.grp}}).ok());
  REQUIRE(s.dispatch(SetSendLevel{f.mos, f.echo, -9.0f}).ok());
  REQUIRE(s.dispatch(SetTrackMute{f.muted, false}).ok());
  const TrackId off = s.ids().track();
  REQUIRE(s.dispatch(playback_fixture::midiWithInstrument(s.ids(), off, "Off")).ok());
  playback_fixture::wireSeries(s);
  REQUIRE(s.dispatch(SetTrackActive{off, false}).ok());
}

// `a` with its context, as the app has it: it listens. `b` hears the project with the solos that `a` hears, as edits.
struct Heard {
  playback_fixture::Fixture f;
  fs::path dir;
  std::unique_ptr<app::ProjectLink> a, b;
  std::unique_ptr<views::ViewContext> ctx;
  views::ViewContext::Subscription sub;
  Snapshot model;
  int64_t time = 0;
  std::vector<float> l = std::vector<float>(kBlock), r = std::vector<float>(kBlock), bl = std::vector<float>(kBlock), br = std::vector<float>(kBlock);
  std::vector<float> outA, outB;  // the left sides
  double worst = 0.0, peak = 0.0;

  explicit Heard(const std::string& name, const std::function<void(playback_fixture::Fixture&)>& prepare = {}, bool freeze = false)
      : dir(fs::temp_directory_path() / ("pq_test_listening_" + name)) {
    fs::remove_all(dir);
    fs::create_directories(dir);
    gSeconds = 0.0;
    f.store.setDeviceLibrary(&playback_fixture::unitsLibrary());
    if (prepare) prepare(f);
    for (auto* to : {&a, &b}) {
      app::LinkConfig c;
      c.compileThread = false;
      c.sleepAfterMs = 0.0f;
      c.jit = false;
      c.freeze = freeze;
      c.blockFrames = kBlock;
      c.projectDir = utf8(dir / (to == &a ? "a" : "b"));
      c.sleepDir = utf8(dir / "renders");
      c.policyClock = [] { return gSeconds; };
      auto made = app::ProjectLink::create(c, f.snap());
      REQUIRE_MESSAGE(made.ok(), (made.ok() ? std::string() : made.error().message));
      *to = std::move(made.value());
    }
    a->setEngineLoad([] { return 10.0; });
    ctx = std::make_unique<views::ViewContext>(*a);
    ctx->store().setDeviceLibrary(&playback_fixture::unitsLibrary());
    ctx->store().reset(f.snap());
    a->attach(*ctx);
    a->flush();
    model = f.snap();
    sub = ctx->subscribe([this](const StoreEvent& e) {
      if (e.kind != StoreEventKind::GestureCommit) give(e.kind, e.changes);
    });
  }
  ~Heard() {
    a->detach();
    sub = {};
    ctx.reset();
    a.reset();
    b.reset();
    std::error_code ec;
    fs::remove_all(dir, ec);
  }
  Snapshot asHeard() const {
    Batch solos{"Solo", {}};
    forEachTrack(*ctx->doc(), [&](const Track& t, const Track*) {
      if (t.kind != TrackKind::Master && t.mixer.solo != ctx->soloHeard(t)) solos.commands.push_back(SetTrackSolo{t.id, !t.mixer.solo});
    });
    if (solos.commands.empty()) return ctx->doc();
    DocumentStore s(ctx->doc());
    REQUIRE(s.dispatch(solos).ok());
    return s.current();
  }
  void give(StoreEventKind kind, ChangeSet c) {
    const Snapshot was = model;
    model = asHeard();
    forEachTrack(*model, [&](const Track& t, const Track*) {
      if (const Track* o = findTrackPtr(*was, t.id); o == nullptr || o->mixer.solo != t.mixer.solo)
        c.mark(kChangeParam), c.params.push_back(ParamRef::track(ParamKind::TrackSolo, t.id)), c.tracks.push_back(t.id);
    });
    c.normalize();
    b->onDocumentChange({kind, was, model, c});
    b->flush();
  }
  void listen(const std::optional<Tracks>& to) {
    ctx->listen(to);
    give(StoreEventKind::Dispatch, {});
  }
  bool edit(const Command& c) {
    const bool ok = ctx->store().dispatch(playback_fixture::inUnits(ctx->store(), c)).ok();
    a->flush();
    return ok;
  }
  void both(const std::function<void(app::ProjectLink&)>& fn) { fn(*a), fn(*b); }
  // How many samples differ.
  uint64_t run(double seconds, bool tick = false) {
    uint64_t differ = 0;
    for (uint32_t k = 0, n = static_cast<uint32_t>(seconds * kSr / kBlock) + 1; k < n; ++k) {
      gSeconds += kBlock / kSr;
      float* x[2] = {l.data(), r.data()};
      float* y[2] = {bl.data(), br.data()};
      {
        RtScope rt;
        DenormalGuard dg;
        a->engine().process(engine::AudioBlock{nullptr, 0, x, 2, kBlock, time});
        b->engine().process(engine::AudioBlock{nullptr, 0, y, 2, kBlock, time});
      }
      time += kBlock;
      for (uint32_t i = 0; i < kBlock; ++i) {
        differ += l[i] != bl[i] || r[i] != br[i] ? 1u : 0u;
        worst = std::max({worst, std::fabs(static_cast<double>(l[i]) - bl[i]), std::fabs(static_cast<double>(r[i]) - br[i])});
        peak = std::max({peak, std::fabs(static_cast<double>(bl[i])), std::fabs(static_cast<double>(br[i]))});
      }
      outA.insert(outA.end(), l.begin(), l.end()), outB.insert(outB.end(), bl.begin(), bl.end());
      if (tick && k % 8 == 7) {
        (void)a->playhead(), (void)b->playhead();
        for (app::ProjectLink* p : {a.get(), b.get()}) {
          bool rendering = false;
          forEachTrack(*ctx->doc(), [&](const Track& t, const Track*) { rendering |= p->trackSleep(t.id).state == State::Rendering; });
          if (rendering) REQUIRE(p->waitForFreeze(60.0));
        }
      }
    }
    return differ;
  }
  // The difference from here on for `seconds`, against what is heard (dB).
  double nullDb(double seconds, double least = 0.005) {
    worst = peak = 0.0;
    (void)run(seconds, true);
    REQUIRE(peak > least);
    return 20.0 * std::log10(std::max(worst, 1e-30) / peak);
  }
  State state(TrackId t) const { return a->trackSleep(t).state; }
  bool until(TrackId t, State s, double seconds) {
    for (double at = 0.0; at < seconds && state(t) != s; at += 0.1) (void)run(0.1, true);
    return state(t) == s;
  }
};

}  // namespace

TEST_CASE("VS.19 link: random edits, undo and deleted tracks while others are listened to: as the project with those solos, bit for bit") {
  const auto env = [](const char* n, int d) { const char* v = std::getenv(n); return v != nullptr ? std::atoi(v) : d; };
  const int rounds = env("PQ_LISTEN_ROUNDS", 2), from = env("PQ_LISTEN_SEED", 1);
  double loudest = 0.0;
  uint32_t listened = 0;
  for (int round = from; round < from + rounds; ++round) {
    CAPTURE(round);
    Heard h("random", song);
    std::mt19937 rng(static_cast<uint32_t>(round));
    const auto of = [&](size_t n) { return static_cast<size_t>(rng() % n); };
    h.both([](app::ProjectLink& x) { x.setLoop({0, kTicksPerWhole, true}), x.play(0); });
    REQUIRE(h.run(0.3) == 0);
    std::string done;
    for (int step = 0; step < 70; ++step) {
      Tracks all;
      forEachTrack(*h.ctx->doc(), [&](const Track& t, const Track*) { if (t.kind != TrackKind::Master) all.push_back(t.id); });
      const TrackId t = all[of(all.size())];
      size_t what = of(16);
      if ((what == 7 || what == 15) && t == h.f.grp) what = 4;  // (its lane: a hand overrides it, which only a link with a context knows)
      done += " " + std::to_string(what) + ":" + std::to_string(t.value);
      if (what < 4) {
        Tracks to{t};
        while (of(3) == 0) to.push_back(all[of(all.size())]);
        h.listen(to);
      } else if (what == 4) {
        h.listen(std::nullopt);
      } else if (what < 7) {
        const ops::EditResult e = h.ctx->pressSolo({&t, 1}, of(2) == 0);
        REQUIRE(e.ok());
        if (!e->empty()) REQUIRE(h.edit(e->command));
        h.give(StoreEventKind::Dispatch, {});
      } else if (what == 7) (void)h.edit(SetTrackVolume{t, -static_cast<float>(of(12))});
      else if (what == 8) (void)h.edit(SetTrackMute{t, of(2) == 0});
      else if (what == 9) (void)h.edit(SetTrackActive{t, of(4) != 0});
      else if (what == 10) (void)h.edit(SetSendLevel{t, h.f.echo, -static_cast<float>(of(20))});
      else if (what == 11 && all.size() > 3 && of(2) == 0) (void)h.edit(RemoveTrack{t});
      else if (what == 12) (void)h.edit(MoveTrack{t, of(2) == 0 ? h.f.grp : TrackId{}});
      else if (what == 13) (void)h.ctx->redo();
      else if (what == 14) (void)h.ctx->undo();
      else if (what == 15) {
        REQUIRE(h.ctx->store().beginGesture("Volume").ok());
        (void)h.edit(SetTrackVolume{t, -3.0f});
        h.listen(Tracks{all[of(all.size())]});
        (void)h.edit(SetTrackVolume{t, -5.0f});
        REQUIRE(h.ctx->store().commitGesture().ok());
      }
      h.a->flush(), h.b->flush();
      listened += h.ctx->listening() != nullptr ? 1 : 0;
      const uint64_t differ = h.run(0.1);
      REQUIRE_MESSAGE(differ == 0, differ << " samples after" << done);
    }
    loudest = std::max(loudest, h.peak);
  }
  CHECK(listened > 20);
  CHECK(loudest > 0.05);
}

TEST_CASE("VS.19 link: a track that is frozen while others are listened to holds its own sound; frozen ones are soloed and come back like the rest") {
  std::string plain;
  {
    Heard h("frozen_plain", song, true);
    REQUIRE(h.edit(SetTrackFrozen{h.f.lead, true}));
    REQUIRE(h.a->waitForFreeze(60.0));
    const auto r = h.a->frozenRender(h.f.lead);
    REQUIRE(r.has_value());
    plain = bytesOf(fs::path(std::u8string(r->path.begin(), r->path.end())));
    REQUIRE(plain.size() > 100000);
  }
  for (const bool lead : {false, true}) {  // who is listened to while Lead is rendered
    CAPTURE(lead);
    Heard h("frozen", song, true);
    h.both([](app::ProjectLink& x) { x.setLoop({0, 2 * kTicksPerWhole, true}), x.play(0); });
    CHECK(h.run(0.5) == 0);
    h.listen(Tracks{lead ? h.f.lead : h.f.mos});
    REQUIRE(h.edit(SetTrackFrozen{h.f.lead, true}));
    CHECK(h.ctx->listening() != nullptr);
    REQUIRE(h.a->waitForFreeze(60.0));
    REQUIRE(h.b->waitForFreeze(60.0));
    const auto r = h.a->frozenRender(h.f.lead);
    REQUIRE(r.has_value());
    CHECK(bytesOf(fs::path(std::u8string(r->path.begin(), r->path.end()))) == plain);
    CHECK(h.run(0.5) == 0);
    h.peak = 0.0;
    for (const std::optional<Tracks>& to : std::vector<std::optional<Tracks>>{Tracks{h.f.lead}, Tracks{h.f.grp}, std::nullopt, Tracks{h.f.echo}, Tracks{h.f.lead, h.f.mos}, std::nullopt}) {
      h.listen(to);
      CHECK(h.run(0.6) == 0);
    }
    CHECK(h.peak > 0.02);
    REQUIRE(h.edit(SetTrackFrozen{h.f.lead, false}));
    h.a->flush(), h.b->flush();
    CHECK(h.run(1.0) == 0);
  }
}

TEST_CASE("VS.19 sleep: tracks fall asleep by themselves while others are listened to: by the project's rules; heard from the render, and all is back") {
  Heard h("asleep", {}, true);
  const TrackId lead = h.f.lead, mos = h.f.mos;
  h.a->setAutoSleep({.on = true, .trackPercent = 0.001f, .projectPercent = 95.0f});
  h.both([](app::ProjectLink& x) { x.setLoop({0, 2 * kTicksPerWhole, true}), x.play(0); });
  h.listen(Tracks{mos});
  (void)h.run(6.0, true);
  gSeconds += 16.0;  // a track the project itself silences would be asked after 20 s, one that is heard after 30
  (void)h.run(4.0, true);
  CHECK_FALSE(h.a->trackSleep(lead).asked);
  gSeconds += 100.0;
  REQUIRE_MESSAGE(h.until(lead, State::Asleep, 90.0), h.a->trackSleep(lead).why);
  REQUIRE_MESSAGE(h.until(mos, State::Asleep, 90.0), h.a->trackSleep(mos).why);
  CHECK(h.ctx->listening() != nullptr);
  CHECK(h.nullDb(2.0) <= -60.0);
  h.listen(Tracks{lead});
  CHECK(h.nullDb(4.0) <= -60.0);
  h.listen(std::nullopt);
  CHECK(h.nullDb(4.0) <= -60.0);
  CHECK(h.state(lead) == State::Asleep);  // (a solo of either kind touches nobody)
  CHECK(h.state(mos) == State::Asleep);
  // An edit while others are listened to wakes it as ever.
  h.listen(Tracks{mos});
  REQUIRE(h.edit(RemoveNotes{ClipRef{lead, h.f.leadClip}, {keyOf(*findTrackPtr(*h.ctx->doc(), lead)->clips.front().clip->notes.begin())}}));
  CHECK(h.state(lead) != State::Asleep);
  (void)h.run(1.0, true);
  h.listen(std::nullopt);
  (void)h.run(4.0, true);
  CHECK(h.nullDb(4.0) <= -60.0);
}

TEST_CASE("VS.19 sleep: a track the project silences sleeps for that; listened to it is heard as when the mixer solos it") {
  Heard h("woken", [](playback_fixture::Fixture& f) {
    REQUIRE(f.store.dispatch(SetTrackSolo{f.mos, true}).ok());
    const NoteKey key = keyOf(*findTrackPtr(*f.snap(), f.lead)->clips.front().clip->notes.begin());
    REQUIRE(f.store.dispatch(SetNoteProperty{ClipRef{f.lead, f.leadClip}, {key}, NoteProperty::VelocityRange, 20.0f}).ok());  // (heard, it may not)
  }, true);
  const TrackId lead = h.f.lead;
  h.both([](app::ProjectLink& x) { x.setLoop({0, 2 * kTicksPerWhole, true}); });
  for (app::ProjectLink* x : {h.a.get(), h.b.get()}) {  // both sleep: what is compared is the waking
    REQUIRE(x->requestSleep(lead));
    for (int k = 0; k < 200 && x->trackSleep(lead).state != State::Ready; ++k) {
      REQUIRE(x->waitForFreeze(60.0));
      (void)h.run(0.01, true);
    }
    REQUIRE_MESSAGE(x->trackSleep(lead).state == State::Ready, x->trackSleep(lead).why);
  }
  h.both([](app::ProjectLink& x) { x.play(0); });
  for (int k = 0; k < 400 && (h.state(lead) != State::Asleep || h.b->trackSleep(lead).state != State::Asleep); ++k) (void)h.run(0.05, true);
  REQUIRE(h.state(lead) == State::Asleep);
  REQUIRE(h.b->trackSleep(lead).state == State::Asleep);
  (void)h.run(0.5, true);
  h.peak = 0.0;
  h.listen(Tracks{lead});
  CHECK(h.a->trackSleep(lead).why == "heard again");
  CHECK(h.b->trackSleep(lead).why == "heard again");
  CHECK(h.run(1.0, true) == 0);
  CHECK(h.peak > 0.005);
  CHECK(h.state(lead) == State::Live);
  h.listen(std::nullopt);
  CHECK(h.run(2.0, true) == 0);
}

TEST_CASE("VS.19 link: another project, the autosave and the crash copy while somebody is listened to") {
  Heard h("elsewhere", song);
  h.both([](app::ProjectLink& x) { x.setLoop({0, kTicksPerWhole, true}), x.play(0); });
  REQUIRE(h.edit(SetTrackVolume{h.f.mos, -4.0f}));
  const auto saved = [&](bool crash, const std::string& name) {
    app::Autosaver s(h.dir / name / "autosave", h.dir / name, false);
    if (crash) {
      const auto wrote = s.saveNow(*h.ctx);
      REQUIRE(wrote.ok());
      CHECK(wrote.value());
    } else {
      (void)s.tick(*h.ctx, 0.0);
      (void)s.tick(*h.ctx, 100.0);
      (void)s.tick(*h.ctx, 200.0);
      s.flush();
    }
    CHECK(s.writes() == 1);
    // Who is listened to is nothing to save.
    const std::optional<Tracks> now = h.ctx->listening() != nullptr ? std::optional(*h.ctx->listening()) : std::nullopt;
    h.listen(Tracks{h.f.echo});
    (void)s.tick(*h.ctx, 300.0);
    (void)s.tick(*h.ctx, 500.0);
    s.flush();
    CHECK(s.writes() == 1);
    h.listen(now);
    return bytesOf(h.dir / name / "autosave" / "project.pqd");
  };
  const std::string plain = saved(false, "plain");
  REQUIRE(plain.size() > 1000);
  CHECK(saved(true, "crash_plain") == plain);
  h.listen(Tracks{h.f.lead});
  CHECK(saved(false, "meanwhile") == plain);
  CHECK(saved(true, "crash_meanwhile") == plain);
  CHECK(h.run(0.5) == 0);
  // Another engine, a project in the background: he is still listened to, and what ends or changes there is heard at the return.
  for (const auto& [rate, frames] : {std::pair{44100.0, 128u}, std::pair{kSr, kBlock}}) h.both([&, hz = rate, n = frames](app::ProjectLink& x) { REQUIRE(x.setEngine(hz, n).ok()); });
  h.both([](app::ProjectLink& x) { x.setLoop({0, kTicksPerWhole, true}), x.play(0); });
  h.peak = 0.0;
  CHECK(h.run(1.0) == 0);
  CHECK(h.peak > 0.005);
  for (const std::optional<Tracks>& to : std::vector<std::optional<Tracks>>{Tracks{h.f.mos}, std::nullopt}) {
    h.both([](app::ProjectLink& x) { x.park(); });
    h.listen(to);
    h.both([](app::ProjectLink& x) { x.unpark(), x.play(0); });
    h.peak = 0.0;
    CHECK(h.run(1.0) == 0);
    CHECK(h.peak > 0.005);
  }
  h.listen(Tracks{h.f.lead});
  // Another project: the ids of this one mean nothing there.
  playback_fixture::Fixture other;
  h.ctx->store().reset(other.snap());
  h.a->flush(), h.b->flush();
  CHECK(h.ctx->listening() == nullptr);
  h.both([](app::ProjectLink& x) { x.setLoop({0, kTicksPerWhole, true}), x.play(0); });
  h.peak = 0.0;
  CHECK(h.run(1.0) == 0);
  CHECK(h.peak > 0.02);
}
