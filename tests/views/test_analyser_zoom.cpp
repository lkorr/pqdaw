// BR.P: what an analyser face costs as the canvas zooms in. Every analyser face is painted with a live signal at
// canvas zoom 1, 2, 4.2 and 8 on a 1920 × 1009 canvas (the ticket's window), the face's corner on screen, and what a
// frame costs is COUNTED, not timed: the vertices and indices its paint emits, the bytes it uploads to its textures
// and the textures it makes. A face's cost at zoom 4 – 8 must stay near its cost at zoom 1 — a picture's resolution is
// its data's, not the screen's; geometry denser than the device px is not drawn, and nothing off screen is.

#include <doctest/doctest.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <memory>
#include <string>
#include <vector>

#include "../../src/views/src/meta/faces.h"
#include "pq/meta/band_wave.h"
#include "pq/meta/loudness.h"
#include "pq/meta/oscilloscope.h"
#include "pq/meta/spectrogram.h"
#include "pq/meta/spectrum.h"
#include "pq/meta/stereo.h"
#include "pq/meta/view3d.h"
#include "pq/ui/draw_list.h"
#include "pq/ui/face_painter.h"
#include "pq/ui/gpu.h"
#include "pq/ui/offscreen.h"
#include "pq/ui/renderer.h"
#include "pq/ui/texture_pool.h"
#include "pq/ui/theme.h"
#include "pq/views/devices/analysis.h"
#include "pq/views/meta/face_targets.h"
#include "pq/views/meta/meta_face.h"

using namespace pq;
using namespace pq::views;
using namespace pq::views::devices;
using namespace pq::ui;

namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr double kSr = 48000.0;

struct Clock {
  static double& now() {
    static double c = 10.0;
    return c;
  }
};

class DataTarget final : public MetaTarget {
public:
  explicit DataTarget(const meta::Type& t) : type_(&t) {}
  const meta::Type* targetType() const noexcept override { return type_; }
  double value(size_t) const override { return 0.0; }
  void begin(const char*) override {}
  void set(size_t, double) override {}
  void end() override {}
  void cancel() override {}
  void reset(size_t) override {}
  meta::DataPtr data() const override { return data_ ? data_ : MetaTarget::data(); }
  void setData(meta::DataPtr d) override { data_ = std::move(d); }
  meta::DataPtr data_;

private:
  const meta::Type* type_;
};

struct Gpu {
  std::unique_ptr<GpuContext> ctx;
  std::unique_ptr<Renderer> renderer;
  static Gpu& get() {
    static Gpu g = [] {
      Gpu x;
      GpuOptions o;
      o.validation = true;
      auto c = GpuContext::create(o);
      REQUIRE_MESSAGE(c.ok(), (c.ok() ? "" : c.error().message));
      x.ctx = std::move(*c);
      auto r = Renderer::create(*x.ctx, OffscreenTarget::kFormat, 1);
      REQUIRE(r.ok());
      x.renderer = std::move(*r);
      return x;
    }();
    return g;
  }
};

// Music-like stereo: a chord with harmonics, a beating partial that differs between the channels, a kick every half
// second and a little noise; the tap's layout is the analysers' (beat at 120 bpm, a 220 Hz pitch, L, R).
struct Source {
  uint64_t at = 0;
  uint32_t rng = 0x1234567u;
  void write(TapRing& tap, uint32_t n) {
    static thread_local std::vector<float> b, p, l, r;
    b.resize(n), p.resize(n), l.resize(n), r.resize(n);
    for (uint32_t j = 0; j < n; ++j) {
      const double t = static_cast<double>(at + j) / kSr;
      double v = 0.0;
      for (const double f : {110.0, 220.0, 277.18, 329.63})
        for (int h = 1; h <= 5; ++h) v += 0.07 / h * std::sin(2.0 * kPi * f * h * t + h);
      const double kt = std::fmod(t, 0.5);
      v += 0.5 * std::exp(-kt * 18.0) * std::sin(2.0 * kPi * (50.0 + 90.0 * std::exp(-kt * 30.0)) * kt);
      rng = rng * 1664525u + 1013904223u;
      const double nz = (static_cast<double>(rng >> 8) / 8388608.0 - 1.0) * 0.01;
      const double side = 0.08 * std::sin(2.0 * kPi * 1500.0 * t) * std::sin(2.0 * kPi * 0.7 * t);
      b[j] = static_cast<float>(t * 2.0);
      p[j] = 220.0f;
      l[j] = static_cast<float>(v + nz + side);
      r[j] = static_cast<float>(v - nz * 0.5 - side);
    }
    const float* ch[4] = {b.data(), p.data(), l.data(), r.data()};
    tap.write(ch, 4, n);
    at += n;
  }
};

struct Cost {
  double vertices = 0.0, indices = 0.0;  // per paint (mean)
  double uploadBytes = 0.0;              // per paint (mean)
  uint64_t textures = 0;                 // made during the measured paints
  double paintMs = 0.0, pollMs = 0.0;    // medians (information only: never checked)
};

constexpr int kCanvasW = 1920, kCanvasH = 1009;

struct ZoomRig {
  TapRing tap{4, 32768, 4096};
  SpectrumFeed feed{tap, AnalysisHub::config(kSr), SpectrumFeed::Manual{}};
  std::unique_ptr<MetaFace> face;
  std::unique_ptr<Theme> theme;
  DrawList dl;
  Source src;
  double step = 1.0;
  float zoom = 1.0f;
  TexturePool* pool;
  explicit ZoomRig(const meta::Type& t, float z) : face(makeFace(t)), zoom(z), pool(Gpu::get().renderer->images().get()) {
    auto th = loadTheme(defaultThemePath());
    REQUIRE(th.ok());
    theme = std::make_unique<Theme>(*th);
    MetaFace::setClock(+[]() -> double { return Clock::now(); });
    REQUIRE(face != nullptr);
    face->bind(std::make_unique<DataTarget>(t), nullptr);
    face->setAnalysis([this] { return &feed; }, [] {});
  }
  ~ZoomRig() { MetaFace::setClock(nullptr); }
  void run(double seconds) {
    double left = seconds;
    while (left > 1e-9) {
      const double chunk = std::min(left, 2048.0 / kSr);
      src.write(tap, static_cast<uint32_t>(std::lround(chunk * kSr)));
      feed.step(step += chunk);
      left -= chunk;
    }
  }
  void paint() {
    dl.reset(kCanvasW, kCanvasH);
    dl.pushClip({0.0f, 0.0f, static_cast<float>(kCanvasW), static_cast<float>(kCanvasH)});  // the canvas's own clip
    FaceEnv env;
    env.theme = theme.get();
    env.uiScale = 1.0f;
    FacePainter p(dl, {{40.0f, 40.0f}, zoom});
    p.setImages(pool);
    face->paintLive(p, env);
    dl.popClip();
  }
  // One displayed frame at `hz`: the audio that arrived, the host's poll, the paint.
  void frame(double hz) {
    run(1.0 / hz);
    Clock::now() += 1.0 / hz;
    (void)face->pollVoices();
    paint();
  }
  Cost measure(int frames = 120) {
    paint();
    for (int i = 0; i < 90; ++i) frame(10.0);  // 9 s: every history is full and the size has rested
    for (int i = 0; i < 30; ++i) frame(60.0);
    Cost c;
    const uint64_t b0 = pool->bytesUpdated(), t0 = pool->creates();
    std::vector<double> pm, qm;
    for (int i = 0; i < frames; ++i) {
      run(1.0 / 60.0);
      Clock::now() += 1.0 / 60.0;
      const auto a = std::chrono::steady_clock::now();
      (void)face->pollVoices();
      const auto b = std::chrono::steady_clock::now();
      paint();
      const auto e = std::chrono::steady_clock::now();
      qm.push_back(std::chrono::duration<double, std::milli>(b - a).count());
      pm.push_back(std::chrono::duration<double, std::milli>(e - b).count());
      c.vertices += static_cast<double>(dl.vertices().size());
      c.indices += static_cast<double>(dl.indices().size());
    }
    c.vertices /= frames;
    c.indices /= frames;
    c.uploadBytes = static_cast<double>(pool->bytesUpdated() - b0) / frames;
    c.textures = pool->creates() - t0;
    std::sort(pm.begin(), pm.end());
    std::sort(qm.begin(), qm.end());
    c.paintMs = pm[pm.size() / 2];
    c.pollMs = qm[qm.size() / 2];
    return c;
  }
};

// What a face may cost at zoom 8 against zoom 1. Where a number is over 1 it is the face's own resolution limit (named);
// "was": the ratio before BR.P (zoom 8 / zoom 1, the same signal), where the task changed it.
struct Analyser {
  const char* name;
  const meta::Type& (*type)() noexcept;
  double vertices;  // zoom 8 vertices ≤ this × zoom 1's
  double uploads;   // zoom 8 upload bytes per frame ≤ this × zoom 1's (0: the face uploads nothing)
};
const Analyser kAnalysers[] = {
    // The picture is the same quads at every zoom (the labels' glyphs come and go); its texture is the data's:
    // 1024 × 1024 against 256 × 256 — 4 × the columns a second, each 4 × the rows, and the gate's bounded recolour (three
    // bands of 16 rows a paint). (It was 30×, in 32 rects a frame; the bytes are not the cost — see test_spectrogram_display.)
    {"Spectrogram", &meta::spectrogramType, 2.0, 16.0},
    {"Spectrum", &meta::spectrumType, 4.5, 0.0},            // a step per device px up to its 1024 analysis points
    // Two spline points per VISIBLE device px in three passes, less what a ribbon does not need (was 13.8×: the whole
    // plot's width, on or off screen).
    {"Oscilloscope", &meta::oscilloscopeType, 5.0, 0.0},
    {"Stereo Field", &meta::stereoFieldType, 1.2, 0.0},
    {"Stereo Image", &meta::stereoImageType, 1.2, 0.0},
    {"Phase Scope", &meta::phaseScopeType, 1.2, 0.0},
    {"Band Levels", &meta::bandLevelsType, 2.0, 0.0},       // (was 11.7×: a spline chord per device px of every band's line)
    {"Waveform", &meta::waveformType, 3.0, 0.0},            // its 720 columns
    // A slice's own 512 points (a point per 2 px up to them), the part in the window (BR.U: 3.5× of 37465 before).
    {"Waterfall", &meta::waterfallType, 3.5, 0.0},
    {"Stereo Spectrogram", &meta::stereoSpectrogramType, 2.0, 4.5},  // its canvas: the plot's px up to 768²
    {"Level Meter", &meta::levelMeterType, 2.0, 0.0},
    {"LUFS Meter", &meta::lufsMeterType, 2.5, 0.0},
    {"Loudness History", &meta::loudnessHistoryType, 7.5, 0.0},  // three noisy traces, a chord a visible px (was 17×)
};
constexpr float kZooms[] = {1.0f, 2.0f, 4.2f, 8.0f};

}  // namespace

TEST_CASE("analyser faces: BR.P — a frame's vertices, uploads and textures stay near zoom 1's when zoomed in") {
  for (const Analyser& a : kAnalysers) {
    Cost at[4];
    for (int z = 0; z < 4; ++z) {
      ZoomRig rig(a.type(), kZooms[z]);
      at[z] = rig.measure();
      MESSAGE(std::string(a.name) << " @ zoom " << kZooms[z] << ": " << at[z].vertices << " vertices, " << at[z].indices << " indices, "
                                  << at[z].uploadBytes << " B uploaded / frame, " << at[z].textures << " textures made; poll " << at[z].pollMs
                                  << " ms, paint " << at[z].paintMs << " ms");
    }
    CAPTURE(std::string(a.name));
    REQUIRE(at[0].vertices > 0.0);
    for (int z = 1; z < 4; ++z) {
      CAPTURE(kZooms[z]);
      CHECK(at[z].vertices <= a.vertices * at[0].vertices);
      CHECK(at[z].textures == 0);  // a resting size makes no texture
      if (a.uploads == 0.0) CHECK(at[z].uploadBytes == 0.0);
      else CHECK(at[z].uploadBytes <= a.uploads * at[0].uploadBytes);
    }
    // Past the screen nothing grows: zoom 8 costs what zoom 4.2 does (the plot is wider than the window at both).
    CHECK(at[3].vertices <= 1.8 * at[2].vertices);
  }
}

// BR.U: the Waterfall's frame. Its terrain was 140 strips of two rows each, every vertex projected, lit and copied
// every frame: 37k vertices and 1.5 ms a paint at zoom 1, 123k and 4.7 ms at zoom 4.2 and 8. A slice's heights and lit
// colours are now kept while the camera and the options stand (a frame computes the live edge and the slices beside
// the ends), the rows' vertices are shared between strips, and nothing outside the clip is emitted. The picture is the same.
TEST_CASE("analyser faces: BR.U — the Waterfall's frame: cached slices, shared rows, the visible part") {
  struct At {
    double vertices = 0.0, builds = 0.0, ms = 0.0;
  };
  auto run = [](float zoom, bool solid) {
    ZoomRig rig(meta::waterfallType(), zoom);
    if (!solid) REQUIRE(waterfallTestControl(*rig.face, "solid", 0.0));
    const Cost c = rig.measure();
    WaterfallShown s0, s1;
    REQUIRE(waterfallShown(*rig.face, s0));
    for (int i = 0; i < 120; ++i) rig.frame(60.0);
    REQUIRE(waterfallShown(*rig.face, s1));
    REQUIRE(s1.slices > 100);
    return At{c.vertices, static_cast<double>(s1.sliceBuilds - s0.sliceBuilds) / 120.0, c.paintMs};
  };
  const At z1 = run(1.0f, true), z4 = run(4.2f, true), z8 = run(8.0f, true);
  MESSAGE("Waterfall solid: zoom 1 " << z1.vertices << " vertices, " << z1.builds << " slice builds / frame, " << z1.ms << " ms; zoom 4.2 "
                                     << z4.vertices << ", " << z4.builds << ", " << z4.ms << " ms; zoom 8 " << z8.vertices << ", " << z8.builds
                                     << ", " << z8.ms << " ms");
  // The cache: a frame builds the live edge (heights, colours), and per new slice the ends' neighbours — not the 140
  // drawn (× 2: heights and colours).
  for (const At& a : {z1, z4, z8}) CHECK(a.builds <= 12.0);
  // Shared rows: at most a vertex per drawn point (140 slices × the columns ≤ 512, the walls, the ridge's four strokes).
  CHECK(z1.vertices <= 24000.0);  // (it was 37465)
  CHECK(z4.vertices <= 75000.0);  // (it was 122771)
  CHECK(z8.vertices <= 62000.0);  // (it was 122883: the part of the plot past the window's edge is not emitted)
  // Another analysis (an ANALYSIS option restarts it): its slices are numbered from 0 again — under the numbers of
  // slices the cache holds. Every slice shown afterwards has its heights built from the new data.
  {
    ZoomRig rig(meta::waterfallType(), 1.0f);
    (void)rig.measure(30);
    WaterfallShown before, after;
    REQUIRE(waterfallShown(*rig.face, before));
    REQUIRE(before.slices > 100);
    REQUIRE(waterfallTestControl(*rig.face, "fft", 12.0));
    for (int i = 0; i < 30; ++i) rig.frame(60.0);  // half a second of the new analysis: slices 0 … n, cached
    REQUIRE(waterfallShown(*rig.face, before));
    REQUIRE(waterfallTestControl(*rig.face, "fft", 11.0));
    for (int i = 0; i < 30; ++i) rig.frame(60.0);  // and of another: slices 0 … n again
    REQUIRE(waterfallShown(*rig.face, after));
    REQUIRE(after.slices >= 10);
    REQUIRE(after.slices < 100);  // (it started again)
    CHECK(after.heightBuilds - before.heightBuilds + 1 >= after.slices);  // (the newest is drawn as the live edge)
  }
  const At w1 = run(1.0f, false), w4 = run(4.2f, false), w8 = run(8.0f, false);
  MESSAGE("Waterfall wireframe: zoom 1 " << w1.vertices << " vertices, " << w1.builds << " slice builds / frame, " << w1.ms << " ms; zoom 4.2 "
                                         << w4.vertices << ", " << w4.builds << ", " << w4.ms << " ms; zoom 8 " << w8.vertices << ", " << w8.builds
                                         << ", " << w8.ms << " ms");
  // BR.V: the wireframe from its cache: a slice's curve is thinned and mitred when it is new or the camera, the size or
  // an option moved, not every frame (a frame: the live edge, and the slice a new one brings in).
  {
    ZoomRig rig(meta::waterfallType(), 4.2f);
    REQUIRE(waterfallTestControl(*rig.face, "solid", 0.0));
    (void)rig.measure(30);
    WaterfallShown s0, s1;
    REQUIRE(waterfallShown(*rig.face, s0));
    for (int i = 0; i < 120; ++i) rig.frame(60.0);
    REQUIRE(waterfallShown(*rig.face, s1));
    const double builds = static_cast<double>(s1.wireBuilds - s0.wireBuilds) / 120.0;
    MESSAGE("Waterfall wireframe @ zoom 4.2: " << builds << " curves built a frame; " << s1.wirePoints << " points drawn for " << s1.wireSourcePoints
                                              << " visible columns");
    CHECK(builds <= 4.0);  // (80 are drawn)
    // Thinned: the points a stroke needs, not every column (this signal: about half; a level that moves from column
    // to column keeps its points — the stroke's colours are the level's).
    CHECK(s1.wirePoints > 0);
    CHECK(s1.wireSourcePoints > 10000);
    CHECK(s1.wirePoints * 10 <= s1.wireSourcePoints * 7);
    // A turned camera: every curve once (the thinning is the screen's), then the cache again.
    REQUIRE(waterfallTestControl(*rig.face, "yaw", 90.0));
    REQUIRE(waterfallTestControl(*rig.face, "pitch", 0.0));
    rig.frame(60.0);
    WaterfallShown turned, side;
    REQUIRE(waterfallShown(*rig.face, turned));
    CHECK(turned.wireBuilds - s1.wireBuilds >= 60);
    for (int i = 0; i < 60; ++i) rig.frame(60.0);
    REQUIRE(waterfallShown(*rig.face, side));
    MESSAGE("... edge-on (yaw 90): " << side.wirePoints << " points for " << side.wireSourcePoints << " columns, " << side.vertices << " vertices");
    CHECK(static_cast<double>(side.wireBuilds - turned.wireBuilds) / 60.0 <= 4.0);
    CHECK(side.wirePoints * 10 <= side.wireSourcePoints * 7);
  }
  // Two strokes a slice (the line and its bright core; three more under the newest fifth: the glow), four vertices a
  // point, the points a stroke needs within a quarter px (it was every column: 122436 vertices at zoom 1, 410860 at
  // 4.2, 345284 at 8).
  CHECK(w1.vertices <= 86000.0);
  CHECK(w4.vertices <= 235000.0);
  CHECK(w8.vertices <= 222000.0);
}

// BR.U: the Stereo Spectrogram's canvas. The scrolling canvas resolved and uploaded, per texel row, everything between
// the first and the last texel a point touched — and the points arriving (the newest face of the box) and those leaving
// (the oldest) lie at opposite sides: 105 KB a frame at zoom 1, 448 KB at its cap. Now the 8 × 8 texel tiles they touched.
TEST_CASE("analyser faces: BR.U — the Stereo Spectrogram resolves and uploads the tiles its points touched") {
  auto run = [](float zoom) {
    ZoomRig rig(meta::stereoSpectrogramType(), zoom);
    const Cost c = rig.measure();
    StereoSpectrogramShown s0, s1;
    REQUIRE(stereoSpectrogramShown(*rig.face, s0));
    const uint64_t b0 = rig.pool->bytesUpdated(), u0 = rig.pool->updates();
    for (int i = 0; i < 120; ++i) rig.frame(60.0);
    REQUIRE(stereoSpectrogramShown(*rig.face, s1));
    REQUIRE(s1.scrolling);
    REQUIRE(s1.cloud > 1000);
    CHECK(s1.rebuilds == s0.rebuilds);  // (the canvas scrolled: no full re-splat)
    const double resolved = static_cast<double>(s1.resolvedTexels - s0.resolvedTexels) / 120.0;
    const double uploaded = static_cast<double>(rig.pool->bytesUpdated() - b0) / 120.0;
    MESSAGE("Stereo Spectrogram @ zoom " << zoom << ": " << s1.cloud << " points held, " << resolved << " texels resolved, " << uploaded
                                         << " B uploaded a frame in " << static_cast<double>(rig.pool->updates() - u0) / 120.0 << " rects; paint " << c.paintMs << " ms");
    // What is uploaded is what was resolved (whole tiles; a rect is a run of them).
    CHECK(uploaded <= 4.0 * resolved + 1.0);
    return uploaded;
  };
  CHECK(run(1.0f) <= 30000.0);   // (it was 104653)
  CHECK(run(8.0f) <= 100000.0);  // (it was 447629)
}

// The gesture: while the canvas zooms, every frame is another device size. A face with a picture of its own keeps it
// (stretched) until the size rests: no texture is made and nothing is laid out again on the way.
TEST_CASE("analyser faces: BR.P — a zoom gesture makes no texture until the size rests") {
  for (const auto type : {&meta::spectrogramType, &meta::stereoSpectrogramType}) {
    ZoomRig rig(type(), 1.5f);
    rig.paint();
    for (int i = 0; i < 40; ++i) rig.frame(10.0);
    for (int i = 0; i < 30; ++i) rig.frame(60.0);
    const uint64_t made = rig.pool->creates();
    const uint64_t bytes = rig.pool->bytesUpdated();
    for (int i = 0; i < 45; ++i) {  // 1.5x → 5.7x, 3 % a frame
      rig.zoom *= 1.03f;
      rig.frame(60.0);
    }
    CAPTURE(std::string(type().name));
    CHECK(rig.pool->creates() == made);
    const double perFrame = static_cast<double>(rig.pool->bytesUpdated() - bytes) / 45.0;
    MESSAGE(std::string(type().name) << ": " << perFrame << " B uploaded per frame of the zoom");
    for (int i = 0; i < 30; ++i) rig.frame(60.0);  // half a second at rest: the one new picture
    CHECK(rig.pool->creates() == made + 1);
  }
}
