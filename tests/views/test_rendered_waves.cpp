// SX.4: rendered clip waveforms in the views' waveform cache (pq/views/waveforms.h "RENDERED waveforms"): the content
// key (every param that changes the render moves it; the envelope never does), the synchronous path (the wave is the
// render: frames and overview), the render thread (debounced, a newer key cancels the running render, the previous
// render drawn meanwhile, the swap), the memory budget (frames dropped first, a deep zoom renders again), and the thread
// stopped cleanly (renderer removed mid-render, project closed mid-render, the context destroyed mid-render). The real
// render (the app's clip player) is checked against the offline render in tests/app/test_clip_waves.cpp.

#include <doctest/doctest.h>

#include <atomic>
#include <chrono>
#include <climits>
#include <cmath>
#include <functional>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

#include "../../src/views/src/arrangement/internal.h"
#include "pq/document/edit_clips.h"
#include "pq/ui/draw_list.h"
#include "pq/views/fake_transport.h"
#include "pq/views/view_context.h"
#include "pq/views/waveforms.h"
#include "views_test_util.h"

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

using namespace pq;
using namespace pq::views;
using namespace std::chrono_literals;

namespace {

struct QueuePoster {
  std::mutex m;
  std::vector<std::function<void()>> q;
  ViewContext::UiPoster poster() {
    return [this](std::function<void()> f) {
      std::lock_guard<std::mutex> l(m);
      q.push_back(std::move(f));
    };
  }
  int pump() {
    std::vector<std::function<void()>> run;
    {
      std::lock_guard<std::mutex> l(m);
      run.swap(q);
    }
    for (auto& f : run) f();
    return static_cast<int>(run.size());
  }
};

// The audio fixture (tests/views/fixtures/audio) with Drums' clips switched to Beats.
struct Rig {
  FakeTransport transport;
  std::unique_ptr<ViewContext> ctx = std::make_unique<ViewContext>(transport);
  std::vector<doc::ClipRef> drums;
  Rig() {
    REQUIRE(ctx->openProject(test::fixtureDir("audio")).ok());
    doc::forEachTrack(*ctx->doc(), [&](const doc::Track& t, const doc::Track*) {
      if (t.name == "Drums")
        for (const doc::ClipSlot& c : t.clips) drums.push_back({t.id, c.id});
    });
    REQUIRE(drums.size() == 3);
    apply(doc::ops::setAudioClipWarp(*ctx->doc(), drums, doc::AudioWarp::Beats, 120.0));
  }
  void apply(const doc::ops::EditResult& e) {
    REQUIRE_MESSAGE(e.ok(), (e.ok() ? std::string() : e.error().message));
    REQUIRE(ctx->store().dispatch(e->command).ok());
  }
  const doc::AudioClip& clip(size_t i) const {
    const doc::Track* t = doc::findTrackPtr(*ctx->doc(), drums[i].track);
    return *t->clips[static_cast<size_t>(doc::findClipIndex(*t, drums[i].clip))].audio;
  }
  uint64_t key(size_t i) const { return clipRenderKey(*ctx->doc(), drums[i].track, clip(i)); }
  RenderedLookup look(size_t i) { return ctx->waveforms().rendered(ctx->doc(), drums[i], clip(i), key(i)); }
  // What a paint below the finest overview level does (audio_paint.cpp paintClipWaveform): the frames, null while none.
  const media::SampleWindow* deep(size_t i) {
    const RenderedLookup l = look(i);
    return l.wave != nullptr ? ctx->waveforms().renderedFrames(ctx->doc(), drums[i], clip(i), *l.wave) : nullptr;
  }
  void transpose(size_t i, double cents) {
    apply(doc::ops::setAudioClipTranspose(*ctx->doc(), std::span<const doc::ClipRef>(&drums[i], 1), doc::AudioTranspose::inCents(cents)));
  }
};

// A stand-in render: the clip body's frames at the config rate, a sine whose frequency follows the key bits it is given
// (so two keys give two different waves); `gate` false blocks it (polling the cancel flag) until opened.
struct FakeRender {
  std::atomic<int> calls{0};
  std::atomic<int> cancelledSeen{0};
  std::atomic<bool> gate{true};
  std::atomic<int64_t> frames{0};
  ClipWaveFn fn() {
    return [this](const doc::Project& p, const ClipWaveRequest& q) -> Result<std::vector<std::vector<float>>> {
      ++calls;
      while (!gate.load()) {
        if (q.cancel != nullptr && q.cancel->load()) {
          ++cancelledSeen;
          return Error{ErrorCode::Unknown, "cancelled", {}};
        }
        std::this_thread::sleep_for(1ms);
      }
      const doc::Track* t = doc::findTrackPtr(p, q.clip.track);
      const doc::AudioClip& c = *t->clips[static_cast<size_t>(doc::findClipIndex(*t, q.clip.clip))].audio;
      const TempoMap& tm = p.timeline->tempoMap;
      const int64_t n = frames.load() > 0 ? frames.load()
                                          : tm.ticksToSamples(c.start + c.length, q.config.sampleRate) -
                                                tm.ticksToSamples(c.start, q.config.sampleRate);
      const double f = 50.0 + std::abs(c.transpose.cents) / 10.0;
      std::vector<std::vector<float>> out(2, std::vector<float>(static_cast<size_t>(n)));
      for (int64_t i = 0; i < n; ++i) {
        out[0][static_cast<size_t>(i)] = static_cast<float>(0.5 * std::sin(i * f * 6.283185307179586 / q.config.sampleRate));
        out[1][static_cast<size_t>(i)] = -out[0][static_cast<size_t>(i)];
      }
      return out;
    };
  }
};

template <class P>
bool waitFor(P pred, std::chrono::milliseconds limit = 5000ms) {
  const auto end = std::chrono::steady_clock::now() + limit;
  while (!pred()) {
    if (std::chrono::steady_clock::now() > end) return false;
    std::this_thread::sleep_for(1ms);
  }
  return true;
}

}  // namespace

TEST_CASE("rendered waves (SX.4): the content key moves with every param that changes the render, never with the envelope") {
  Rig r;
  const doc::Project& p = *r.ctx->doc();
  const doc::AudioClip& base = r.clip(0);
  const uint64_t k0 = r.key(0);
  CHECK(k0 != 0);
  auto key = [&](const doc::AudioClip& c) { return clipRenderKey(p, r.drums[0].track, c); };
  // Off and Re-Pitch draw their source.
  doc::AudioClip off = base;
  off.warp = doc::AudioWarp::Off;
  CHECK(key(off) == 0);
  off.warp = doc::AudioWarp::RePitch;
  CHECK(key(off) == 0);
  std::vector<std::pair<const char*, std::function<void(doc::AudioClip&)>>> moves = {
      {"Tones", [](doc::AudioClip& c) { c.warp = doc::AudioWarp::Tones; }},
      {"Texture", [](doc::AudioClip& c) { c.warp = doc::AudioWarp::Texture; }},
      {"Complex", [](doc::AudioClip& c) { c.warp = doc::AudioWarp::Complex; }},
      {"ComplexPro", [](doc::AudioClip& c) { c.warp = doc::AudioWarp::ComplexPro; }},
      {"transpose", [](doc::AudioClip& c) { c.transpose = doc::AudioTranspose::inCents(700.0); }},
      {"detune", [](doc::AudioClip& c) { c.detuneCents = 12.0f; }},
      {"reverse", [](doc::AudioClip& c) { c.reverse = true; }},
      {"start", [](doc::AudioClip& c) { c.start += kPpq; }},
      {"length", [](doc::AudioClip& c) { c.length -= kPpq; }},
      {"contentStart", [](doc::AudioClip& c) { c.contentStart += kPpq / 4; }},
      {"loop", [](doc::AudioClip& c) { c.loop.enabled = true; }},
      {"sourceBpm", [](doc::AudioClip& c) { c.sourceBpm = 100.0; }},
      {"marker", [](doc::AudioClip& c) { c.markers.push_back({1000.0, kPpq}); }},
      {"granulation", [](doc::AudioClip& c) { c.warpParams.beatsGranulation = 0; }},
      {"beatsLoop", [](doc::AudioClip& c) { c.warpParams.beatsLoop = doc::BeatsLoop::Off; }},
      {"beatsEnvelope", [](doc::AudioClip& c) { c.warpParams.beatsEnvelope = 40.0f; }},
      {"grain", [](doc::AudioClip& c) { c.warpParams.grainSizeMs = 80.0f; }},
      {"flux", [](doc::AudioClip& c) { c.warpParams.flux = 50.0f; }},
      {"formants", [](doc::AudioClip& c) { c.warpParams.formants = 20.0f; }},
      {"envelope order", [](doc::AudioClip& c) { c.warpParams.envelope = 64.0f; }},
      {"id (Texture's seed)", [](doc::AudioClip& c) { c.id = doc::ClipId{c.id.value + 1000}; }},
  };
  std::vector<uint64_t> seen = {k0};
  for (auto& [name, f] : moves) {
    doc::AudioClip c = base;
    f(c);
    const uint64_t k = key(c);
    CAPTURE(name);
    CHECK(k != 0);
    CHECK(std::find(seen.begin(), seen.end(), k) == seen.end());
    seen.push_back(k);
  }
  std::vector<std::pair<const char*, std::function<void(doc::AudioClip&)>>> stays = {
      {"gain", [](doc::AudioClip& c) { c.gainDb = -12.0f; }},
      {"fade in", [](doc::AudioClip& c) { c.fadeIn = {kPpq, -1.0f}; }},
      {"fade out", [](doc::AudioClip& c) { c.fadeOut = {kPpq, 1.0f}; }},
      {"crossfade", [](doc::AudioClip& c) { c.crossfadeIn = kPpq / 2; }},
      {"name", [](doc::AudioClip& c) { c.name = "other"; }},
      {"active", [](doc::AudioClip& c) { c.active = false; }},
      {"noEdgeFade", [](doc::AudioClip& c) { c.noEdgeFade = true; }},
  };
  for (auto& [name, f] : stays) {
    doc::AudioClip c = base;
    f(c);
    CAPTURE(name);
    CHECK(key(c) == k0);
  }
  // The tempo over the clip moves it.
  doc::Project p2 = p;
  auto tl = std::make_shared<doc::Timeline>(*p.timeline);
  tl->tempo = {TempoPoint{0, 140.0}};
  auto tm = TempoMap::create(tl->tempo);
  REQUIRE(tm.ok());
  tl->tempoMap = std::move(*tm);
  p2.timeline = tl;
  CHECK(clipRenderKey(p2, r.drums[0].track, base) != k0);
  // The render config and the sample's path are part of the cache's key: a rate change renders again.
  FakeRender fr;
  ClipWaveConfig cfg;
  r.ctx->waveforms().setClipRenderer(fr.fn(), [&] { return cfg; });
  REQUIRE(r.look(0).wave != nullptr);
  CHECK(fr.calls == 1);
  REQUIRE(r.look(0).wave != nullptr);
  CHECK(fr.calls == 1);  // cached
  cfg.sampleRate = 44100.0;
  const RenderedLookup at44 = r.look(0);
  REQUIRE(at44.wave != nullptr);
  CHECK(fr.calls == 2);
  CHECK(at44.wave->rate == 44100.0);
}

TEST_CASE("rendered waves (SX.4): without a poster the render runs at once; the wave holds its frames and their overview") {
  Rig r;
  FakeRender fr;
  r.ctx->waveforms().setClipRenderer(fr.fn());
  const RenderedLookup l = r.look(0);
  REQUIRE(l.wave != nullptr);
  CHECK_FALSE(l.rendering);
  CHECK_FALSE(l.stale);
  const RenderedWave& w = *l.wave;
  REQUIRE(w.overview);
  REQUIRE(w.frames);
  const TempoMap& tm = r.ctx->doc()->timeline->tempoMap;
  const int64_t n = tm.ticksToSamples(r.clip(0).start + r.clip(0).length, 48000.0) - tm.ticksToSamples(r.clip(0).start, 48000.0);
  CHECK(w.frames->frames == n);
  CHECK(w.overview->frames() == static_cast<uint64_t>(n));
  CHECK(w.overview->complete());
  CHECK(w.overview->channels() == 2);
  // Level 0 bucket 3 == the quantised min / max of its frames.
  const float* ch1 = w.frames->channel(1);
  float lo = 1, hi = -1;
  for (uint32_t i = 3 * media::kOverviewBucketFrames; i < 4 * media::kOverviewBucketFrames; ++i) {
    lo = std::min(lo, ch1[i]);
    hi = std::max(hi, ch1[i]);
  }
  CHECK(w.overview->minMax(0, 1)[6] == media::quantiseMin(lo));
  CHECK(w.overview->minMax(0, 1)[7] == media::quantiseMax(hi));
  // A renderer that fails: no wave (the mapped source is drawn), not retried on the same snapshot.
  r.ctx->waveforms().setClipRenderer([](const doc::Project&, const ClipWaveRequest&) -> Result<std::vector<std::vector<float>>> {
    return Error{ErrorCode::NotFound, "no", {}};
  });
  CHECK(r.look(1).wave == nullptr);
  CHECK_FALSE(r.look(1).rendering);
  CHECK(r.ctx->waveforms().rendersStarted() == 1);
}

TEST_CASE("rendered waves (SX.4): the thread debounces, a newer key cancels the running render, the old render stands in, then swaps") {
  Rig r;
  QueuePoster qp;
  r.ctx->setUiPoster(qp.poster());
  FakeRender fr;
  fr.gate = false;
  Waveforms& wf = r.ctx->waveforms();
  wf.setClipRenderer(fr.fn());
  const auto t0 = std::chrono::steady_clock::now();
  RenderedLookup l = r.look(0);
  CHECK(l.rendering);
  CHECK(l.wave == nullptr);
  if (std::chrono::steady_clock::now() - t0 < Waveforms::kRenderDebounce / 2) CHECK(wf.rendersStarted() == 0);  // the debounce (unless stalled)
  REQUIRE(waitFor([&] { return wf.rendersStarted() == 1; }));
  CHECK(std::chrono::steady_clock::now() - t0 >= Waveforms::kRenderDebounce);
  // An edit mid-render: the running render is cancelled, the new key queued.
  doc::AudioTranspose tr = doc::AudioTranspose::inCents(700.0);
  r.apply(doc::ops::setAudioClipTranspose(*r.ctx->doc(), std::span<const doc::ClipRef>(&r.drums[0], 1), tr));
  l = r.look(0);
  CHECK(l.rendering);
  REQUIRE(waitFor([&] { return fr.cancelledSeen == 1; }));
  REQUIRE(waitFor([&] { return wf.rendersStarted() == 2; }));
  fr.gate = true;
  REQUIRE(wf.waitRendersIdle());
  CHECK(qp.pump() >= 1);
  CHECK(wf.rendersDone() == 1);  // the cancelled one was never stored
  l = r.look(0);
  REQUIRE(l.wave != nullptr);
  CHECK_FALSE(l.stale);
  CHECK_FALSE(l.rendering);
  const RenderedWave* first = l.wave;
  CHECK(wf.lastSwapSeconds() < 0.05);
  // Another edit: the previous render is drawn (stale) until the new one arrives; then it swaps.
  tr.cents = 1200.0;
  r.apply(doc::ops::setAudioClipTranspose(*r.ctx->doc(), std::span<const doc::ClipRef>(&r.drums[0], 1), tr));
  l = r.look(0);
  CHECK(l.rendering);
  CHECK(l.stale);
  CHECK(l.wave == first);
  REQUIRE(wf.waitRendersIdle());
  REQUIRE(waitFor([&] { return wf.rendersStarted() == 3; }));
  REQUIRE(wf.waitRendersIdle());
  qp.pump();
  l = r.look(0);
  REQUIRE(l.wave != nullptr);
  CHECK_FALSE(l.stale);
  CHECK(l.wave != first);
  // Undo: the earlier render is still cached (no render).
  REQUIRE(r.ctx->store().undo());
  l = r.look(0);
  CHECK(l.wave == first);
  CHECK_FALSE(l.rendering);
  CHECK(fr.calls == 3);
  // Nothing renders while idle.
  std::this_thread::sleep_for(250ms);
  CHECK(fr.calls == 3);
  r.ctx->setUiPoster({});
}

// BR25.D: the older render stood in for any edit within the same bounds: content slid under them jumped back until its render came.
TEST_CASE("rendered waves (BR25.D): the older render does not stand in for a clip whose start marker moved") {
  Rig r;
  QueuePoster qp;
  r.ctx->setUiPoster(qp.poster());
  FakeRender fr;
  Waveforms& wf = r.ctx->waveforms();
  wf.setClipRenderer(fr.fn());
  (void)r.look(0);
  REQUIRE(waitFor([&] { return wf.rendersStarted() == 1; }));
  REQUIRE(wf.waitRendersIdle());
  qp.pump();
  REQUIRE(r.look(0).wave != nullptr);
  doc::AudioClip c = r.clip(0);
  c.contentStart += kPpq;
  REQUIRE(r.ctx->store().dispatch(doc::SetAudioClip{r.drums[0], std::make_shared<const doc::AudioClip>(std::move(c))}).ok());
  const RenderedLookup l = r.look(0);
  CHECK(l.rendering);
  CHECK(l.wave == nullptr);  // the source, mapped, is drawn meanwhile
  CHECK_FALSE(l.stale);
  REQUIRE(waitFor([&] { return wf.rendersStarted() == 2; }));
  REQUIRE(wf.waitRendersIdle());
  qp.pump();
  CHECK(r.look(0).wave != nullptr);
}

// ZW.8: the sample view draws the older render too, stretched by the clip it was made of; two views of one clip ask for one render.
TEST_CASE("rendered waves (ZW.8): the older render is given with the clip it was made of, whatever its bounds, and is there without asking for a new one") {
  Rig r;
  QueuePoster qp;
  r.ctx->setUiPoster(qp.poster());
  FakeRender fr;
  Waveforms& wf = r.ctx->waveforms();
  wf.setClipRenderer(fr.fn());
  CHECK(wf.lastRender(r.drums[0].clip) == nullptr);
  CHECK(wf.rendersStarted() == 0);
  CHECK(r.look(0).last == nullptr);
  REQUIRE(wf.waitRendersIdle());
  qp.pump();
  const RenderedWave* first = r.look(0).wave;
  REQUIRE(first != nullptr);
  CHECK(r.look(0).last == nullptr);  // (it is this clip's own)
  CHECK(wf.lastRender(r.drums[0].clip) == first);
  REQUIRE(first->clip != nullptr);
  CHECK(*first->clip == r.clip(0));
  const doc::AudioClip was = r.clip(0);
  doc::AudioClip c = was;
  c.length -= kPpq;
  REQUIRE(r.ctx->store().dispatch(doc::SetAudioClip{r.drums[0], std::make_shared<const doc::AudioClip>(std::move(c))}).ok());
  const int calls = fr.calls;
  CHECK(wf.lastRender(r.drums[0].clip) == first);
  std::this_thread::sleep_for(3 * Waveforms::kRenderDebounce);
  CHECK(fr.calls == calls);  // looked at, not asked for
  const RenderedLookup l = r.look(0);
  CHECK(l.rendering);
  CHECK(l.wave == nullptr);
  CHECK(l.last == first);
  CHECK(*l.last->clip == was);
  REQUIRE(wf.waitRendersIdle());
  qp.pump();
  REQUIRE(r.look(0).wave != nullptr);
  CHECK(*r.look(0).wave->clip == r.clip(0));
  CHECK(fr.calls == calls + 1);
  r.ctx->setUiPoster({});
}

TEST_CASE("rendered waves (SX.4): the memory budget drops the least recently drawn frames first; a deep zoom renders again") {
  Rig r;
  FakeRender fr;
  Waveforms& wf = r.ctx->waveforms();
  wf.setClipRenderer(fr.fn());
  fr.frames = 100000;  // 2 ch x 4 B: 800 kB of frames per render
  wf.setRenderBudget(2u << 20);
  for (size_t i = 0; i < 3; ++i) REQUIRE(r.look(i).wave != nullptr);
  CHECK(wf.renderBytes() <= wf.renderBudget());
  const RenderedLookup l0 = r.look(0);  // the least recently drawn before this lookup
  REQUIRE(l0.wave != nullptr);
  CHECK_FALSE(l0.wave->frames);  // its frames went
  REQUIRE(l0.wave->overview);    // its overview stayed
  CHECK(r.look(2).wave->frames);
  // A deep zoom on it renders it again with its frames (here at once: no poster).
  const int calls = fr.calls;
  const media::SampleWindow* w = wf.renderedFrames(r.ctx->doc(), r.drums[0], r.clip(0), *l0.wave);
  REQUIRE(w != nullptr);
  CHECK(w->frames == 100000);
  CHECK(fr.calls == calls + 1);
  CHECK(wf.renderBytes() <= wf.renderBudget());
  // A render longer than half the budget keeps only its overview (never re-rendered for frames).
  fr.frames = 400000;
  const doc::AudioTranspose tr = doc::AudioTranspose::inCents(100.0);
  r.apply(doc::ops::setAudioClipTranspose(*r.ctx->doc(), std::span<const doc::ClipRef>(&r.drums[1], 1), tr));
  const RenderedLookup big = r.look(1);
  REQUIRE(big.wave != nullptr);
  CHECK_FALSE(big.wave->frames);
  const int before = fr.calls;
  CHECK(wf.renderedFrames(r.ctx->doc(), r.drums[1], r.clip(1), *big.wave) == nullptr);
  CHECK(fr.calls == before);
}

// Every version of a clip kept its frames (384 kB per second of clip and edit), up to the budget.
TEST_CASE("rendered waves: only a clip's newest version keeps its frames; an undone one renders them again once, when a deep zoom asks") {
  Rig r;
  FakeRender fr;
  Waveforms& wf = r.ctx->waveforms();
  wf.setClipRenderer(fr.fn());
  fr.frames = 100000;
  constexpr uint64_t kFrames = 100000 * 2 * sizeof(float);
  REQUIRE(r.look(1).wave != nullptr);  // (another clip's stay)
  uint64_t overviews = r.look(1).wave->overview->bytes();
  for (int i = 1; i <= 6; ++i) {
    r.transpose(0, 100.0 * i);
    const RenderedLookup l = r.look(0);
    REQUIRE(l.wave != nullptr);
    overviews += l.wave->overview->bytes();
    CHECK(r.deep(0) != nullptr);
    CHECK(fr.calls == 1 + i);  // no render more for the frames
    CHECK(wf.renderBytes() == overviews + 2 * kFrames);
  }
  CHECK(r.deep(1) != nullptr);
  REQUIRE(r.ctx->store().undo());
  REQUIRE(r.look(0).wave != nullptr);  // its overview, at once
  CHECK(fr.calls == 7);
  for (int i = 0; i < 10; ++i) CHECK(r.deep(0) != nullptr);
  CHECK(fr.calls == 8);
  CHECK(wf.renderBytes() == overviews + 2 * kFrames);
}

TEST_CASE("rendered waves: a deep zoom on an older version without frames, drawn meanwhile, does not cancel the newer render") {
  Rig r;
  QueuePoster qp;
  r.ctx->setUiPoster(qp.poster());
  FakeRender fr;
  Waveforms& wf = r.ctx->waveforms();
  wf.setClipRenderer(fr.fn());
  auto settle = [&](uint64_t started) {
    REQUIRE(waitFor([&] { return wf.rendersStarted() >= started; }));
    REQUIRE(wf.waitRendersIdle());
    qp.pump();
  };
  (void)r.look(0);
  settle(1);
  r.transpose(0, 300.0);
  (void)r.look(0);
  settle(2);
  REQUIRE(r.ctx->store().undo());  // back on the first version, whose frames went
  REQUIRE(r.look(0).wave != nullptr);
  CHECK_FALSE(r.look(0).wave->frames);
  // Another edit; the first version is drawn, zoomed in, while the new one renders.
  fr.gate = false;
  r.transpose(0, 500.0);
  CHECK(r.look(0).stale);
  REQUIRE(waitFor([&] { return wf.rendersStarted() == 3; }));
  for (int i = 0; i < 20; ++i) CHECK(r.deep(0) == nullptr);
  std::this_thread::sleep_for(3 * Waveforms::kRenderDebounce);
  CHECK(fr.cancelledSeen == 0);
  CHECK(wf.rendersStarted() == 3);
  fr.gate = true;
  settle(3);
  CHECK_FALSE(r.look(0).stale);
  CHECK(r.deep(0) != nullptr);
  CHECK(wf.rendersStarted() == 3);
  r.ctx->setUiPoster({});
}

TEST_CASE("rendered waves (SX.4): the thread stops cleanly: renderer removed, project closed, context destroyed mid-render") {
  for (int mode = 0; mode < 3; ++mode) {
    CAPTURE(mode);
    Rig r;
    QueuePoster qp;
    r.ctx->setUiPoster(qp.poster());
    FakeRender fr;
    fr.gate = false;
    r.ctx->waveforms().setClipRenderer(fr.fn());
    (void)r.look(0);
    REQUIRE(waitFor([&] { return r.ctx->waveforms().rendersStarted() == 1; }));
    const auto t0 = std::chrono::steady_clock::now();
    if (mode == 0) {
      r.ctx->waveforms().setClipRenderer({});
      CHECK(fr.cancelledSeen == 1);
      CHECK_FALSE(r.ctx->waveforms().hasClipRenderer());
    } else if (mode == 1) {
      r.ctx->newProject();  // Waveforms::clear: the render cancelled, its result dropped
      REQUIRE(waitFor([&] { return fr.cancelledSeen == 1; }));
      REQUIRE(r.ctx->waveforms().waitRendersIdle());
      qp.pump();
      CHECK(r.ctx->waveforms().rendersDone() == 0);
      CHECK(r.ctx->waveforms().renderBytes() == 0);
    } else {
      r.ctx.reset();  // joins
      CHECK(fr.cancelledSeen == 1);
    }
    CHECK(std::chrono::steady_clock::now() - t0 < 2s);
    qp.pump();  // a late post finds no owner
  }
}

namespace {

// BR.V: a stand-in progressive render: FakeRender's frames at an amplitude that follows the transpose (0.1 untransposed,
// else 0.8), handed over as four equal parts in the order 2, 0, 3, 1 — one each time `allow` goes up — and returned
// whole once `allow` passes 4. A cancel ends it at once.
struct PartRender {
  std::atomic<int> calls{0}, allow{0}, sent{0}, cancelledSeen{0};
  std::atomic<int64_t> focusFrom{-1}, focusTo{-1}, focusPoint{-2}, frames{0};
  static float amp(const doc::AudioClip& c) { return c.transpose.cents == 0.0 ? 0.1f : 0.8f; }
  ClipWaveFn fn() {
    return [this](const doc::Project& p, const ClipWaveRequest& q) -> Result<std::vector<std::vector<float>>> {
      ++calls;
      focusFrom = q.focusFrom;
      focusTo = q.focusTo;
      focusPoint = q.focusPoint;
      const doc::Track* t = doc::findTrackPtr(p, q.clip.track);
      const doc::AudioClip& c = *t->clips[static_cast<size_t>(doc::findClipIndex(*t, q.clip.clip))].audio;
      const TempoMap& tm = p.timeline->tempoMap;
      const int64_t n = tm.ticksToSamples(c.start + c.length, q.config.sampleRate) - tm.ticksToSamples(c.start, q.config.sampleRate);
      frames = n;
      std::vector<std::vector<float>> out(2, std::vector<float>(static_cast<size_t>(n)));
      for (int64_t i = 0; i < n; ++i) {
        out[0][static_cast<size_t>(i)] = amp(c) * static_cast<float>(std::sin(static_cast<double>(i) * 0.37));
        out[1][static_cast<size_t>(i)] = -out[0][static_cast<size_t>(i)];
      }
      auto waitAllow = [&](int k) {
        while (allow.load() <= k) {
          if (q.cancel != nullptr && q.cancel->load()) return false;
          std::this_thread::sleep_for(1ms);
        }
        return true;
      };
      const int order[4] = {2, 0, 3, 1};
      for (int i = 0; i < 4; ++i) {
        if (!waitAllow(i)) {
          ++cancelledSeen;
          return Error{ErrorCode::Unknown, "cancelled", {}};
        }
        const int64_t a = n * order[i] / 4, b = n * (order[i] + 1) / 4;
        const float* planar[2] = {out[0].data() + a, out[1].data() + a};
        if (q.progress) q.progress(ClipWaveRequest::Part{n, 2, a, b - a, planar});
        ++sent;
      }
      if (!waitAllow(4)) {
        ++cancelledSeen;
        return Error{ErrorCode::Unknown, "cancelled", {}};
      }
      return out;
    };
  }
};

using Ranges = std::vector<std::pair<int64_t, int64_t>>;

}  // namespace

// BR.V: a render's finished parts are drawn as they come (in view first), over what the clip showed before.
TEST_CASE("rendered waves (BR.V): parts of a running render arrive in the order rendered, over the older render; a cancelled run's part never lands on the newer edit") {
  Rig r;
  QueuePoster qp;
  r.ctx->setUiPoster(qp.poster());
  PartRender pr;
  Waveforms& wf = r.ctx->waveforms();
  wf.setClipRenderer(pr.fn());
  // The asking view's focus reaches the render as frames of its result.
  const doc::AudioClip c0 = r.clip(0);
  RenderFocus focus;
  focus.from = c0.start + c0.length / 2;
  focus.to = c0.start + 2 * c0.length;  // (past the clip's end: clamped to it)
  focus.point = c0.start + 3 * c0.length / 4;
  focus.hasPoint = true;
  RenderedLookup l = wf.rendered(r.ctx->doc(), r.drums[0], r.clip(0), r.key(0), &focus);
  CHECK(l.rendering);
  CHECK(l.wave == nullptr);
  CHECK(l.partial == nullptr);
  REQUIRE(waitFor([&] { return pr.calls == 1; }));
  const int64_t n = pr.frames;
  REQUIRE(n > 8 * 4 * media::kOverviewBucketFrames);
  const TempoMap& tm = r.ctx->doc()->timeline->tempoMap;
  const int64_t s0 = tm.ticksToSamples(c0.start, 48000.0);
  CHECK(pr.focusFrom == tm.ticksToSamples(focus.from, 48000.0) - s0);
  CHECK(pr.focusTo == n);
  CHECK(pr.focusPoint == tm.ticksToSamples(focus.point, 48000.0) - s0);
  // The first part (the third quarter): the lookup has it, and nothing else yet.
  pr.allow = 1;
  REQUIRE(waitFor([&] { return pr.sent == 1; }));
  CHECK(qp.pump() >= 1);
  l = r.look(0);
  CHECK(l.rendering);
  CHECK(l.wave == nullptr);  // (no older render: the mapped source under it)
  REQUIRE(l.partial != nullptr);
  CHECK(l.partial->done == Ranges{{n * 2 / 4, n * 3 / 4}});
  CHECK(l.partial->wave.frames == nullptr);
  REQUIRE(l.partial->wave.overview);
  const media::WaveformOverview& o1 = *l.partial->wave.overview;
  CHECK(o1.frames() == static_cast<uint64_t>(n));
  CHECK(o1.channels() == 2);
  {  // a level-0 bucket inside the part holds its frames' min / max; one outside it is still silence
    const uint64_t in = static_cast<uint64_t>(n * 2 / 4) / media::kOverviewBucketFrames + 2;
    float lo = 1, hi = -1;
    for (uint64_t i = in * media::kOverviewBucketFrames; i < (in + 1) * media::kOverviewBucketFrames; ++i) {
      const float v = 0.1f * static_cast<float>(std::sin(static_cast<double>(i) * 0.37));
      lo = std::min(lo, v);
      hi = std::max(hi, v);
    }
    CHECK(o1.minMax(0, 0)[2 * in] == media::quantiseMin(lo));
    CHECK(o1.minMax(0, 0)[2 * in + 1] == media::quantiseMax(hi));
    CHECK(o1.minMax(0, 1)[2 * in] == media::quantiseMin(-hi));
    CHECK(o1.minMax(0, 0)[2] == 0);
    CHECK(o1.minMax(0, 0)[3] == 0);
    // The coarsest level spans the part.
    const size_t top = o1.levelCount() - 1;
    CHECK(o1.minMax(top, 0)[0] <= media::quantiseMin(-0.099f));
    CHECK(o1.minMax(top, 0)[1] >= media::quantiseMax(0.099f));
  }
  CHECK(wf.renderParts() == 1);
  CHECK(wf.rendersDone() == 0);
  const uint64_t serial1 = l.partial->serial;
  // The next two: sorted, and neighbours merged.
  pr.allow = 2;
  REQUIRE(waitFor([&] { return pr.sent == 2; }));
  qp.pump();
  l = r.look(0);
  REQUIRE(l.partial != nullptr);
  CHECK(l.partial->done == Ranges{{0, n / 4}, {n * 2 / 4, n * 3 / 4}});
  CHECK(l.partial->serial > serial1);
  pr.allow = 3;
  REQUIRE(waitFor([&] { return pr.sent == 3; }));
  qp.pump();
  l = r.look(0);
  REQUIRE(l.partial != nullptr);
  CHECK(l.partial->done == Ranges{{0, n / 4}, {n * 2 / 4, n}});
  // The whole render: the wave, no parts left.
  pr.allow = 5;
  REQUIRE(wf.waitRendersIdle());
  qp.pump();
  l = r.look(0);
  REQUIRE(l.wave != nullptr);
  CHECK_FALSE(l.stale);
  CHECK_FALSE(l.rendering);
  CHECK(l.partial == nullptr);
  CHECK(wf.rendersDone() == 1);
  const RenderedWave* first = l.wave;

  // An edit: the older render stands in, the new one's parts come over it.
  pr.allow = 0;
  pr.sent = 0;
  doc::AudioTranspose tr = doc::AudioTranspose::inCents(700.0);
  r.apply(doc::ops::setAudioClipTranspose(*r.ctx->doc(), std::span<const doc::ClipRef>(&r.drums[0], 1), tr));
  l = r.look(0);
  CHECK(l.rendering);
  CHECK(l.stale);
  CHECK(l.wave == first);
  CHECK(l.partial == nullptr);
  REQUIRE(waitFor([&] { return pr.calls == 2; }));
  pr.allow = 1;
  REQUIRE(waitFor([&] { return pr.sent == 1; }));
  // Its first part is posted but not drained yet when the next edit comes: the run is cancelled, and the part — a
  // picture of the edit before — is dropped when it is drained, never shown for the newer key.
  const uint64_t partsBefore = wf.renderParts();
  tr.cents = 1200.0;
  r.apply(doc::ops::setAudioClipTranspose(*r.ctx->doc(), std::span<const doc::ClipRef>(&r.drums[0], 1), tr));
  pr.allow = 0;
  pr.sent = 0;
  l = r.look(0);
  CHECK(l.rendering);
  CHECK(l.partial == nullptr);
  CHECK(qp.pump() >= 1);
  CHECK(wf.renderParts() == partsBefore);
  l = r.look(0);
  CHECK(l.partial == nullptr);
  CHECK(l.wave == first);
  CHECK(l.stale);
  REQUIRE(waitFor([&] { return pr.cancelledSeen == 1; }));
  // The newer run's own part does land.
  REQUIRE(waitFor([&] { return pr.calls == 3; }));
  pr.allow = 1;
  REQUIRE(waitFor([&] { return pr.sent == 1; }));
  qp.pump();
  l = r.look(0);
  REQUIRE(l.partial != nullptr);
  CHECK(l.partial->done == Ranges{{n * 2 / 4, n * 3 / 4}});
  CHECK(l.partial->wave.overview->minMax(l.partial->wave.overview->levelCount() - 1, 0)[1] > media::quantiseMax(0.7f));  // the 1200-cent render's level
  CHECK(l.wave == first);
  CHECK(wf.renderParts() == partsBefore + 1);
  // Undo to the 700-cent key while 1200 runs: asked again (its cancelled run left nothing behind), no part of 1200 shown.
  REQUIRE(r.ctx->store().undo());
  l = r.look(0);
  CHECK(l.rendering);
  CHECK(l.partial == nullptr);
  pr.allow = 5;
  REQUIRE(waitFor([&] { return pr.calls == 4; }));
  REQUIRE(wf.waitRendersIdle());
  qp.pump();
  l = r.look(0);
  REQUIRE(l.wave != nullptr);
  CHECK_FALSE(l.stale);
  CHECK(l.partial == nullptr);
  CHECK(l.wave != first);
  CHECK(wf.rendersDone() == 2);  // the first and this one; the two cancelled runs stored nothing
  r.ctx->setUiPoster({});
}

// ZW.8: the track and the sample window ask for one render of a clip.
TEST_CASE("rendered waves (ZW.8): a queued render starts with what the view that shows the least of the clip has in view") {
  Rig r;
  QueuePoster qp;
  r.ctx->setUiPoster(qp.poster());
  PartRender pr;
  pr.allow = 5;
  Waveforms& wf = r.ctx->waveforms();
  wf.setClipRenderer(pr.fn());
  const doc::AudioClip c0 = r.clip(0);
  const auto focus = [&](Ticks from, Ticks to) {
    RenderFocus f;
    f.from = c0.start + from;
    f.to = c0.start + to;
    return f;
  };
  const RenderFocus track = focus(0, 4 * kPpq), window = focus(kPpq, 2 * kPpq);
  const auto t0 = std::chrono::steady_clock::now();
  for (const RenderFocus* f : {&track, &window, &track}) (void)wf.rendered(r.ctx->doc(), r.drums[0], r.clip(0), r.key(0), f);
  const bool queued = std::chrono::steady_clock::now() - t0 < Waveforms::kRenderDebounce / 2;
  REQUIRE(wf.waitRendersIdle());
  qp.pump();
  CHECK(pr.calls == 1);
  if (queued) {  // (unless this thread was held up until it had started)
    CHECK(pr.focusFrom == static_cast<int64_t>(24000));
    CHECK(pr.focusTo == static_cast<int64_t>(48000));
  }
  r.ctx->setUiPoster({});
}

// BR.V: what the lanes draw meanwhile: the columns of the frame ranges that arrived from the new render, the others
// from the older one (not blank, not the new render's silence).
TEST_CASE("rendered waves (BR.V): a clip whose render is arriving draws the arrived ranges from it and the rest from the older render") {
  Rig r;
  const doc::Track* t = doc::findTrackPtr(*r.ctx->doc(), r.drums[0].track);
  const doc::AudioClipPtr clip = t->clips[static_cast<size_t>(doc::findClipIndex(*t, r.drums[0].clip))].audio;
  const TempoMap& tm = r.ctx->doc()->timeline->tempoMap;
  const int64_t n = tm.ticksToSamples(clip->start + clip->length, 48000.0) - tm.ticksToSamples(clip->start, 48000.0);
  auto tone = [&](float amp) {
    std::vector<float> v(static_cast<size_t>(n));
    for (int64_t i = 0; i < n; ++i) v[static_cast<size_t>(i)] = amp * static_cast<float>(std::sin(static_cast<double>(i) * 0.37));
    return v;
  };
  const std::vector<float> quiet = tone(0.1f), loud = tone(0.8f);
  // The older render (quiet, whole) and the arriving one (loud; its second half is there).
  RenderedWave older;
  {
    auto o = media::WaveformOverview::create(1, static_cast<uint64_t>(n), 48000, 1);
    media::OverviewBuilder b(*o);
    const float* planar[1] = {quiet.data()};
    b.add(planar, static_cast<uint64_t>(n));
    b.finish();
    older.overview = std::move(o);
  }
  PartialWave part;
  {
    auto o = media::WaveformOverview::create(1, static_cast<uint64_t>(n), 48000, 2);
    o->publish(o->frames());
    const float* planar[1] = {loud.data() + n / 2};
    media::mergeOverviewRange(*o, planar, static_cast<uint64_t>(n / 2), static_cast<uint64_t>(n - n / 2));
    part.wave.overview = std::move(o);
    part.done = {{n / 2, n}};
    part.serial = 1;
  }
  const arrangement::AudioLayout L = arrangement::makeAudioLayout(*r.ctx->doc(), r.drums[0].track, clip);
  const arrangement::AudioEnvelope env = arrangement::audioEnvelope(*clip, L, tm, {});
  const double W = 800.0, k = W / static_cast<double>(clip->length);
  const float mid = 100.0f;
  auto extents = [&](const arrangement::WaveSource& src, float xa, float xb) {  // the widest reach from the centre line over [xa, xb)
    ui::DrawList dl;
    dl.reset(800, 200);
    (void)arrangement::paintClipWaveform(dl, r.ctx->waveforms(), *older.overview, *clip, L, env, tm, k, 0.0, 0.0f, static_cast<float>(W),
                                         0.0f, 2.0f * mid, ui::rgba(255, 255, 255), 1.0f, src);
    float reach = -1.0f;
    for (const ui::Vertex& v : dl.vertices())
      if (v.pos.x >= xa && v.pos.x < xb) reach = std::max(reach, std::abs(v.pos.y - mid));
    return reach;
  };
  arrangement::WaveSource whole;
  whole.rendered = &older;
  arrangement::WaveSource arriving = whole;
  arriving.partial = &part;
  const float g = env.gain * mid;
  // Before any part: quiet all over.
  CHECK(extents(whole, 4.0f, 396.0f) == doctest::Approx(0.1f * g).epsilon(0.2));
  CHECK(extents(whole, 404.0f, 796.0f) == doctest::Approx(0.1f * g).epsilon(0.2));
  // With the second half arrived: the left half still the older render, the right half the new one.
  CHECK(extents(arriving, 4.0f, 396.0f) == doctest::Approx(0.1f * g).epsilon(0.2));
  CHECK(extents(arriving, 404.0f, 796.0f) == doctest::Approx(0.8f * g).epsilon(0.1));
  // No older render: the left half is the mapped source (drawn, whatever its level), the right half the new render.
  arrangement::WaveSource fresh;
  fresh.partial = &part;
  const media::WaveformOverview* srcOv = r.ctx->waveforms().overview(clip->sample);
  REQUIRE(srcOv != nullptr);
  {
    ui::DrawList dl;
    dl.reset(800, 200);
    (void)arrangement::paintClipWaveform(dl, r.ctx->waveforms(), *srcOv, *clip, L, env, tm, k, 0.0, 0.0f, static_cast<float>(W), 0.0f,
                                         2.0f * mid, ui::rgba(255, 255, 255), 1.0f, fresh);
    size_t left = 0;
    float reach = 0.0f;
    for (const ui::Vertex& v : dl.vertices()) {
      if (v.pos.x < 396.0f) ++left;
      if (v.pos.x >= 404.0f) reach = std::max(reach, std::abs(v.pos.y - mid));
    }
    CHECK(left > 0);
    CHECK(reach == doctest::Approx(0.8f * g).epsilon(0.1));
  }
}

// BR.AH (ticket 2026-12-14_08-37-23): while the tempo is dragged every move is a new key, so the newest render never
// arrives and the older one is drawn. A render's frames follow the tempo it was rendered under; drawn through the song's
// tempo now, a warped clip changed size during the drag and jumped back when it ended. The render keeps its timeline,
// and the stale render is drawn through it: a Complex clip rendered at 120 BPM draws the same columns at 140 BPM, and
// under a tempo ramp, as at 120 (its length in ticks never changes).
TEST_CASE("rendered waves (BR.AH): a stale render is drawn through the tempo it was rendered under; a tempo drag leaves the clip's picture alone") {
  Rig r;
  r.apply(doc::ops::setAudioClipWarp(*r.ctx->doc(), std::span<const doc::ClipRef>(&r.drums[0], 1), doc::AudioWarp::Complex, 120.0));
  REQUIRE(r.ctx->doc()->timeline->tempoMap.bpmAt(r.clip(0).start) == 120.0);
  // A render whose level rises over its frames (where a frame lands shows in the picture). No poster: it runs at once.
  // Once `dragging`, a render never finishes (each move of a drag cancels it).
  std::atomic<bool> dragging{false};
  r.ctx->waveforms().setClipRenderer([&dragging](const doc::Project& p, const ClipWaveRequest& q) -> Result<std::vector<std::vector<float>>> {
    if (dragging.load()) {
      while (q.cancel == nullptr || !q.cancel->load()) std::this_thread::sleep_for(1ms);
      return Error{ErrorCode::Unknown, "cancelled", {}};
    }
    const doc::Track* t = doc::findTrackPtr(p, q.clip.track);
    const doc::AudioClip& c = *t->clips[static_cast<size_t>(doc::findClipIndex(*t, q.clip.clip))].audio;
    const TempoMap& tm = p.timeline->tempoMap;
    const int64_t n = tm.ticksToSamples(c.start + c.length, q.config.sampleRate) - tm.ticksToSamples(c.start, q.config.sampleRate);
    std::vector<std::vector<float>> out(1, std::vector<float>(static_cast<size_t>(n)));
    for (int64_t i = 0; i < n; ++i)
      out[0][static_cast<size_t>(i)] = static_cast<float>(i) / static_cast<float>(n) * static_cast<float>(std::sin(static_cast<double>(i) * 0.37));
    return out;
  });
  const RenderedLookup at120 = r.look(0);
  REQUIRE(at120.wave != nullptr);
  CHECK_FALSE(at120.stale);
  const RenderedWave* w = at120.wave;
  REQUIRE(w->timeline != nullptr);
  CHECK(w->timeline->tempoMap.bpmAt(r.clip(0).start) == 120.0);
  const media::WaveformOverview* srcOv = r.ctx->waveforms().overview(r.clip(0).sample);
  REQUIRE(srcOv != nullptr);
  // The clip's picture under the song's tempo map now, drawn from `wave`.
  auto picture = [&](const RenderedWave& wave) {
    const doc::Track* t = doc::findTrackPtr(*r.ctx->doc(), r.drums[0].track);
    const doc::AudioClipPtr clip = t->clips[static_cast<size_t>(doc::findClipIndex(*t, r.drums[0].clip))].audio;
    const TempoMap& tm = r.ctx->doc()->timeline->tempoMap;
    const arrangement::AudioLayout L = arrangement::makeAudioLayout(*r.ctx->doc(), r.drums[0].track, clip);
    const arrangement::AudioEnvelope env = arrangement::audioEnvelope(*clip, L, tm, {});
    const double W = 800.0, k = W / static_cast<double>(clip->length);
    arrangement::WaveSource src;
    src.rendered = &wave;
    ui::DrawList dl;
    dl.reset(800, 200);
    (void)arrangement::paintClipWaveform(dl, r.ctx->waveforms(), *srcOv, *clip, L, env, tm, k, 0.0, 0.0f, static_cast<float>(W), 0.0f,
                                         200.0f, ui::rgba(255, 255, 255), 1.0f, src);
    std::vector<std::pair<float, float>> v;
    for (const ui::Vertex& x : dl.vertices()) v.emplace_back(x.pos.x, x.pos.y);
    return v;
  };
  const auto ref = picture(*w);
  REQUIRE(ref.size() > 100);
  // The drag: a poster, so the new key's render waits for its debounce (and each move would cancel it).
  QueuePoster qp;
  r.ctx->setUiPoster(qp.poster());
  dragging = true;
  const std::vector<std::vector<TempoPoint>> maps = {{TempoPoint{0, 140.0}},
                                                      {TempoPoint{0, 100.0, TempoCurve::Linear}, TempoPoint{16 * kPpq, 170.0}}};
  for (const auto& m : maps) {
    CAPTURE(m.size());
    REQUIRE(r.ctx->store().dispatch(doc::SetTempoMap{m}).ok());
    const RenderedLookup l = r.look(0);
    REQUIRE(l.wave == w);  // the older render stands in
    CHECK(l.stale);
    const auto now = picture(*l.wave);
    REQUIRE(now.size() == ref.size());
    float worst = 0.0f;
    for (size_t i = 0; i < ref.size(); ++i)
      worst = std::max({worst, std::abs(now[i].first - ref[i].first), std::abs(now[i].second - ref[i].second)});
    CHECK(worst < 1e-3f);
  }
  // Without its timeline (the old behaviour) the same render drawn at 140 BPM is another picture: the test sees it.
  {
    REQUIRE(r.ctx->store().dispatch(doc::SetTempoMap{{TempoPoint{0, 140.0}}}).ok());
    RenderedWave bare = *w;
    bare.timeline.reset();
    const auto now = picture(bare);
    bool differs = now.size() != ref.size();
    for (size_t i = 0; i < ref.size() && !differs; ++i)
      differs = std::abs(now[i].first - ref[i].first) > 0.5f || std::abs(now[i].second - ref[i].second) > 0.5f;
    CHECK(differs);
  }
  r.ctx->waveforms().setClipRenderer({});
  r.ctx->setUiPoster({});
}

#ifdef _WIN32
// BR.R: in Windows' background mode (idle CPU priority) the render waited for seconds to minutes while the cores were
// busy: the drawn clip followed its edit only once playback stopped.
TEST_CASE("rendered waves (BR.R): the render thread runs at normal priority, not in background mode") {
  Rig r;
  QueuePoster qp;
  r.ctx->setUiPoster(qp.poster());
  std::atomic<int> priority{INT_MIN};
  FakeRender fr;
  Waveforms& wf = r.ctx->waveforms();
  wf.setClipRenderer([&, inner = fr.fn()](const doc::Project& p, const ClipWaveRequest& q) {
    priority = GetThreadPriority(GetCurrentThread());
    return inner(p, q);
  });
  CHECK(r.look(0).rendering);
  REQUIRE(waitFor([&] { return wf.rendersStarted() == 1; }));
  REQUIRE(wf.waitRendersIdle());
  CHECK(priority.load() == THREAD_PRIORITY_NORMAL);
  // (The check can tell: a thread in background mode reports another priority.)
  int background = THREAD_PRIORITY_NORMAL;
  std::thread([&] {
    SetThreadPriority(GetCurrentThread(), THREAD_MODE_BACKGROUND_BEGIN);
    background = GetThreadPriority(GetCurrentThread());
    SetThreadPriority(GetCurrentThread(), THREAD_MODE_BACKGROUND_END);
  }).join();
  CHECK(background != THREAD_PRIORITY_NORMAL);
  r.ctx->setUiPoster({});
}
#endif
