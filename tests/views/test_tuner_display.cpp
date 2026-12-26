// FX.3 (pq/meta/tuner.h; src/views/src/meta/tuner_face.cpp): the Tuner.
//   tones      synthetic tones through the tap (the Oscilloscope's layout) into the face: the detected Hz, the nearest
//              degree of the target's tuning and the cents off it, the needle's span — in 12-EDO, 31-EDO and a JI scale
//              (5-limit major, by ratios), and with no tuning known (12-EDO at A 440, Live's octave numbers)
//   history    pitched frames fill the strip, silence leaves gaps; a face not painted lets its feed go
//   module     a Tuner module on a MIDI track: its panel is the face; its track's tuning names the degree (the default
//              12-EDO's "A4"-style names through DocTarget::pitchName); golden tuner-panel (a reading shown, 2x)

#include <doctest/doctest.h>

#include <array>
#include <cmath>
#include <memory>
#include <string>
#include <vector>

#include "../../src/views/src/meta/faces.h"  // FX.3: what the face shows (tests)
#include "../ui/golden_check.h"
#include "pq/document/devices.h"
#include "pq/document/edit_devices.h"
#include "pq/document/edit_tracks.h"
#include "pq/document/modules.h"
#include "pq/meta/tuner.h"
#include "pq/ui/draw_list.h"
#include "pq/ui/face_painter.h"
#include "pq/ui/image.h"
#include "pq/ui/test_driver.h"
#include "pq/ui/theme.h"
#include "pq/views/devices/analysis.h"
#include "pq/views/fake_transport.h"
#include "pq/views/meta/meta_face.h"
#include "pq/views/panel/group_panel_face.h"
#include "pq/views/view_context.h"

using namespace pq;
using namespace pq::views;
using namespace pq::views::devices;
using namespace pq::ui;

namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr double kSr = 48000.0;
constexpr double kRef = 261.6255653005986;  // the tunings' degree 0 (middle C)

// A tuning as a target sees it: the degrees of one equave in cents (ascending, the first 0), an equave, names.
struct TestTuning {
  std::vector<double> cents;
  double equave = 1200.0;
  std::vector<std::string> names;
};
TestTuning edo(int n) {
  TestTuning t;
  for (int d = 0; d < n; ++d) {
    t.cents.push_back(1200.0 * d / n);
    t.names.push_back(std::to_string(d));
  }
  return t;
}
TestTuning ji() {  // 5-limit major
  TestTuning t;
  const std::array<std::pair<int, int>, 7> r = {{{1, 1}, {9, 8}, {5, 4}, {4, 3}, {3, 2}, {5, 3}, {15, 8}}};
  for (const auto& [n, d] : r) {
    t.cents.push_back(1200.0 * std::log2(static_cast<double>(n) / d));
    t.names.push_back(std::to_string(n) + "/" + std::to_string(d));
  }
  return t;
}

// A target with a tuning (none: no tuning known) and the instance's data.
class TuningTarget final : public MetaTarget {
public:
  explicit TuningTarget(std::optional<TestTuning> t, meta::DataPtr data) : t_(std::move(t)), data_(std::move(data)) {}
  const meta::Type* targetType() const noexcept override { return &meta::tunerType(); }
  double value(size_t) const override { return 0.0; }
  void begin(const char*) override {}
  void set(size_t, double) override {}
  void end() override {}
  void cancel() override {}
  void reset(size_t) override {}
  void pitchGuides(float lo, float hi, std::vector<PitchGuide>& out) const override {
    out.clear();
    if (!t_) return;
    for (int eq = -6; eq <= 6; ++eq)
      for (size_t d = 0; d < t_->cents.size(); ++d) {
        const double hz = kRef * std::exp2((eq * t_->equave + t_->cents[d]) / 1200.0);
        if (hz >= lo && hz <= hi) out.push_back({static_cast<float>(hz), static_cast<int32_t>(d), eq});
      }
  }
  uint64_t guidesKey() const override { return 7; }
  meta::DataPtr data() const override { return data_ ? data_ : MetaTarget::data(); }
  std::string pitchName(const PitchGuide& g) const override {
    return t_ ? t_->names[static_cast<size_t>(g.degree)] + " " + std::to_string(g.equave) : std::string();
  }

private:
  std::optional<TestTuning> t_;
  meta::DataPtr data_;
};

struct Clock {
  static double& now() {
    static double c = 10.0;
    return c;
  }
};

// The tap in the Oscilloscope's layout (beat, note, L, R), a face over it.
struct Rig {
  double sr;
  TapRing tap{4, 32768, 4096};
  SpectrumFeed feed;
  std::unique_ptr<MetaFace> face = makeFace(meta::tunerType());
  std::unique_ptr<Theme> theme;
  DrawList dl;
  uint64_t at = 0;
  double step = 1.0;
  explicit Rig(std::optional<TestTuning> t, double rate = kSr, meta::DataPtr data = {})
      : sr(rate), feed(tap, AnalysisHub::config(rate), SpectrumFeed::Manual{}) {
    auto th = loadTheme(defaultThemePath());
    REQUIRE(th.ok());
    theme = std::make_unique<Theme>(*th);
    MetaFace::setClock(+[]() -> double { return Clock::now(); });
    REQUIRE(face != nullptr);
    face->bind(std::make_unique<TuningTarget>(std::move(t), std::move(data)), nullptr);
    face->setAnalysis([this] { return &feed; }, [] {});
  }
  ~Rig() { MetaFace::setClock(nullptr); }
  void paint() {
    dl.reset(1000, 600);
    FaceEnv env;
    env.theme = theme.get();
    env.uiScale = 1.0f;
    FacePainter p(dl, {{10.0f, 10.0f}, 2.0f});
    face->paintLive(p, env);
  }
  // `seconds` of a tone at `hz` (a few harmonics: a tuner's usual input; amp 0: silence), polled every 1/60 s.
  TunerShown play(double seconds, double hz, double amp = 0.4) {
    const auto frames = static_cast<uint32_t>(seconds * sr);
    std::vector<float> b(800), note(800, 0.0f), l(800);
    for (uint32_t i = 0; i < frames; i += 800) {
      const uint32_t k = std::min<uint32_t>(800, frames - i);
      for (uint32_t j = 0; j < k; ++j) {
        const double t = static_cast<double>(at + j) / sr;
        b[j] = static_cast<float>(2.0 * t);
        double v = 0.0;
        for (int h = 1; h <= 4; ++h) v += std::sin(2.0 * kPi * hz * h * t) / h;
        l[j] = static_cast<float>(amp * v);
      }
      const float* ch[4] = {b.data(), note.data(), l.data(), l.data()};
      tap.write(ch, 4, k);
      at += k;
      feed.step(step += static_cast<double>(k) / sr);
      Clock::now() += static_cast<double>(k) / sr;
      paint();
      (void)face->pollVoices();
    }
    TunerShown s;
    REQUIRE(tunerShown(*face, s));
    return s;
  }
};

double centsOf(double hz, double ref) { return 1200.0 * std::log2(hz / ref); }

}  // namespace

TEST_CASE("FX.3 Tuner: synthetic tones named in 12-EDO, 31-EDO and a JI scale, cents off the nearest degree") {
  struct Case {
    const char* what;
    std::optional<TestTuning> tuning;
    int32_t degree, equave;
    double offCents;  // the tone: that degree + this
    std::string name;
    double half;  // the needle's span
  };
  const TestTuning e31 = edo(31), j = ji();
  const std::vector<Case> cases = {
      {"12-EDO A, in tune", edo(12), 9, 0, 0.0, "9 0", 50.0},
      {"12-EDO A, +19.6 c (445 Hz)", edo(12), 9, 0, centsOf(445.0, 440.0), "9 0", 50.0},
      {"12-EDO an octave down, -30 c", edo(12), 4, -1, -30.0, "4 -1", 50.0},
      {"31-EDO degree 10, +5 c", e31, 10, 0, 5.0, "10 0", 600.0 / 31.0},
      {"31-EDO degree 18, -12 c", e31, 18, 0, -12.0, "18 0", 600.0 / 31.0},
      {"JI 5/4, -14 c", j, 2, 0, -14.0, "5/4 0", 0.5 * centsOf(5.0 / 4.0, 9.0 / 8.0)},
      {"JI 3/2 an octave up, +8 c", j, 4, 1, 8.0, "3/2 1", 0.5 * centsOf(3.0 / 2.0, 4.0 / 3.0)},  // (the larger gap: 9/8 below)
  };
  for (const Case& c : cases) {
    CAPTURE(std::string(c.what));
    const double degCents = c.equave * c.tuning->equave + c.tuning->cents[static_cast<size_t>(c.degree)];
    const double hz = kRef * std::exp2((degCents + c.offCents) / 1200.0);
    Rig r(c.tuning);
    const TunerShown s = r.play(0.6, hz);
    MESSAGE(c.what << ": " << s.hz << " Hz (" << hz << "), " << s.name << " " << s.cents << " c (clarity " << s.clarity << ")");
    CHECK(s.acquired);
    REQUIRE(s.pitched);
    CHECK(s.tuning);
    CHECK(std::fabs(centsOf(s.hz, hz)) < 1.0);
    CHECK(s.degree == c.degree);
    CHECK(s.equave == c.equave);
    CHECK(s.name == c.name);
    CHECK(std::fabs(s.cents - c.offCents) < 1.0);
    CHECK(s.halfStep == doctest::Approx(c.half).epsilon(1e-3));
    CHECK(s.referenceHz == doctest::Approx(kRef).epsilon(1e-6));
  }
}

TEST_CASE("OPT C1 Tuner: at its lowest pitch it reads the same from its own short history as from the longest, 192 kHz included") {
  const auto lowest = std::make_shared<const meta::DataValue>(meta::DataValue::record({{"min", meta::DataValue::num(20.0)}}));
  for (const double rate : {48000.0, 192000.0}) {
    CAPTURE(rate);
    Rig own(edo(12), rate, lowest), whole(edo(12), rate, lowest);
    whole.feed.acquire(kWantScope);
    const TunerShown a = own.play(0.5, 40.0), b = whole.play(0.5, 40.0);
    REQUIRE(a.pitched);
    REQUIRE(b.pitched);
    CHECK(a.hz == doctest::Approx(b.hz).epsilon(1e-6));
    CHECK(a.clarity == doctest::Approx(b.clarity).epsilon(1e-6));
    CHECK(own.feed.historyBytes() == whole.feed.historyBytes() / 4);
  }
}

TEST_CASE("FX.3 Tuner: no tuning known — 12-EDO at A 440 with Live's octave numbers") {
  Rig r(std::nullopt);
  const TunerShown s = r.play(0.6, 440.0 * std::exp2(7.0 / 1200.0));
  REQUIRE(s.pitched);
  CHECK_FALSE(s.tuning);
  CHECK(s.name == "A3");
  CHECK(std::fabs(s.cents - 7.0) < 1.0);
  CHECK(s.halfStep == doctest::Approx(50.0));
}

TEST_CASE("FX.3 Tuner: the history strip fills while pitched, gaps in silence; a face not painted lets its feed go") {
  Rig r(edo(12));
  TunerShown s = r.play(1.0, 330.0);
  REQUIRE(s.pitched);
  const size_t pitched = s.history;
  CHECK(pitched > 30);  // ~60 polls a second
  s = r.play(1.0, 330.0, 0.0);  // silence: the tracker holds a lost pitch for 30 frames, then drops it
  CHECK_FALSE(s.pitched);
  CHECK(s.history <= pitched + 31);
  // Not painted for longer than 0.5 s: after one unanswered repaint it lets go.
  for (int i = 0; i < 4; ++i) {
    Clock::now() += 0.4;
    (void)r.face->pollVoices();
  }
  REQUIRE(tunerShown(*r.face, s));
  CHECK_FALSE(s.acquired);
}

namespace {

const doc::DeviceLibrary& devLib() {
  static std::unique_ptr<doc::DeviceLibrary> lib = [] {
    auto res = doc::loadDeviceLibrary(std::string(PQ_TEST_DATA_DIR) + "/../stdlib");
    REQUIRE_MESSAGE(res.ok(), (res.ok() ? std::string() : res.error().message));
    return std::move(*res);
  }();
  return *lib;
}

}  // namespace

TEST_CASE("FX.3 Tuner module: its panel is the face, the track's tuning names the degree; render: tuner-panel (2x)") {
  FakeTransport port;
  ViewContext ctx{port};
  ctx.setDeviceLibrary(&devLib());
  doc::DocumentStore& st = ctx.store();
  auto run = [&](const doc::ops::EditResult& e) {
    REQUIRE_MESSAGE(e.ok(), (e.ok() ? std::string() : e.error().message));
    REQUIRE(st.dispatch(e->command).ok());
    return *e;
  };
  const doc::TrackId track = run(doc::ops::createTrack(*st.current(), st.ids(), doc::TrackKind::Midi, {}, "Tune")).tracks.at(0);
  doc::IdSource local;
  doc::EngineRoles roles;
  const doc::ops::Edit e = run(doc::ops::pasteBlocks(*st.current(), st.ids(), track, doc::engineModuleBlocks(local, doc::ModuleKind::Tuner, {}, &roles)));
  const doc::DeviceId group = e.devices.at(roles.group.value - 1);
  const doc::PanelPtr panel = doc::findDevice(*ctx.doc(), group).device->panel;
  REQUIRE(panel != nullptr);
  CHECK(panel->width == 240.0f);
  CHECK(panel->height == 150.0f);
  const float scale = 2.0f;
  TestDriver d(static_cast<uint32_t>(panel->width * scale), static_cast<uint32_t>(panel->height * scale), scale);
  panel::PanelHost* host = nullptr;
  auto face = std::make_unique<panel::GroupPanelFace>(panel::docPanelSource(ctx, group, false),
                                                      panel::makeDocPanelTarget(ctx, group, [&host]() -> Widget* { return host; }));
  host = &d.setRoot<panel::PanelHost>("panel", std::move(face));
  d.tree().layoutNow();
  REQUIRE(d.enableGpu().ok());
  d.advance(0.1);
  // The panel's own Tuner face (the target shares one per binding): a reading as if detected, 445 Hz with a history.
  const doc::PanelElement* rich = nullptr;
  for (const doc::PanelElement& el : panel->elements)
    if (el.kind == "tuner") rich = &el;
  REQUIRE(rich != nullptr);
  REQUIRE_FALSE(rich->bindings.empty());
  const std::shared_ptr<MetaFace> tf = host->panelFace()->target().engineFace(rich->bindings[0], "tuner", host);
  REQUIRE(tf != nullptr);
  std::vector<float> trail;
  for (int i = 0; i < 90; ++i) trail.push_back(i < 20 ? std::nanf("") : static_cast<float>(30.0 * std::exp(-0.05 * (i - 20)) * std::cos(0.4 * i) + 19.6));
  REQUIRE(tunerTestReading(*tf, 445.0f, 0.97f, trail));
  TunerShown s;
  REQUIRE(tunerShown(*tf, s));
  CHECK(s.tuning);  // the track's (the project's default tuning)
  CHECK(s.pitched);
  CHECK_FALSE(s.name.empty());
  CHECK(std::fabs(s.cents - centsOf(445.0, 440.0)) < 0.05);  // the default 12-EDO has A = 440
  MESSAGE("445 Hz in the track's tuning: " << s.name << " " << s.cents << " c, ref " << s.referenceHz << " Hz");
  host->notifyChanged();
  d.advance(0.1);
  auto img = d.render();
  REQUIRE_MESSAGE(img.ok(), (img.ok() ? "" : img.error().message));
  auto ref = readPng(std::string(PQ_TEST_DATA_DIR) + "/views/golden/tuner-panel.png");
  if (!ref) {
    (void)writePng("tuner-panel.actual.png", *img);
    FAIL_CHECK("no golden tuner-panel: wrote tuner-panel.actual.png");
  } else {
    ImageDiff diff;
    CHECK(pq::ui::test::matchesGolden("tuner-panel", *img, *ref, true, &diff));
  }
  d.tree().setRoot(std::make_unique<Widget>());
}
