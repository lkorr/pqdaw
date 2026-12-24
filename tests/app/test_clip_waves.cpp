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
#include "pq/document/edit_clips.h"
#include "pq/document/edit_tracks.h"
#include "pq/engine/null_device.h"
#include "pq/media/wav_file.h"
#include "pq/ui/image.h"
#include "pq/ui/test_driver.h"
#include "pq/ui/theme.h"
#include "pq/views/arrangement/arrangement.h"
#include "pq/views/audio_clip/audio_clip_view.h"
#include "pq/views/fake_transport.h"
#include "pq/views/shell/shell.h"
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

// BR25.D: the clip view draws a file's samples through its warp markers. Heard: the clip through the engine's clip player
// (Re-Pitch: every source position is exact). Drawn: the ink in the picture.
TEST_CASE("clip waves (BR25.D): a click stretched between two warp markers is drawn in the column where it is heard, whole and "
          "zoomed in") {
  Rig r("pq_clip_clicks", 0.1);
  constexpr int64_t kClicks[] = {9001, 27001, 35003, 44007, 60013};
  std::vector<std::vector<float>> ch(1, std::vector<float>(96'000));
  for (const int64_t at : kClicks) ch[0][static_cast<size_t>(at)] = 0.9f;
  const fs::path wav = r.dir / "clicks.wav";
  REQUIRE(media::writeWav(wav, ch, 48000).ok());
  SampleRef s;
  s.id = r.ctx.store().ids().sample();
  s.path = utf8(wav);
  s.size = fs::file_size(wav);
  s.frames = 96'000;
  s.rate = 48000.0;
  s.channels = 1;
  s.displayName = "clicks";
  REQUIRE(r.ctx.store().dispatch(AddSample{s}).ok());
  // Half a second pulled to three quarters: the second to the fourth click lie between the markers.
  AudioClip c = r.audio();
  c.sample = s.id;
  c.warp = AudioWarp::RePitch;
  c.sourceBpm = 120.0;
  c.markers = {{24'000.0, kPpq}, {48'000.0, 5 * kPpq / 2}};
  c.contentStart = 0;
  c.loop.enabled = false;
  c.length = 6 * kPpq;
  c.colour = Colour{0xD050E0};  // (none of the display's lines has it)
  REQUIRE(r.ctx.store().dispatch(SetAudioClip{r.clip, std::make_shared<const AudioClip>(c)}).ok());
  auto link = makeLink(r.ctx.doc());
  const auto out = link->renderClip(*r.ctx.doc(), r.clip, ProjectLink::ClipRenderOptions{false, nullptr});
  REQUIRE_MESSAGE(out.ok(), (out.ok() ? std::string() : out.error().message));
  std::vector<double> heard;  // content ticks (120 BPM)
  const std::vector<float>& a = (*out)[0];
  for (size_t i = 0; i < a.size(); ++i) {
    if (!(a[i] > 0.3f)) continue;
    // (Its peak: between two samples it is as high in both.)
    const auto from = a.begin() + static_cast<std::ptrdiff_t>(i), to = a.begin() + static_cast<std::ptrdiff_t>(std::min(a.size(), i + 200));
    const auto peak = static_cast<double>(std::max_element(from, to) - a.begin());
    heard.push_back(peak / link->sampleRate() * 2.0 * static_cast<double>(kPpq));
    i += 200;
  }
  REQUIRE(heard.size() == std::size(kClicks));

  struct Screen {
    ui::TestDriver d{1280, 900};
    std::unique_ptr<views::Shell> shell;
    ~Screen() { d.tree().setRoot(std::make_unique<ui::Widget>()); }
  } screen;
  ui::TestDriver& d = screen.d;
  auto made = views::Shell::create(d.tree(), r.ctx);
  REQUIRE_MESSAGE(made.ok(), (made.ok() ? std::string() : made.error().message));
  screen.shell = std::move(*made);
  if (auto* body = dynamic_cast<ui::Splitter*>(d.find("main/body"))) body->setPosition(420.0f);
  r.ctx.setDetailVisible(true);
  r.ctx.setDetailClip(r.clip);
  d.tree().layoutNow();
  d.step();
  REQUIRE(d.enableGpu().ok());
  const views::AudioClipView* v = views::findAudioClipView(*screen.shell);
  REQUIRE(v != nullptr);
  const ui::Rgba ink = ui::lerp(ui::hex(c.colour.rgb), ui::rgba(255, 255, 255), 0.16f);
  // The clicks in the picture: runs of columns with ink well above the zero line, each one's middle.
  const auto drawn = [&] {
    d.tree().invalidateAll();
    d.step();
    auto img = d.render();
    REQUIRE(img.ok());
    const ui::IRect w = v->sampleRect();
    REQUIRE(w.w > 300);
    REQUIRE(w.h > 60);
    std::vector<double> xs;
    double sum = 0.0, at = 0.0;
    for (int32_t x = w.x; x <= w.right(); ++x) {
      int n = 0;
      for (int32_t y = w.y; x < w.right() && y < w.y + w.h / 2 - 3; ++y) {
        const uint8_t* px = img->pixel(static_cast<uint32_t>(x), static_cast<uint32_t>(y));
        n += std::abs(int(px[0]) - int(ui::redOf(ink))) + std::abs(int(px[1]) - int(ui::greenOf(ink))) + std::abs(int(px[2]) - int(ui::blueOf(ink))) < 90 ? 1 : 0;
      }
      if (n > w.h / 16) {
        sum += n;
        at += n * (static_cast<double>(x) + 0.5);
      } else if (sum > 0.0) {
        xs.push_back(at / sum);
        sum = at = 0.0;
      }
    }
    return xs;
  };
  const auto compare = [&](const char* what, size_t atLeast) {
    CAPTURE(what);
    const std::vector<double> xs = drawn();
    const ui::IRect w = v->sampleRect();
    size_t in = 0;
    double worst = 0.0;
    for (const double t : heard) {
      const double x = static_cast<double>(v->xOfContent(t));
      if (x < w.x + 2.0 || x > w.right() - 2.0) continue;
      ++in;
      double off = 1e9;
      for (const double at : xs) off = std::min(off, std::abs(at - x));
      CAPTURE(x);
      CHECK(off <= 1.0);
      worst = std::max(worst, off);
    }
    MESSAGE(what, ": ", in, " clicks in view, ", xs.size(), " drawn, at most ", worst, " px from where they are heard");
    CHECK(in >= atLeast);
  };
  compare("whole", std::size(kClicks));
  CHECK(std::abs(v->xOfContent(heard[2]) - v->xOfContent(static_cast<double>(kClicks[2]) / 24'000.0 * static_cast<double>(kPpq))) > 10.0f);  // (stretched, that is)
  for (const size_t i : {size_t{1}, size_t{2}, size_t{4}}) {
    const ui::IRect w = v->sampleRect();
    const ui::Vec2 p{v->xOfContent(heard[i]), static_cast<float>(w.y) + 0.3f * static_cast<float>(w.h)};
    for (int k = 0; k < 10; ++k) (void)d.wheel(p, 1.0f);
    CHECK(v->sampleView().z1 - v->sampleView().z0 < 0.2);
    compare("zoomed in", 1);
    for (int k = 0; k < 30; ++k) (void)d.wheel(p, -1.0f);
  }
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

// BR.V: a render hands over the parts it has finished, what the caller shows first.
TEST_CASE("clip waves (BR.V): a render's parts — each the result's frames, together all of it once, the caller's focus first; none after a cancel") {
  Rig r("pq_clip_waves_parts", 13.0);
  auto link = makeLink(r.ctx.doc());
  struct Got {
    int64_t frame0 = 0, frames = 0;
    std::vector<float> left;
  };
  auto render = [&](AudioWarp mode, uint32_t threads, int64_t focusFrom, int64_t focusTo, std::vector<Got>& parts, int64_t& total,
                    std::atomic<bool>* cancelAfterFirst = nullptr) {
    r.warp(mode, 500.0);
    app::ClipRenderSettings s = link->clipRenderSettings();
    s.envelope = false;
    s.threads = threads;
    s.focusFrom = focusFrom;
    s.focusTo = focusTo;
    s.cancel = cancelAfterFirst;
    parts.clear();
    s.progress = [&](const app::ClipRenderSettings::Part& p) {
      total = p.totalFrames;
      CHECK(p.channels == 2);
      parts.push_back({p.frame0, p.frames, std::vector<float>(p.planar[0], p.planar[0] + p.frames)});
      if (cancelAfterFirst != nullptr) cancelAfterFirst->store(true);
    };
    return app::renderClipAlone(*r.ctx.doc(), r.clip, r.file, link->samplePool(), s);
  };
  auto checkWhole = [&](const std::vector<Got>& parts, const std::vector<std::vector<float>>& out, int64_t total) {
    REQUIRE(total == static_cast<int64_t>(out[0].size()));
    std::vector<uint8_t> seen(out[0].size(), 0);
    size_t wrong = 0, twice = 0;
    for (const Got& g : parts) {
      REQUIRE(g.frame0 >= 0);
      REQUIRE(g.frame0 + g.frames <= total);
      for (int64_t i = 0; i < g.frames; ++i) {
        wrong += g.left[static_cast<size_t>(i)] != out[0][static_cast<size_t>(g.frame0 + i)] ? 1 : 0;
        twice += seen[static_cast<size_t>(g.frame0 + i)]++ ? 1 : 0;
      }
    }
    CHECK(wrong == 0);  // a part is the result's frames (final when handed over)
    CHECK(twice == 0);
    CHECK(static_cast<size_t>(std::count(seen.begin(), seen.end(), uint8_t{1})) == seen.size());  // together: all of it
  };
  std::vector<Got> parts;
  int64_t total = 0;
  // Beats over a resident sample, 2 threads: 4 ranges taken in turn, the one holding the focus (the last tenth) first, then
  // its neighbour, the farthest one last. A range is taken when another is done, so the first part is one of the first two
  // and the farthest range comes third at the earliest (not: the second part is the neighbour; a thread that waits for a
  // core hands it over after the third).
  {
    const int64_t n = static_cast<int64_t>(13.0 * 48000.0);
    auto out = render(AudioWarp::Beats, 2, n * 9 / 10, n, parts, total);
    REQUIRE(out.ok());
    REQUIRE(parts.size() == 4);
    checkWhole(parts, *out, total);
    CHECK(parts[0].frame0 >= total * 2 / 5);
    CHECK(parts[1].frame0 > 0);
    // No focus: from the start.
    auto plain = render(AudioWarp::Beats, 4, 0, 0, parts, total);
    REQUIRE(plain.ok());
    checkWhole(parts, *plain, total);
    CHECK(differing(*out, *plain) == 0);  // (the order rendered changes no frame)
  }
  // Tones: one pass, start to end, a part every kClipRenderMaxRangeSeconds.
  {
    auto out = render(AudioWarp::Tones, 4, 0, 0, parts, total);
    REQUIRE(out.ok());
    CHECK(parts.size() >= 3);
    checkWhole(parts, *out, total);
    for (size_t i = 1; i < parts.size(); ++i) CHECK(parts[i].frame0 == parts[i - 1].frame0 + parts[i - 1].frames);
    if (!parts.empty()) CHECK(parts[0].frame0 == 0);
  }
  // A cancel raised while the first part is handed over: an error, and no part after it.
  {
    std::atomic<bool> cancel{false};
    auto out = render(AudioWarp::Complex, 4, 0, 0, parts, total, &cancel);
    CHECK_FALSE(out.ok());
    CHECK(parts.size() == 1);
  }
}

// BR.V: a streamed sample (a file past the pool's resident limit) renders on one thread: from the focus to the end,
// then the start.
TEST_CASE("clip waves (BR.V): a streamed sample's render starts at the caller's focus; its parts are the one-pass render's frames" *
          doctest::test_suite("slow")) {
  Rig r("pq_clip_waves_streamed", 200.0);
  auto link = makeLink(r.ctx.doc());
  r.warp(AudioWarp::Beats, 500.0);
  app::ClipRenderSettings s = link->clipRenderSettings();
  s.envelope = false;
  auto one = app::renderClipAlone(*r.ctx.doc(), r.clip, r.file, link->samplePool(), s);  // one thread, no parts: start to end
  REQUIRE(one.ok());
  const auto n = static_cast<int64_t>((*one)[0].size());
  s.threads = 6;
  s.focusFrom = n / 2;
  s.focusTo = n / 2 + 4 * 48000;
  std::vector<std::pair<int64_t, int64_t>> parts;
  size_t wrong = 0;
  s.progress = [&](const app::ClipRenderSettings::Part& p) {
    parts.emplace_back(p.frame0, p.frames);
    for (int64_t i = 0; i < p.frames; ++i) wrong += p.planar[0][i] != (*one)[0][static_cast<size_t>(p.frame0 + i)] ? 1 : 0;
  };
  auto out = app::renderClipAlone(*r.ctx.doc(), r.clip, r.file, link->samplePool(), s);
  REQUIRE(out.ok());
  CHECK(differing(*one, *out) == 0);
  CHECK(wrong == 0);
  REQUIRE(parts.size() >= 4);
  // The first part begins at the focus (the engine block at or before it), the parts follow to the end, then the start.
  CHECK(parts[0].first <= s.focusFrom);
  CHECK(parts[0].first > s.focusFrom - 4096);
  int64_t covered = 0;
  for (const auto& [a, len] : parts) covered += len;
  CHECK(covered == n);
  CHECK(std::any_of(parts.begin(), parts.end(), [](const auto& p) { return p.first == 0; }));
}

// BR.V: edit → the part of the clip in view is right (and → the whole clip), through the render thread. Before BR.V the
// two were the same time: nothing was drawn until the whole render was there (BR.R's numbers for this clip).
TEST_CASE("clip waves (BR.V): edit -> the range in view drawn right, and the whole clip — 34 s per mode, 4 min Beats / Complex Pro, idle and under load" *
          doctest::test_suite("perf")) {
  struct Case {
    double seconds;
    AudioWarp mode;
    const char* name;
  };
  const Case cases[] = {{34.28, AudioWarp::Beats, "Beats"},       {34.28, AudioWarp::Tones, "Tones"},
                        {34.28, AudioWarp::Texture, "Texture"},   {34.28, AudioWarp::Complex, "Complex"},
                        {34.28, AudioWarp::ComplexPro, "Complex Pro"}, {240.0, AudioWarp::Beats, "Beats"},
                        {240.0, AudioWarp::ComplexPro, "Complex Pro"}};
  double built = 0.0;
  std::unique_ptr<Rig> rig;
  std::unique_ptr<ProjectLink> link;
  std::mutex pm;
  std::vector<std::function<void()>> posted;
  auto drain = [&] {
    std::vector<std::function<void()>> got;
    {
      std::lock_guard l(pm);
      got.swap(posted);
    }
    for (auto& f : got) f();
  };
  for (const Case& cs : cases) {
    if (built != cs.seconds) {
      if (rig) rig->ctx.waveforms().setClipRenderer({});
      link.reset();
      rig.reset();  // (before the next one: both use one folder)
      rig = std::make_unique<Rig>("pq_clip_waves_brv", cs.seconds);
      link = makeLink(rig->ctx.doc());
      rig->ctx.setUiPoster([&](std::function<void()> fn) {
        std::lock_guard l(pm);
        posted.push_back(std::move(fn));
      });
      rig->ctx.waveforms().setClipRenderer(app::clipWaveSource(*link), [&] { return app::clipWaveConfig(*link); });
      built = cs.seconds;
    }
    Rig& r = *rig;
    r.warp(cs.mode, 1400.0);
    // The view shows 4 s in the middle of the clip.
    const TempoMap& tm = r.ctx.doc()->timeline->tempoMap;
    const AudioClip c0 = r.audio();
    views::RenderFocus focus;
    focus.from = static_cast<Ticks>(tm.secondsToTicks(tm.ticksToSeconds(c0.start) + cs.seconds / 2 - 2.0));
    focus.to = static_cast<Ticks>(tm.secondsToTicks(tm.ticksToSeconds(c0.start) + cs.seconds / 2 + 2.0));
    const int64_t s0 = tm.ticksToSamples(c0.start, 48000.0);
    const int64_t fa = tm.ticksToSamples(focus.from, 48000.0) - s0, fb = tm.ticksToSamples(focus.to, 48000.0) - s0;
    struct Times {
      double view = 0, whole = 0;
      uint64_t parts = 0;
    };
    auto edit = [&](double cents) {
      r.apply(ops::setAudioClipTranspose(*r.ctx.doc(), std::span<const ClipRef>(&r.clip, 1), AudioTranspose{TransposeUnit::Cents, cents, 0, tuning::Rational(1)}));
      const uint64_t parts0 = r.ctx.waveforms().renderParts();
      const auto t0 = std::chrono::steady_clock::now();
      Times t;
      for (;;) {
        drain();
        const uint64_t key = views::clipRenderKey(*r.ctx.doc(), r.track, r.audio());
        const views::RenderedLookup l = r.ctx.waveforms().rendered(r.ctx.doc(), r.clip, r.audio(), key, &focus);
        const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        const bool whole = l.wave != nullptr && !l.stale;
        bool view = whole;
        if (!view && l.partial != nullptr)
          for (const auto& [a, b] : l.partial->done) view = view || (a <= fa && b >= fb);
        if (view && t.view == 0) t.view = ms;
        if (whole || ms > 120000.0) {
          t.whole = ms;
          t.parts = r.ctx.waveforms().renderParts() - parts0;
          return t;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
      }
    };
    (void)edit(1300.0);
    const Times idle = edit(1200.0);
    std::atomic<bool> stop{false};
    std::vector<std::thread> busy;
    for (unsigned i = 0; i < std::thread::hardware_concurrency(); ++i)
      busy.emplace_back([&] {
        volatile double x = 0;
        while (!stop.load(std::memory_order_relaxed)) x = x + 1.0;
      });
    const Times loaded = edit(1100.0);
    stop = true;
    for (auto& t : busy) t.join();
    MESSAGE(std::to_string(static_cast<int>(cs.seconds)) << " s " << std::string(cs.name) << ": edit -> 4 s in view right " << idle.view << " ms, whole clip " << idle.whole << " ms ("
                       << idle.parts << " parts); with every core busy " << loaded.view << " / " << loaded.whole << " ms");
    CHECK(idle.view <= idle.whole);
  }
  if (rig) rig->ctx.waveforms().setClipRenderer({});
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
