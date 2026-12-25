// TX.scope: the feed's scope history (kWantScope: no spectrum analysed; reads, "none" outside the history; settles on
// silence; a watched feed wakes on sound), the Oscilloscope face (its feed from the host's source, held while painted
// and let go when hidden; the pitch timebase from a detected pitch and from the note; channels; beat slots;
// persistence; freeze; its options as the instance's data, one undo step each), the scenes device-meta-scope and
// project-meta-scope, and the UI frame cost of 4 scopes.

#include <doctest/doctest.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <memory>
#include <string>
#include <vector>

#include "../../src/views/src/meta/faces.h"  // TX.scope: the face's frame (tests)
#include "../ui/golden_check.h"
#include "pq/document/devices.h"
#include "pq/meta/oscilloscope.h"
#include "pq/ui/draw_list.h"
#include "pq/ui/face_painter.h"
#include "pq/ui/image.h"
#include "pq/ui/theme.h"
#include "pq/views/devices/analysis.h"
#include "pq/views/meta/meta_face.h"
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

double bright(double ph) {
  double v = 0.0;
  for (int k = 1; k <= 8; ++k) v += std::sin(2.0 * kPi * k * ph + 0.7 * k * k) / k;
  return 0.45 * v;
}

// Writes `seconds` of the 4-channel scope layout into the tap from frame `at`: beat (120 bpm), note Hz, L, rGain · L.
void writeScope(TapRing& tap, double seconds, float noteHz, double (*sig)(double), uint64_t& at, float rGain = 0.5f) {
  const auto n = static_cast<uint32_t>(seconds * kSr);
  std::vector<float> b(1024), hz(1024), l(1024), r(1024);
  for (uint32_t i = 0; i < n; i += 1024) {
    const uint32_t k = std::min<uint32_t>(1024, n - i);
    for (uint32_t j = 0; j < k; ++j) {
      const double t = static_cast<double>(at + j) / kSr;
      b[j] = static_cast<float>(t * 2.0);
      hz[j] = noteHz;
      l[j] = static_cast<float>(sig(t));
      r[j] = rGain * l[j];
    }
    const float* ch[4] = {b.data(), hz.data(), l.data(), r.data()};
    tap.write(ch, 4, k);
    at += k;
  }
}
double bright220(double t) { return 0.5 * bright(220.0 * t); }
double silence(double) { return 0.0; }

struct Clock {
  static double& now() {
    static double c = 10.0;
    return c;
  }
};

// A target that keeps the instance's data (one "undo step" per setData outside a gesture).
class DataTarget final : public MetaTarget {
public:
  const meta::Type* targetType() const noexcept override { return &meta::oscilloscopeType(); }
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

struct FaceRig {
  TapRing tap{4, 32768, 4096};
  SpectrumFeed feed{tap, AnalysisHub::config(kSr), SpectrumFeed::Manual{}};
  std::unique_ptr<MetaFace> face = makeFace(meta::oscilloscopeType());
  std::unique_ptr<Theme> theme;
  DrawList dl;
  int wakes = 0;
  uint64_t at = 0;
  double step = 1.0;
  explicit FaceRig(std::unique_ptr<MetaTarget> target = nullptr) {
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
    FacePainter p(dl, {{10.0f, 10.0f}, 2.0f});
    face->paintLive(p, env);
  }
  // Plays `seconds` through the tap into the feed's history, then one poll.
  ScopeShown play(double seconds, float noteHz = 0.0f, double (*sig)(double) = bright220) {
    writeScope(tap, seconds, noteHz, sig, at);
    feed.step(step += seconds);
    Clock::now() += 1.0 / 60.0;
    paint();  // painted: shown
    (void)face->pollVoices();
    ScopeShown s;
    REQUIRE(scopeShown(*face, s));
    return s;
  }
};

}  // namespace

TEST_CASE("scope feed: the history without any spectrum, none outside it, settles on silence, wakes on sound") {
  TapRing tap(4, 32768, 4096);
  SpectrumFeed feed(tap, AnalysisHub::config(kSr), SpectrumFeed::Manual{});
  CHECK(feed.scopeChannels() == 4);
  feed.setWatch(true);
  int posts = 0;
  feed.setWakePost([&] { ++posts; });
  feed.acquire(kWantScope);
  CHECK(tap.wanted());
  uint64_t at = 0;
  writeScope(tap, 0.25, 196.0f, bright220, at, -1.0f);  // a pure side signal: its mono is 0, it still sounds
  feed.step(1.0);
  CHECK(feed.hopsAnalysed() == 0);  // a scope-only consumer: no spectrum
  bool settled = true;
  CHECK(feed.scopeEnd(settled) == at);
  CHECK_FALSE(settled);
  std::vector<float> c[4];
  for (auto& v : c) v.resize(64);
  float* out[4] = {c[0].data(), c[1].data(), c[2].data(), c[3].data()};
  CHECK(feed.scopeRead(at - 32, 64, out) == 32);  // half of it is not written yet
  CHECK(c[0][0] == doctest::Approx(2.0 * static_cast<double>(at - 32) / kSr));
  CHECK(c[1][0] == 196.0f);
  CHECK(c[2][5] == doctest::Approx(bright220(static_cast<double>(at - 32 + 5) / kSr)));
  CHECK(c[3][5] == -c[2][5]);
  CHECK(std::isnan(c[0][40]));  // not held: no clock, no note, zero signal
  CHECK(std::isnan(c[1][40]));
  CHECK(c[2][40] == 0.0f);
  // Silence for longer than the longest window: settled; then sound posts one wake.
  double now = 1.0;
  for (int k = 0; k < 30; ++k) {
    writeScope(tap, 0.1, 0.0f, silence, at);
    feed.step(now += 0.1);
  }
  feed.scopeEnd(settled);
  CHECK(settled);
  CHECK(posts == 0);
  writeScope(tap, 0.1, 0.0f, bright220, at, -1.0f);
  feed.step(now += 0.1);
  feed.scopeEnd(settled);
  CHECK_FALSE(settled);
  CHECK(posts == 1);
  // Nothing arrives (the unit sleeps): silence is appended (no clock) until it rests.
  for (int k = 0; k < 40; ++k) feed.step(now += 0.1);
  const uint64_t end = feed.scopeEnd(settled);
  CHECK(end > at);
  CHECK(settled);
  CHECK(feed.scopeRead(end - 64, 64, out) == 64);
  CHECK(std::isnan(c[0][10]));
  CHECK(c[2][10] == 0.0f);
  feed.release(kWantScope);
  CHECK_FALSE(tap.wanted());
}

TEST_CASE("scope face: held while painted, a still trace from the detected pitch and from the note, let go when hidden") {
  FaceRig rig;
  REQUIRE(rig.face->wantsAnalysis());
  CHECK_FALSE(rig.tap.wanted());  // not painted yet
  rig.paint();
  CHECK(rig.tap.wanted());
  // A detected 220 Hz (no note): the default timebase (Pitch, Constant 52.2 ms).
  std::vector<double> phases;
  ScopeShown s;
  for (int k = 0; k < 40; ++k) {
    s = rig.play(1.0 / 60.0);
    if (k >= 10) phases.push_back(std::fmod(220.0 * static_cast<double>(s.start) / kSr, 1.0));
  }
  CHECK(s.hasFrame);
  CHECK(s.acquired);
  CHECK(s.pitchHz == doctest::Approx(220.0).epsilon(0.002));
  CHECK_FALSE(s.note);
  CHECK(s.span == static_cast<size_t>(52.2 * 0.001 * kSr));
  for (const double p : phases) {
    double d = p - phases.front();
    d -= std::round(d);
    CHECK(std::fabs(d) * kSr / 220.0 <= 1.0);  // the start sits on the same phase (≤ 1 sample)
  }
  CHECK(s.gain == 1.0f);  // auto gain is off by default (bug-small-fixes): the fixed gain, 1
  // The note (the module per voice): its exact period, Tracking two cycles.
  REQUIRE(scopeTestControl(*rig.face, "lock", 1.0));
  REQUIRE(scopeTestControl(*rig.face, "cyc", 2.0));
  for (int k = 0; k < 5; ++k) s = rig.play(1.0 / 60.0, 196.0f);
  CHECK(s.note);
  CHECK(s.pitchHz == doctest::Approx(196.0f));
  CHECK(s.span == static_cast<size_t>(std::llround(2.0 * kSr / 196.0)));
  // Hidden: polled but not painted — after one unanswered repaint it lets go.
  Clock::now() += 1.0;
  CHECK(rig.face->pollVoices());
  Clock::now() += 0.1;
  CHECK_FALSE(rig.face->pollVoices());
  CHECK_FALSE(rig.tap.wanted());
}

// SW.P8: the regression check of the face's per-frame work — a poll reads (and mixes) only the history frames new since
// the last one, not the tracker's whole window; once the feed has settled on silence and the flat trace is drawn, the
// silence still arriving (a stopped transport) is not analysed at all; sound analyses again at once. Results as before:
// the pitch holds through the incremental reads, and a channel change re-reads the window once.
TEST_CASE("scope face (SW.P8): work per frame follows the new frames; nothing analysed while settled on silence") {
  FaceRig rig;
  rig.paint();
  ScopeShown s = rig.play(0.5);
  const uint64_t first = s.framesRead;
  CHECK(first > 4000);  // the whole window, once
  for (int k = 0; k < 30; ++k) {
    const uint64_t read = s.framesRead, at = rig.at;
    s = rig.play(1.0 / 60.0);
    CHECK(s.framesRead - read == rig.at - at);  // ≈ 800: what arrived, nothing else
  }
  CHECK(s.pitchHz == doctest::Approx(220.0).epsilon(0.002));
  // A channel change: one re-read of the window, then incremental again.
  REQUIRE(scopeTestControl(*rig.face, "ch", 1.0));
  uint64_t read = s.framesRead;
  s = rig.play(1.0 / 60.0);
  CHECK(s.framesRead - read > 4000);
  read = s.framesRead;
  uint64_t at = rig.at;
  s = rig.play(1.0 / 60.0);
  CHECK(s.framesRead - read == rig.at - at);
  // Silence until the feed settles (2.2 s of quiet), then more silence: no frame analysed, nothing read.
  for (int k = 0; k < 160; ++k) s = rig.play(1.0 / 60.0, 0.0f, silence);
  const uint64_t analysed = s.analysed;
  read = s.framesRead;
  for (int k = 0; k < 30; ++k) s = rig.play(1.0 / 60.0, 0.0f, silence);
  CHECK(s.analysed == analysed);
  CHECK(s.framesRead == read);
  CHECK(s.hasFrame);
  // Sound again: analysed on the next poll.
  s = rig.play(1.0 / 60.0);
  CHECK(s.analysed == analysed + 1);
}

TEST_CASE("scope face: channels, freeze, persistence, beat slots") {
  FaceRig rig;
  rig.paint();
  ScopeShown s = rig.play(0.2);
  // L = x, R = x / 2: mid 3x / 4, side x / 4.
  auto peakOf = [&](uint32_t ch) {
    REQUIRE(scopeTestControl(*rig.face, "ch", ch));
    const ScopeShown r = rig.play(1.0 / 60.0);
    CHECK(r.channel == ch);
    float pk = 0.0f;
    for (const float v : r.samples) pk = std::max(pk, std::fabs(v));
    return pk;
  };
  const float left = peakOf(1), right = peakOf(2), mid = peakOf(0), side = peakOf(3);
  CHECK(left > 0.3f);
  CHECK(right == doctest::Approx(0.5f * left).epsilon(0.05));
  CHECK(mid == doctest::Approx(0.75f * left).epsilon(0.05));
  CHECK(side == doctest::Approx(0.25f * left).epsilon(0.05));
  REQUIRE(scopeTestControl(*rig.face, "ch", 1.0));
  // Freeze: the picture holds while the signal goes on.
  s = rig.play(1.0 / 60.0);
  const uint64_t start = s.start;
  REQUIRE(scopeTestControl(*rig.face, "freeze", 1.0));
  s = rig.play(0.1);
  CHECK(s.frozen);
  CHECK(s.start == start);
  REQUIRE(scopeTestControl(*rig.face, "freeze", 0.0));
  // Persistence 0.5: up to 12 traces kept.
  REQUIRE(scopeTestControl(*rig.face, "pers", 0.5));
  for (int k = 0; k < 20; ++k) s = rig.play(1.0 / 60.0);
  CHECK(s.trails == 12);
  const uint32_t before = rig.dl.vtxCurrentIdx();
  rig.paint();
  CHECK(rig.dl.vtxCurrentIdx() > before / 2);  // trails drawn
  // Beat: one bar (4 beats) at 120 bpm is 2 s; the playhead is the clock's phase in it.
  REQUIRE(scopeTestControl(*rig.face, "tb", 2.0));
  s = rig.play(0.5);
  CHECK(s.timebase == 2);
  const double beat = 2.0 * static_cast<double>(rig.at - 1) / kSr;
  CHECK(s.beatPhase == doctest::Approx(std::fmod(beat, 4.0) / 4.0).epsilon(1e-3));
  // A measurement paints its card (no crash at any span).
  REQUIRE(scopeTestControl(*rig.face, "tb", 0.0));
  s = rig.play(1.0 / 60.0);
  REQUIRE(scopeTestMeasure(*rig.face, 10.0, 228.0));
  rig.paint();
  REQUIRE(scopeTestControl(*rig.face, "sheet", 1.0));
  rig.paint();
}

// BR.U (PQ Meter 5898159): an option changed while frozen dropped the frame (other options) and, frozen, never computed
// another: the trace went blank until FREEZE was released. FREEZE holds a copy of the history: the frozen moment is
// drawn again through the new option — not blank, and not what plays now, however long the freeze lasts.
TEST_CASE("scope face: BR.U — an option changed while frozen redraws the frozen moment (not blank, not live)") {
  FaceRig rig;
  rig.paint();
  (void)rig.play(0.5);
  REQUIRE(scopeTestControl(*rig.face, "ch", 1.0));  // Left
  ScopeShown s = rig.play(1.0 / 60.0);
  REQUIRE(s.hasFrame);
  auto peak = [](const ScopeShown& x) {
    float pk = 0.0f;
    for (const float v : x.samples) pk = std::max(pk, std::fabs(v));
    return pk;
  };
  const float left = peak(s);
  REQUIRE(left > 0.3f);
  const uint64_t frozenEnd = rig.at;
  REQUIRE(scopeTestControl(*rig.face, "freeze", 1.0));
  // The channel, frozen: the same moment's right channel (R = L / 2), at once and after the paint.
  REQUIRE(scopeTestControl(*rig.face, "ch", 2.0));
  ScopeShown r;
  REQUIRE(scopeShown(*rig.face, r));
  CHECK(r.hasFrame);
  CHECK(r.channel == 2);
  CHECK(peak(r) == doctest::Approx(0.5f * left).epsilon(0.05));
  CHECK(r.start + r.span <= frozenEnd);
  rig.paint();
  CHECK(rig.dl.vtxCurrentIdx() > 500);  // (a trace, not an empty plot)
  // A long freeze: 7 s of silence pass (the feed's history is 5.5 s: nothing of the frozen moment is left in it).
  for (int k = 0; k < 28; ++k) (void)rig.play(0.25, 0.0f, silence);
  REQUIRE(scopeShown(*rig.face, s));
  CHECK(s.start == r.start);  // (held)
  REQUIRE(scopeTestControl(*rig.face, "win", 20.0));  // the window, frozen
  REQUIRE(scopeShown(*rig.face, s));
  CHECK(s.hasFrame);
  CHECK(peak(s) == doctest::Approx(0.5f * left).epsilon(0.1));  // the frozen sound, not the silence playing now
  CHECK(s.start + s.span <= frozenEnd);
  CHECK(s.span != r.span);
  // The timebase, frozen (Beat reads the whole held history into its slots), and back.
  REQUIRE(scopeTestControl(*rig.face, "tb", 2.0));
  rig.paint();
  REQUIRE(scopeShown(*rig.face, s));
  CHECK(s.hasFrame);
  CHECK(s.timebase == 2);
  REQUIRE(scopeTestControl(*rig.face, "tb", 1.0));
  REQUIRE(scopeShown(*rig.face, s));
  CHECK(s.hasFrame);
  CHECK(peak(s) > 0.1f);
  // Released: what plays now (silence).
  REQUIRE(scopeTestControl(*rig.face, "freeze", 0.0));
  s = rig.play(1.0 / 60.0, 0.0f, silence);
  CHECK(s.hasFrame);
  CHECK(peak(s) < 1e-3f);
  CHECK(s.start + s.span > frozenEnd);
}

TEST_CASE("scope face: options are the instance's data — one step per change, read back by a new face") {
  auto target = std::make_unique<DataTarget>();
  DataTarget* t = target.get();
  {
    FaceRig rig(std::move(target));
    rig.paint();
    REQUIRE(scopeTestControl(*rig.face, "tb", 0.0));
    REQUIRE(scopeTestControl(*rig.face, "glow", 0.8));
    CHECK(t->steps == 2);
    REQUIRE(t->data_ != nullptr);
    CHECK(meta::oscilloscopeType().dataProblem(*t->data_).empty());
    const meta::DataValue* g = t->data_->field("glow");
    REQUIRE(g != nullptr);
    CHECK(g->number == doctest::Approx(0.8));
    CHECK(t->data_->field("ch") == nullptr);  // defaults are not written
    // Undo (the data goes back): the face follows.
    t->data_ = std::make_shared<const meta::DataValue>(meta::DataValue::record({{"tb", meta::DataValue::num(2.0)}}));
    ScopeShown s = rig.play(0.1);
    CHECK(s.timebase == 2);
    // Keep the data for the next face.
    auto kept = std::make_unique<DataTarget>();
    kept->data_ = t->data_;
    FaceRig rig2(std::move(kept));
    s = rig2.play(0.1);
    CHECK(s.timebase == 2);
  }
}

TEST_CASE("render: device-meta-scope matches the golden image") { checkScene("device-meta-scope"); }

TEST_CASE("render: project-meta-scope matches the golden image") { checkScene("project-meta-scope"); }

TEST_CASE("scope displays: the UI frame of 4 scopes (poll + paint)" * doctest::test_suite("perf")) {
  std::vector<std::unique_ptr<FaceRig>> rigs;
  for (int i = 0; i < 4; ++i) {
    rigs.push_back(std::make_unique<FaceRig>());
    rigs.back()->paint();
    (void)rigs.back()->play(0.5);
  }
  REQUIRE(scopeTestControl(*rigs[1]->face, "ch", 4.0));    // L / R lanes
  REQUIRE(scopeTestControl(*rigs[2]->face, "pers", 0.5));  // trails
  REQUIRE(scopeTestControl(*rigs[3]->face, "win", 500.0)); // the envelope
  REQUIRE(scopeTestControl(*rigs[3]->face, "tb", 0.0));
  DrawList dl;
  auto theme = loadTheme(defaultThemePath());
  REQUIRE(theme.ok());
  double pollMs = 0.0;
  auto frame = [&] {
    for (auto& r : rigs) {
      writeScope(r->tap, 1.0 / 60.0, 0.0f, bright220, r->at);
      r->feed.step(r->step += 1.0 / 60.0);
    }
    Clock::now() += 1.0 / 60.0;
    const auto t0 = std::chrono::steady_clock::now();
    dl.reset(2560, 1440);
    for (size_t i = 0; i < rigs.size(); ++i) {
      const auto p0 = std::chrono::steady_clock::now();
      (void)rigs[i]->face->pollVoices();
      pollMs += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - p0).count();
      FaceEnv env;
      env.theme = &*theme;
      env.uiScale = 1.0f;
      FacePainter p(dl, {{20.0f + 620.0f * static_cast<float>(i % 2), 20.0f + 400.0f * static_cast<float>(i / 2)}, 2.3f});
      rigs[i]->face->paintLive(p, env);  // a 260 × 160 face at 2.3x: 600 × 370 device px
    }
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
  };
  for (int i = 0; i < 20; ++i) frame();
  pollMs = 0.0;
  std::vector<double> ms;
  for (int i = 0; i < 200; ++i) ms.push_back(frame());
  std::sort(ms.begin(), ms.end());
  MESSAGE("4 scopes (pitch, L/R lanes, persistence, 500 ms envelope), poll + paint: median " << ms[100] << " ms, p99 " << ms[198]
                                                                                            << " ms; the polls (SW.P8) mean "
                                                                                            << pollMs / 200.0 << " ms");
#ifdef PQ_OPTIMIZED
  CHECK(ms[100] < 4.0);
#endif
}

TEST_CASE("scope face: pointer — chips cycle, a row drag is one step, Alt+wheel zooms, Ctrl+drag measures") {
  auto target = std::make_unique<DataTarget>();
  DataTarget* t = target.get();
  FaceRig rig(std::move(target));
  rig.paint();
  (void)rig.play(0.3);
  auto ev = [&](FacePointer::Kind k, float x, float y, ui::Mods mods = ui::mod::kNone, uint8_t clicks = 1) {
    FacePointer e;
    e.kind = k;
    e.local = {x, y};
    e.device = {2.0f * x, 2.0f * y};
    e.pxPerUnit = 2.0f;
    e.mods = mods;
    e.clicks = clicks;
    return rig.face->onPointer(e);
  };
  // The timebase chip: Pitch → Beat → Fixed (Shift: back).
  CHECK(ev(FacePointer::Kind::Down, 20.0f, 17.0f));
  ScopeShown s = rig.play(1.0 / 60.0);
  CHECK(s.timebase == 2);
  CHECK(ev(FacePointer::Kind::Down, 20.0f, 17.0f, ui::mod::kShift));
  s = rig.play(1.0 / 60.0);
  CHECK(s.timebase == 1);
  CHECK(t->steps == 2);
  // SET (it opens on DISPLAY), the ANALYSIS tab, then drag the Window row (Pitch: Timebase, Pitch lock, Pitch from,
  // Window …) up: one undo step (the tab is view state: no step).
  auto find = [&](int32_t part) {  // VZ.1: the centre of a part, found through hitTest
    float sx = 0.0f, sy = 0.0f;
    int n = 0;
    for (float y = 0.0f; y < 200.0f; y += 0.5f)
      for (float x = 0.0f; x < 540.0f; x += 0.5f)  // (BR.ui: the sheet opens right of the face)
        if (rig.face->hitTest({x, y}, 2.0f) == part) {
          sx += x;
          sy += y;
          ++n;
        }
    REQUIRE(n > 0);
    return Vec2{sx / static_cast<float>(n), sy / static_cast<float>(n)};
  };
  CHECK(ev(FacePointer::Kind::Down, 230.0f, 17.0f));
  const Vec2 tab = find(90);  // sheet::kTabBase + kAnalysis
  CHECK(ev(FacePointer::Kind::Down, tab.x, tab.y));
  const Vec2 row = find(103);
  CHECK(ev(FacePointer::Kind::Down, row.x, row.y));
  CHECK(rig.face->dragging());
  CHECK(ev(FacePointer::Kind::Move, row.x, row.y - 20.0f));
  CHECK(ev(FacePointer::Kind::Move, row.x, row.y - 40.0f));
  CHECK(ev(FacePointer::Kind::Up, row.x, row.y - 40.0f));
  CHECK(t->steps == 3);
  const meta::DataValue* win = t->data_->field("win");
  REQUIRE(win != nullptr);
  CHECK(win->number > 52.2);
  CHECK(ev(FacePointer::Kind::Down, 230.0f, 17.0f));  // close the sheet
  // Alt+wheel over the plot zooms (the canvas keeps the plain wheel).
  FacePointer w;
  w.kind = FacePointer::Kind::Wheel;
  w.local = {130.0f, 80.0f};
  w.wheel = {0.0f, 3.0f};
  CHECK_FALSE(rig.face->onPointer(w));
  w.mods = ui::mod::kAlt;
  CHECK(rig.face->onPointer(w));
  // Ctrl+drag measures; Esc clears; a plain drag pans while zoomed; a double-click resets the zoom.
  CHECK(ev(FacePointer::Kind::Down, 60.0f, 80.0f, ui::mod::kCtrl));
  CHECK(ev(FacePointer::Kind::Move, 120.0f, 80.0f, ui::mod::kCtrl));
  CHECK(ev(FacePointer::Kind::Up, 120.0f, 80.0f, ui::mod::kCtrl));
  ui::KeyEvent esc;
  esc.key = ui::key::kEscape;
  CHECK(rig.face->onKey(esc));
  CHECK_FALSE(rig.face->onKey(esc));
  CHECK(ev(FacePointer::Kind::Down, 100.0f, 80.0f));
  CHECK(ev(FacePointer::Kind::Move, 80.0f, 80.0f));
  CHECK(ev(FacePointer::Kind::Up, 80.0f, 80.0f));
  CHECK(ev(FacePointer::Kind::Down, 100.0f, 80.0f, ui::mod::kNone, 2));
  CHECK_FALSE(ev(FacePointer::Kind::Down, 100.0f, 80.0f));  // not zoomed: the host's (select, move)
}


namespace {
float gAmp = 1.0f;
double sine220(double t) { return gAmp * std::sin(2.0 * kPi * 220.0 * t); }
double slow05(double t) { return std::sin(2.0 * kPi * 0.5 * t); }
double slowLevel(double t) { return 0.2 + 0.05 * t; }
// The largest displayed |value| (gain applied) of a frame.
float shownPeak(const ScopeShown& s) {
  float pk = 0.0f;
  for (const float v : s.samples) pk = std::max(pk, std::fabs(v) * s.gain);
  return pk;
}
}  // namespace

TEST_CASE("scope face: auto gain — off by default; on, a ±1 wave fits, a jump up is never drawn off the plot (bug-small-fixes)") {
  FaceRig rig;
  rig.paint();
  REQUIRE(scopeTestControl(*rig.face, "ch", 1.0));  // L: the wave as written
  gAmp = 1.0f;
  ScopeShown s = rig.play(0.2, 0.0f, sine220);
  CHECK(s.gain == 1.0f);  // the default: a fixed ×1, a ±1 wave exactly full scale
  REQUIRE(scopeTestControl(*rig.face, "agc", 1.0));
  for (int k = 0; k < 30; ++k) {
    s = rig.play(1.0 / 60.0, 0.0f, sine220);
    CHECK(shownPeak(s) <= 0.9f + 1e-4f);  // the ±1 peaks inside the plot, a 10 % margin
  }
  CHECK(shownPeak(s) == doctest::Approx(0.9f).epsilon(0.01));
  // Quiet for 5 s (the peak memory forgets the loud past), then four times louder: drawn inside at once.
  gAmp = 0.25f;
  for (int k = 0; k < 300; ++k) s = rig.play(1.0 / 60.0, 0.0f, sine220);
  CHECK(s.gain == doctest::Approx(3.6f).epsilon(0.02));
  gAmp = 1.0f;
  for (int k = 0; k < 10; ++k) {
    s = rig.play(1.0 / 60.0, 0.0f, sine220);
    CHECK(shownPeak(s) <= 0.9f + 1e-4f);  // (before: the gain eased down from ×4: the wave ran off the plot)
  }
}

TEST_CASE("scope face: a slow wave — one steady gain, no phantom pitch, the newest samples shown (bug-small-fixes)") {
  // Before: a 0.5 Hz sine read as a 6 – 7 kHz pitch (the trace shape-locked to it, a note readout of nonsense), and auto
  // gain scaled the 52 ms in view to 0.72 every frame — ×1.2 … ×18, lagging, the trace up to ±3.8 (off the plot).
  for (const int agc : {0, 1}) {
    CAPTURE(agc);
    FaceRig rig;
    rig.paint();
    REQUIRE(scopeTestControl(*rig.face, "ch", 1.0));
    REQUIRE(scopeTestControl(*rig.face, "trig", 0.0));  // free running: every frame ends at the newest sample
    REQUIRE(scopeTestControl(*rig.face, "agc", agc));
    ScopeShown s;
    float lo = 1e9f, hi = 0.0f;
    for (int k = 0; k < 300; ++k) {  // 5 s: two and a half cycles
      s = rig.play(1.0 / 60.0, 0.0f, slow05);
      CHECK(s.pitchHz == 0.0f);
      CHECK(s.start + s.span == rig.at);
      CHECK(shownPeak(s) <= (agc ? 0.9f : 1.0f) + 1e-4f);
      if (k >= 60) {  // past the first second: a whole half-cycle seen
        lo = std::min(lo, s.gain);
        hi = std::max(hi, s.gain);
      }
    }
    CHECK(hi <= lo * 1.001f);  // one gain over the cycles
    if (agc) CHECK(hi == doctest::Approx(0.9f).epsilon(0.01));
  }
  // A slowly moving level: no pitch either (with auto gain it sits at 0.9 — the level is all there is to scale).
  FaceRig rig;
  rig.paint();
  for (int k = 0; k < 60; ++k) CHECK(rig.play(1.0 / 60.0, 0.0f, slowLevel).pitchHz == 0.0f);
}

// A feed's analysers (0.4 MB each) are made for a spectrum, its history (1 MB a channel) goes once nobody has shown it.
TEST_CASE("scope feed: no analysers for a scope alone; the history is given back when idle and allocated again") {
  TapRing tap(4, 32768, 4096);
  SpectrumFeed feed(tap, AnalysisHub::config(kSr), SpectrumFeed::Manual{});
  CHECK(feed.pointHz(0) > 0.0f);  // (the axis is there from the start)
  CHECK(feed.historyBytes() == 0);
  feed.acquire(kWantScope);
  uint64_t at = 0;
  writeScope(tap, 0.25, 196.0f, bright220, at);
  feed.step(1.0);
  CHECK_FALSE(feed.analysersMade());
  const size_t full = feed.historyBytes();
  CHECK(full >= 4u * SpectrumFeed::kScopeFrames * sizeof(float));
  CHECK_FALSE(feed.trim(1e12, 0.0));  // shown: kept
  feed.release(kWantScope);
  CHECK_FALSE(feed.trim(0.0, 1.0));  // not for long enough
  CHECK(feed.trim(1e12, 1.0));
  CHECK(feed.historyBytes() == 0);
  CHECK_FALSE(feed.trim(1e12, 1.0));
  // Read while it has none: nothing is held.
  std::vector<float> c[4];
  for (auto& v : c) v.resize(64, 1.0f);
  float* out[4] = {c[0].data(), c[1].data(), c[2].data(), c[3].data()};
  (void)feed.scopeRead(at - 64, 64, out);
  CHECK(std::isnan(c[0][10]));
  CHECK(c[2][10] == 0.0f);
  // Shown again: it works as before.
  feed.acquire(kWantScope);
  CHECK(feed.historyBytes() == full);
  writeScope(tap, 0.25, 196.0f, bright220, at);
  feed.step(1.3);
  bool settled = true;
  const uint64_t end = feed.scopeEnd(settled);
  CHECK_FALSE(settled);
  CHECK(feed.scopeRead(end - 64, 64, out) == 64);
  CHECK(c[1][10] == 196.0f);
  // A spectrum wanted beside it: its analysers now.
  feed.acquire(kWantOutput);
  writeScope(tap, 0.25, 196.0f, bright220, at);
  feed.step(1.6);
  CHECK(feed.analysersMade());
  CHECK(feed.hopsAnalysed() > 0);
  feed.release(kWantOutput);
  feed.release(kWantScope);
}
