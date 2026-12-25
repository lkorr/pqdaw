// VS.4 (docs/plans/VS.md): drawing EQ lines on the Visualizer's spectrogram, through the real pointer and key dispatch, and
// what the picture makes of a paint EQ without playing.
//   the strip     the EQ tools only over exactly one source, else off with the reason; its controls over the selected line
//   the gestures  click, drag, wheel, right click, Delete, Esc: one undo step each, the document at every step of a drag
//   the gain      EqShape against the filter design's response in double precision, still and moving; where two EQs differ
//   the picture   only the columns an edit changes are composed; a print through one EQ × (another / it) = a print through
//                 the other: the analyser over the sound filtered by the same design, and as pixels
#include <doctest/doctest.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <complex>
#include <cstdio>
#include <memory>
#include <numbers>
#include <string>
#include <vector>

#include "../../src/views/src/visualizer/eq_lines.h"
#include "../../src/views/src/visualizer/eq_shape.h"
#include "../../src/views/src/visualizer/source_eq.h"
#include "../../src/views/src/visualizer/visualizer_window.h"
#include "pq/document/commands.h"
#include "pq/document/paint_eq.h"
#include "pq/dsp/svf_design.h"
#include "pq/ui/image.h"
#include "pq/ui/overlay.h"
#include "pq/ui/test_driver.h"
#include "pq/views/fake_transport.h"
#include "pq/views/visualizer.h"
#include "visualizer_fixture.h"

using namespace pq;
using namespace pq::ui;
using namespace pq::views;
using namespace pq::views::visualizer;
using pq::dsp::PrintStore;
using pq::views::vtest::TestVisualizerPort;

namespace {

constexpr double kBeat = static_cast<double>(kPpq);
constexpr double kNode = static_cast<double>(PrintStore::kColumnTicks);

std::shared_ptr<const PaintLog> heardWith(std::initializer_list<PaintState> l) { return std::make_shared<const PaintLog>(l); }

struct Stage {
  FakeTransport transport;
  ViewContext ctx{transport};
  TestVisualizerPort port;
  TestDriver d;
  Widget* from = nullptr;
  VisualizerWindow* w = nullptr;
  doc::TrackId a, b;

  // Two tracks printed for 16 beats, the first shown alone.
  Stage() : d(1400, 420) {  // (VS.11: wide enough for the slider beside what Dynamic adds)
    ctx.newProject();
    std::vector<doc::TrackId> old;
    for (const doc::TrackPtr& t : ctx.doc()->tracks) old.push_back(t->id);
    for (const doc::TrackId t : old) REQUIRE(ctx.store().dispatch(doc::RemoveTrack{t}).ok());
    ctx.setVisualizerPort(&port);
    auto& root = d.setRoot<Widget>("root");
    root.setLayout(LayoutKind::Stack);
    from = &root.add<Widget>("app");
    root.add<OverlayLayer>("overlay");
    d.tree().layoutNow();
    a = track("Pad", 0x8499F0), b = track("Bass", 0x4BB416);
    ViewPrefs p = ctx.viewPrefs();
    p.visualizerX = p.visualizerY = 0.0f, p.visualizerW = 1400.0f, p.visualizerH = 420.0f;
    p.visualizerStereo = false;
    ctx.setViewPrefs(p);
    toggleVisualizer(*from, ctx);
    w = findVisualizer(*from);
    REQUIRE(w != nullptr);
    d.tree().layoutNow();
    w->print().setTimeView(0.0, w->print().plotRect().w / (16.0 * kBeat));
    pick(0);
    d.advance(0.1);
  }
  ~Stage() { d.tree().setRoot(std::make_unique<Widget>()); }

  doc::TrackId track(const std::string& name, uint32_t rgb, doc::TrackKind kind = doc::TrackKind::Audio) {
    doc::Track t = doc::makeTrack(ctx.store().ids().track(), kind, name);
    t.colour = doc::Colour{rgb};
    const doc::TrackId id = t.id;
    REQUIRE(ctx.store().dispatch(doc::AddTrack{std::make_shared<const doc::Track>(std::move(t)), {}}).ok());
    VisualizerSource s;
    s.source = static_cast<uint32_t>(port.list.size());
    s.track = id;
    s.name = name;
    s.rgb = rgb;
    s.paint = heardWith({{1, {}}});
    port.list.push_back(s);
    vtest::print(port.store, s.source, 1, name, 0.0, 16.0);
    return id;
  }
  static Vec2 centre(const IRect& r) { return {static_cast<float>(r.x) + 0.5f * static_cast<float>(r.w), static_cast<float>(r.y) + 0.5f * static_cast<float>(r.h)}; }
  void pick(size_t i) { d.click(centre(w->legend().itemRect(i))); }
  void press(const char* control) { d.click(centre(w->tools().find(control)->rect())); }
  Vec2 at(double hz) { return {static_cast<float>(centre(w->print().plotRect()).x), w->print().yOfRow(dsp::sourceRowOf(static_cast<float>(hz)))}; }
  std::optional<doc::PaintEq> eq(doc::TrackId t) const { return doc::paintEq(*ctx.doc(), t); }
  std::vector<doc::PaintBand> bands() const {
    const auto e = eq(a);
    return e ? e->bands : std::vector<doc::PaintBand>{};
  }
  size_t steps() { return ctx.store().history().cursor(); }
  double hz(size_t i) const { return bands().at(i).frequency.at(0.0); }
  double db(size_t i) const { return bands().at(i).gain.at(0.0); }
  double width(size_t i) const { return widthOfQ(bands().at(i).q.at(0.0)); }
  // The band nearest to a frequency (the EQ keeps them in its own order).
  size_t near(double f) const {
    size_t out = 0;
    for (size_t i = 1; i < bands().size(); ++i)
      if (std::fabs(std::log2(hz(i) / f)) < std::fabs(std::log2(hz(out) / f))) out = i;
    return out;
  }
};

// A track with a paint EQ, for EQs with the document's own curves.
struct Painted {
  doc::DocumentStore store;
  doc::TrackId track;
  Painted() {
    doc::Track t = doc::makeTrack(store.ids().track(), doc::TrackKind::Audio, "A");
    track = t.id;
    REQUIRE(store.dispatch(doc::AddTrack{std::make_shared<const doc::Track>(std::move(t)), {}}).ok());
  }
  doc::DeviceId edit(const doc::ops::PaintBandEdit& e) {
    const auto r = doc::ops::paintBands(*store.current(), store.ids(), track, std::span(&e, 1), "EQ");
    REQUIRE_MESSAGE(r.ok(), (r.ok() ? std::string() : r.error().message));
    REQUIRE(store.dispatch(r->command).ok());
    return r->devices.size() > 1 ? r->devices[1] : doc::DeviceId{};
  }
  doc::DeviceId line(double hz, double q, double db, uint32_t type = 4) {
    doc::ops::PaintBandEdit e;
    e.hz = hz, e.q = q, e.gainDb = db, e.type = type;
    return edit(e);
  }
  // A cut that fades in and out over [from, to] beats.
  doc::DeviceId stroke(double hz, double q, double db, double from, double to) {
    doc::ops::PaintBandEdit e;
    e.hz = hz, e.q = q, e.gainDb = 0.0;
    doc::ops::PaintStretch s;
    const auto at = [&](double beat, double units) {
      s.gain.push_back({static_cast<Ticks>(beat * kBeat), static_cast<float>(doc::paintPosition(doc::BandRole::Gain, units)), 0.0f, {}});
    };
    at(from, 0.0), at(0.5 * (from + to), db), at(to, 0.0);
    e.stretches.push_back(std::move(s));
    return edit(e);
  }
  doc::PaintEq eq() const { return doc::paintEq(*store.current(), track).value(); }
  std::shared_ptr<const doc::PaintEq> shared() const { return std::make_shared<const doc::PaintEq>(eq()); }
};

// |H|² of the bands at a tick, in double, straight from the design.
double response(const doc::PaintEq& eq, double tick, double hz, double rate) {
  double p = 1.0;
  for (const doc::PaintBand& b : eq.bands) {
    dsp::SvfParams x = dsp::svfParamsFromInputs(static_cast<float>(b.frequency.at(tick)), static_cast<float>(b.q.at(tick)),
                                                static_cast<float>(std::pow(10.0, b.gain.at(tick) / 20.0)), static_cast<float>(b.type), static_cast<float>(b.stages), 0.0f, rate);
    p *= std::norm(dsp::svfResponse(x, 2.0 * std::numbers::pi * hz / rate));
  }
  return p;
}
double dbOf(double power) { return 10.0 * std::log10(std::max(power, 1e-30)); }

// `x` through the bands as they are at tick 0: the sections of the design as difference equations.
std::vector<float> filtered(const std::vector<float>& in, const doc::PaintEq& eq, double rate) {
  std::vector<double> x(in.begin(), in.end());
  for (const doc::PaintBand& b : eq.bands) {
    dsp::SvfSection s[dsp::kSvfMaxStages];
    const uint32_t n = dsp::svfDesign(dsp::svfParamsFromInputs(static_cast<float>(b.frequency.at(0.0)), static_cast<float>(b.q.at(0.0)),
                                                               static_cast<float>(std::pow(10.0, b.gain.at(0.0) / 20.0)), static_cast<float>(b.type), static_cast<float>(b.stages), 0.0f, rate), s);
    for (uint32_t k = 0; k < n; ++k) {
      // H = (n2 u² + n1 u + n0) / (u² + e1 u + e0), u = z − 1.
      const dsp::SvfSectionPoly p = dsp::svfSectionPoly(dsp::svfKernelCoefs(s[k]));
      const double b0 = p.n2, b1 = p.n1 - 2.0 * p.n2, b2 = p.n2 - p.n1 + p.n0, a1 = p.e1 - 2.0, a2 = 1.0 - p.e1 + p.e0;
      double s1 = 0.0, s2 = 0.0;
      for (double& v : x) {
        const double y = b0 * v + s1;
        s1 = b1 * v - a1 * y + s2;
        s2 = b2 * v - a2 * y;
        v = y;
      }
    }
  }
  std::vector<float> out(x.size());
  for (size_t i = 0; i < x.size(); ++i) out[i] = static_cast<float>(x[i]);
  return out;
}

std::vector<dsp::SourceColumn> analysedSound(const std::vector<float>& l, const std::vector<float>& r) {
  static dsp::SourceKernel kernel(vtest::kRate);
  std::vector<dsp::SourceColumn> out;
  dsp::SourceAnalyzer x(kernel, 0.0);
  x.push(l.data(), r.data(), static_cast<uint32_t>(l.size()), [&](const dsp::SourceColumn& c) { out.push_back(c); });
  return out;
}

}  // namespace

// ---- the gain ----------------------------------------------------------------------------------------------------------------

TEST_CASE("VS.4 eq shape: the response of the filter design at every row, still and moving") {
  Painted p;
  p.line(120.0, 0.7, 9.0);
  p.line(1000.0, 12.0, -24.0);
  p.line(6000.0, 1.4, 5.0);
  p.line(9000.0, 0.7, -7.0, static_cast<uint32_t>(dsp::SvfMode::HighShelf));
  p.line(30.0, 0.71, 0.0, static_cast<uint32_t>(dsp::SvfMode::Highpass));
  for (const double rate : {44100.0, 48000.0, 96000.0}) {
    const doc::PaintEq eq = p.eq();
    const EqShape shape(eq, rate);
    REQUIRE(shape.still() != nullptr);
    double worst = 0.0;
    for (uint32_t r = 0; r < kRows; ++r) {
      const double hz = dsp::sourceRowHz(static_cast<float>(r) + 0.5f);
      worst = std::max(worst, std::fabs(dbOf(shape.still()[r]) - dbOf(response(eq, 0.0, hz, rate))));
    }
    MESSAGE("still, " << rate << " Hz: at most " << worst << " dB off");
    CHECK(worst < 0.01);
  }
  // A stroke on top: the mean of the power over a column, at each level.
  p.stroke(2500.0, 3.0, -18.0, 4.0, 8.0);
  const doc::PaintEq eq = p.eq();
  const EqShape shape(eq, 48000.0);
  CHECK(shape.still() == nullptr);
  AlignedBuffer<float> got(kRows);
  for (const uint32_t level : {0u, 1u, 2u, 3u}) {
    const double wide = kNode * PrintStore::span(level);
    double worst = 0.0;
    for (int64_t n = static_cast<int64_t>(4.0 * kBeat / wide); n < static_cast<int64_t>(8.0 * kBeat / wide); n += level == 0 ? 11 : level == 1 ? 3 : 1) {
      const double t0 = static_cast<double>(n) * wide;
      (void)shape.over(t0, t0 + wide, got.data());
      for (uint32_t r = 3; r < kRows; r += 29) {
        const double hz = dsp::sourceRowHz(static_cast<float>(r) + 0.5f);
        double mean = 0.0;
        for (int i = 0; i < 32; ++i) mean += response(eq, t0 + (i + 0.5) / 32.0 * wide, hz, 48000.0) / 32.0;
        worst = std::max(worst, std::fabs(dbOf(got.data()[r]) - dbOf(mean)));
      }
    }
    MESSAGE("moving, columns of " << PrintStore::span(level) << ": at most " << worst << " dB off");
    CHECK(worst < 0.25);
  }
}

TEST_CASE("VS.4 eq shape: where two EQs differ") {
  Painted p;
  const doc::DeviceId line = p.line(500.0, 1.0, -6.0), stroke = p.stroke(2500.0, 3.0, -18.0, 4.0, 8.0);
  const EqShape before(p.eq(), 48000.0);
  CHECK(before.differs(EqShape(p.eq(), 48000.0)).empty());
  auto now = [&] { return EqShape(p.eq(), 48000.0); };
  // Another stroke of the same band, later: only there.
  doc::ops::PaintBandEdit e;
  e.band = stroke;
  doc::ops::PaintStretch s;
  for (const auto& [beat, db] : {std::pair{10.0, 0.0}, {11.0, -9.0}, {12.0, 0.0}})
    s.gain.push_back({static_cast<Ticks>(beat * kBeat), static_cast<float>(doc::paintPosition(doc::BandRole::Gain, db)), 0.0f, {}});
  e.stretches.push_back(std::move(s));
  p.edit(e);
  const TickSpan more = now().differs(before);
  CHECK(more.from >= 8.0 * kBeat);
  CHECK(more.from <= 10.0 * kBeat);
  CHECK(more.to == 12.0 * kBeat);
  // The line: everywhere. An EQ that does nothing: where the other one does.
  doc::ops::PaintBandEdit m;
  m.band = line, m.hz = 600.0;
  p.edit(m);
  const TickSpan all = now().differs(before);
  CHECK(all.overlaps(0.0, 1.0));
  CHECK(all.overlaps(1e9, 1e9 + 1.0));
  Painted q;
  q.stroke(2500.0, 3.0, -18.0, 4.0, 8.0);
  const TickSpan alone = differs(nullptr, std::make_shared<EqShape>(q.eq(), 48000.0).get());
  CHECK(alone.from == 4.0 * kBeat);
  CHECK(alone.to == 8.0 * kBeat);
}

// ---- the picture -------------------------------------------------------------------------------------------------------------

TEST_CASE("VS.4 picture: a print through one EQ, times the other over it, is the print through the other") {
  Painted p;
  const doc::DeviceId low = p.line(200.0, 0.8, 8.0);
  p.line(3000.0, 4.0, -15.0);
  const doc::PaintEq was = p.eq();
  doc::ops::PaintBandEdit e;
  e.band = low, e.hz = 350.0, e.gainDb = -10.0;
  p.edit(e);
  p.line(9000.0, 2.0, 12.0);
  const doc::PaintEq is = p.eq();
  const EqShape before(was, 48000.0), after(is, 48000.0);
  // Three seconds of noise (every row sounds), of chords, and of both. The gain is exact; the print itself knows a sound's
  // frequency only as well as the analyser's window does (two bins of 23 Hz), so on a slope the gain of a place that near counts.
  auto change = [&](double hz) { return dbOf(response(is, 0.0, hz, 48000.0)) - dbOf(response(was, 0.0, hz, 48000.0)); };
  const double window = 2.0 * 48000.0 / dsp::SourceKernel::kFft;
  for (const char* what : {"noise", "chords", "both"}) {
    const std::string name = what;
    std::vector<float> l(144000), r(144000);
    std::mt19937 rng(3);
    std::normal_distribution<float> g(0.0f, 0.05f);
    const vtest::Sound& pad = vtest::instrument("Pad");
    for (size_t i = 0; i < l.size(); ++i) {
      if (name != "chords") l[i] += g(rng), r[i] += g(rng);
      if (name != "noise") l[i] += pad.l[i], r[i] += pad.r[i];
    }
    const auto a = analysedSound(filtered(l, was, 48000.0), filtered(r, was, 48000.0));
    const auto b = analysedSound(filtered(l, is, 48000.0), filtered(r, is, 48000.0));
    REQUIRE(a.size() == b.size());
    // Row by row, over the time (single cells of noise move with the filter's phase).
    std::vector<double> heard(kRows), off(kRows), beyond(kRows);
    for (uint32_t i = 0; i < kRows; ++i) {
      double x = 0.0, y = 0.0;
      for (size_t c = 40; c + 10 < a.size(); ++c) x += a[c].power[i], y += b[c].power[i];
      heard[i] = dbOf(y);
      off[i] = std::fabs(dbOf(x * after.still()[i] / before.still()[i]) - dbOf(y));
      const double hz = dsp::sourceRowHz(static_cast<float>(i) + 0.5f), did = dbOf(y) - dbOf(x);
      double lo = 1e9, hi = -1e9;
      for (int k = -4; k <= 4; ++k) {
        const double c = change(std::max(5.0, hz + 0.25 * k * window));
        lo = std::min(lo, c), hi = std::max(hi, c);
      }
      beyond[i] = std::max({0.0, lo - did, did - hi});
    }
    const double loudest = *std::max_element(heard.begin(), heard.end());
    std::vector<double> loud;  // the rows within 40 dB of the loudest
    double most = 0.0;
    for (uint32_t i = 0; i < kRows; ++i)
      if (heard[i] > loudest - 40.0) {
        loud.push_back(off[i]);
        // (below 40 Hz a cell of three seconds of noise is a few draws; between two partials lies what the window spills)
        if (name == "noise" && dsp::sourceRowHz(static_cast<float>(i)) > 40.0f) most = std::max(most, beyond[i]);
      }
    std::sort(loud.begin(), loud.end());
    MESSAGE(name << ", predicted against heard: " << loud[loud.size() / 2] << " dB off in the middle, " << loud[loud.size() * 95 / 100] << " in 95 %, " << loud.back() << " at most, of " << loud.size()
                 << " rows; noise beyond the window's reach " << most);
    CHECK(loud[loud.size() / 2] < 0.1);
    CHECK(loud[loud.size() * 95 / 100] < 0.75);
    CHECK(most < 0.3);
  }
}

TEST_CASE("VS.4 picture: an edit of the EQ composes the columns it changes, and a new print of what is seen none") {
  PrintStore store;
  dsp::SourceColumn loud;
  loud.silent = false;
  loud.power.fill(1e-4f);
  auto print = [&](int64_t c0, int64_t c1, uint32_t revision) {
    for (int64_t c = c0; c < c1; ++c) store.write(0, static_cast<double>(c) * kNode, static_cast<double>(c + 1) * kNode, revision, loud);
    store.flush(0);
  };
  print(0, 600, 1);
  Painted p;
  p.stroke(2500.0, 3.0, -18.0, 200.0 / 48.0, 300.0 / 48.0);
  auto stroke = std::make_shared<const EqShape>(p.eq(), 48000.0);
  PrintPicture pic;
  std::vector<PrintPicture::Source> one(1);
  one[0].colour = {0.75f, 0.15f, 20.0f};
  one[0].then = std::make_shared<const PrintedGains>(PrintedGains{{1, nullptr}});
  const PrintPicture::Span span{0.0, 1.0 / kNode, 0.0f, 800.0f};
  auto composed = [&] {
    const uint64_t before = pic.stats().columns;
    for (int i = 0; i < 4; ++i) (void)pic.sync(nullptr, store, span, PrintPicture::Look::All);
    return pic.stats().columns - before;
  };
  pic.setSources(one);
  CHECK(composed() == 801);
  one[0].now = stroke;
  pic.setSources(one);
  const uint64_t under = composed();
  CHECK(under >= 100);
  CHECK(under <= 102);
  pic.setSources(one);
  CHECK(composed() == 0);
  // A line: everything that sounds, not the empty rest.
  p.line(500.0, 1.0, -6.0);
  one[0].now = std::make_shared<const EqShape>(p.eq(), 48000.0);
  pic.setSources(one);
  const uint64_t line = composed();
  CHECK(line >= 600);
  CHECK(line <= 601);
  // It is known now what is printed from here on: nothing that is there looks different.
  one[0].then = std::make_shared<const PrintedGains>(PrintedGains{{1, nullptr}, {2, one[0].now}});
  pic.setSources(one);
  CHECK(composed() == 0);
  print(10, 20, 2);
  CHECK(composed() == 10);
  // Taken away again.
  one[0].now = nullptr;
  pic.setSources(one);
  CHECK(composed() >= 600);
}

TEST_CASE("VS.4 picture: what the window shows after an EQ line is what it shows once the song was played through it") {
  Stage s;
  REQUIRE(s.d.enableGpu().ok());
  auto picture = [&] {
    s.d.leave();
    Image img;
    for (int i = 0; i < 5; ++i) {
      auto r = s.d.render();
      REQUIRE_MESSAGE(r.ok(), (r.ok() ? "" : r.error().message));
      img = std::move(*r);
    }
    return img;
  };
  const Image plain = picture();
  s.press("eq-line");
  s.d.click(s.at(700.0));  // −12 dB, half an octave
  REQUIRE(s.bands().size() == 1);
  s.press("find");  // (the lines are not drawn)
  const Image predicted = picture();
  // Played: every column of the track through that EQ, printed at the revision the port says goes with it.
  const std::shared_ptr<const doc::PaintEq> eq = std::make_shared<const doc::PaintEq>(*s.eq(s.a));
  const EqShape shape(*eq, s.ctx.sampleRate());
  const vtest::Analysed& pad = vtest::analysed("Pad");
  const double step = pad.hop * vtest::kTicksPerFrame;
  for (int64_t i = 0; (static_cast<double>(i) - 0.5) * step < 16.0 * kBeat; ++i) {
    dsp::SourceColumn c = pad.columns[static_cast<size_t>(i % static_cast<int64_t>(pad.columns.size()))];
    for (uint32_t r = 0; r < kRows; ++r) c.power[r] *= shape.still()[r], c.side[r] *= shape.still()[r];
    s.port.store.write(0, std::max(0.0, (static_cast<double>(i) - 0.5) * step), std::min((static_cast<double>(i) + 0.5) * step, 16.0 * kBeat), 2, c);
  }
  s.port.store.flush(0);
  s.port.list[0].paint = heardWith({{1, {}}, {2, {eq}}});
  s.port.changed();
  const Image heard = picture();
  auto apart = [&](const Image& x, const Image& y) {
    const IRect r = s.w->print().plotRect();
    double sum = 0.0;
    for (int32_t j = r.y; j < r.bottom(); ++j)
      for (int32_t i = r.x; i < r.right(); ++i)
        for (int32_t k = 0; k < 3; ++k) {
          const size_t at = (static_cast<size_t>(j) * x.width + static_cast<size_t>(i)) * 4 + static_cast<size_t>(k);
          sum += std::abs(static_cast<int>(x.rgba[at]) - static_cast<int>(y.rgba[at]));
        }
    return sum / (3.0 * r.w * r.h);
  };
  MESSAGE("mean difference of a pixel (of 255): line " << apart(plain, predicted) << ", predicted against heard " << apart(predicted, heard));
  CHECK(apart(plain, predicted) > 0.5);
  CHECK(apart(predicted, heard) < 0.15 * apart(plain, predicted));
}

// ---- the strip and the gestures ------------------------------------------------------------------------------------------------

TEST_CASE("VS.4 tools: the strip's tools, and what puts them away") {
  Stage s;
  ToolStrip& strip = s.w->tools();
  Widget* line = strip.find("eq-line");
  REQUIRE(line != nullptr);
  CHECK(line->enabled());
  CHECK_FALSE(strip.find("strength")->visible());
  s.press("eq-line");
  CHECK(strip.mode() == PlotMode::EqLine);
  CHECK(s.w->print().tool() == &s.w->lines());
  CHECK(strip.find("strength")->visible());
  CHECK(strip.find("width")->visible());
  // Pressed twice: back to finding.
  s.press("eq-line");
  CHECK(strip.mode() == PlotMode::Find);
  CHECK(s.w->print().tool() == nullptr);
  // A frozen track: nothing can be drawn on it, and a tool in hand is put away.
  s.press("eq-line");
  REQUIRE(s.ctx.store().dispatch(doc::SetTrackFrozen{s.a, true}).ok());
  CHECK_FALSE(line->enabled());
  CHECK(strip.mode() == PlotMode::Find);
  CHECK(std::string(line->info().body).find("frozen") != std::string::npos);
  s.press("eq-line");
  CHECK(strip.mode() == PlotMode::Find);
  REQUIRE(s.ctx.store().dispatch(doc::SetTrackFrozen{s.a, false}).ok());
  CHECK(line->enabled());
  // Without the spectrogram there is nothing to draw on.
  s.w->setShown(VisualizerWindow::View::Spectrogram, false);
  CHECK_FALSE(strip.visible());
}

TEST_CASE("VS.4 lines: click, drag, wheel, right click: one undo step each, heard at every step") {
  Stage s;
  s.press("eq-line");
  const size_t before = s.steps();
  const Ticks marker = s.ctx.startMarker();
  // A click: the EQ and one bell, as the strip says; the start marker stays.
  s.d.click(s.at(1000.0));
  REQUIRE(s.bands().size() == 1);
  CHECK(s.steps() == before + 1);
  CHECK(std::fabs(s.hz(0) / 1000.0 - 1.0) < 0.03);  // (a pixel)
  CHECK(std::fabs(s.db(0) + 6.0) < 0.05);
  CHECK(std::fabs(s.width(0) - 0.5) < 0.01);
  CHECK(s.eq(s.a)->exact());
  CHECK_FALSE(s.eq(s.b).has_value());
  CHECK(s.ctx.startMarker() == marker);
  CHECK(s.w->lines().selected() == s.bands()[0].id);
  // A drag of it: every frame is in the document at once, one undo step in all.
  s.d.move(s.at(1000.0));
  CHECK(s.w->lines().hovered() == s.bands()[0].id);
  s.d.down(s.at(1000.0));
  std::vector<double> way;
  for (const double hz : {1200.0, 2000.0, 3000.0}) {
    s.d.move(s.at(hz));
    s.d.advance(1.0 / 60.0);  // (it follows once a frame)
    way.push_back(s.hz(0));
  }
  CHECK(std::fabs(way[1] / 2000.0 - 1.0) < 0.05);
  s.d.up(s.at(3000.0));
  CHECK(s.bands().size() == 1);
  CHECK(std::fabs(s.hz(0) / 3000.0 - 1.0) < 0.05);
  CHECK(s.steps() == before + 2);
  REQUIRE(s.ctx.store().undo());
  CHECK(std::fabs(s.hz(0) / 1000.0 - 1.0) < 0.03);
  REQUIRE(s.ctx.store().redo());
  // The wheel over it: its width, a run is one step; elsewhere it scrolls, with Ctrl it zooms.
  for (int i = 0; i < 4; ++i) s.d.wheel(s.at(3000.0), 1.0f);
  CHECK(std::fabs(s.width(0) - 1.0) < 0.02);
  CHECK(s.steps() == before + 3);
  s.d.wheel(s.at(3000.0), 1.0f, 0.0f, mod::kCtrl);
  s.d.wheel(s.at(300.0), 1.0f);
  CHECK(std::fabs(s.width(0) - 1.0) < 0.02);
  s.w->print().setRows(0.0, kRows);
  s.d.move(s.at(300.0));
  s.d.wheel(s.at(3000.0), -4.0f);
  CHECK(std::fabs(s.width(0) - 0.5) < 0.02);
  CHECK(s.steps() == before + 4);
  // A second one by click and drag in one go; the right button takes the first away.
  s.d.drag(s.at(200.0), s.at(100.0));
  REQUIRE(s.bands().size() == 2);
  CHECK(std::fabs(s.hz(s.near(100.0)) / 100.0 - 1.0) < 0.06);
  CHECK(std::fabs(s.hz(s.near(3000.0)) / 3000.0 - 1.0) < 0.05);
  CHECK(s.steps() == before + 5);
  s.d.click(s.at(3000.0), mod::kNone, PointerButton::Right);
  REQUIRE(s.bands().size() == 1);
  CHECK(std::fabs(s.hz(0) / 100.0 - 1.0) < 0.06);
  CHECK(s.steps() == before + 6);
  s.d.click(s.at(3000.0), mod::kNone, PointerButton::Right);  // nothing there
  CHECK(s.steps() == before + 6);
  // A click on it changes nothing; Delete takes it.
  s.d.click(s.at(s.hz(0)));
  CHECK(s.steps() == before + 6);
  s.d.press("Delete");
  CHECK(s.bands().empty());
  CHECK(s.steps() == before + 7);
  for (int i = 0; i < 7; ++i) REQUIRE(s.ctx.store().undo());
  CHECK_FALSE(s.eq(s.a).has_value());
}

TEST_CASE("VS.4 lines: Esc gives back what was there; an undo, the EQ's own panel and a deleted EQ are followed") {
  Stage s;
  s.press("eq-line");
  const size_t before = s.steps();
  // A new one that is thought better of: nothing is left of it, the EQ included.
  s.d.down(s.at(1000.0));
  s.d.move(s.at(1500.0));
  CHECK(s.bands().size() == 1);
  s.d.press("Escape");
  CHECK_FALSE(s.eq(s.a).has_value());
  CHECK(s.steps() == before);
  s.d.move(s.at(1700.0));  // (the rest of the press is nobody's)
  s.d.up(s.at(1700.0));
  CHECK_FALSE(s.eq(s.a).has_value());
  CHECK(visualizerOpen(*s.from));
  s.d.click(s.at(1000.0));
  s.d.down(s.at(1000.0));
  s.d.move(s.at(4000.0));
  s.d.press("Escape");
  s.d.up(s.at(4000.0));
  CHECK(std::fabs(s.hz(0) / 1000.0 - 1.0) < 0.03);
  CHECK(s.steps() == before + 1);
  // Changed elsewhere: taken hold of where it is now.
  doc::ops::PaintBandEdit e;
  e.band = s.bands()[0].id, e.hz = 5000.0;
  auto r = doc::ops::paintBands(*s.ctx.doc(), s.ctx.store().ids(), s.a, std::span(&e, 1), "elsewhere");
  REQUIRE(r.ok());
  REQUIRE(s.ctx.store().dispatch(r->command).ok());
  s.d.drag(s.at(5000.0), s.at(6000.0));
  CHECK(s.bands().size() == 1);
  CHECK(std::fabs(s.hz(0) / 6000.0 - 1.0) < 0.05);
  // Its EQ deleted: the next click makes a new one.
  const doc::DeviceId old = s.eq(s.a)->id;
  REQUIRE(s.ctx.store().dispatch(doc::RemoveDevice{old}).ok());
  CHECK_FALSE(s.eq(s.a).has_value());
  CHECK_FALSE(s.w->lines().selected().valid());
  s.d.click(s.at(500.0));
  REQUIRE(s.bands().size() == 1);
  CHECK(s.eq(s.a)->id != old);
}

TEST_CASE("VS.4 lines: the strip's controls set the next line and change the selected one") {
  Stage s;
  s.press("eq-line");
  s.press("boost");
  auto* strength = dynamic_cast<Fader*>(s.w->tools().find("strength"));
  auto* width = dynamic_cast<DragBox*>(s.w->tools().find("width"));
  REQUIRE(strength != nullptr);
  REQUIRE(width != nullptr);
  const size_t before = s.steps();
  s.d.wheel(Stage::centre(width->rect()), 10.0f);  // (nothing is selected: no edit)
  s.d.advance(1.0);
  CHECK(s.steps() == before);
  const double wide = width->value();
  CHECK(wide > 0.5);
  s.d.click(s.at(1000.0));
  CHECK(std::fabs(s.db(0) - 6.0) < 0.05);
  CHECK(std::fabs(s.width(0) - wide) < 0.02);
  // The strength: one undo step for the drag, the document at every step.
  const Vec2 thumb = Stage::centre(strength->thumbRect());
  s.d.down(thumb);
  s.d.move({thumb.x + 10.0f, thumb.y});
  const double mid = s.db(0);
  s.d.move({thumb.x + 200.0f, thumb.y});
  s.d.up({thumb.x + 200.0f, thumb.y});
  CHECK(mid > 6.5);
  CHECK(mid < 23.5);
  CHECK(std::fabs(s.db(0) - 24.0) < 0.05);
  CHECK(s.steps() == before + 2);
  REQUIRE(s.ctx.store().undo());
  CHECK(std::fabs(s.db(0) - 6.0) < 0.05);
  CHECK(std::fabs(strength->value() - 6.0) < 0.06);  // the strip shows the line
  // Cut, for the next line: the one just drawn stays a boost.
  s.press("cut");
  CHECK(std::fabs(s.db(0) - 6.0) < 0.05);
  CHECK(s.steps() == before + 1);
  CHECK(!s.w->lines().selected().valid());
  // Picked up again it is turned, in one step.
  s.d.click(s.at(1000.0));
  CHECK(s.w->lines().selected().valid());
  s.press("cut");
  CHECK(std::fabs(s.db(0) + 6.0) < 0.05);
  CHECK(s.steps() == before + 2);
  // Another one, then the first again: the strip shows what is selected.
  s.d.click(s.at(100.0));
  s.d.wheel(s.at(100.0), -4.0f);
  const double narrow = s.width(s.near(100.0));
  CHECK(narrow < 0.6 * s.width(s.near(1000.0)));
  s.d.click(s.at(1000.0));
  CHECK(std::fabs(width->value() - s.width(s.near(1000.0))) < 0.02);
  s.d.click(s.at(100.0));
  CHECK(std::fabs(width->value() - narrow) < 0.02);
}

TEST_CASE("VS.4 lines: a line too many is refused with a message, and nothing is left open") {
  Stage s;
  s.press("eq-line");
  std::vector<doc::ops::PaintBandEdit> all(doc::kMaxBandsPerChain);
  for (size_t i = 0; i < all.size(); ++i) all[i].hz = 20.0 + static_cast<double>(i), all[i].gainDb = -1.0;
  const auto r = doc::ops::paintBands(*s.ctx.doc(), s.ctx.store().ids(), s.a, all, "EQ");
  REQUIRE(r.ok());
  REQUIRE(s.ctx.store().dispatch(r->command).ok());
  const size_t before = s.steps();
  s.d.click(s.at(5000.0));
  CHECK(s.bands().size() == doc::kMaxBandsPerChain);
  CHECK(s.steps() == before);
  CHECK_FALSE(s.ctx.store().inGesture());
  CHECK(s.ctx.status().find(std::to_string(doc::kMaxBandsPerChain) + " bands") != std::string::npos);
}

// ---- costs -------------------------------------------------------------------------------------------------------------------

TEST_CASE("VS.4 eq shape costs (perf)" * doctest::test_suite("perf")) {
  Painted p;
  for (int i = 0; i < 8; ++i) p.line(100.0 * (i + 1), 1.0, -6.0);
  const auto t = [](auto&& f, int n) {
    const auto t0 = std::chrono::steady_clock::now();
    for (int i = 0; i < n; ++i) f(i);
    return std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - t0).count() / n;
  };
  const doc::PaintEq still = p.eq();
  const double made = t([&](int) { (void)EqShape(still, 48000.0); }, 2000);
  for (int i = 0; i < 4; ++i) p.stroke(300.0 * (i + 1), 2.0, -9.0, 0.0, 64.0);
  const EqShape moving(p.eq(), 48000.0);
  AlignedBuffer<float> out(kRows);
  const double fine = t([&](int i) { (void)moving.over(i * kNode, (i + 1) * kNode, out.data()); }, 3000);
  const double coarse = t([&](int i) { (void)moving.over(i * 64 * kNode, (i + 1) * 64 * kNode, out.data()); }, 40);
  std::printf("[perf] EqShape of 8 still bands %.1f us; a column of 4 moving bands %.2f us, one of 64 grid columns %.1f us\n", made, fine, coarse);
  // The picture of 16 sources that all sound, 1800 columns in view: the one that is drawn on alone, then every one with an EQ.
  PrintStore store;
  const char* names[] = {"Kick", "Bass", "Pad", "Keys", "Lead", "Vocal", "Double", "Hats"};
  constexpr double kColumns = 1800.0;
  for (uint32_t i = 0; i < 16; ++i) vtest::print(store, i, 1, names[i % 8], 0.0, kColumns / 48.0);
  std::vector<PrintPicture::Source> all(16);
  const auto was = std::make_shared<const PrintedGains>(PrintedGains{{1, nullptr}});
  for (uint32_t i = 0; i < 16; ++i) all[i].number = i, all[i].colour = {0.75f, 0.15f, 20.0f * static_cast<float>(i)}, all[i].then = was;
  const PrintPicture::Span span{0.0, 1.0 / kNode, 0.0f, static_cast<float>(kColumns)};
  RowGainPtr lines[2];
  for (int i = 0; i < 2; ++i) {
    Painted q;
    q.line(700.0 + 100.0 * i, 1.0, -12.0);
    lines[i] = std::make_shared<const EqShape>(q.eq(), 48000.0);
  }
  for (const size_t shown : {size_t{1}, size_t{16}}) {
    PrintPicture pic;
    std::span<PrintPicture::Source> shownNow(all.data(), shown);
    auto look = [&] { (void)pic.sync(nullptr, store, span, PrintPicture::Look::All); };
    auto settle = [&] { while (pic.sync(nullptr, store, span, PrintPicture::Look::All).more) {} };
    pic.setSources(shownNow);
    settle();
    double first = 0.0, whole = 0.0;
    int frames = 0;
    constexpr int kSteps = 20;
    for (int i = 0; i < kSteps; ++i) {  // steps of a drag: every shown source's line moves
      for (PrintPicture::Source& x : shownNow) x.now = lines[i & 1];
      pic.setSources(shownNow);
      first += t([&](int) { look(); }, 1);
      whole += t([&](int) { for (bool more = true; more; ++frames) more = pic.sync(nullptr, store, span, PrintPicture::Look::All).more; }, 1);
    }
    std::printf("[perf] a line moves on %zu source(s), 1800 columns in view: the first frame %.2f ms, the rest %.2f ms in %.1f frames\n", shown,
                1e-3 * first / kSteps, 1e-3 * whole / kSteps, static_cast<double>(frames) / kSteps);
    // Nothing changed.
    const uint64_t before = pic.stats().columns;
    const double idle = t([&](int) { look(); }, 50);
    CHECK(pic.stats().columns == before);
    std::printf("[perf] looking at all of it when nothing changed: %.3f ms\n", 1e-3 * idle);
  }
}
