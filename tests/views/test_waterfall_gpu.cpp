// VS.0: the Waterfall's terrain on the GPU (pq/ui/terrain.h): goldens (solid, wireframe, a turned camera in perspective,
// two at once), each slice placed by its own time in the stream, one GPU pass per change and none at rest, a Terrain fed
// by somebody else's levels; what a frame costs the UI thread and the GPU with 1 and 4 playing (perf).

#include <doctest/doctest.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <memory>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "../../src/views/src/meta/camera3d.h"
#include "../../src/views/src/meta/faces.h"
#include "../ui/golden_check.h"
#include "pq/meta/view3d.h"
#include "pq/ui/draw_list.h"
#include "pq/ui/face_painter.h"
#include "pq/ui/frame_pacer.h"
#include "pq/ui/gpu.h"
#include "pq/ui/image.h"
#include "pq/ui/offscreen.h"
#include "pq/ui/renderer.h"
#include "pq/ui/terrain.h"
#include "pq/ui/texture_pool.h"
#include "pq/ui/theme.h"
#include "pq/views/devices/analysis.h"
#include "pq/views/meta/meta_face.h"

using namespace pq;
using namespace pq::ui;
using namespace pq::views;
using namespace pq::views::devices;

namespace {

constexpr double kSr = 48000.0, kPi = 3.14159265358979323846;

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

// Music-like stereo: a chord with harmonics, a kick every half second, a little noise.
struct Source {
  uint64_t at = 0;
  uint32_t rng = 0x1234567u;
  void write(TapRing& tap, uint32_t n) {
    static thread_local std::vector<float> l, r;
    l.resize(n), r.resize(n);
    for (uint32_t j = 0; j < n; ++j) {
      const double t = static_cast<double>(at + j) / kSr;
      double v = 0.0;
      for (const double f : {110.0, 277.18, 329.63})
        for (int h = 1; h <= 3; ++h) v += 0.08 / h * std::sin(2.0 * kPi * f * h * t + h);
      const double kt = std::fmod(t, 0.5);
      v += 0.5 * std::exp(-kt * 18.0) * std::sin(2.0 * kPi * (50.0 + 90.0 * std::exp(-kt * 30.0)) * kt);
      rng = rng * 1664525u + 1013904223u;
      const double nz = (static_cast<double>(rng >> 8) / 8388608.0 - 1.0) * 0.01;
      l[j] = static_cast<float>(v + nz);
      r[j] = static_cast<float>(v - nz * 0.5);
    }
    const float* ch[4] = {l.data(), r.data(), l.data(), r.data()};
    tap.write(ch, 4, n);
    at += n;
  }
};

double pct(std::vector<double> v, double p) {
  if (v.empty()) return 0.0;
  std::sort(v.begin(), v.end());
  return v[std::min(v.size() - 1, static_cast<size_t>(p * static_cast<double>(v.size())))];
}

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

double gNow = 10.0;

// One Waterfall on a feed the test steps.
struct Wf {
  TapRing tap{4, 32768, 4096};
  SpectrumFeed feed{tap, AnalysisHub::config(kSr), SpectrumFeed::Manual{}};
  std::unique_ptr<MetaFace> face = makeFace(meta::waterfallType());
  Source src;
  double clock = 1.0;
  Wf() {
    MetaFace::setClock(+[]() -> double { return gNow; });
    face->bind(std::make_unique<DataTarget>(meta::waterfallType()), nullptr);
    face->setAnalysis([this] { return &feed; }, [] {});
  }
  void set(const char* key, double v) { REQUIRE(waterfallTestControl(*face, key, v)); }
  void hear(uint32_t samples) {
    while (samples > 0) {
      const uint32_t n = std::min(samples, 4096u);
      src.write(tap, n);
      feed.step(clock += n / kSr);
      samples -= n;
    }
  }
  WaterfallShown shown() const {
    WaterfallShown s;
    REQUIRE(waterfallShown(*face, s));
    return s;
  }
};

struct Canvas {
  std::unique_ptr<Theme> theme;
  std::unique_ptr<OffscreenTarget> target;
  DrawList dl;
  uint32_t w, h;
  Canvas(uint32_t width, uint32_t height) : w(width), h(height) {
    auto th = loadTheme(defaultThemePath());
    REQUIRE(th.ok());
    theme = std::make_unique<Theme>(*th);
    auto t = OffscreenTarget::create(*Gpu::get().ctx, w, h, 1);
    REQUIRE(t.ok());
    target = std::move(*t);
  }
  void begin() { dl.reset(w, h); }
  void paint(Wf& wf, Vec2 at, float scale) {
    FaceEnv env;
    env.theme = theme.get();
    env.uiScale = 1.0f;
    FacePainter p(dl, {at, scale});
    p.setImages(Gpu::get().renderer->images().get());
    wf.face->paintLive(p, env);
  }
  Image image() {
    REQUIRE(target->draw(*Gpu::get().renderer, dl, rgba(10, 12, 16)).ok());
    auto img = target->read();
    REQUIRE_MESSAGE(img.ok(), (img.ok() ? "" : img.error().message));
    return std::move(*img);
  }
};

void checkView(const std::string& name, const Image& img) {
  auto ref = readPng(std::string(PQ_TEST_DATA_DIR) + "/views/golden/" + name + ".png");
  if (!ref.ok()) {
    REQUIRE(writePng(name + ".actual.png", img).ok());
    FAIL_CHECK("no golden " << name << ": wrote " << name << ".actual.png");
    return;
  }
  CHECK(ui::test::matchesGolden(name, img, *ref));
}

// Pixels of [x0, x1) that differ by more than 2 in a channel.
size_t differing(const Image& a, const Image& b, uint32_t x0, uint32_t x1) {
  REQUIRE(a.width == b.width);
  REQUIRE(a.height == b.height);
  size_t n = 0;
  for (uint32_t y = 0; y < a.height; ++y)
    for (uint32_t x = x0; x < x1; ++x) {
      const size_t o = (static_cast<size_t>(y) * a.width + x) * 4;
      int d = 0;
      for (size_t c = 0; c < 4; ++c) d = std::max(d, std::abs(static_cast<int>(a.rgba[o + c]) - static_cast<int>(b.rgba[o + c])));
      n += d > 2 ? 1u : 0u;
    }
  return n;
}

}  // namespace

TEST_CASE("Waterfall: the GPU terrain — solid, wireframe, a turned camera in perspective, zoomed past the window (goldens)") {
  struct Scene {
    const char* name;
    std::vector<std::pair<const char*, double>> set;
    float scale;
    Vec2 at;
  };
  const Scene scenes[] = {
      {"waterfall-gpu-solid", {}, 2.0f, {0.0f, 0.0f}},
      {"waterfall-gpu-wire", {{"solid", 0.0}}, 2.0f, {0.0f, 0.0f}},
      {"waterfall-gpu-turned", {{"yaw", -130.0}, {"pitch", 35.0}, {"roll", 8.0}, {"persp", 0.8}, {"zoom", 0.8}, {"fade", 0.7}, {"col", 3.0}}, 2.0f, {0.0f, 0.0f}},
      {"waterfall-gpu-canvas", {{"yaw", 20.0}, {"pitch", 25.0}}, 5.0f, {-420.0f, -260.0f}},  // (most of the well is off screen)
  };
  for (const Scene& s : scenes) {
    CAPTURE(std::string(s.name));
    Wf wf;
    for (const auto& [k, v] : s.set) wf.set(k, v);
    Canvas cv(640, 380);
    cv.begin();
    cv.paint(wf, s.at, s.scale);  // shown: it takes the feed
    wf.hear(7 * 48000);
    (void)wf.face->pollVoices();
    cv.begin();
    cv.paint(wf, s.at, s.scale);
    checkView(s.name, cv.image());
  }
  MetaFace::setClock(nullptr);
  CHECK(Gpu::get().ctx->validationErrorCount() == 0);
}

// They share the renderer's multisampled target and its passes, and nothing else: each looks as it does alone.
TEST_CASE("Waterfall: two at once, of different sizes and looks, are each what they are alone (GPU)") {
  Wf a, b;
  b.set("solid", 0.0);
  b.set("yaw", 120.0);
  b.set("col", 3.0);
  b.src.at = 24000;  // (other music)
  Canvas cv(1000, 400);
  auto draw = [&](bool first, bool second) {
    cv.begin();
    if (first) cv.paint(a, {0.0f, 0.0f}, 2.0f);
    if (second) cv.paint(b, {660.0f, 90.0f}, 1.0f);
    return cv.image();
  };
  (void)draw(true, true);
  a.hear(4 * 48000);
  b.hear(6 * 48000);
  (void)a.face->pollVoices();
  (void)b.face->pollVoices();
  const Image both = draw(true, true);
  checkView("waterfall-gpu-two", both);
  // Alone (turned and back: drawn again in a frame of its own, not kept from the one above).
  auto again = [](Wf& w, double yaw) {
    const uint64_t n = w.shown().renders;
    w.set("yaw", yaw + 90.0);
    return n;
  };
  (void)again(a, 45.0);
  (void)draw(true, false);
  a.set("yaw", 45.0);
  CHECK(differing(both, draw(true, false), 0, 645) == 0);
  (void)again(b, 120.0);
  (void)draw(false, true);
  b.set("yaw", 120.0);
  CHECK(differing(both, draw(false, true), 655, 1000) == 0);
  MetaFace::setClock(nullptr);
  CHECK(Gpu::get().ctx->validationErrorCount() == 0);
}

// The bugs this replaced: slices were placed by their number (a new one shifted, rescaled or swapped every row), against
// a scroll that followed the lumps the audio arrives in.
TEST_CASE("Waterfall: a slice stands at its own time: rows move together, evenly, whatever arrives") {
  Wf wf;
  Canvas cv(660, 400);
  auto paint = [&] {
    cv.begin();
    cv.paint(wf, {0.0f, 0.0f}, 2.0f);
  };
  paint();
  wf.hear(9 * 48000);
  gNow += 1.0 / 60.0;
  (void)wf.face->pollVoices();
  paint();
  WaterfallState st;
  std::vector<float> live;
  bool settled = false;
  (void)wf.feed.waterfallRead(0, st, live, settled);
  const double span = st.config.spanSec * kSr;
  REQUIRE(st.pitch > 0);
  // T by ring slot (−9: not shown), of the rows that are one slice.
  auto shown = [&] {
    std::vector<double> T(kTerrainSlots, -9.0);
    double prev = 9.0;
    for (const TerrainRow& r : waterfallRows(*wf.face)) {
      CHECK(r.T <= 1.0f);
      CHECK(r.T >= -1.0f);
      if (prev < 9.0) CHECK(r.T >= prev);  // (this camera: oldest first)
      prev = r.T;
      if (r.slotA < static_cast<float>(kTerrainSlots) && r.T > -1.0f) T[static_cast<size_t>(r.slotA)] = r.T;
    }
    return T;
  };
  std::vector<double> before = shown();
  double pos = wf.shown().position, worst = 0.0, lo = 1e9, hi = 0.0;
  uint64_t arrived = wf.src.at;
  size_t compared = 0, appeared = 0;
  for (int f = 0; f < 480; ++f) {
    gNow += 1.0 / 60.0;
    // The audio comes in buffers of 1024 (none on some frames, two on none).
    const auto due = static_cast<uint64_t>(9.0 * kSr + (f + 1) * kSr / 60.0) / 1024 * 1024;
    if (due > arrived) wf.hear(static_cast<uint32_t>(due - arrived)), arrived = due;
    (void)wf.face->pollVoices();
    paint();
    const double now = wf.shown().position, moved = 2.0 * (now - pos) / span;
    const std::vector<double> after = shown();
    size_t in = 0;
    for (size_t s = 0; s < after.size(); ++s) {
      if (after[s] > -9.0) ++in;
      if (after[s] > -9.0 && before[s] <= -9.0) ++appeared;
      if (after[s] <= -9.0 || before[s] <= -9.0) continue;
      worst = std::max(worst, std::fabs(before[s] - after[s] - moved));
      ++compared;
    }
    CHECK(in >= 240);  // the whole span, every slice of it
    if (f > 240) lo = std::min(lo, now - pos), hi = std::max(hi, now - pos);
    before = after;
    pos = now;
  }
  CHECK(compared > 100000);
  CHECK(appeared >= 7 * 48000 / st.pitch);
  CHECK(worst < 1e-5);  // every slice moved by exactly what the scroll moved
  MESSAGE("samples a frame: " << lo << " to " << hi << " (800 at 60 Hz)");
  CHECK(lo > 0.96 * 800.0);
  CHECK(hi < 1.04 * 800.0);
  MetaFace::setClock(nullptr);
}

TEST_CASE("Waterfall: at rest, frozen or not painted it asks for no GPU pass and no upload") {
  Wf wf;
  Canvas cv(660, 400);
  auto frame = [&] {
    gNow += 1.0 / 60.0;
    (void)wf.face->pollVoices();
    cv.begin();
    cv.paint(wf, {0.0f, 0.0f}, 2.0f);
    REQUIRE(cv.target->submit(*Gpu::get().renderer, cv.dl, rgba(10, 12, 16)).ok());
  };
  frame();
  wf.hear(3 * 48000);
  for (int i = 0; i < 90; ++i) frame();  // the scroll runs out to the newest audio, the edge eases in
  const WaterfallShown a = wf.shown();
  CHECK(a.renders > 0);
  CHECK(a.position == 3.0 * kSr);  // all of it is shown
  for (int i = 0; i < 30; ++i) frame();
  WaterfallShown b = wf.shown();
  CHECK(b.renders == a.renders);
  CHECK(b.slicesUploaded == a.slicesUploaded);
  for (int i = 0; i < 30; ++i) {  // music, but nothing paints it (scrolled away; the frames go on without it)
    gNow += 1.0 / 60.0;
    wf.hear(800);
    (void)wf.face->pollVoices();
  }
  b = wf.shown();
  CHECK(b.renders == a.renders);
  CHECK(b.slicesUploaded == a.slicesUploaded);
  MetaFace::setClock(nullptr);
}

// The renderer's part knows nothing of the Waterfall: rows of 512 levels from anybody (VS.9's compressor), seen flat on.
TEST_CASE("Terrain: somebody else's levels, seen from the front: the height and the colour are the level's, the rest is clear") {
  Terrain t;
  Renderer& r = *Gpu::get().renderer;
  REQUIRE(t.attach(r.images().get()));
  CHECK_FALSE(t.attach(r.images().get()));  // (kept)
  // Two slices: a floor at -60 dB (a quarter up), and a step to -20 dB (three quarters) in the upper half of the columns.
  std::vector<float> levels(2 * kTerrainCols, -60.0f);
  for (size_t x = kTerrainCols / 2; x < kTerrainCols; ++x) levels[x] = levels[kTerrainCols + x] = -20.0f;
  t.setLevels(5, levels);
  std::vector<Rgba> pal(static_cast<size_t>(kTerrainPalette) * kTerrainPalette);
  for (size_t i = 0; i < pal.size(); ++i) pal[i] = i % kTerrainPalette < kTerrainPalette / 2 ? rgba(255, 0, 0) : rgba(0, 0, 255);  // by level
  t.setPalette(pal);
  TerrainView v;
  v.sx = 100.0f, v.sy = 50.0f, v.cx = 100.0f, v.cy = 50.0f;
  v.floorDb = -80.0f, v.invRange = 1.0f / 80.0f;
  v.shading = 0.0f;
  const TerrainRow rows[2] = {{5.0f, 5.0f, 0.0f, -1.0f, 5.0f, 5.0f, 0.0f, 0.0f}, {6.0f, 6.0f, 0.0f, 1.0f, 5.0f, 5.0f, 0.0f, 0.5f}};
  REQUIRE(t.render(200, 100, rows, v, {}));
  CHECK(t.renders() == 1);
  REQUIRE(t.render(200, 100, rows, v, {}));  // the same again: kept
  CHECK(t.renders() == 1);
  Canvas cv(240, 140);
  cv.begin();
  t.draw(cv.dl, 20.0f, 20.0f);
  const Image img = cv.image();
  auto at = [&](uint32_t x, uint32_t y) {
    const size_t o = (static_cast<size_t>(y) * img.width + x) * 4;
    return std::array<int, 3>{img.rgba[o], img.rgba[o + 1], img.rgba[o + 2]};
  };
  const std::array<int, 3> clear{10, 12, 16};
  // The low half: up to a quarter of the height (y 95 … 120 of the canvas), red; above it nothing.
  CHECK(at(70, 80) == clear);
  CHECK(at(70, 110)[0] > 60);
  CHECK(at(70, 110)[2] < 40);
  // The high half: up to three quarters (y 45 … 120), blue at the top.
  CHECK(at(170, 35) == clear);
  CHECK(at(170, 50)[2] > 60);
  CHECK(at(170, 50)[0] < 40);
  CHECK(at(5, 100) == clear);
  CHECK(at(230, 100) == clear);
  CHECK(Gpu::get().ctx->validationErrorCount() == 0);
}

// VS.30: a picture's terrain with two heights a slot (Terrain::setSecond), next to one that is given the mix of them.
TEST_CASE("Terrain: on the way between its slots' two heights it is drawn as if it were that high, from the side and from the front, and nothing is uploaded") {
  constexpr uint32_t kAcross = 384, kSlices = 40, kFirst = kTerrainSlots - kSlices;
  const auto pool = Gpu::get().renderer->images();
  const auto texture = pool->create(kAcross, kSlices + 2, TextureFilter::Linear);
  REQUIRE(texture.ok());
  std::vector<Rgba> cells;
  for (uint32_t n = 0; n < kSlices + 2; ++n)
    for (uint32_t r = 0; r < kAcross; ++r) cells.push_back(rgba(static_cast<uint8_t>(60 + r / 3), static_cast<uint8_t>(90 + 3 * n), 120));
  REQUIRE(pool->update(*texture, {0, 0, kAcross, kSlices + 2}, {reinterpret_cast<const uint8_t*>(cells.data()), cells.size() * sizeof(Rgba)}).ok());
  // Hills, and the same ones with grass on them.
  std::vector<float> low, high;
  for (uint32_t n = 0; n < kSlices; ++n)
    for (uint32_t r = 0; r < kAcross; ++r) {
      low.push_back(0.35f + 0.25f * std::sin(0.03f * static_cast<float>(r) + 0.4f * static_cast<float>(n)));
      high.push_back(low.back() + 0.2f * static_cast<float>((r * 7u + n * 13u) % 17u) / 16.0f);
    }
  const std::vector<float> now(kTerrainCols, 0.4f);
  const auto lines = [&](float way) {  // (its slopes' colours are in it, too)
    std::vector<float> out(size_t{kSlices} * kTerrainCols, 0.0f);
    for (uint32_t n = 0; n < kSlices; ++n)
      for (uint32_t r = 0; r < kAcross; ++r) {
        const float a = low[size_t{n} * kAcross + r], b = high[size_t{n} * kAcross + r];
        out[size_t{n} * kTerrainCols + r] = terrainSlope(a + (b - a) * way, 0x40A0F0);
      }
    return out;
  };
  Terrain both, one;
  REQUIRE(both.attach(pool.get(), 2, true));
  CHECK_FALSE(both.attach(pool.get(), 2, true));
  REQUIRE(one.attach(pool.get(), 2));
  both.setLevels(kFirst, lines(0.0f));
  both.setSecond(kFirst, high, kAcross);
  for (Terrain* t : {&both, &one}) t->setLevels(kTerrainLiveSlot, now);
  // A row a slice, one between two of them, what is live at the front.
  std::vector<TerrainRow> rows;
  std::vector<TerrainRowLook> looks;
  for (uint32_t n = 0; n <= kSlices; ++n) {
    TerrainRow row;
    row.slotA = row.slotB = static_cast<float>(n < kSlices ? kFirst + n : kTerrainLiveSlot);
    if (n == 20) row.slotB += 1.0f, row.mix = 0.5f;
    row.T = 2.0f * static_cast<float>(n) / kSlices - 1.0f;
    if (n > 0) row.refA = rows.back().slotA, row.refB = rows.back().slotB, row.refMix = rows.back().mix, row.invDT = 0.5f * kSlices;
    rows.push_back(row);
    TerrainRowLook look;
    look.column = static_cast<float>(n) + 0.5f;
    looks.push_back(look);
  }
  const uint64_t sent = both.slicesUploaded();
  for (const bool front : {false, true}) {
    const cam3d::Projector p(cam3d::Pose{front ? 0.0f : 40.0f, front ? 0.0f : 35.0f, 0.0f, 1.0f, 0.0f, 0.0f}, false, 0.0f, Rect{0.0f, 0.0f, 400.0f, 300.0f});
    TerrainView v;
    std::copy_n(p.R, 9, v.R);
    if (front) v.R[2] = v.R[5] = 0.0f;
    v.sx = p.sx, v.sy = p.sy, v.cx = p.cx, v.cy = p.cy;
    v.floorDb = 0.0f, v.invRange = 1.0f, v.height = 0.5f;
    v.shading = front ? 0.0f : 0.75f;
    TerrainPicture pic;
    pic.texture = *texture;
    pic.lines = static_cast<float>(kSlices), pic.rows = pic.row1 = static_cast<float>(kAcross);
    pic.front = kSlices, pic.thin = front ? 1.0f : 0.0f;
    std::fill(std::begin(pic.rules), std::end(pic.rules), -1.0f);
    Image before;
    for (const float way : {0.0f, 0.25f, 0.5f, 0.75f, 1.0f}) {
      CAPTURE(front);
      CAPTURE(way);
      one.setLevels(kFirst, lines(way));
      std::array<Image, 2> img;
      for (size_t i = 0; i < 2; ++i) {
        Terrain& t = i == 0 ? both : one;
        pic.second = i == 0 ? way : 0.0f;
        REQUIRE(t.render(400, 300, rows, v, pic, looks, {}));
        Canvas cv(400, 300);
        cv.begin();
        t.draw(cv.dl, 0.0f, 0.0f);
        img[i] = cv.image();
      }
      int64_t apart = 0, moved = 0;
      int others = 0;
      for (size_t k = 0; k < img[0].rgba.size(); ++k) {
        const int d = std::abs(int{img[0].rgba[k]} - int{img[1].rgba[k]});
        apart += d, others += d > 8 ? 1 : 0;
        if (way > 0.0f) moved += std::abs(int{img[0].rgba[k]} - int{before.rgba[k]});
      }
      MESSAGE(std::string(front ? "from the front, " : "from the side, ") << way << " of the way: " << apart << " apart in all, " << others << " by more than 8; " << moved
                                                                         << " from the step before");
      if (way == 0.0f) CHECK(apart == 0);
      CHECK(others <= 40);  // (of 480 000: heights to 1 / 4096, so a pixel on an edge here and there)
      if (way > 0.0f) CHECK(100 * apart < moved);
      before = std::move(img[0]);
    }
  }
  CHECK(both.slicesUploaded() == sent);
  pool->destroy(*texture);
  CHECK(Gpu::get().ctx->validationErrorCount() == 0);
}

// VS.51: what is low because the picture is tilted is not see-through for that.
TEST_CASE("Terrain: from the front a second height is as see-through as it says, not as it is high") {
  constexpr uint32_t kAcross = 384, kSlices = 12;
  constexpr float kLow = 0.08f;
  const auto pool = Gpu::get().renderer->images();
  const auto texture = pool->create(kAcross, kSlices + 2, TextureFilter::Linear);
  REQUIRE(texture.ok());
  const std::vector<Rgba> cells(size_t{kAcross} * (kSlices + 2), rgba(60, 160, 90));
  REQUIRE(pool->update(*texture, {0, 0, kAcross, kSlices + 2}, {reinterpret_cast<const uint8_t*>(cells.data()), cells.size() * sizeof(Rgba)}).ok());
  std::vector<TerrainRow> rows;
  std::vector<TerrainRowLook> looks;
  for (uint32_t n = 0; n < kSlices; ++n) {
    TerrainRow row;
    row.slotA = row.slotB = static_cast<float>(n);
    row.T = 2.0f * static_cast<float>(n) / (kSlices - 1) - 1.0f;
    if (n > 0) row.refA = row.refB = rows.back().slotA, row.invDT = 0.5f * (kSlices - 1);
    rows.push_back(row);
    TerrainRowLook look;
    look.column = static_cast<float>(n) + 0.5f;
    looks.push_back(look);
  }
  Terrain t;
  REQUIRE(t.attach(pool.get(), 0, true));
  // The slices reach up to kLow, one after the other a little lower, so that every strip has a face; the light in the picture, and over them.
  const auto seen = [&](auto&& as) {
    std::vector<float> levels(size_t{kSlices} * kTerrainCols, 0.0f), second;
    for (uint32_t n = 0; n < kSlices; ++n)
      for (uint32_t r = 0; r < kAcross; ++r) second.push_back(as(n % 2 == 0 ? kLow : 0.0f));
    t.setLevels(0, levels);
    t.setSecond(0, second, kAcross);
    TerrainView v;
    const cam3d::Projector p(cam3d::Pose{0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f}, false, 0.0f, Rect{0.0f, 0.0f, 300.0f, 300.0f});
    std::copy_n(p.R, 9, v.R);
    v.R[2] = v.R[5] = 0.0f;
    v.sx = p.sx, v.sy = p.sy, v.cx = p.cx, v.cy = p.cy;
    v.floorDb = 0.0f, v.invRange = 1.0f, v.height = 0.5f, v.shading = 0.0f;
    TerrainPicture pic;
    pic.texture = *texture;
    pic.lines = static_cast<float>(kSlices), pic.rows = pic.row1 = static_cast<float>(kAcross);
    pic.front = kSlices + 1, pic.thin = 1.0f, pic.second = 1.0f, pic.wallAlpha = 0.0f;
    std::fill(std::begin(pic.rules), std::end(pic.rules), -1.0f);
    REQUIRE(t.render(300, 300, rows, v, pic, looks, {}));
    Canvas cv(300, 300);
    cv.begin();
    t.draw(cv.dl, 0.0f, 0.0f);
    const Image img = cv.image();
    const auto line = [&](float h) { return static_cast<uint32_t>(std::lround(p.cy - p.sy * (h - 0.5f))); };
    std::pair<int, int> sum{0, 0};
    const uint8_t none = img.pixel(150, line(0.5f))[1];
    for (uint32_t y = line(kLow) + 2; y + 2 < line(0.0f); ++y) sum.first += img.pixel(150, y)[1] - none;
    for (uint32_t y = line(1.0f); y + 2 < line(kLow); ++y) sum.second += std::abs(img.pixel(150, y)[1] - none);
    return sum;
  };
  const std::pair<int, int> own = seen([](float h) { return h; }), same = seen([](float h) { return terrainThin(h, h); }), little = seen([](float h) { return terrainThin(h, 0.2f); }), whole = seen([](float h) { return terrainThin(h, 1.0f); });
  MESSAGE("light where it stands: " << own.first << " as see-through as it is high, " << same.first << " told so, " << little.first << " told a fifth, " << whole.first << " told all of it");
  CHECK(own.first == 0);
  CHECK(same.first == 0);
  CHECK(little.first > 100);
  CHECK(whole.first > 2 * little.first);
  for (const auto& x : {own, same, little, whole}) CHECK(x.second == 0);  // (it is as high as before)
  pool->destroy(*texture);
  CHECK(Gpu::get().ctx->validationErrorCount() == 0);
}

// Which side of the surface a pixel shows is read from its triangle's winding, which turns over with the order of the rows
// and of the columns: a wrong case would light the top as an underside.
TEST_CASE("Terrain: a flat surface has the same light from every side above it, and is dimmer from below") {
  Terrain t;
  REQUIRE(t.attach(Gpu::get().renderer->images().get()));
  t.setLevels(0, std::vector<float>(2 * kTerrainCols, -40.0f));
  t.setPalette(std::vector<Rgba>(static_cast<size_t>(kTerrainPalette) * kTerrainPalette, rgba(200, 200, 200)));
  auto centre = [&](float yaw, float pitch) {
    const cam3d::Projector p(cam3d::Pose{yaw, pitch, 0.0f, 1.0f, 0.0f, 0.0f}, false, 0.0f, Rect{0.0f, 0.0f, 200.0f, 200.0f});
    TerrainView v;
    std::copy_n(p.R, 9, v.R);
    v.sx = p.sx, v.sy = p.sy, v.cx = p.cx, v.cy = p.cy;
    v.floorDb = -80.0f, v.invRange = 1.0f / 80.0f;  // (the surface lies through the box's middle)
    v.newestLast = p.R[8] >= 0.0f;
    TerrainRow rows[2] = {{0.0f, 0.0f, 0.0f, -1.0f, 0.0f, 0.0f, 0.0f, 0.0f}, {1.0f, 1.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 0.5f}};
    if (!v.newestLast) std::swap(rows[0], rows[1]);
    REQUIRE(t.render(200, 200, rows, v, {}));
    Canvas cv(200, 200);
    cv.begin();
    t.draw(cv.dl, 0.0f, 0.0f);
    const Image img = cv.image();
    return static_cast<int>(img.pixel(100, 100)[0]);
  };
  const int top = centre(45.0f, 40.0f);
  CHECK(top > 120);
  for (const float yaw : {-135.0f, -45.0f, 20.0f, 70.0f, 110.0f, 135.0f, 160.0f}) {
    CAPTURE(yaw);
    CHECK(std::abs(centre(yaw, 40.0f) - top) <= 1);
    CHECK(centre(yaw, -40.0f) < top - 40);
  }
}

// The UI thread's cost and the frames' spacing with 1 and 4 Waterfalls playing: real analysis threads, a device thread
// writing 480-sample buffers every 10 ms, frames on the compositor's passes into an offscreen target (no window).
// Information only: nothing is checked (it depends on the machine and what else runs).
TEST_CASE("Waterfall: UI ms, frame intervals and GPU ms with 1 and 4 playing (perf)" * doctest::test_suite("perf")) {
  GpuOptions o;
  auto gpu = GpuContext::create(o);
  REQUIRE(gpu.ok());
  auto th = loadTheme(defaultThemePath());
  REQUIRE(th.ok());
  constexpr uint32_t kW = 1920, kH = 1009;
  constexpr float kScale = 2.6f;
  for (const bool solid : {true, false})
    for (const int count : {1, 4}) {
      auto renderer = Renderer::create(**gpu, OffscreenTarget::kFormat, 2);
      REQUIRE(renderer.ok());
      auto target = OffscreenTarget::create(**gpu, kW, kH, 2);
      REQUIRE(target.ok());
      REQUIRE((*target)->enableProfiling().ok());
      struct One {
        TapRing tap{4, 32768, 4096};
        std::unique_ptr<SpectrumFeed> feed;
        std::unique_ptr<MetaFace> face;
      };
      std::vector<std::unique_ptr<One>> all;
      for (int i = 0; i < count; ++i) {
        auto w = std::make_unique<One>();
        w->feed = std::make_unique<SpectrumFeed>(w->tap, AnalysisHub::config(kSr));
        w->face = makeFace(meta::waterfallType());
        w->face->bind(std::make_unique<DataTarget>(meta::waterfallType()), nullptr);
        w->face->setAnalysis([f = w->feed.get()] { return f; }, [] {});
        if (!solid) REQUIRE(waterfallTestControl(*w->face, "solid", 0.0));
        all.push_back(std::move(w));
      }
      std::atomic<bool> quit{false};
      std::thread device([&] {
        std::vector<Source> src(all.size());
        auto due = std::chrono::steady_clock::now();
        while (!quit.load()) {
          for (size_t i = 0; i < all.size(); ++i) src[i].write(all[i]->tap, 480);
          due += std::chrono::microseconds(10000);
          std::this_thread::sleep_until(due);
        }
      });
      DrawList dl;
      FramePacer pacer;
      using Clock = std::chrono::steady_clock;
      auto ms = [](Clock::duration d) { return std::chrono::duration<double, std::milli>(d).count(); };
      std::vector<double> ui, paint, gaps, gpuMs;
      auto frame = [&](bool stats) {
        const auto t0 = Clock::now();
        for (auto& w : all) (void)w->face->pollVoices();
        const auto t1 = Clock::now();
        dl.reset(kW, kH);
        for (int i = 0; i < count; ++i) {
          FaceEnv env;
          env.theme = &*th;
          env.uiScale = 1.0f;
          FacePainter p(dl, {{8.0f + static_cast<float>(i % 2) * 840.0f, 4.0f + static_cast<float>(i / 2) * 500.0f}, kScale});
          p.setImages((*renderer)->images().get());
          all[static_cast<size_t>(i)]->face->paintLive(p, env);
        }
        const auto t2 = Clock::now();
        REQUIRE((*target)->submit(**renderer, dl, rgba(10, 12, 16)).ok());
        const auto t3 = Clock::now();
        if (stats) {
          auto st = (*target)->lastFrameStats();
          if (st.ok() && st->hasTimes) gpuMs.push_back(st->drawMs);
          return;
        }
        ui.push_back(ms(t3 - t0));
        paint.push_back(ms(t2 - t1));
      };
      auto run = [&](double seconds, bool stats) {
        const auto end = Clock::now() + std::chrono::duration<double>(seconds);
        auto last = Clock::now();
        bool first = true;
        while (Clock::now() < end) {
          (void)pacer.wait();
          const auto now = Clock::now();
          if (!first && !stats) gaps.push_back(ms(now - last));
          first = false;
          last = now;
          frame(stats);
        }
      };
      run(6.5, false);  // the history fills
      MESSAGE("the slowest UI frame while it filled (the pipelines' making is in the first run's): " << pct(ui, 1.0) << " ms");
      ui.clear(), paint.clear(), gaps.clear();
      const double from = static_cast<double>(dl.vertices().size());
      run(5.0, false);
      run(1.0, true);
      // Paced, the card rests at low clocks; frame after frame (each drawn anew: the camera creeps) it does not.
      std::vector<double> busy;
      const std::vector<double> paced = ui, pacedPaint = paint;
      for (int k = 0; k < 400; ++k) {
        for (auto& w : all) REQUIRE(waterfallTestControl(*w->face, "yaw", 45.0 + 0.01 * (k % 100)));
        frame(false);
        if (k >= 200)
          if (auto st = (*target)->lastFrameStats(); st.ok() && st->hasTimes) busy.push_back(st->drawMs);
      }
      quit.store(true);
      device.join();
      REQUIRE((*target)->finish().ok());
      const double p50 = pct(gaps, 0.5);
      size_t late = 0;
      for (double g : gaps) late += g > 1.5 * p50 ? 1u : 0u;
      MESSAGE((solid ? "solid" : "wireframe") << ", " << count << " playing: UI " << pct(paced, 0.5) << " ms p50, " << pct(paced, 0.99) << " p99 (paint "
                                             << pct(pacedPaint, 0.5) << "); interval p50 " << p50 << " p99 " << pct(gaps, 0.99) << " max " << pct(gaps, 1.0)
                                             << " ms, late " << late << " of " << gaps.size() << "; GPU " << pct(gpuMs, 0.5) << " ms p50 (busy: "
                                             << pct(busy, 0.5) << "); " << from
                                             << " vertices");
      all.clear();
    }
}
