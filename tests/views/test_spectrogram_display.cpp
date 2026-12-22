// TX.spectrogram: the feed's spectrogram columns (kWantSpectrogram: no spectrum analysed; the request with the most
// columns decides; settles after a display's worth of silent columns; a watched feed wakes on sound), the Spectrogram
// face (its feed from the host, held while painted and let go when hidden; a sine on its texel rows; the colour options
// recolour from the cache without re-analysing; a new axis starts over; Loop places columns by the tapped beat; options
// are the instance's data), the ring texture (only new columns are uploaded per frame), the scenes
// device-meta-spectrogram and project-meta-spectrogram, and the UI frame of 4 spectrograms.

#include <doctest/doctest.h>

#include <algorithm>
#include <atomic>
#include <thread>
#include <chrono>
#include <cmath>
#include <memory>
#include <string>
#include <vector>

#include "../../src/views/src/meta/faces.h"  // TX.spectrogram: the face's picture (tests)
#include "../ui/golden_check.h"
#include "pq/document/devices.h"
#include "pq/document/edit_meta.h"
#include "pq/document/edit_tracks.h"
#include "pq/dsp/spectrogram.h"
#include "pq/meta/spectrogram.h"
#include "pq/ui/draw_list.h"
#include "pq/ui/face_painter.h"
#include "pq/ui/gpu.h"
#include "pq/ui/image.h"
#include "pq/ui/offscreen.h"
#include "pq/ui/renderer.h"
#include "pq/ui/texture_pool.h"
#include "pq/ui/theme.h"
#include "pq/views/devices/analysis.h"
#include "pq/views/fake_transport.h"
#include "pq/views/meta/face_targets.h"
#include "pq/views/meta/meta_face.h"
#include "pq/views/view_context.h"
#include "pq/views/view_scenes.h"

using namespace pq;
using namespace pq::views;
using namespace pq::views::devices;
using namespace pq::ui;

namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr double kSr = 48000.0;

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

double sine1k(double t) { return 0.5 * std::sin(2.0 * kPi * 1000.0 * t); }
double silence(double) { return 0.0; }
double chord(double t) {
  double v = 0.0;
  for (const double f : {220.0, 277.18, 329.63})
    for (int h = 1; h <= 4; ++h) v += 0.12 / h * std::sin(2.0 * kPi * f * h * t + h);
  return v;
}

// `seconds` of the Spectrogram's tap layout from frame `at`: beat (120 bpm), 0, L, R = L.
void writeGram(TapRing& tap, double seconds, double (*sig)(double), uint64_t& at) {
  const auto n = static_cast<uint32_t>(seconds * kSr);
  std::vector<float> b(1024), z(1024, 0.0f), l(1024);
  for (uint32_t i = 0; i < n; i += 1024) {
    const uint32_t k = std::min<uint32_t>(1024, n - i);
    for (uint32_t j = 0; j < k; ++j) {
      const double t = static_cast<double>(at + j) / kSr;
      b[j] = static_cast<float>(t * 2.0);
      l[j] = static_cast<float>(sig(t));
    }
    const float* ch[4] = {b.data(), z.data(), l.data(), l.data()};
    tap.write(ch, 4, k);
    at += k;
  }
}

// The same through `feed`, stepped every 4096 frames (as its worker reads the tap: it never falls behind the tap's ring).
void stream(TapRing& tap, SpectrumFeed& feed, double seconds, double (*sig)(double), uint64_t& at, double& clock) {
  double left = seconds;
  while (left > 1e-9) {
    const double chunk = std::min(left, 4096.0 / kSr);
    writeGram(tap, chunk, sig, at);
    feed.step(clock += chunk);
    left -= chunk;
  }
}

struct Clock {
  static double& now() {
    static double c = 10.0;
    return c;
  }
};

class DataTarget final : public MetaTarget {
public:
  const meta::Type* targetType() const noexcept override { return &meta::spectrogramType(); }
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

struct FaceRig {
  TapRing tap{4, 32768, 4096};
  SpectrumFeed feed{tap, AnalysisHub::config(kSr), SpectrumFeed::Manual{}};
  std::unique_ptr<MetaFace> face = makeFace(meta::spectrogramType());
  std::unique_ptr<Theme> theme;
  DrawList dl;
  TexturePool* pool = nullptr;
  int wakes = 0;
  uint64_t at = 0;
  double step = 1.0;
  float scale = 2.0f;
  explicit FaceRig(std::unique_ptr<MetaTarget> target = nullptr, TexturePool* images = nullptr) : pool(images) {
    auto th = loadTheme(defaultThemePath());
    REQUIRE(th.ok());
    theme = std::make_unique<Theme>(*th);
    MetaFace::setClock(+[]() -> double { return Clock::now(); });
    REQUIRE(face != nullptr);
    face->bind(std::move(target), nullptr);
    face->setAnalysis([this] { return &feed; }, [this] { ++wakes; });
  }
  ~FaceRig() { MetaFace::setClock(nullptr); }
  void paint() {
    dl.reset(1000, 600);
    FaceEnv env;
    env.theme = theme.get();
    env.uiScale = 1.0f;
    FacePainter p(dl, {{10.0f, 10.0f}, scale});
    p.setImages(pool);
    face->paintLive(p, env);
  }
  GramShown play(double seconds, double (*sig)(double) = sine1k) {
    stream(tap, feed, seconds, sig, at, step);
    Clock::now() += 1.0 / 60.0;
    (void)face->pollVoices();
    paint();
    GramShown s;
    REQUIRE(gramShown(*face, s));
    return s;
  }
};

uint32_t luma(Rgba c) { return redOf(c) + greenOf(c) + blueOf(c); }

// The texel row the analysis row of `hz` falls in (the face's reduce: row r covers texel y = r · texRows / 1024).
uint32_t texelRowOf(float hz, uint32_t texRows, float fMax) {
  const float r = (1.0f - dsp::FreqAxis(dsp::FreqScale::Log, 0.0f, fMax).unit(hz)) * 1023.0f;
  return static_cast<uint32_t>(std::lround(r)) * texRows / 1024u;
}

}  // namespace

TEST_CASE("spectrogram feed: columns without any spectrum, the largest request decides, settles on silence, wakes") {
  TapRing tap{4, 32768, 4096};
  SpectrumFeed feed(tap, AnalysisHub::config(kSr), SpectrumFeed::Manual{});
  int posts = 0;
  feed.setWatch(true);
  feed.setWakePost([&] { ++posts; });
  SpectrogramRequest small, big;
  small.config.hop = 1000;
  small.columns = 128;
  big.config.hop = 500;
  big.columns = 256;
  int keyA = 0, keyB = 0;
  feed.setSpectrogram(&keyA, small);
  feed.acquire(kWantSpectrogram);
  CHECK(tap.wanted());
  uint64_t at = 0;
  double clock = 1.0;
  stream(tap, feed, 1.0, sine1k, at, clock);
  GramState st = feed.gramState();
  REQUIRE(st.running);
  CHECK(st.hop == 1000);
  CHECK(feed.hopsAnalysed() == 0);  // a spectrogram-only consumer: no spectrum
  CHECK(st.end >= 40);
  // A second display with more columns decides; its removal gives the first one back.
  feed.setSpectrogram(&keyB, big);
  stream(tap, feed, 0.5, sine1k, at, clock);
  CHECK(feed.gramState().hop == 500);
  const uint64_t before = feed.gramState().end;
  feed.clearSpectrogram(&keyB);
  stream(tap, feed, 0.5, sine1k, at, clock);
  st = feed.gramState();
  CHECK(st.hop == 1000);
  CHECK(st.end > before);  // the sequence continued through both changes
  // Reads: what is held, its centres ascending, a bright row on the sine's.
  std::vector<float> rows(4 * SpectrumFeed::kGramRows);
  std::vector<GramColumn> info(4);
  REQUIRE(feed.gramRead(st.end - 4, 4, rows.data(), info.data()) == 4);
  CHECK(info[1].centre > info[0].centre);
  CHECK(info[2].peak > 0.1f);  // −6 dB
  CHECK(feed.gramRead(st.end, 4, rows.data(), info.data()) == 0);  // not yet made
  // Silence: settles once the display's columns (128) of silence have passed; sound wakes it.
  stream(tap, feed, 0.2, silence, at, clock);
  CHECK_FALSE(feed.gramState().settled);
  stream(tap, feed, 3.0, silence, at, clock);
  CHECK(feed.gramState().settled);
  stream(tap, feed, 0.5, silence, at, clock);
  CHECK(posts == 0);
  stream(tap, feed, 0.1, sine1k, at, clock);
  CHECK_FALSE(feed.gramState().settled);
  CHECK(posts == 1);
  feed.release(kWantSpectrogram);
  CHECK_FALSE(tap.wanted());
}

TEST_CASE("spectrogram face: held while painted, a sine on its texel rows, let go when hidden") {
  FaceRig rig;
  rig.paint();  // shown: acquires and asks for its columns
  GramShown s;
  REQUIRE(gramShown(*rig.face, s));
  CHECK(s.acquired);
  CHECK(s.cols == 512);       // 284 world units at 2x: 568 px — the 512-column step (BR.P: 256 / 512 / 1024)
  CHECK(s.texRows == 512);    // 154 world units at 2x: 308 px — the 512-row step (128 / 256 / 512 / 1024)
  CHECK(s.texCols == 512 + 128);  // (VS.0: spare columns for what is analysed and not scrolled to yet)
  CHECK(s.request.columns == 512);
  CHECK(s.request.config.hop == 563);  // 6 s across 512 columns at 48 kHz
  CHECK_FALSE(s.texture);              // no GPU: the picture is coloured, not uploaded
  s = rig.play(2.0);
  CHECK(s.hop == 563);
  REQUIRE(s.read > 150);
  const uint32_t y = texelRowOf(1000.0f, s.texRows, 24000.0f);
  Rgba c = 0;
  float db = 0.0f;
  int row = -1;
  REQUIRE(gramTexel(*rig.face, s.read - 10, y, c, db, row));
  CHECK(row >= 0);
  CHECK(std::fabs(db + 6.02f) < 1.0f);  // the cached level: −6 dB (before tilt and gate)
  const uint32_t lit = luma(c);
  CHECK(lit > 300);
  // Far from the line the picture is dark.
  for (const int dy : {-40, -20, 20, 40}) {
    Rgba o = 0;
    REQUIRE(gramTexel(*rig.face, s.read - 10, static_cast<uint32_t>(static_cast<int>(y) + dy), o, db, row));
    CHECK(luma(o) < lit / 8);
  }
  // The servo's right edge follows the newest column (BR.P: in the picture's columns, the time buckets).
  REQUIRE(s.head >= 0);
  CHECK(s.display >= static_cast<double>(s.head + 1) - 12.0);
  CHECK(s.display <= static_cast<double>(s.head + 1) + 1.0);
  // Freeze: nothing new is read; unfreeze reads on.
  REQUIRE(gramTestControl(*rig.face, "freeze", 1.0));
  const uint64_t held = s.read;
  s = rig.play(0.5);
  CHECK(s.read == held);
  REQUIRE(gramTestControl(*rig.face, "freeze", 0.0));
  s = rig.play(0.1);
  CHECK(s.read > held);
  // Hidden: no paint for a while — after one unanswered repaint it lets go of the feed.
  Clock::now() += 1.0;
  CHECK(rig.face->pollVoices());  // the probe repaint
  Clock::now() += 0.1;
  CHECK_FALSE(rig.face->pollVoices());
  REQUIRE(gramShown(*rig.face, s));
  CHECK_FALSE(s.acquired);
  CHECK_FALSE(rig.tap.wanted());
}

TEST_CASE("spectrogram face: colours recolour from the cache, a new axis starts over, Loop places by the beat") {
  FaceRig rig;
  rig.paint();
  REQUIRE(gramTestControl(*rig.face, "gate", 0.0));  // a fixed mapping for the comparisons
  GramShown s = rig.play(1.5, chord);
  const uint32_t y = texelRowOf(220.0f, s.texRows, 24000.0f);
  const uint64_t col = s.read - 8;
  Rgba magma = 0, inferno = 0, raised = 0;
  float db = 0.0f;
  int row = -1;
  REQUIRE(gramTexel(*rig.face, col, y, magma, db, row));
  const float level = db;
  const uint64_t requests = s.request.columns > 0 ? s.requests : 0;
  REQUIRE(gramTestControl(*rig.face, "map", 1.0));  // Inferno: recoloured, not re-analysed
  rig.paint();
  REQUIRE(gramTexel(*rig.face, col, y, inferno, db, row));
  CHECK(inferno != magma);
  CHECK(db == level);
  REQUIRE(gramShown(*rig.face, s));
  CHECK(s.requests == requests);  // the analysis request did not change
  REQUIRE(gramTestControl(*rig.face, "ceil", -40.0));  // a lower ceiling: brighter
  rig.paint();
  REQUIRE(gramTexel(*rig.face, col, y, raised, db, row));
  CHECK(luma(raised) >= luma(inferno));
  // A new axis: the request changes, the feed's mapping moves on and the picture starts over.
  const uint32_t mapping = s.mapping;
  REQUIRE(gramTestControl(*rig.face, "scale", 1.0));  // mel
  s = rig.play(0.3, chord);
  CHECK(s.request.config.scale == dsp::FreqScale::Mel);
  CHECK(s.mapping == mapping + 1);
  REQUIRE(gramTexel(*rig.face, col, y, raised, db, row));
  CHECK(row == -1);  // the old column was cleared
  // Loop over one bar: a column lands on the slot of its beat's phase (120 bpm: a bar is 2 s).
  REQUIRE(gramTestControl(*rig.face, "scale", 0.0));
  REQUIRE(gramTestControl(*rig.face, "ph", 1.0));
  s = rig.play(1.0, chord);
  CHECK(s.loop);
  REQUIRE(s.loopHead >= 0);
  // The newest column's centre is about half a window plus the reach behind the newest sample; its beat (the tap's)
  // places it: the slot is the bar phase of a time a little before `at`.
  const double tEnd = static_cast<double>(rig.at) / kSr;
  const double phase = std::fmod(tEnd * 2.0, 4.0) / 4.0;
  const double slot = phase * s.cols;
  CHECK(static_cast<double>(s.loopHead) <= slot + 1.0);
  CHECK(static_cast<double>(s.loopHead) >= slot - 0.15 * kSr / s.hop - 2.0);
  // The hop follows the tempo: one bar across the columns (2 s / 576 columns at 48 kHz ≈ 167).
  s = rig.play(0.2, chord);
  CHECK(s.request.config.hop == doctest::Approx(2.0 * kSr / s.cols).epsilon(0.03));
  Rgba lit = 0;
  REQUIRE(gramSlotTexel(*rig.face, static_cast<uint32_t>(s.loopHead), y, lit));
  CHECK(luma(lit) > 100);
}

TEST_CASE("spectrogram face: options are the instance's data — one step per change, read back by a new face") {
  auto target = std::make_unique<DataTarget>();
  DataTarget* t = target.get();
  FaceRig rig(std::move(target));
  rig.paint();
  REQUIRE(gramTestControl(*rig.face, "map", 4.0));
  REQUIRE(gramTestControl(*rig.face, "span", 3.0));
  CHECK(t->steps == 2);
  REQUIRE(t->data_ != nullptr);
  CHECK(meta::spectrogramType().dataProblem(*t->data_).empty());
  const meta::DataValue* f = t->data_->field("span");
  REQUIRE(f != nullptr);
  CHECK(f->number == doctest::Approx(3.0));
  CHECK(t->data_->field("ch") == nullptr);  // defaults are not written
  GramShown s = rig.play(0.2);
  CHECK(s.request.config.hop == 281);  // 3 s across 512 columns
  // Another face reads them back.
  auto kept = std::make_unique<DataTarget>();
  kept->data_ = t->data_;
  FaceRig rig2(std::move(kept));
  rig2.paint();
  REQUIRE(gramShown(*rig2.face, s));
  CHECK(s.request.config.hop == 281);
  // A sheet and the keyboard paint (no crash at any option).
  REQUIRE(gramTestControl(*rig2.face, "keys", 2.0));
  REQUIRE(gramTestControl(*rig2.face, "tune", 1.0));
  REQUIRE(gramTestHover(*rig2.face, {150.0f, 80.0f}));
  rig2.paint();
  REQUIRE(gramTestControl(*rig2.face, "sheet", 1.0));
  rig2.paint();
}

TEST_CASE("spectrogram face: the ring texture — created once, then only the new columns are uploaded per frame") {
  Gpu& g = Gpu::get();
  TexturePool* pool = g.renderer->images().get();
  REQUIRE(pool != nullptr);
  FaceRig rig(nullptr, pool);
  rig.paint();
  REQUIRE(gramTestControl(*rig.face, "gate", 0.0));  // the gate's floor estimate recolours history now and then
  GramShown s = rig.play(1.0, chord);
  REQUIRE(s.texture);
  const uint64_t full = static_cast<uint64_t>(s.texCols) * s.texRows * 4;
  CHECK(s.uploadBytes >= full);  // the first paint uploads the whole ring
  const uint32_t live = g.renderer->liveTextures();
  uint64_t bytes = s.uploadBytes, cols = s.read, frames = 0;
  for (int i = 0; i < 60; ++i) {
    s = rig.play(1.0 / 60.0, chord);
    ++frames;
  }
  const uint64_t perFrame = (s.uploadBytes - bytes) / frames;
  const double colsPerFrame = static_cast<double>(s.read - cols) / static_cast<double>(frames);
  MESSAGE("per frame: " << colsPerFrame << " new columns, " << perFrame << " bytes uploaded (" << s.texRows << " rows)");
  // Each new column and the blank slot after it: (columns + 1) · rows · 4 bytes, nothing else.
  CHECK(static_cast<double>(perFrame) <= (colsPerFrame + 1.5) * s.texRows * 4.0);
  CHECK(g.renderer->liveTextures() == live);  // no texture was made again
  // With the gate on, the floor estimate recolours what changed only.
  REQUIRE(gramTestControl(*rig.face, "gate", 1.0));
  bytes = s.uploadBytes;
  for (int i = 0; i < 60; ++i) s = rig.play(1.0 / 60.0, chord);
  MESSAGE("with the gate: " << (s.uploadBytes - bytes) / 60 << " bytes per frame");
}

TEST_CASE("spectrogram face: the scale lines are the track tuning's degrees (DocTarget::pitchGuides)") {
  FakeTransport port;
  ViewContext ctx{port};
  doc::DocumentStore& store = ctx.store();
  auto run = [&](doc::ops::EditResult e) {
    REQUIRE_MESSAGE(e.ok(), (e.ok() ? std::string() : e.error().message));
    REQUIRE(store.dispatch(e->command).ok());
    return *e;
  };
  doc::TuningDef edo22;
  edo22.system = *tuning::Edo::make(22);
  const doc::TuningId b = run(doc::ops::addMainTuning(*store.current(), store.ids(), "22edo", edo22, doc::Colour{0xE0A43C})).tunings.at(0);
  const doc::TrackId track =
      run(doc::ops::createTrack(*store.current(), store.ids(), doc::TrackKind::Midi, {}, "A", doc::Colour{0x3FA9F5})).tracks.at(0);
  const doc::DeviceId dev = run(doc::ops::addMetaDevice(*store.current(), store.ids(), track, "spectrogram")).devices.at(0);
  DocTarget t(ctx, dev, "", meta::spectrogramType());
  std::vector<PitchGuide> g;
  // The project's first main tuning (12-EDO, C3 = 261.626 Hz): twelve degrees an octave, degree 0 on the Cs.
  t.pitchGuides(100.0f, 1000.0f, g);
  REQUIRE(g.size() == 40);  // 3.32 octaves: G#1 (103.8 Hz) … B4 (987.8 Hz) in C3 = 261.626 Hz naming
  for (size_t i = 1; i < g.size(); ++i) CHECK(g[i].hz / g[i - 1].hz == doctest::Approx(std::pow(2.0, 1.0 / 12.0)).epsilon(1e-5));
  const auto c3 = std::find_if(g.begin(), g.end(), [](const PitchGuide& p) { return p.degree == 0 && p.equave == 0; });
  REQUIRE(c3 != g.end());
  CHECK(c3->hz == doctest::Approx(261.626f).epsilon(1e-5));
  // The track in 22-EDO: the key changes, twenty-two degrees an octave.
  const uint64_t key = t.guidesKey();
  REQUIRE(store.dispatch(doc::SetTrackTuning{track, doc::TuningAssignment::mainTuning(b)}).ok());
  CHECK(t.guidesKey() != key);
  t.pitchGuides(261.0f, 523.0f, g);
  REQUIRE(g.size() == 22);
  CHECK(g[1].hz / g[0].hz == doctest::Approx(std::pow(2.0, 1.0 / 22.0)).epsilon(1e-5));
}

TEST_CASE("render: device-meta-spectrogram matches the golden image") { checkScene("device-meta-spectrogram"); }

TEST_CASE("render: project-meta-spectrogram matches the golden image") { checkScene("project-meta-spectrogram"); }

TEST_CASE("spectrogram displays: the UI frame of 4 spectrograms (poll + colour + upload + paint)" * doctest::test_suite("perf")) {
  Gpu& g = Gpu::get();
  std::vector<std::unique_ptr<FaceRig>> rigs;
  for (int i = 0; i < 4; ++i) {
    rigs.push_back(std::make_unique<FaceRig>(nullptr, g.renderer->images().get()));
    rigs.back()->scale = 2.0f;
    rigs.back()->paint();
    (void)rigs.back()->play(1.0, chord);
  }
  REQUIRE(gramTestControl(*rigs[1]->face, "keys", 1.0));
  REQUIRE(gramTestControl(*rigs[2]->face, "ph", 1.0));
  REQUIRE(gramTestControl(*rigs[3]->face, "src", 1.0));
  DrawList dl;
  auto theme = loadTheme(defaultThemePath());
  REQUIRE(theme.ok());
  auto frame = [&] {
    for (auto& r : rigs) {
      stream(r->tap, r->feed, 1.0 / 60.0, chord, r->at, r->step);  // the analysis thread's side (not timed)
    }
    Clock::now() += 1.0 / 60.0;
    const auto t0 = std::chrono::steady_clock::now();
    dl.reset(2560, 1440);
    for (size_t i = 0; i < rigs.size(); ++i) {
      (void)rigs[i]->face->pollVoices();
      FaceEnv env;
      env.theme = &*theme;
      env.uiScale = 1.0f;
      FacePainter p(dl, {{20.0f + 620.0f * static_cast<float>(i % 2), 20.0f + 400.0f * static_cast<float>(i / 2)}, 2.0f});
      p.setImages(g.renderer->images().get());
      rigs[i]->face->paintLive(p, env);  // a 300 × 170 face at 2x: 600 × 340 device px
    }
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
  };
  auto run = [&](const char* what) {
    for (int i = 0; i < 20; ++i) frame();
    std::vector<double> ms;
    for (int i = 0; i < 200; ++i) ms.push_back(frame());
    std::sort(ms.begin(), ms.end());
    MESSAGE("4 spectrograms (keyboard, loop, colour by frequency), " << std::string(what) << ", poll + colour + upload + paint: median "
                                                                     << ms[100] << " ms, p99 " << ms[198] << " ms");
    return ms[100];
  };
  const double gated = run("gate on");
  for (auto& r : rigs) REQUIRE(gramTestControl(*r->face, "gate", 0.0));
  const double plain = run("gate off");
#ifdef PQ_OPTIMIZED
  CHECK(gated < 4.0);
  CHECK(plain < 4.0);
#endif
}

// TMM.13-fix1 M4: the feed's worker analyses without the lock the UI reads under. It held gramMutex_ across
// dsp::Spectrogram::push (13 – 15 ms per 4096-frame chunk), so a shown spectrogram stalled UI frames by up to 10 ms
// (the review's probe_gram: p99 6.6 – 8.2 ms). Wall-clock: the perf tier.
TEST_CASE("spectrogram feed: the UI's reads never wait for the worker's analysis" * doctest::test_suite("perf")) {
  using Clock = std::chrono::steady_clock;
  auto tap = std::make_shared<TapRing>(4, 16384, 64);
  SpectrumFeed feed(tap, AnalysisHub::config(48000.0));
  feed.setWatch(true);
  const int key = 0;
  feed.acquire(kWantSpectrogram);
  SpectrogramRequest q;
  q.config.fftSize = 16384;  // the face's largest window, a short hop: the costliest analysis
  q.config.hop = 32;
  q.columns = 1024;
  feed.setSpectrogram(&key, q);
  // SW.P4: the best of up to 3 runs of 3 s. The worker analyses all the time (16384-point FFTs at a 32-sample hop), so a
  // read that waits for it waits in every run; one preemption of the UI thread (6 ms once beside another worker's build)
  // is in one run only.
  std::vector<float> rows(16 * SpectrumFeed::kGramRows);
  std::vector<GramColumn> info(16);
  std::vector<double> waits;
  uint64_t last = 0, columns = 0;
  for (int attempt = 0; attempt < 3; ++attempt) {
    waits.clear();
    std::atomic<bool> stop{false};
    std::thread audio([&] {  // the audio thread: real time, 64-frame blocks
      std::vector<float> l(64), r(64), b(64, 0.0f), p(64, 0.0f);
      const float* ch[4] = {b.data(), p.data(), l.data(), r.data()};
      uint64_t t = 0;
      auto next = Clock::now();
      while (!stop.load()) {
        for (uint32_t i = 0; i < 64; ++i, ++t)
          l[i] = r[i] = 0.4f * static_cast<float>(std::sin(0.05 * static_cast<double>(t)) + 0.5 * std::sin(0.71 * static_cast<double>(t)));
        tap->write(ch, 4, 64);
        next += std::chrono::microseconds(1333);
        std::this_thread::sleep_until(next);
      }
    });
    const auto t0 = Clock::now();
    while (Clock::now() - t0 < std::chrono::seconds(3)) {  // the UI: 60 Hz, as SpectrogramFace::ingest reads
      const auto a = Clock::now();
      const GramState st = feed.gramState();
      for (uint64_t from = std::max(last, st.oldest); from < st.end;) {
        const uint32_t got = feed.gramRead(from, 16, rows.data(), info.data());
        if (got == 0) break;
        from += got;
      }
      last = st.end;
      waits.push_back(std::chrono::duration<double, std::milli>(Clock::now() - a).count());
      std::this_thread::sleep_for(std::chrono::milliseconds(16));
    }
    stop = true;
    audio.join();
    columns = feed.gramState().end;
    std::sort(waits.begin(), waits.end());
    MESSAGE("UI reads: " << waits.size() << " frames, median " << waits[waits.size() / 2] << " ms, p99 "
                         << waits[waits.size() * 99 / 100] << " ms, max " << waits.back() << " ms; " << columns << " columns");
    if (waits[waits.size() * 99 / 100] <= 1.0 && waits.back() <= 3.0) break;
  }
  feed.clearSpectrogram(&key);
  feed.release(kWantSpectrogram);
  CHECK(columns > 100u);  // the worker did analyse meanwhile
  CHECK(waits[waits.size() * 99 / 100] <= 1.0);
  CHECK(waits.back() <= 3.0);
}

// TMM.13-fix1 L17: a paint whose painter has no texture pool (or another renderer's) kept drawing the face's texture:
// an id of another renderer. It now draws the ground only.
TEST_CASE("spectrogram face: a painter without its texture pool never draws the face's texture") {
  Gpu& g = Gpu::get();
  TexturePool* pool = g.renderer->images().get();
  REQUIRE(pool != nullptr);
  FaceRig rig(nullptr, pool);
  rig.paint();
  GramShown s = rig.play(1.0, chord);
  REQUIRE(s.texture);
  auto used = [&] {
    std::vector<TextureId> ids;
    for (const DrawCmd& c : rig.dl.commands())
      if (std::find(ids.begin(), ids.end(), c.texture) == ids.end()) ids.push_back(c.texture);
    return ids;
  };
  const std::vector<TextureId> with = used();  // the glyph atlas and the face's ring texture
  rig.pool = nullptr;
  rig.paint();
  const std::vector<TextureId> without = used();
  uint32_t dropped = 0;
  for (const TextureId t : with) dropped += std::find(without.begin(), without.end(), t) == without.end() ? 1u : 0u;
  for (const TextureId t : without) CHECK(std::find(with.begin(), with.end(), t) != with.end());
  CHECK(dropped == 1u);  // the ring texture, and nothing else
}

// VZ.1: a zoom (the canvas scale moving every frame) used to rebuild the picture each time the plot crossed a 64-row
// granule or a 12 % column step: a new texture, the ring re-read, reduced, recoloured and uploaded in one frame — a
// hitch on every step of the gesture. The picture is now stretched while the size moves and rebuilt once it rests.
TEST_CASE("spectrogram face: a zoom stretches the picture, rebuilt once after the size rests") {
  Gpu& g = Gpu::get();
  FaceRig rig(nullptr, g.renderer->images().get());
  rig.scale = 1.5f;
  rig.paint();
  GramShown s = rig.play(2.0, chord);
  REQUIRE(s.texture);
  const uint64_t r0 = s.rebuilds;
  const uint32_t rows0 = s.texRows, cols0 = s.cols;
  std::vector<double> ms;
  for (int i = 0; i < 40; ++i) {  // 1.5x → 4.9x, 3 % a frame
    rig.scale *= 1.03f;
    const auto t0 = std::chrono::steady_clock::now();
    s = rig.play(1.0 / 60.0, chord);
    ms.push_back(std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count());
  }
  std::sort(ms.begin(), ms.end());
  MESSAGE("zoom frames (stream + poll + paint): median " << ms[ms.size() / 2] << " ms, max " << ms.back() << " ms");
  CHECK(s.rebuilds == r0);  // stretched while the size moves
  CHECK(s.texRows == rows0);
  CHECK(s.cols == cols0);
  double rebuildMs = 0.0;
  for (int i = 0; i < 30; ++i) {  // half a second at rest
    const auto t0 = std::chrono::steady_clock::now();
    s = rig.play(1.0 / 60.0, chord);
    rebuildMs = std::max(rebuildMs, std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count());
  }
  MESSAGE("at rest: the rebuild's frame " << rebuildMs << " ms (" << s.cols << " columns × " << s.texRows << " rows)");
  CHECK(s.rebuilds == r0 + 1);  // one rebuild at the new size
  CHECK(s.texRows >= std::min<uint32_t>(1024, static_cast<uint32_t>(154.0f * rig.scale)));
  CHECK(s.cols > cols0);
  CHECK(s.read > 0);
}

TEST_CASE("spectrogram face: VZ.2 — Custom stops in dB (fenced by their neighbours), Silence opacity un-blends the ground") {
  auto target = std::make_unique<DataTarget>();
  DataTarget* t = target.get();
  FaceRig rig(std::move(target));
  rig.paint();
  REQUIRE(gramTestControl(*rig.face, "gate", 0.0));
  GramShown s = rig.play(1.5, chord);
  const uint32_t y = texelRowOf(220.0f, s.texRows, 24000.0f);
  const uint64_t col = s.read - 8;
  Rgba magma = 0, custom = 0, see = 0, empty = 0;
  float db = 0.0f;
  int row = -1;
  REQUIRE(gramTexel(*rig.face, col, y, magma, db, row));
  // Custom with its default stops (Magma's own positions on −100 … −24 dB at gamma 1.57) paints Magma again.
  REQUIRE(gramTestControl(*rig.face, "map", 10.0));
  rig.paint();
  REQUIRE(gramTexel(*rig.face, col, y, custom, db, row));
  for (const uint32_t ch : {redOf(custom) - redOf(magma), greenOf(custom) - greenOf(magma), blueOf(custom) - blueOf(magma)})
    CHECK((static_cast<int32_t>(ch) >= -4 && static_cast<int32_t>(ch) <= 4));
  // A stop halts 1 dB from its neighbours: Stop 3 dragged up past Stop 4 (−37) stays at −38.
  REQUIRE(gramTestControl(*rig.face, "s3", -10.0));
  REQUIRE(t->data_ != nullptr);
  const meta::DataValue* s3 = t->data_->field("s3");
  REQUIRE(s3 != nullptr);
  CHECK(s3->number == doctest::Approx(-38.0));
  // Moving the floor keeps the stops' dB (they are stored in dB).
  REQUIRE(gramTestControl(*rig.face, "floor", -120.0));
  CHECK(t->data_->field("s3")->number == doctest::Approx(-38.0));
  REQUIRE(gramTestControl(*rig.face, "floor", -100.0));
  // Silence opacity under 1: silence is transparent (the ground is drawn under it at that opacity), signal opaque-ish.
  REQUIRE(gramTestControl(*rig.face, "map", 0.0));
  REQUIRE(gramTestControl(*rig.face, "sil", 0.5));
  rig.paint();
  REQUIRE(gramTexel(*rig.face, col, y, see, db, row));
  CHECK(alphaOf(see) > 0u);
  REQUIRE(gramTexel(*rig.face, col, 0, empty, db, row));  // the top row (24 kHz): nothing there
  CHECK(alphaOf(empty) == 0u);
  REQUIRE(gramTestControl(*rig.face, "sil", 1.0));
  rig.paint();
  REQUIRE(gramTexel(*rig.face, col, 0, empty, db, row));
  CHECK(alphaOf(empty) == 255u);
}

// ---- BR.P: what the picture costs zoomed in ------------------------------------------------------------------------------
// The ticket: at canvas zoom 4.2 a Spectrogram stuttered. Measured (check build, 300 frames at 60 Hz): the UI frame went
// 0.055 ms at zoom 1 → 1.2 ms (p99 4 – 10, max 25) at zoom 4.2 and 1.9 ms (max 16) at zoom 8, 5.7 → 140 → 173 KB uploaded
// in 4 → 26 → 32 rects a frame, because the picture's texels followed the screen (1040 × 704 … 1024) and the gate's
// floor estimate recoloured an eighth of the ROWS of that every paint, each row a cache line per column. After: 0.03 ms
// at zoom 1, 0.36 ms (p99 1 – 1.5) at zoom 4.2 and 8, in 3 rects. The checks below count (texels coloured, bytes,
// rects, textures); nothing is timed.

namespace {

// A steady mix: a chord, a kick every half second, noise 40 dB down (the gate's floor has something to estimate).
double steadyMix(double t) {
  static uint32_t rng = 0x2545F491u;
  rng = rng * 1664525u + 1013904223u;
  const double kt = std::fmod(t, 0.5);
  return chord(t) + 0.4 * std::exp(-kt * 18.0) * std::sin(2.0 * kPi * (50.0 + 90.0 * std::exp(-kt * 30.0)) * kt) +
         (static_cast<double>(rng >> 8) / 8388608.0 - 1.0) * 0.01;
}
// The same with the noise stepping 18 dB up and down every 0.7 s: the floor moves all the time.
double movingFloor(double t) {
  static uint32_t rng = 0x9E3779B9u;
  rng = rng * 1664525u + 1013904223u;
  const double level = std::fmod(t, 1.4) < 0.7 ? 0.004 : 0.032;
  return chord(t) + (static_cast<double>(rng >> 8) / 8388608.0 - 1.0) * level;
}

struct FrameCost {
  double colouredMean = 0.0, bytesMean = 0.0, rectsMean = 0.0, columnsMean = 0.0;
  uint64_t colouredMax = 0, bytesMax = 0;
  uint64_t rebuilds = 0, textures = 0;
  uint32_t cols = 0, texCols = 0, rows = 0, hop = 0;
};

FrameCost frameCost(float zoom, double (*sig)(double), int frames = 240) {
  Gpu& g = Gpu::get();
  TexturePool* pool = g.renderer->images().get();
  FaceRig rig(nullptr, pool);
  rig.scale = zoom;
  rig.paint();
  GramShown s = rig.play(1.0, sig);
  for (int i = 0; i < 80; ++i) s = rig.play(0.1, sig);  // 8 s: the span is full, the size has rested, the floor is seeded
  FrameCost c;
  const uint64_t rb0 = s.rebuilds, tx0 = pool->creates(), read0 = s.read;
  for (int i = 0; i < frames; ++i) {
    const uint64_t col0 = s.coloured, by0 = s.uploadBytes, up0 = pool->updates();
    s = rig.play(1.0 / 60.0, sig);
    c.colouredMean += static_cast<double>(s.coloured - col0);
    c.bytesMean += static_cast<double>(s.uploadBytes - by0);
    c.rectsMean += static_cast<double>(pool->updates() - up0);
    c.colouredMax = std::max(c.colouredMax, s.coloured - col0);
    c.bytesMax = std::max(c.bytesMax, s.uploadBytes - by0);
  }
  c.colouredMean /= frames, c.bytesMean /= frames, c.rectsMean /= frames;
  c.columnsMean = static_cast<double>(s.read - read0) / frames;
  c.rebuilds = s.rebuilds - rb0;
  c.textures = pool->creates() - tx0;
  c.cols = s.cols, c.texCols = s.texCols, c.rows = s.texRows, c.hop = s.hop;
  return c;
}

}  // namespace

TEST_CASE("spectrogram face: BR.P — zoomed in, a frame colours and uploads a bounded number of texels") {
  constexpr uint64_t kBudget = 65536;  // the face's kGateTexels: what a paint may recolour for a floor that moved
  FrameCost at[4];
  const float zooms[4] = {1.0f, 2.0f, 4.2f, 8.0f};
  for (int z = 0; z < 4; ++z) {
    for (int moving = 0; moving < 2; ++moving) {
      const FrameCost c = frameCost(zooms[z], moving ? movingFloor : steadyMix);
      if (!moving) at[z] = c;
      MESSAGE("zoom " << zooms[z] << std::string(moving ? ", moving floor: " : ", steady: ") << c.cols << " + " << c.texCols - c.cols << " columns × "
                      << c.rows << " rows, hop " << c.hop << "; per frame " << c.columnsMean << " columns, " << c.colouredMean
                      << " texels coloured (max " << c.colouredMax << "), " << c.bytesMean << " B uploaded (max " << c.bytesMax
                      << ") in " << c.rectsMean << " rects");
      CHECK(c.rebuilds == 0);  // a resting size never rebuilds
      CHECK(c.textures == 0);
      // Whatever the floor does, a paint colours the columns that arrived and at most the budget on top (zoomed in it
      // was up to an eighth of the picture's rows: 133 k texels in one paint) ...
      const uint64_t newColumns = static_cast<uint64_t>(std::ceil(c.columnsMean) + 2.0) * c.rows;
      CHECK(c.colouredMax <= newColumns + kBudget);
      // ... and uploads those (each with the blank slot after it) and the recoloured rows; in a handful of rects.
      CHECK(c.bytesMax <= (2 * newColumns + kBudget) * 4);
      CHECK(c.rectsMean <= 8.0);  // (it was 26 – 32 zoomed in: a rect per run of rows)
    }
  }
  // The geometry is the data's, in steps: zoom 4.2 and zoom 8 are the same picture (1024 columns of 1024 rows).
  CHECK(at[0].cols == 256);
  CHECK(at[1].cols == 512);
  CHECK(at[2].cols == 1024);
  CHECK(at[3].cols == 1024);
  CHECK(at[2].rows == at[3].rows);
  CHECK(at[3].rows == 1024);
}

// The zoom itself: a new resolution step re-reads the feed's ring, and every column lands at its own time — the history
// analysed at the coarser hop stays where it was (it used to be squeezed into the right half, the left blank until the
// span had passed again: the black band in the ticket's shot).
TEST_CASE("spectrogram face: BR.P — a zoom across a resolution step keeps the whole span") {
  Gpu& g = Gpu::get();
  FaceRig rig(nullptr, g.renderer->images().get());
  rig.scale = 1.5f;  // 426 × 231 px: 512 columns × 256 rows
  rig.paint();
  REQUIRE(gramTestControl(*rig.face, "gate", 0.0));
  GramShown s = rig.play(1.0);
  for (int i = 0; i < 70; ++i) s = rig.play(0.1);  // 7 s of the 1 kHz sine: the 6 s span is full
  CHECK(s.cols == 512);
  CHECK(s.texRows == 256);
  const uint64_t r0 = s.rebuilds;
  rig.scale = 4.2f;  // 1193 × 647 px: 1024 × 1024
  for (int i = 0; i < 30; ++i) s = rig.play(1.0 / 60.0);  // the size rests: one rebuild
  CHECK(s.rebuilds == r0 + 1);
  REQUIRE(s.cols == 1024);
  REQUIRE(s.texRows == 1024);
  CHECK(s.request.config.hop == 281);  // the analysis follows: 6 s across 1024 columns
  REQUIRE(s.head > 1024);
  // The sine's line is there across the whole span: at the newest columns, in the middle and 5.5 s back.
  const uint32_t y = texelRowOf(1000.0f, s.texRows, 24000.0f);
  for (const double back : {0.02, 0.25, 0.5, 0.75, 0.92}) {
    const auto bucket = static_cast<uint64_t>(s.head) - static_cast<uint64_t>(back * s.cols);
    uint32_t best = 0;
    for (int dy = -3; dy <= 3; ++dy) {
      Rgba c = 0;
      REQUIRE(gramSlotTexel(*rig.face, static_cast<uint32_t>(bucket % s.texCols), static_cast<uint32_t>(static_cast<int>(y) + dy), c));
      best = std::max(best, luma(c));
    }
    CAPTURE(back);
    CHECK(best > 300);
  }
  // And back out: the finer columns share the coarser ones (the louder per texel); still the whole span.
  rig.scale = 1.5f;
  for (int i = 0; i < 30; ++i) s = rig.play(1.0 / 60.0);
  CHECK(s.rebuilds == r0 + 2);
  REQUIRE(s.cols == 512);
  const uint32_t y2 = texelRowOf(1000.0f, s.texRows, 24000.0f);
  for (const double back : {0.02, 0.5, 0.92}) {
    const auto bucket = static_cast<uint64_t>(s.head) - static_cast<uint64_t>(back * s.cols);
    uint32_t best = 0;
    for (int dy = -2; dy <= 2; ++dy) {
      Rgba c = 0;
      REQUIRE(gramSlotTexel(*rig.face, static_cast<uint32_t>(bucket % s.texCols), static_cast<uint32_t>(static_cast<int>(y2) + dy), c));
      best = std::max(best, luma(c));
    }
    CAPTURE(back);
    CHECK(best > 300);
  }
}

// The scroll: the hosts poll a face on the readout grid (30 Hz by default). Zoomed in a column is several px, and the
// picture moved 6 – 13 px a step. A picture that scrolls faster than 60 device px a second now steps on the face's own
// clock (Face::update / nextWake: every displayed frame under the canvas), coasting between the polls.
TEST_CASE("spectrogram face: BR.P — a fast scroll steps at the display's rate between the polls") {
  struct Host final : FaceHost {
    int asked = 0;
    ui::Widget* hostWidget() noexcept override { return nullptr; }
    void faceNeedsUpdate(Face&) noexcept override { ++asked; }
  };
  for (const float zoom : {1.0f, 4.2f}) {
    Host host;
    FaceRig rig;
    rig.face->attach(&host);
    rig.scale = zoom;
    rig.paint();
    GramShown s = rig.play(1.0, chord);
    for (int i = 0; i < 120; ++i) {  // 4 s polled at 30 Hz
      stream(rig.tap, rig.feed, 1.0 / 30.0, chord, rig.at, rig.step);
      Clock::now() += 1.0 / 30.0;
      (void)rig.face->pollVoices();
      rig.paint();
    }
    REQUIRE(gramShown(*rig.face, s));
    CAPTURE(zoom);
    if (zoom < 2.0f) {  // 284 px across 6 s: 47 px a second — the readout rate is enough
      CHECK_FALSE(s.smooth);
      CHECK(host.asked == 0);
      CHECK(rig.face->nextWake() > 1e12);
      Clock::now() += 1.0 / 120.0;
      CHECK_FALSE(rig.face->update(Clock::now()));
      continue;
    }
    CHECK(s.smooth);  // 1193 px across 6 s: 199 px a second
    CHECK(host.asked >= 1);
    CHECK(rig.face->nextWake() <= Clock::now());
    // Between two polls the picture moves on every displayed frame, evenly: three 120 Hz steps and the poll's own.
    // (The first polls after the host starts stepping it settle how far behind the measured position it runs.)
    std::vector<double> steps;
    int stalls = 0;
    for (int poll = 0; poll < 40; ++poll) {
      double before = s.display;
      for (int k = 0; k < 3; ++k) {
        Clock::now() += 1.0 / 120.0;
        if (!rig.face->update(Clock::now()) && poll >= 10) ++stalls;
        rig.paint();
        REQUIRE(gramShown(*rig.face, s));
        steps.push_back(s.display - before);
        before = s.display;
      }
      stream(rig.tap, rig.feed, 1.0 / 30.0, chord, rig.at, rig.step);
      Clock::now() += 1.0 / 120.0;
      (void)rig.face->pollVoices();
      rig.paint();
      REQUIRE(gramShown(*rig.face, s));
      steps.push_back(s.display - before);
    }
    // 1024 columns across 6 s: 1.42 columns per 120 Hz step. No step stalls and none jumps (polled alone the picture
    // stood still for three steps and then moved 5.7 columns: 6.6 px).
    const std::vector<double> tail(steps.end() - 60, steps.end());
    const double lo = *std::min_element(tail.begin(), tail.end()), hi = *std::max_element(tail.begin(), tail.end());
    MESSAGE("120 Hz steps, in columns: " << lo << " … " << hi);
    CHECK(stalls == 0);
    CHECK(lo > 0.7);
    CHECK(hi < 2.2);
    CHECK(s.display <= static_cast<double>(s.head + 2));  // never past what was analysed
    // Frozen (or off screen) the face's clock stops.
    REQUIRE(gramTestControl(*rig.face, "freeze", 1.0));
    Clock::now() += 1.0 / 120.0;
    CHECK_FALSE(rig.face->update(Clock::now()));
    CHECK(rig.face->nextWake() > 1e12);
  }
}

// The colouring paths (a new column; a band of rows whose floor moved; eight texels at a time under Colour by Level, one
// at a time otherwise) write the same texels: after any paint the picture is what a fresh colouring would give.
TEST_CASE("spectrogram face: BR.P — every colouring path writes the same texels") {
  for (const float zoom : {1.0f, 2.0f, 4.2f}) {
    FaceRig rig;
    rig.scale = zoom;
    rig.paint();
    GramShown s = rig.play(1.0, movingFloor);
    for (int i = 0; i < 60; ++i) {
      s = rig.play(0.1, movingFloor);
      if (i % 10 == 9) CHECK(gramColourCheck(*rig.face) == 0);
    }
    REQUIRE(s.read > 50);
    const std::pair<const char*, double> options[] = {{"gexp", 2.5}, {"gdep", 0.4}, {"tilt", -3.0}, {"sil", 0.5},
                                                      {"gate", 0.0}, {"gate", 1.0}, {"src", 1.0}, {"src", 2.0}};
    for (const auto& [key, v] : options) {  // … and through the options
      REQUIRE(gramTestControl(*rig.face, key, v));
      for (int i = 0; i < 12; ++i) s = rig.play(0.1, movingFloor);
      CAPTURE(std::string(key));
      CHECK(gramColourCheck(*rig.face) == 0);
    }
  }
}
