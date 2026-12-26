// TX.spectrum: the analysis feed (input / output / measured response from a 4-channel tap; silence; watching; hidden),
// the reusable spectrum plot (silence draws nothing; what it draws follows the style), the Spectrum face (its feed from
// the host's source, polled while it moves, letting go when its host is hidden), the scenes device-meta-spectrum and
// project-meta-spectrum, and the UI frame cost of 8 displays.

#include <doctest/doctest.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <complex>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include "../../src/views/src/meta/faces.h"  // VZ.1: the Spectrum face's style (tests)
#include "../ui/golden_check.h"
#include "pq/document/devices.h"
#include "pq/document/meta.h"
#include "pq/document/modules.h"
#include "pq/document/modules_imager.h"
#include "pq/meta/user_defaults.h"
#include "pq/meta/spectrum.h"
#include "pq/ui/colormap.h"
#include "pq/ui/draw_list.h"
#include "pq/ui/face_painter.h"
#include "pq/ui/image.h"
#include "pq/ui/theme.h"
#include "pq/views/devices/analysis.h"
#include "pq/views/devices/analysis.h"
#include "pq/views/devices/spectrum_plot.h"
#include "pq/views/meta/meta_face.h"
#include "pq/views/view_scenes.h"

using namespace pq;
using namespace pq::views;
using namespace pq::views::devices;
using namespace pq::ui;

namespace {

constexpr double kPi = 3.14159265358979323846;

const doc::DeviceLibrary& library() {
  static std::unique_ptr<doc::DeviceLibrary> lib = [] {
    auto r = doc::loadDeviceLibrary(std::string(PQ_TEST_DATA_DIR) + "/../stdlib");
    REQUIRE_MESSAGE(r.ok(), (r.ok() ? std::string() : r.error().message));
    return std::move(*r);
  }();
  return *lib;
}

void checkScene(const std::string& name) {
  uint32_t w = 0, h = 0;
  viewSceneDefaultSize(name, w, h);
  GpuOptions o;
  o.validation = true;
  auto img = renderViewScene(name, {}, w, h, {}, o, &library());
  REQUIRE_MESSAGE(img.ok(), (img.ok() ? "" : img.error().message));
  auto ref = readPng(std::string(PQ_TEST_DATA_DIR) + "/views/golden/" + name + ".png");
  if (!ref) {
    (void)writePng(name + ".actual.png", *img);
    FAIL_CHECK("no golden " << name << ": wrote " << name << ".actual.png");
    return;
  }
  ImageDiff d;
  CHECK(pq::ui::test::matchesGolden(name, *img, *ref, true, &d));
  MESSAGE(name << ": " << pq::ui::test::describe(d));
}

// A deterministic white noise block.
struct Noise {
  uint32_t s = 0x2468ACEu;
  float next(float a) {
    s = s * 1664525u + 1013904223u;
    return a * (static_cast<float>(s >> 8) / 8388608.0f - 1.0f);
  }
};

// Writes `seconds` of a 4-channel tap block by block: input = noise · inAmp, output = f(input).
template <class F>
void writeTap(TapRing& tap, double seconds, F f, float inAmp = 0.3f, Noise* n = nullptr) {
  static Noise shared;
  Noise& nz = n != nullptr ? *n : shared;
  std::vector<float> x(512), y(512);
  for (uint32_t b = 0; b < static_cast<uint32_t>(seconds * 48000.0 / 512.0); ++b) {
    for (uint32_t i = 0; i < 512; ++i) {
      x[i] = nz.next(inAmp);
      y[i] = f(x[i]);
    }
    const float* ch[4] = {x.data(), x.data(), y.data(), y.data()};
    tap.write(ch, 4, 512);
  }
}

uint32_t nearestPoint(const SpectrumFeed& f, float hz) {
  uint32_t best = 0;
  for (uint32_t p = 1; p < f.config().points; ++p)
    if (std::fabs(std::log(f.pointHz(p) / hz)) < std::fabs(std::log(f.pointHz(best) / hz))) best = p;
  return best;
}

}  // namespace

TEST_CASE("analysis feed: a 4-channel tap gives the input, the output and the measured response when wanted") {
  TapRing tap(4, 32768, 1024);
  dsp::SpectrumConfig sc;
  SpectrumFeed feed(tap, sc, SpectrumFeed::Manual{});
  CHECK(feed.hasInput());
  feed.acquire(kWantOutput);  // output only: no response computed
  writeTap(tap, 0.5, [](float x) { return 0.5f * x; });
  feed.step(1.0);
  SpectrumSnapshot s;
  bool settled = false;
  feed.snapshot(0, s, settled);
  CHECK(s.out.size() == sc.points);
  CHECK(s.response.empty());
  CHECK(s.in.empty());
  // Wanting the response (and the input): a −6 dB device reads −6 dB where the input has energy.
  feed.acquire(kWantInput | kWantResponse);
  for (int k = 0; k < 8; ++k) {
    writeTap(tap, 0.25, [](float x) { return 0.5f * x; });
    feed.step(1.5 + 0.25 * k);
  }
  const uint64_t seq = feed.snapshot(0, s, settled);
  CHECK(seq > 0);
  REQUIRE(s.response.size() == sc.points);
  REQUIRE(s.confidence.size() == sc.points);
  REQUIRE(s.in.size() == sc.points);
  float worst = 0.0f;
  uint32_t shown = 0;
  for (uint32_t p = 0; p < sc.points; ++p) {
    if (feed.pointHz(p) < 50.0f || feed.pointHz(p) > 20000.0f || s.confidence[p] < 0.99f) continue;
    ++shown;
    worst = std::max(worst, std::fabs(s.response[p] + 6.0206f));
  }
  CHECK(shown > sc.points / 2);
  CHECK(worst < 0.1f);
  // The output's level sits 6 dB under the input's.
  const uint32_t p1k = nearestPoint(feed, 1000.0f);
  CHECK(s.in[p1k] - s.out[p1k] == doctest::Approx(6.02).epsilon(0.05));
  feed.release(kWantInput | kWantResponse);
  feed.release(kWantOutput);
}

TEST_CASE("analysis feed: silence shows no response and settles; a watched feed wakes its displays when sound comes") {
  TapRing tap(4, 32768, 1024);
  dsp::SpectrumConfig sc;
  SpectrumFeed feed(tap, sc, SpectrumFeed::Manual{});
  feed.setWatch(true);
  int posts = 0;
  feed.setWakePost([&] { ++posts; });
  int woken = 0;
  feed.addWaker(&woken, [&] { ++woken; });
  feed.acquire(kWantOutput | kWantResponse);
  // Silence flowing (an engine block of zeros): nothing confident, levels at the floor, settled.
  double now = 1.0;
  for (int k = 0; k < 40; ++k) {
    writeTap(tap, 0.1, [](float) { return 0.0f; }, 0.0f);
    feed.step(now += 0.1);
  }
  SpectrumSnapshot s;
  bool settled = false;
  feed.snapshot(0, s, settled);
  CHECK(settled);
  for (const float c : s.confidence) CHECK(c == 0.0f);
  const uint64_t hops = feed.hopsAnalysed();
  // Still silent: nothing is analysed at all (the zeros are skipped).
  writeTap(tap, 0.5, [](float) { return 0.0f; }, 0.0f);
  feed.step(now += 0.5);
  CHECK(feed.hopsAnalysed() == hops);
  CHECK(posts == 0);
  // Sound: the feed leaves rest and posts one wake (the UI thread then runs the wakers).
  writeTap(tap, 0.2, [](float x) { return x; });
  feed.step(now += 0.2);
  feed.snapshot(0, s, settled);
  CHECK_FALSE(settled);
  CHECK(posts == 1);
  feed.runWakers();
  CHECK(woken == 1);
  feed.removeWaker(&woken);
  feed.release(kWantOutput | kWantResponse);
  CHECK_FALSE(tap.wanted());
}

TEST_CASE("analysis feed: unrelated input and output (a generator) show no response") {
  TapRing tap(4, 32768, 1024);
  dsp::SpectrumConfig sc;
  SpectrumFeed feed(tap, sc, SpectrumFeed::Manual{});
  feed.acquire(kWantResponse);
  Noise other;
  other.s = 0x13579BDu;
  for (int k = 0; k < 12; ++k) {
    writeTap(tap, 0.25, [&](float) { return other.next(0.3f); });
    feed.step(1.0 + 0.25 * k);
  }
  SpectrumSnapshot s;
  bool settled = false;
  feed.snapshot(0, s, settled);
  uint32_t shown = 0;
  for (const float c : s.confidence) shown += c > 0.0f ? 1 : 0;
  CHECK(shown <= sc.points / 100);
  feed.release(kWantResponse);
}

// BR22.F (ticket 21-30-26): audio arrives in 512-frame buffers, the worker looks every 1/60 s, the display draws at 60 Hz:
// the newest hop repeats on a third of the frames and jumps two or three hops on others. What is drawn must move by the
// same amount every frame (here: a tone whose level rises steadily, with no display smoothing to hide a step).
TEST_CASE("spectrum plot (BR22.F): every display frame shows its own moment of the stream, whatever the buffers and the worker do") {
  for (const uint32_t buffer : {256u, 512u, 1024u, 2048u}) {
    CAPTURE(buffer);
    TapRing tap(2, 32768, 1024);
    dsp::SpectrumConfig sc;
    sc.attackMs = sc.releaseMs = 1.0f;
    SpectrumFeed feed(tap, sc, SpectrumFeed::Manual{});
    SpectrumPlot plot;
    SpectrumPlotStyle st;
    st.easeSeconds = 0.0f;
    plot.setStyle(st);
    plot.setFeed(&feed, [] {});
    uint64_t written = 0;
    double nextStep = 100.003;
    std::vector<float> x(buffer);
    std::vector<double> moves;
    float last = 0.0f;
    for (int f = 0; f < 180; ++f) {
      const double now = 100.0 + f / 60.0;
      for (double t = now - 1.0 / 60.0; t < now; t += 0.0005) {  // the audio callbacks and the worker, in time order
        while (static_cast<double>(written + buffer) / 48000.0 <= t - 99.9) {
          for (uint32_t i = 0; i < buffer; ++i, ++written) {
            const double s = static_cast<double>(written) / 48000.0;
            x[i] = static_cast<float>(std::pow(10.0, (-60.0 + 12.0 * s) / 20.0) * std::sin(6.283185307179586 * 3000.0 * s));
          }
          const float* ch[2] = {x.data(), x.data()};
          tap.write(ch, 2, buffer);
        }
        if (t >= nextStep) {
          feed.step(t);
          nextStep += 0.0173;
        }
      }
      plot.frame(now, true);
      const float at = plot.levelAt(3000.0f);
      if (f > 90) moves.push_back(at - last);
      last = at;
    }
    double mean = 0.0;
    for (const double m : moves) mean += m / static_cast<double>(moves.size());
    CHECK(mean == doctest::Approx(12.0 / 60.0).epsilon(0.05));  // the stream's own pace
    const auto [lo, hi] = std::minmax_element(moves.begin(), moves.end());
    CHECK(*lo > 0.6 * mean);
    CHECK(*hi < 1.4 * mean);
  }
}

TEST_CASE("spectrum playhead (BR22.F): stops on the newest hop, never goes back, catches up after a stall") {
  SpectrumPlayhead h;
  double t = h.advance(1.0, 5.0);
  CHECK(t == 5.0);
  double now = 1.0;
  for (int i = 0; i < 30; ++i) CHECK(h.advance(now += 1.0 / 60.0, 5.0) == 5.0);
  double before = 5.0;
  for (int i = 0; i < 60; ++i) {
    const double at = h.advance(now += 1.0 / 60.0, 5.0 + (i + 1) / 60.0);
    CHECK(at >= before);
    CHECK(at <= 5.0 + (i + 1) / 60.0);
    before = at;
  }
  CHECK(h.advance(now += 1.0 / 60.0, 9.0) == doctest::Approx(9.0 - h.delay()));  // seconds behind: at once
  for (int i = 0; i < 12; ++i) t = h.advance(now += 1.0 / 60.0, 9.0);
  CHECK(t == 9.0);  // no more hops: the last one is reached
}

TEST_CASE("analysis hub: one watched feed per device tap; a new tap supersedes; no tap, no feed") {
  auto tapA = std::make_shared<TapRing>(4, 16384, 1024);
  std::shared_ptr<TapRing> current = tapA;
  int posted = 0;
  AnalysisHub hub([&](doc::DeviceId d) { return d.value == 7 ? current : nullptr; }, 48000.0,
                  [&](std::function<void()> f) {
                    ++posted;
                    f();
                  });
  CHECK(hub.feed(doc::DeviceId{3}) == nullptr);
  SpectrumFeed* f = hub.feed(doc::DeviceId{7});
  REQUIRE(f != nullptr);
  CHECK(f->watching());
  CHECK(hub.feed(doc::DeviceId{7}) == f);
  f->acquire();
  current = std::make_shared<TapRing>(4, 16384, 1024);  // the device's slot was given a new tap
  SpectrumFeed* g = hub.feed(doc::DeviceId{7});
  REQUIRE(g != nullptr);
  CHECK(g != f);
  f->release();  // the old feed goes once nobody holds it
  CHECK(hub.feed(doc::DeviceId{7}) == g);
}

// VS.0: 192 kHz ran 375 analyses a second.
TEST_CASE("analysis hub: at most 240 analyses a second at any rate; the fall after a tone takes the same time") {
  for (const double sr : {44100.0, 48000.0, 96000.0}) CHECK(AnalysisHub::config(sr).hop == 512);
  for (const double sr : {176400.0, 192000.0}) CHECK(sr / AnalysisHub::config(sr).hop <= 240.0);
  constexpr double sr = 192000.0;
  dsp::SpectrumConfig capped = AnalysisHub::config(sr), every = capped;
  every.hop = 512;
  dsp::SpectrumAnalyzer a(capped), b(every);
  std::vector<float> x(static_cast<size_t>(sr / 2));
  for (size_t i = 0; i < x.size(); ++i) x[i] = static_cast<float>(0.5 * std::sin(2.0 * kPi * 1000.0 * static_cast<double>(i) / sr));
  (void)a.push(x.data(), static_cast<uint32_t>(x.size()));
  (void)b.push(x.data(), static_cast<uint32_t>(x.size()));
  auto top = [](const dsp::SpectrumAnalyzer& s) { return *std::max_element(s.levelsDb().begin(), s.levelsDb().end()); };
  CHECK(std::fabs(top(a) + 6.02f) < 0.5f);
  CHECK(std::fabs(top(a) - top(b)) < 0.1f);
  std::fill(x.begin(), x.end(), 0.0f);
  (void)a.push(x.data(), static_cast<uint32_t>(0.3 * sr));
  (void)b.push(x.data(), static_cast<uint32_t>(0.3 * sr));
  MESSAGE("0.3 s after the tone: " << top(a) << " dB, analysed every hop of 512: " << top(b));
  CHECK(top(b) < -20.0f);
  CHECK(std::fabs(top(a) - top(b)) < 1.5f);
}

TEST_CASE("spectrum plot: silence draws no curve; the measured response draws where it is confident") {
  auto theme = loadTheme(defaultThemePath());
  REQUIRE(theme.ok());
  const uint32_t P = 256;
  SpectrumSnapshot s;
  s.out.assign(P, -140.0f);
  s.peaks.assign(P, -140.0f);
  SpectrumPlot plot;
  SpectrumPlotStyle st;
  st.peaks = true;
  st.response = true;
  plot.setStyle(st);
  plot.setShownForTest(s, static_cast<float>(P));
  DrawList dl;
  dl.reset(800, 400);
  const Rect r{10, 10, 610, 210};
  const SpectrumAxis ax{r.x0, r.x1};
  plot.paintSpectrum(dl, r, ax, 1.0f);
  plot.paintResponse(dl, r, ax, 1.0f);
  CHECK(dl.vtxCurrentIdx() == 0);  // nothing at the floor, no response known
  // A signal and a confident response: both draw.
  for (uint32_t p = 0; p < P; ++p) s.out[p] = -30.0f;
  s.response.assign(P, 3.0f);
  s.confidence.assign(P, 1.0f);
  plot.setShownForTest(s, static_cast<float>(P));
  plot.paintSpectrum(dl, r, ax, 1.0f);
  const uint32_t afterSpectrum = dl.vtxCurrentIdx();
  CHECK(afterSpectrum > 0);
  plot.paintResponse(dl, r, ax, 1.0f);
  CHECK(dl.vtxCurrentIdx() > afterSpectrum);
  CHECK(plot.levelAt(1000.0f) == doctest::Approx(-30.0f));
  float conf = 0.0f;
  CHECK(plot.responseAt(1000.0f, &conf) == doctest::Approx(3.0f));
  CHECK(conf == doctest::Approx(1.0f));
  // A response with no confidence draws nothing more.
  s.confidence.assign(P, 0.0f);
  plot.setShownForTest(s, static_cast<float>(P));
  const uint32_t before = dl.vtxCurrentIdx();
  plot.paintResponse(dl, r, ax, 1.0f);
  CHECK(dl.vtxCurrentIdx() == before);
}

TEST_CASE("spectrum face: reads its host's feed, polls while it moves, lets go when its host stops painting it") {
  auto theme = loadTheme(defaultThemePath());
  REQUIRE(theme.ok());
  std::unique_ptr<MetaFace> face = makeFace(meta::spectrumType());
  REQUIRE(face != nullptr);
  REQUIRE(face->wantsAnalysis());
  double clock = 10.0;

  static double* gClock = nullptr;
  gClock = &clock;
  MetaFace::setClock(+[]() -> double { return *gClock; });
  face->bind(nullptr, nullptr);
  CHECK(face->voices() == nullptr);  // no source: drawn as its grid
  TapRing tap(4, 32768, 1024);
  dsp::SpectrumConfig sc;
  SpectrumFeed feed(tap, sc, SpectrumFeed::Manual{});
  SpectrumFeed* source = nullptr;  // the tap appears later (the unit compiles)
  int wakes = 0;
  face->setAnalysis([&] { return source; }, [&] { ++wakes; });
  REQUIRE(face->voices() != nullptr);
  CHECK(face->pollVoices());  // no feed yet: a repaint that asks again
  CHECK_FALSE(tap.wanted());
  source = &feed;
  FaceEnv env;
  env.theme = &*theme;
  env.uiScale = 1.0f;
  DrawList dl;
  dl.reset(800, 400);
  FacePainter p(dl, {{10.0f, 10.0f}, 1.5f});
  face->paintLive(p, env);  // shown: holds the feed
  CHECK(tap.wanted());
  writeTap(tap, 0.3, [](float x) { return x; });
  feed.step(1.0);
  CHECK(face->pollVoices());  // new levels
  CHECK(face->animating());
  // Its host hides it (no more paints): after one unanswered repaint it lets go of the feed.
  clock += 1.0;
  CHECK(face->pollVoices());  // the probe: asks for a repaint
  clock += 0.1;
  CHECK_FALSE(face->pollVoices());
  CHECK_FALSE(tap.wanted());
  MetaFace::setClock(nullptr);
}

// BR.U: the readout grid polls a face 30 times a second (Preferences → Display); PQ Meter's curve moves with the
// display. While its levels move and the plot is large enough for that to show, the face steps its ease every displayed
// frame on its own clock (Face::update / nextWake) — no analysis, a pass over the eased arrays — and repaints only what
// can be seen moving: a steady tone and silence repaint nothing, a small plot keeps the readout rate.
TEST_CASE("spectrum face: BR.U — the curve eases every displayed frame while it moves; steady or silent repaints nothing") {
  auto theme = loadTheme(defaultThemePath());
  REQUIRE(theme.ok());
  static double gNow = 0.0;
  gNow = 50.0;
  MetaFace::setClock(+[]() -> double { return gNow; });
  struct Host final : FaceHost {
    int asks = 0;
    ui::Widget* hostWidget() noexcept override { return nullptr; }
    void faceNeedsUpdate(Face&) noexcept override { ++asks; }
  };
  struct Counts {
    int polls = 0, pollRepaints = 0, steps = 0, stepRepaints = 0;
    double stepUs = 0.0, paintUs = 0.0;
  };
  constexpr double kDisplayHz = 120.0, kReadoutHz = 30.0;
  for (const float scale : {2.0f, 0.5f}) {  // a plot 448 px across; one 112 px across (under kSmoothMinPx)
    CAPTURE(scale);
    TapRing tap(4, 32768, 1024);  // (before the face: it holds the feed until it is destroyed)
    SpectrumFeed feed(tap, AnalysisHub::config(48000.0), SpectrumFeed::Manual{});
    Host host;
    std::unique_ptr<MetaFace> face = makeFace(meta::spectrumType());
    REQUIRE(face != nullptr);
    face->bind(nullptr, nullptr);
    face->attach(&host);
    face->setAnalysis([&] { return &feed; }, [] {});
    FaceEnv env;
    env.theme = &*theme;
    env.uiScale = 1.0f;
    DrawList dl;
    auto paint = [&] {
      dl.reset(1000, 600);
      FacePainter p(dl, {{10.0f, 10.0f}, scale});
      face->paintLive(p, env);
    };
    paint();
    uint64_t at = 0;
    Noise nz;
    // `seconds` of displayed frames: the audio of each, the analysis, the readout poll every fourth, the face's own
    // step when it is due; a repaint paints (as the host would).
    auto run = [&](double seconds, int kind) {  // 0: noise swelling 3 times a second, 1: a steady 1 kHz tone, 2: silence
      Counts c;
      std::vector<double> stepT, paintT;
      const int frames = static_cast<int>(seconds * kDisplayHz);
      std::vector<float> x(400);
      for (int f = 0; f < frames; ++f) {
        for (uint32_t i = 0; i < 400; ++i, ++at) {
          const double t = static_cast<double>(at) / 48000.0;
          x[i] = kind == 0   ? nz.next(static_cast<float>(0.02 + 0.4 * std::fabs(std::sin(2.0 * kPi * 1.5 * t))))
                 : kind == 1 ? static_cast<float>(0.3 * std::sin(2.0 * kPi * 1000.0 * t))
                             : 0.0f;
        }
        const float* ch[4] = {x.data(), x.data(), x.data(), x.data()};
        tap.write(ch, 4, 400);
        gNow += 1.0 / kDisplayHz;
        feed.step(gNow);
        bool repaint = false;
        // (The hosts poll on the readout grid while the face is live; sound on its tap wakes them: here each run's start.)
        if (f % static_cast<int>(kDisplayHz / kReadoutHz) == 0 && (face->animating() || f == 0)) {
          ++c.polls;
          if (face->pollVoices()) ++c.pollRepaints, repaint = true;
        }
        if (face->nextWake() <= gNow) {
          ++c.steps;
          const auto t0 = std::chrono::steady_clock::now();
          const bool moved = face->update(gNow);
          stepT.push_back(std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - t0).count());
          if (moved) ++c.stepRepaints, repaint = true;
        }
        if (repaint || f % 12 == 0) {  // (a host showing it paints it now and then anyway: here 10 times a second)
          const auto t0 = std::chrono::steady_clock::now();
          paint();
          paintT.push_back(std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - t0).count());
        }
      }
      std::sort(stepT.begin(), stepT.end());
      std::sort(paintT.begin(), paintT.end());
      c.stepUs = stepT.empty() ? 0.0 : stepT[stepT.size() / 2];
      c.paintUs = paintT.empty() ? 0.0 : paintT[paintT.size() / 2];
      return c;
    };
    (void)run(0.5, 0);
    const Counts moving = run(1.0, 0);
    MESSAGE("scale " << scale << ", levels moving, 1 s at " << kDisplayHz << " Hz: " << moving.pollRepaints << " / " << moving.polls
                     << " polls repainted, " << moving.stepRepaints << " / " << moving.steps << " own steps repainted; a step "
                     << moving.stepUs << " us, a paint " << moving.paintUs << " us (medians)");
    if (scale >= 1.0f) {
      CHECK(host.asks >= 1);
      CHECK(spectrumSmooth(*face));
      // Every displayed frame moved the curve: the readout's 30 a second and the frames between them.
      CHECK(moving.pollRepaints + moving.stepRepaints >= 100);
      CHECK(moving.stepRepaints >= 80);
    } else {
      CHECK(host.asks == 0);  // too small for it to show: the readout rate
      CHECK_FALSE(spectrumSmooth(*face));
      CHECK(moving.steps == 0);
      CHECK(moving.pollRepaints >= 20);
    }
    // A steady tone: the levels arrive, then nothing moves — new analysis frames with the same levels repaint nothing,
    // and the face's own clock stops.
    (void)run(9.0, 1);  // (the peak line holds 1.5 s, then falls 12 dB a second to the tone's own skirts)
    const Counts steady = run(1.0, 1);
    MESSAGE("scale " << scale << ", a steady tone, 1 s: " << steady.pollRepaints << " polls and " << steady.stepRepaints << " of " << steady.steps
                     << " own steps repainted");
    CHECK(steady.pollRepaints + steady.stepRepaints == 0);
    CHECK(steady.steps == 0);
    CHECK_FALSE(spectrumSmooth(*face));
    CHECK(std::isinf(face->nextWake()));
    // Silence: the curve falls to the floor, then rests; the feed settles and the face asks for nothing more.
    (void)run(9.0, 2);
    const Counts silent = run(1.0, 2);
    CHECK(silent.pollRepaints + silent.stepRepaints == 0);
    CHECK(silent.steps == 0);
    CHECK_FALSE(face->animating());
    CHECK(std::isinf(face->nextWake()));
  }
  MetaFace::setClock(nullptr);
}

namespace {
// VZ.1: an instance's data, as the document keeps it (one step per write outside a gesture).
class SpectrumData final : public MetaTarget {
public:
  const meta::Type* targetType() const noexcept override { return &meta::spectrumType(); }
  double value(size_t) const override { return 0.0; }
  void begin(const char*) override { gesture_ = true; }
  void set(size_t, double) override {}
  void end() override {
    gesture_ = false;
    ++steps;
  }
  void cancel() override { gesture_ = false; }
  void reset(size_t) override {}
  meta::DataPtr data() const override { return data_ ? data_ : MetaTarget::data(); }
  void setData(meta::DataPtr d) override {
    data_ = std::move(d);
    if (!gesture_) ++steps;
  }
  int steps = 0;
  meta::DataPtr data_;

private:
  bool gesture_ = false;
};
}  // namespace

TEST_CASE("spectrum face: SET — DISPLAY options reach the plot, ANALYSIS the feed; SAVE DEFAULT seeds new instances") {
  auto theme = loadTheme(defaultThemePath());
  REQUIRE(theme.ok());
  TapRing tap(4, 32768, 1024);  // (before the face: it holds the feed until it is destroyed)
  SpectrumFeed feed(tap, AnalysisHub::config(48000.0), SpectrumFeed::Manual{});
  std::unique_ptr<MetaFace> face = makeFace(meta::spectrumType());
  REQUIRE(face != nullptr);
  auto owned = std::make_unique<SpectrumData>();
  SpectrumData* t = owned.get();
  face->bind(std::move(owned), nullptr);
  face->setAnalysis([&] { return &feed; }, [] {});
  FaceEnv env;
  env.theme = &*theme;
  env.uiScale = 1.0f;
  DrawList dl;
  auto paint = [&] {
    dl.reset(800, 400);
    FacePainter p(dl, {{10.0f, 10.0f}, 2.0f});
    face->paintLive(p, env);
  };
  paint();
  CHECK(feed.tuning() == SpectrumTuning{});  // the factory options are the hub's analysis
  auto find = [&](int32_t part) {  // the centre of a part, through hitTest
    float sx = 0.0f, sy = 0.0f;
    int n = 0;
    for (float y = 0.0f; y < 150.0f; y += 0.5f)
      for (float x = 0.0f; x < 500.0f; x += 0.5f)  // (BR.ui: the sheet opens right of the face)
        if (face->hitTest({x, y}, 2.0f) == part) {
          sx += x;
          sy += y;
          ++n;
        }
    REQUIRE_MESSAGE(n > 0, "part " << part);
    return Vec2{sx / static_cast<float>(n), sy / static_cast<float>(n)};
  };
  auto ev = [&](FacePointer::Kind k, Vec2 at, uint8_t clicks = 1) {
    FacePointer e;
    e.kind = k;
    e.button = PointerButton::Left;
    e.local = at;
    e.device = {at.x * 2.0f, at.y * 2.0f};
    e.pxPerUnit = 2.0f;
    e.clicks = clicks;
    return face->onPointer(e);
  };
  CHECK(ev(FacePointer::Kind::Down, find(3)));  // SET
  paint();
  // DISPLAY (the tab it opens on): Peak line, Floor, … — drag Floor down 40 px: one step, the plot's floor.
  const Vec2 floorRow = find(101);
  CHECK(ev(FacePointer::Kind::Down, floorRow));
  CHECK(face->dragging());
  CHECK(ev(FacePointer::Kind::Move, {floorRow.x, floorRow.y + 20.0f}));
  CHECK(ev(FacePointer::Kind::Up, {floorRow.x, floorRow.y + 20.0f}));
  CHECK(t->steps == 1);
  REQUIRE(t->data_ != nullptr);
  const meta::DataValue* fl = t->data_->field("floor");
  REQUIRE(fl != nullptr);
  CHECK(fl->number < -78.0);
  SpectrumPlotStyle st;
  REQUIRE(spectrumStyle(*face, st));
  CHECK(st.floorDb == doctest::Approx(fl->number));
  CHECK(feed.tuning() == SpectrumTuning{});  // a display option leaves the analysis alone
  // ANALYSIS: Window 2048 → dragged up; Smoothing clicked to 1/24 octave: the feed's tuning.
  CHECK(ev(FacePointer::Kind::Down, find(90)));
  const Vec2 fftRow = find(100);
  CHECK(ev(FacePointer::Kind::Down, fftRow));
  CHECK(ev(FacePointer::Kind::Move, {fftRow.x, fftRow.y - 60.0f}));
  CHECK(ev(FacePointer::Kind::Up, {fftRow.x, fftRow.y - 60.0f}));
  CHECK(feed.tuning().fftSize > 2048u);
  CHECK(ev(FacePointer::Kind::Down, find(102)));
  CHECK(feed.tuning().smoothingOct == doctest::Approx(1.0f / 24.0f));
  writeTap(tap, 1.0, [](float x) { return 0.5f * x; });  // (the 8192 window · 4 below 500 Hz fills first)
  CHECK(feed.step(1.0) > 0);  // the worker remakes its analysers with the tuning and runs them
  // SAVE DEFAULT: the store holds these options; a new instance starts from them; existing data is untouched.
  CHECK(meta::userDefaultData("spectrum") == nullptr);
  CHECK(ev(FacePointer::Kind::Down, find(92)));
  const meta::DataPtr saved = meta::userDefaultData("spectrum");
  REQUIRE(saved != nullptr);
  CHECK(*saved == *t->data_);
  const doc::MetaInstance fresh = doc::defaultMetaInstance(meta::spectrumType());
  REQUIRE(fresh.data != nullptr);
  CHECK(*fresh.data == *saved);
  // … and so does a module placed from the catalog (moduleBlocks: the node menu, the browser, the Create menu; M4).
  {
    const doc::BlockSet blocks = doc::moduleBlocks(doc::ModuleKind::Spectrum);
    const doc::MetaInstance* placed = nullptr;
    for (const doc::DevicePtr& d : blocks.devices)
      if (d->patch == std::string(doc::kMetaDevicePrefix) + "spectrum") placed = d->metaAt("");
    REQUIRE(placed != nullptr);
    REQUIRE(placed->data != nullptr);
    CHECK(*placed->data == *saved);
  }
  // RESET: the factory options (the saved default stays).
  const int before = t->steps;
  CHECK(ev(FacePointer::Kind::Down, find(93)));
  CHECK(t->steps == before + 1);
  CHECK(t->data_->fields.empty());
  CHECK(feed.tuning() == SpectrumTuning{});
  CHECK(meta::userDefaultData("spectrum") != nullptr);
  meta::setUserDefaultData("spectrum", nullptr);
  const doc::MetaInstance plain = doc::defaultMetaInstance(meta::spectrumType());
  REQUIRE(plain.data != nullptr);
  CHECK(plain.data->fields.empty());
}

TEST_CASE("spectrum face: VZ.2 — scale, range and the average reach the feed; a Custom stop halts at its neighbour") {
  auto theme = loadTheme(defaultThemePath());
  REQUIRE(theme.ok());
  TapRing tap(4, 32768, 1024);
  SpectrumFeed feed(tap, AnalysisHub::config(48000.0), SpectrumFeed::Manual{});
  std::unique_ptr<MetaFace> face = makeFace(meta::spectrumType());
  REQUIRE(face != nullptr);
  auto owned = std::make_unique<SpectrumData>();
  SpectrumData* t = owned.get();
  face->bind(std::move(owned), nullptr);
  face->setAnalysis([&] { return &feed; }, [] {});
  FaceEnv env;
  env.theme = &*theme;
  env.uiScale = 1.0f;
  DrawList dl;
  auto paint = [&] {
    dl.reset(800, 400);
    FacePainter p(dl, {{10.0f, 10.0f}, 2.0f});
    face->paintLive(p, env);
  };
  paint();
  auto find = [&](int32_t part) {
    float sx = 0.0f, sy = 0.0f;
    int n = 0;
    for (float y = 0.0f; y < 150.0f; y += 0.5f)
      for (float x = 0.0f; x < 500.0f; x += 0.5f)
        if (face->hitTest({x, y}, 2.0f) == part) {
          sx += x;
          sy += y;
          ++n;
        }
    REQUIRE_MESSAGE(n > 0, "part " << part);
    return Vec2{sx / static_cast<float>(n), sy / static_cast<float>(n)};
  };
  auto ev = [&](FacePointer::Kind k, Vec2 at, uint8_t clicks = 1, ui::Mods mods = 0) {
    FacePointer e;
    e.kind = k;
    e.button = PointerButton::Left;
    e.local = at;
    e.device = {at.x * 2.0f, at.y * 2.0f};
    e.pxPerUnit = 2.0f;
    e.clicks = clicks;
    e.mods = mods;
    return face->onPointer(e);
  };
  CHECK(ev(FacePointer::Kind::Down, find(3)));  // SET
  paint();
  // ANALYSIS: … Frequency scale (row 8) → Mel; Average line (row 11) on: the feed's tuning.
  CHECK(ev(FacePointer::Kind::Down, find(90)));
  CHECK(ev(FacePointer::Kind::Down, find(108)));
  CHECK(feed.tuning().scale == dsp::FreqScale::Mel);
  CHECK(ev(FacePointer::Kind::Down, find(111)));
  CHECK(feed.tuning().average);
  writeTap(tap, 1.0, [](float x) { return 0.5f * x; });
  CHECK(feed.step(1.0) > 0);
  SpectrumSnapshot snap;
  bool settled = false;
  (void)feed.snapshot(0, snap, settled);
  CHECK(snap.axis.scale() == dsp::FreqScale::Mel);  // the new axis is what the points are on
  CHECK(snap.average.size() == snap.out.size());
  SpectrumPlotStyle st;
  REQUIRE(spectrumStyle(*face, st));
  CHECK(st.axis.scale() == dsp::FreqScale::Mel);
  CHECK(st.average);
  // DISPLAY: Colormap (row 5) Shift-clicked back from Ice (4) to Custom (10): the stop rows appear; Stop 3 (row 8)
  // dragged far up halts 1 dB under Stop 4 (−20).
  CHECK(ev(FacePointer::Kind::Down, find(91)));
  for (int i = 0; i < 5; ++i) CHECK(ev(FacePointer::Kind::Down, find(105), 1, ui::mod::kShift));
  REQUIRE(spectrumStyle(*face, st));
  CHECK(st.colormap == ui::Gradient::kCustomIndex);
  paint();
  const Vec2 s3 = find(108);
  CHECK(ev(FacePointer::Kind::Down, s3));
  CHECK(ev(FacePointer::Kind::Move, {s3.x, s3.y - 80.0f}));
  CHECK(ev(FacePointer::Kind::Up, {s3.x, s3.y - 80.0f}));
  REQUIRE(t->data_ != nullptr);
  REQUIRE(t->data_->field("s3") != nullptr);
  CHECK(t->data_->field("s3")->number == doctest::Approx(-21.0));
  REQUIRE(spectrumStyle(*face, st));
  CHECK(st.stopsDb[1] == doctest::Approx(-21.0f));
}

TEST_CASE("spectrum plot: VZ.2 — bars paint the columns (no curve, no peaks); the colour window is 0 dBFS-pinned") {
  auto theme = loadTheme(defaultThemePath());
  REQUIRE(theme.ok());
  const uint32_t P = 256;
  SpectrumSnapshot s;
  s.out.assign(P, -30.0f);
  s.peaks.assign(P, -20.0f);
  SpectrumPlot plot;
  SpectrumPlotStyle st;
  st.peaks = true;
  st.draw = SpectrumDraw::Bars;
  plot.setStyle(st);
  plot.setShownForTest(s, static_cast<float>(P));
  DrawList dl;
  dl.reset(800, 400);
  const Rect r{10, 10, 610, 210};
  const SpectrumAxis ax{r.x0, r.x1};
  plot.paintSpectrum(dl, r, ax, 1.0f);
  const uint32_t steps = 600;
  CHECK(dl.vtxCurrentIdx() == (steps - 1) * 4);  // one quad per column, nothing else
  CHECK(dl.indices().size() == (steps - 1) * 6);
  // Ice by level over −80 … 0 dBFS: −30 dB sits 5/8 up the ramp whatever the floor and ceiling (the palette holds
  // 128 levels).
  auto ice = [](float lt) {
    return withAlpha(lutAt(colormapLut(Colormap::Ice), std::floor(lt * 127.0f + 0.5f) / 127.0f), 255);
  };
  CHECK(plot.colourAt(0.5f, -30.0f) == ice(50.0f / 80.0f));
  st.floorDb = -60.0f;
  plot.setStyle(st);
  CHECK(plot.colourAt(0.5f, -30.0f) == ice(50.0f / 80.0f));
  st.colourFollow = true;  // following the scale: −30 is half way up −60 … 0
  plot.setStyle(st);
  CHECK(plot.colourAt(0.5f, -30.0f) == ice(0.5f));
}

TEST_CASE("spectrum meta module: pass-through, a signal tap of request 0") {
  const meta::Type& t = meta::spectrumType();
  CHECK(t.chainInput == 0);
  REQUIRE(t.resources != nullptr);
  const auto req = t.resources({}, {});
  REQUIRE(req.size() == 1);
  CHECK(req[0].kind == meta::ResourceKind::SignalTap);
}

TEST_CASE("render: device-meta-spectrum matches the golden image") { checkScene("device-meta-spectrum"); }

TEST_CASE("render: project-meta-spectrum matches the golden image") { checkScene("project-meta-spectrum"); }

TEST_CASE("spectrum displays: the UI frame of 8 displays (paint of every layer)" * doctest::test_suite("perf")) {
  auto theme = loadTheme(defaultThemePath());
  REQUIRE(theme.ok());
  const uint32_t P = 1024;
  SpectrumSnapshot s;
  s.out.resize(P);
  s.peaks.resize(P);
  s.response.resize(P);
  s.confidence.assign(P, 1.0f);
  for (uint32_t p = 0; p < P; ++p) {
    s.out[p] = -20.0f - 30.0f * static_cast<float>(p) / P + 6.0f * std::sin(0.05f * static_cast<float>(p));
    s.peaks[p] = s.out[p] + 4.0f;
    s.response[p] = 6.0f * std::sin(0.01f * static_cast<float>(p));
  }
  std::vector<std::unique_ptr<SpectrumPlot>> plots;
  for (int i = 0; i < 8; ++i) {
    auto pl = std::make_unique<SpectrumPlot>();
    SpectrumPlotStyle st;
    st.peaks = true;
    st.response = true;
    pl->setStyle(st);
    pl->setShownForTest(s, static_cast<float>(P));
    plots.push_back(std::move(pl));
  }
  DrawList dl;
  PlotText text;  // no text system: the labels' backing pads only
  auto frame = [&] {
    dl.reset(2560, 1440);
    for (int i = 0; i < 8; ++i) {
      const float x = 20.0f + 620.0f * static_cast<float>(i % 4), y = 20.0f + 360.0f * static_cast<float>(i / 4);
      plots[i]->paintAll(dl, {x, y, x + 600.0f, y + 220.0f}, *theme, 2.0f, text);  // a 300 × 110 display at 2x
    }
  };
  for (int i = 0; i < 20; ++i) frame();
  std::vector<double> ms;
  for (int i = 0; i < 200; ++i) {
    const auto t0 = std::chrono::steady_clock::now();
    frame();
    ms.push_back(std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count());
  }
  std::sort(ms.begin(), ms.end());
  MESSAGE("8 spectrum displays (spectrum + peaks + response + grid, 600 x 220 device px each): median " << ms[100] << " ms, p99 "
                                                                                                      << ms[198] << " ms");
#ifdef PQ_OPTIMIZED
  CHECK(ms[100] < 4.0);
#endif
}

// BR.P: the Spectrum's feed — a new tilt keeps the curve (it started again from silence: a floor snapshot at every step
// of a drag), and the channel analysed (PQ Meter's Left / Right / Side; the mid was all the port had).
TEST_CASE("analysis feed: BR.P — a new tilt goes on from the levels shown; the output spectrum's channel") {
  TapRing tap(4, 32768, 1024);
  dsp::SpectrumConfig sc;
  SpectrumFeed feed(tap, sc, SpectrumFeed::Manual{});
  feed.acquire(kWantOutput);
  // Output: the same noise in L and −R (a pure side signal: its mid is silence).
  Noise nz;
  auto write = [&](double seconds) {
    std::vector<float> l(512), r(512), z(512, 0.0f);
    for (uint32_t b = 0; b < static_cast<uint32_t>(seconds * 48000.0 / 512.0); ++b) {
      for (uint32_t i = 0; i < 512; ++i) {
        l[i] = nz.next(0.3f);
        r[i] = -l[i];
      }
      const float* ch[4] = {z.data(), z.data(), l.data(), r.data()};
      tap.write(ch, 4, 512);
    }
  };
  double now = 1.0;
  auto run = [&](double seconds) {
    for (int k = 0; k < static_cast<int>(seconds / 0.25); ++k) {
      write(0.25);
      feed.step(now += 0.25);
    }
  };
  const uint32_t p = nearestPoint(feed, 2000.0f);
  SpectrumSnapshot s;
  bool settled = false;
  run(1.0);
  feed.snapshot(0, s, settled);
  CHECK(s.out[p] <= sc.floorDb + 1.0f);  // the mid of L = −R: nothing
  SpectrumTuning t;
  t.channel = 3;  // side
  feed.setTuning(t);
  run(1.5);
  feed.snapshot(0, s, settled);
  const float side = s.out[p];
  CHECK(side > -70.0f);
  t.channel = 1;  // left: the same level (L alone is the side of this signal)
  feed.setTuning(t);
  run(1.5);
  feed.snapshot(0, s, settled);
  CHECK(s.out[p] == doctest::Approx(side).epsilon(0.05));
  const float left = s.out[p];
  // A new tilt (structural: the analysers are remade): the snapshot published at once is the curve moved by the
  // tilt's difference (2 kHz: + 2 dB for + 2 dB / octave), not the floor.
  t.tiltDbPerOct = sc.tiltDbPerOct + 2.0f;
  feed.setTuning(t);
  feed.step(now += 0.001);  // (nothing new on the tap: the remake alone)
  feed.snapshot(0, s, settled);
  CHECK(s.out[p] == doctest::Approx(left + 2.0f).epsilon(0.03));
  // A new axis starts from silence, as before.
  t.scale = dsp::FreqScale::Linear;
  feed.setTuning(t);
  feed.step(now += 0.001);
  feed.snapshot(0, s, settled);
  CHECK(s.out[p] == sc.floorDb);
}
