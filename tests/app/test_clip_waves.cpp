// SX.4: the arrangement's rendered waveforms through the app's render (pq/app/clip_waves.h): renderClip without the
// envelope == the clip rendered with no gain / fades / declick (the same clip player, no second warp implementation),
// a deactivated clip renders the same, the views' cached wave holds exactly those frames; the golden
// arrangement-audio-rendered (a Beats clip +7 st beside its Off copy); (perf, release) the render time of a 4-min Beats and
// a 4-min Complex Pro clip and the UI-thread cost of the swap.

#include <doctest/doctest.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <atomic>
#include <functional>
#include <memory>
#include <mutex>
#include <thread>
#include <string>
#include <vector>

#include "../ui/golden_check.h"
#include "pq/app/clip_waves.h"
#include "pq/app/project_link.h"
#include "pq/document/edit_ops.h"
#include "pq/engine/null_device.h"
#include "pq/media/wav_file.h"
#include "pq/ui/image.h"
#include "pq/views/fake_transport.h"
#include "pq/views/view_context.h"
#include "pq/views/view_scenes.h"
#include "pq/views/waveforms.h"

using namespace pq;
using namespace pq::doc;
using pq::app::ProjectLink;
namespace fs = std::filesystem;

namespace {

std::string utf8(const fs::path& p) {
  const std::u8string s = p.generic_u8string();
  return std::string(reinterpret_cast<const char*>(s.data()), s.size());
}

// A context with one audio track playing a drum-like file (a decaying noise hit every quarter second).
struct Rig {
  views::FakeTransport transport;
  views::ViewContext ctx{transport};
  fs::path dir;
  std::string file;
  TrackId track;
  ClipRef clip;
  Rig(const char* name, double seconds) : dir(fs::temp_directory_path() / name) {
    std::error_code ec;
    fs::remove_all(dir, ec);
    fs::create_directories(dir);
    const auto frames = static_cast<int64_t>(seconds * 48000.0);
    std::vector<std::vector<float>> ch(2, std::vector<float>(static_cast<size_t>(frames)));
    uint32_t rng = 7;
    for (int64_t i = 0; i < frames; ++i) {
      rng = rng * 1664525u + 1013904223u;
      const double env = std::exp(-static_cast<double>(i % 12000) / 1500.0);
      const double x = env * (0.6 * (static_cast<double>(rng >> 8) / 8388608.0 - 1.0) + 0.3 * std::sin(i * 0.02));
      ch[0][static_cast<size_t>(i)] = static_cast<float>(x);
      ch[1][static_cast<size_t>(i)] = static_cast<float>(0.8 * x);
    }
    const fs::path p = dir / "hits.wav";
    REQUIRE(media::writeWav(p, ch, 48000).ok());
    file = utf8(p);
    DocumentStore& st = ctx.store();
    auto t = ops::createTrack(*st.current(), st.ids(), TrackKind::Audio);
    REQUIRE(t.ok());
    REQUIRE(st.dispatch(t->command).ok());
    track = t->tracks.at(0);
    SampleRef s;
    s.id = st.ids().sample();
    s.path = file;
    s.size = fs::file_size(p);
    s.frames = frames;
    s.rate = 48000.0;
    s.channels = 2;
    s.displayName = "hits";
    const ops::NewAudioClip nc{track, kPpq / 2 + 1234, s.id, "Hits"};
    auto c = ops::addAudioClips(*st.current(), st.ids(), std::span<const SampleRef>(&s, 1), std::span<const ops::NewAudioClip>(&nc, 1));
    REQUIRE(c.ok());
    REQUIRE(st.dispatch(c->command).ok());
    clip = c->clips.at(0);
  }
  ~Rig() {
    std::error_code ec;
    fs::remove_all(dir, ec);
  }
  void apply(const ops::EditResult& e) {
    REQUIRE_MESSAGE(e.ok(), (e.ok() ? std::string() : e.error().message));
    REQUIRE(ctx.store().dispatch(e->command).ok());
  }
  const AudioClip& audio() const {
    const Track* t = findTrackPtr(*ctx.doc(), track);
    return *t->clips[static_cast<size_t>(findClipIndex(*t, clip.clip))].audio;
  }
  void warp(AudioWarp w, double cents) {
    apply(ops::setAudioClipWarp(*ctx.doc(), std::span<const ClipRef>(&clip, 1), w, 120.0));
    apply(ops::setAudioClipTranspose(*ctx.doc(), std::span<const ClipRef>(&clip, 1), AudioTranspose{TransposeUnit::Cents, cents, 0, tuning::Rational(1)}));
  }
};

std::unique_ptr<ProjectLink> makeLink(const Snapshot& s) {
  app::LinkConfig c;
  c.compileThread = false;
  c.sleepAfterMs = 0.0f;
  auto l = ProjectLink::create(c, s);
  REQUIRE_MESSAGE(l.ok(), (l.ok() ? std::string() : l.error().message));
  return std::move(l.value());
}

size_t differing(const std::vector<std::vector<float>>& a, const std::vector<std::vector<float>>& b) {
  if (a.size() != b.size()) return SIZE_MAX;
  size_t n = 0;
  for (size_t c = 0; c < a.size(); ++c) {
    if (a[c].size() != b[c].size()) return SIZE_MAX;
    for (size_t i = 0; i < a[c].size(); ++i) n += a[c][i] != b[c][i] ? 1 : 0;
  }
  return n;
}

}  // namespace

TEST_CASE("clip waves (SX.4): the render without the envelope is the clip player's, and the views' cached wave holds it") {
  Rig r("pq_clip_waves_eq", 2.0);
  r.warp(AudioWarp::Beats, 700.0);
  auto link = makeLink(r.ctx.doc());
  // The content alone: the same clip with no gain, fades or edge declick renders the same frames.
  const Snapshot plain = r.ctx.doc();
  r.apply(ops::setAudioClipGain(*r.ctx.doc(), std::span<const ClipRef>(&r.clip, 1), -6.0f));
  r.apply(ops::setAudioClipFades(*r.ctx.doc(), r.clip, AudioFade{kPpq / 2, 0.5f}, AudioFade{kPpq, -0.5f}));
  const Snapshot shaped = r.ctx.doc();
  auto content = link->renderClip(*shaped, r.clip, ProjectLink::ClipRenderOptions{false, nullptr});
  REQUIRE_MESSAGE(content.ok(), (content.ok() ? std::string() : content.error().message));
  app::ClipRenderSettings s = link->clipRenderSettings();
  s.edgeDeclick = false;
  auto ref = app::renderClipAlone(*plain, r.clip, r.file, link->samplePool(), s);
  REQUIRE(ref.ok());
  REQUIRE(content->size() == 2);
  float peak = 0;
  for (float x : (*content)[0]) peak = std::max(peak, std::fabs(x));
  CHECK(peak > 0.1f);
  CHECK(differing(*content, *ref) == 0);
  // With the envelope it differs (gain, fades), so the option is what removed it.
  auto played = link->renderClip(*shaped, r.clip);
  REQUIRE(played.ok());
  CHECK(differing(*played, *content) > 1000);
  // A deactivated clip is drawn too: the same frames.
  REQUIRE(r.ctx.store().dispatch(Command{SetClipActive{r.clip, false}}).ok());
  auto inactive = link->renderClip(*r.ctx.doc(), r.clip, ProjectLink::ClipRenderOptions{false, nullptr});
  REQUIRE(inactive.ok());
  CHECK(differing(*inactive, *content) == 0);
  REQUIRE(r.ctx.store().undo());
  // The views' cache (no poster: at once) through the app's source holds exactly these frames.
  r.ctx.waveforms().setClipRenderer(app::clipWaveSource(*link), [&] { return app::clipWaveConfig(*link); });
  const uint64_t key = views::clipRenderKey(*r.ctx.doc(), r.track, r.audio());
  const views::RenderedLookup l = r.ctx.waveforms().rendered(r.ctx.doc(), r.clip, r.audio(), key);
  REQUIRE(l.wave != nullptr);
  REQUIRE(l.wave->frames);
  CHECK(l.wave->rate == link->sampleRate());
  const media::SampleWindow& w = *l.wave->frames;
  REQUIRE(w.channels == 2);
  REQUIRE(w.frames == static_cast<int64_t>((*content)[0].size()));
  size_t diff = 0;
  for (uint32_t c = 0; c < 2; ++c)
    for (int64_t i = 0; i < w.frames; ++i) diff += w.channel(c)[i] != (*content)[c][static_cast<size_t>(i)] ? 1 : 0;
  CHECK(diff == 0);
  CHECK(l.wave->overview->frames() == static_cast<uint64_t>(w.frames));
  // A fade edit keeps the key (the wave is reused; the arrangement applies the fade at draw time).
  r.apply(ops::setAudioClipFades(*r.ctx.doc(), r.clip, AudioFade{kPpq, 0.0f}, AudioFade{}));
  CHECK(views::clipRenderKey(*r.ctx.doc(), r.track, r.audio()) == key);
  CHECK(r.ctx.waveforms().rendered(r.ctx.doc(), r.clip, r.audio(), key).wave == l.wave);
  r.ctx.waveforms().setClipRenderer({});  // before the link goes
}

TEST_CASE("clip waves (SX.4): golden arrangement-audio-rendered — a Beats clip +7 st drawn from its render beside its Off copy") {
  const char* scene = "arrangement-audio-rendered";
  views::setSceneClipWaveSource(app::sceneClipWaveSource());
  uint32_t w = 0, h = 0;
  views::viewSceneDefaultSize(scene, w, h);
  ui::GpuOptions o;
  o.validation = true;
  auto img = views::renderViewScene(scene, std::string(PQ_TEST_DATA_DIR) + "/views/fixtures/audio", w, h, {}, o);
  views::setSceneClipWaveSource({});
  REQUIRE_MESSAGE(img.ok(), (img.ok() ? "" : img.error().message));
  const std::string path = std::string(PQ_TEST_DATA_DIR) + "/views/golden/" + scene + ".png";
  auto ref = ui::readPng(path);
  if (!ref) (void)ui::writePng(std::string(scene) + ".actual.png", *img);
  REQUIRE_MESSAGE(ref.ok(), (ref.ok() ? "" : ref.error().message));
  ui::ImageDiff diff;
  CHECK(pq::ui::test::matchesGolden(scene, *img, *ref, true, &diff));
  MESSAGE(std::string(scene) << ": " << pq::ui::test::describe(diff));
}

TEST_CASE("clip waves (SX.4): a 4-min Beats and a 4-min Complex Pro clip render off the UI thread; the swap is cheap" *
          doctest::test_suite("perf")) {
  Rig r("pq_clip_waves_perf", 240.0);
  auto link = makeLink(r.ctx.doc());
  for (const AudioWarp mode : {AudioWarp::Beats, AudioWarp::ComplexPro}) {
    r.warp(mode, 700.0);
    (void)link->renderClip(*r.ctx.doc(), r.clip, ProjectLink::ClipRenderOptions{false, nullptr});  // warm: in the pool
    const auto t0 = std::chrono::steady_clock::now();
    auto f = link->renderClip(*r.ctx.doc(), r.clip, ProjectLink::ClipRenderOptions{false, nullptr});
    const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    REQUIRE(f.ok());
    // The cache: render + overview on this thread (no poster), the swap's UI-thread part measured by the cache.
    r.ctx.waveforms().setClipRenderer(app::clipWaveSource(*link), [&] { return app::clipWaveConfig(*link); });
    const uint64_t key = views::clipRenderKey(*r.ctx.doc(), r.track, r.audio());
    const auto t1 = std::chrono::steady_clock::now();
    const views::RenderedLookup l = r.ctx.waveforms().rendered(r.ctx.doc(), r.clip, r.audio(), key);
    const double total = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t1).count();
    REQUIRE(l.wave != nullptr);
    MESSAGE(std::string(mode == AudioWarp::Beats ? "Beats" : "Complex Pro") << " 4-min stereo clip +7 st: render " << ms << " ms; render + overview "
                                                                 << total << " ms; UI-thread swap " << 1000.0 * r.ctx.waveforms().lastSwapSeconds()
                                                                 << " ms");
    CHECK(r.ctx.waveforms().lastSwapSeconds() < 0.005);
    r.ctx.waveforms().setClipRenderer({});
  }
}

// BR.R: the rendered waveform of a long clip is rendered as ranges in parallel (ClipRenderSettings::threads).
TEST_CASE("clip waves (BR.R): a long clip rendered as parallel ranges — Beats, Tones, Texture the same frames, Complex / Pro the same level curve; a cancel stops every range") {
  Rig r("pq_clip_waves_ranges", 13.0);
  auto link = makeLink(r.ctx.doc());
  app::ClipRenderSettings s = link->clipRenderSettings();
  s.envelope = false;
  const std::pair<AudioWarp, const char*> modes[] = {{AudioWarp::Beats, "Beats"},     {AudioWarp::Tones, "Tones"},
                                                     {AudioWarp::Texture, "Texture"}, {AudioWarp::Complex, "Complex"},
                                                     {AudioWarp::ComplexPro, "Complex Pro"}};
  for (const auto& [mode, name] : modes) {
    CAPTURE(name);
    r.warp(mode, 500.0);
    s.threads = 1;
    auto one = app::renderClipAlone(*r.ctx.doc(), r.clip, r.file, link->samplePool(), s);
    s.threads = 4;  // 13 s: 4 ranges of ≥ kClipRenderMinRangeSeconds
    auto par = app::renderClipAlone(*r.ctx.doc(), r.clip, r.file, link->samplePool(), s);
    REQUIRE(one.ok());
    REQUIRE(par.ok());
    REQUIRE(one->size() == 2);
    REQUIRE(par->size() == 2);
    REQUIRE((*one)[0].size() == (*par)[0].size());
    if (!pq::dsp::warpComplex(mode)) {  // slices and Texture grains are placed by song time; Tones renders serially
      CHECK(differing(*one, *par) == 0);
      continue;
    }
    // What a waveform draws: the level over time. Per 100 ms, no window of the parallel render strays from the serial
    // one's by more than a fraction of the clip's level, and the first 20 ms after a seam (where a range's player has
    // just run in) are as loud as the serial render's: no dip, no gap.
    auto rms = [](const std::vector<float>& x, size_t from, size_t len) {
      double e = 0;
      for (size_t i = from; i < from + len; ++i) e += static_cast<double>(x[i]) * x[i];
      return std::sqrt(e / static_cast<double>(len));
    };
    const size_t win = 4800, n = (*one)[0].size() / win;
    double worst = 0, total = 0;
    for (size_t w = 0; w < n; ++w) {
      const double a = rms((*one)[0], w * win, win), b = rms((*par)[0], w * win, win);
      worst = std::max(worst, std::fabs(a - b));
      total += a;
    }
    const double mean = total / static_cast<double>(n);
    // Where the frames first differ: the first seam (the first range is the serial render's start).
    size_t seam = 0;
    while (seam < (*one)[0].size() && (*one)[0][seam] == (*par)[0][seam]) ++seam;
    MESSAGE(std::string(name) << ": mean 100-ms RMS " << mean << ", worst window difference " << worst << "; frames differ from "
                              << seam << " of " << (*one)[0].size());
    CHECK(mean > 0.01);
    CHECK(worst < 0.35 * mean);
    CHECK(seam > (*one)[0].size() / 5);  // the first of 4 ranges is the serial render
    REQUIRE(seam + 960 < (*one)[0].size());
    const double sa = rms((*one)[0], seam, 960), sb = rms((*par)[0], seam, 960);
    CHECK(sb > 0.5 * sa);
    CHECK(sb < 2.0 * sa + 0.01);
  }
  // A cancel raised before the render: no range plays on (it returns the error at once).
  std::atomic<bool> cancel{true};
  s.cancel = &cancel;
  const auto t0 = std::chrono::steady_clock::now();
  auto none = app::renderClipAlone(*r.ctx.doc(), r.clip, r.file, link->samplePool(), s);
  CHECK_FALSE(none.ok());
  MESSAGE("cancelled render returned in " << std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count() << " ms");
}

// BR.R: where the time from a warp edit to the drawn / played result goes, for the ticket's clip (34 s stereo 48 kHz).
TEST_CASE("clip waves (BR.R): a 34-s clip per mode — the render alone, and edit → wave through the render thread, idle and under load" *
          doctest::test_suite("perf")) {
  Rig r("pq_clip_waves_brr", 34.28);
  auto link = makeLink(r.ctx.doc());
  std::mutex pm;
  std::vector<std::function<void()>> posted;
  r.ctx.setUiPoster([&](std::function<void()> fn) {
    std::lock_guard l(pm);
    posted.push_back(std::move(fn));
  });
  r.ctx.waveforms().setClipRenderer(app::clipWaveSource(*link), [&] { return app::clipWaveConfig(*link); });
  auto drain = [&] {
    std::vector<std::function<void()>> got;
    {
      std::lock_guard l(pm);
      got.swap(posted);
    }
    for (auto& f : got) f();
  };
  auto editToWave = [&](double cents) {
    r.apply(ops::setAudioClipTranspose(*r.ctx.doc(), std::span<const ClipRef>(&r.clip, 1), AudioTranspose{TransposeUnit::Cents, cents, 0, tuning::Rational(1)}));
    const auto t0 = std::chrono::steady_clock::now();
    for (;;) {
      drain();
      const uint64_t key = views::clipRenderKey(*r.ctx.doc(), r.track, r.audio());
      const views::RenderedLookup l = r.ctx.waveforms().rendered(r.ctx.doc(), r.clip, r.audio(), key);
      const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
      if (l.wave != nullptr && !l.stale) return ms;
      if (ms > 120000.0) return ms;
      std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
  };
  const std::pair<AudioWarp, const char*> modes[] = {{AudioWarp::Beats, "Beats"},     {AudioWarp::Tones, "Tones"},
                                                     {AudioWarp::Texture, "Texture"}, {AudioWarp::Complex, "Complex"},
                                                     {AudioWarp::ComplexPro, "Complex Pro"}};
  for (const auto& [mode, name] : modes) {
    r.warp(mode, 1400.0);
    (void)link->renderClip(*r.ctx.doc(), r.clip, ProjectLink::ClipRenderOptions{false, nullptr});
    const auto t0 = std::chrono::steady_clock::now();
    auto f = link->renderClip(*r.ctx.doc(), r.clip, ProjectLink::ClipRenderOptions{false, nullptr});
    const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    REQUIRE(f.ok());
    (void)editToWave(1300.0);
    const double idle = editToWave(1200.0);
    std::atomic<bool> stop{false};
    std::vector<std::thread> busy;
    for (unsigned i = 0; i < std::thread::hardware_concurrency(); ++i)
      busy.emplace_back([&] {
        volatile double x = 0;
        while (!stop.load(std::memory_order_relaxed)) x = x + 1.0;
      });
    const double loaded = editToWave(1100.0);
    stop = true;
    for (auto& t : busy) t.join();
    MESSAGE(std::string(name) << ": render " << ms << " ms; edit -> wave idle " << idle << " ms; with every core busy " << loaded << " ms");
  }
  r.ctx.waveforms().setClipRenderer({});
}

// BR.R: the audio side of the same edit while the transport plays: the UI-thread cost of the edit (the image build) and
// the engine blocks until the audio thread plays the new image / has finished handing over.
TEST_CASE("clip waves (BR.R): a 34-s clip per mode — a transpose edit while playing: UI-thread ms, blocks to the swap and to the end of the handover" *
          doctest::test_suite("perf")) {
  Rig r("pq_clip_waves_brr_audio", 34.28);
  auto link = makeLink(r.ctx.doc());
  link->attach(r.ctx);
  engine::NullDevice dev;
  engine::StreamConfig sc;
  sc.sampleRate = 48000;
  sc.bufferFrames = 256;
  sc.outputChannels = 2;
  REQUIRE(dev.open(sc, link->callback()).ok());
  // (Re-Pitch has no transpose: its pitch is its speed.)
  const std::pair<AudioWarp, const char*> modes[] = {{AudioWarp::Beats, "Beats"},     {AudioWarp::Tones, "Tones"},
                                                     {AudioWarp::Texture, "Texture"}, {AudioWarp::Complex, "Complex"},
                                                     {AudioWarp::ComplexPro, "Complex Pro"}};
  for (const auto& [mode, name] : modes) {
    r.warp(mode, 1400.0);
    REQUIRE(link->waitForSamples(20.0));
    link->play(r.audio().start + 8 * kPpq);
    for (int b = 0; b < 400; ++b) dev.processBlock();
    const engine::Timeline& tl = link->engine().timeline();
    double uiMs = 0;
    uint32_t toSwap = 0, toSettle = 0;
    for (int e = 0; e < 3; ++e) {
      const uint64_t swaps = tl.stats().audioSwaps;
      const auto t0 = std::chrono::steady_clock::now();
      r.apply(ops::setAudioClipTranspose(*r.ctx.doc(), std::span<const ClipRef>(&r.clip, 1),
                                         AudioTranspose{TransposeUnit::Cents, 1300.0 - 100.0 * e, 0, tuning::Rational(1)}));
      uiMs = std::max(uiMs, std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count());
      uint32_t b = 0;
      for (; b < 4000 && tl.stats().audioSwaps == swaps; ++b) dev.processBlock();
      toSwap = std::max(toSwap, b);
      for (; b < 4000 && tl.clipPlayer().swapping(); ++b) dev.processBlock();
      toSettle = std::max(toSettle, b);
      for (int k = 0; k < 200; ++k) dev.processBlock();
    }
    link->stop();
    for (int b = 0; b < 50; ++b) dev.processBlock();
    MESSAGE(std::string(name) << ": edit on the UI thread " << uiMs << " ms; blocks (256 f = 5.3 ms) to the swap " << toSwap
                              << ", to the end of the handover " << toSettle);
  }
  dev.close();
  link->detach();
}
