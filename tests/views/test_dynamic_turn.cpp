// VS.11 in the spectrogram that turns (turn_view.h, VS.10): dynamic bands in its front edge, through the real dispatch over a
// printed song.
//   the curves   faint the most a band does, strong what it does now, by the law it is heard with; its node stays at the full Gain
//   late         behind a Track Delay: what a band did to the sound of the front edge, not what it does at that beat (VS.15)
//   stages       one while it is dynamic: Alt and the wheel over its node say why
//   once         the static picture leaves a dynamic band out: what it does is in the levels once, and only where it is known
//   now          stopped, the front edge is a sixteenth note from the marker on: so is what the bands do in it
//   pictures     the engine's own detector over the song's sound, through the display tap, on the master's EQ (slow): they are
//                visualizer_dynamic_*.png in the working directory; costs (perf)
#include <doctest/doctest.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <complex>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include "../../src/views/src/visualizer/eq_lines.h"
#include "../../src/views/src/visualizer/eq_shape.h"
#include "../../src/views/src/visualizer/freq_axis.h"
#include "../../src/views/src/visualizer/turn_view.h"
#include "../../src/views/src/visualizer/visualizer_window.h"
#include "pq/core/aligned_buffer.h"
#include "pq/core/tap_ring.h"
#include "pq/document/commands.h"
#include "pq/document/edit_devices.h"
#include "pq/document/edit_modules.h"
#include "pq/document/edit_panels.h"
#include "pq/document/modules_eq.h"
#include "pq/document/paint_eq.h"
#include "pq/document/panel.h"
#include "pq/dsp/atoms.h"
#include "pq/dsp/band_dynamics.h"
#include "visualizer_stage.h"

using namespace pq;
using namespace pq::ui;
using namespace pq::views;
using namespace pq::views::visualizer;
using vtest::centre;
using vtest::kBar;

namespace {

constexpr double kBarTicks = static_cast<double>(kBar);

struct Moves final : BandMotion {
  uint64_t stamped = 1;
  std::vector<BandMove> all;
  double from = 0.0, to = 1e15;  // where something is known
  size_t at(uint32_t, double tick, std::span<BandMove> out) const override {
    if (tick < from || tick >= to) return 0;
    std::copy_n(all.begin(), std::min(out.size(), all.size()), out.begin());
    return all.size();
  }
  uint64_t stamp() const noexcept override { return stamped; }
};

struct Turning : vtest::Stage {
  VisualizerWindow* w = nullptr;
  std::shared_ptr<TapRing> ring = std::make_shared<TapRing>(4, 65536, 4096);
  explicit Turning(uint32_t wide = 1100, uint32_t high = 560) : vtest::Stage(wide, high) {
    ctx.setAnalysisSource([](doc::DeviceId) -> std::shared_ptr<TapRing> { return nullptr; }, vtest::kRate);
    ctx.setSignalTapSource([this](doc::DeviceId, std::string_view path) -> std::shared_ptr<TapRing> {
      return path == doc::tapPath(doc::ElementTap::Signal, doc::kBandShareOutput) ? ring : nullptr;
    });
  }
  void show(double a, double b) {
    w = &open({0, 0, static_cast<float>(d.tree().width()), static_cast<float>(d.tree().height())});
    bars(*w, a, b);
    REQUIRE(d.enableGpu().ok());
    settle();
  }
  void settle(double seconds = 0.7) {
    d.advance(seconds);
    for (int i = 0; i < 3; ++i) {
      REQUIRE(d.render().ok());
      d.advance(0.02);
    }
  }
  void press(const char* name) {
    Widget* b = w->tools().find(name);
    if (b == nullptr) b = w->find(name);
    REQUIRE(b != nullptr);
    d.click(centre(b->rect()));
  }
  void to(const char* name) {
    press(name);
    settle();
  }
  doc::PaintEq eq() const {
    const auto e = doc::paintEq(*ctx.doc(), w->lines().target());
    REQUIRE(e.has_value());
    return *e;
  }
  // A dynamic line of what is shown, drawn in the flat picture at 6 bars.
  doc::DeviceId line(double hz) {
    press("eq-line");
    press("dynamic");
    PaintSettings p = w->tools().settings();
    p.strength = 12.0;  // (these cases are about a line of that much)
    w->tools().setSettings(p);
    const IRect r = w->print().plotRect();
    d.click({static_cast<float>(r.x) + 0.25f * static_cast<float>(r.w), w->print().yOfRow(dsp::sourceRowOf(static_cast<float>(hz)))});
    const doc::PaintEq e = eq();
    REQUIRE(e.bands.size() == 1);
    REQUIRE(e.bands[0].dynamic);
    return e.bands[0].id;
  }
  void gain(doc::DeviceId band, double db) {
    doc::ops::PaintBandEdit e;
    e.band = band, e.gainDb = db;
    const auto r = doc::ops::paintBands(*ctx.doc(), ctx.store().ids(), w->lines().target(), std::span(&e, 1), "EQ Line");
    REQUIRE(r.ok());
    REQUIRE(ctx.store().dispatch(r->command).ok());
  }
  // The terrain at bar 9 and a bit, all that is done to it in it.
  std::vector<float> levels(TurnView::Coat* its = nullptr) {
    settle(0.1);
    std::vector<float> h(dsp::SourceColumn::kRows);
    TurnView::Coat coat;
    if (its == nullptr) its = &coat;
    (void)w->turn().slice(static_cast<int64_t>(9.03 * kBarTicks / (w->print().picture().columnTicks() * static_cast<double>(w->turn().sliceColumns()))), h.data(), *its);
    return h;
  }
};

// Where a height is with so many dB more, and how many dB of height two are apart.
double movedBy(uint32_t r, float height, double db) {
  static const RowHeights kLaw;
  return static_cast<double>(kLaw.moved(r, height, static_cast<float>(db)));
}
double apartDb(double a, double b) { return std::fabs(a - b) / static_cast<double>(kHeightPerDb); }

// The song's sound in bars [a, b) as visualizer_stage.h song() places its instruments (its tracks, not its groups).
vtest::Sound mixOf(int a, int b) {
  struct Part {
    const char* name;
    std::vector<std::pair<int, int>> bars;
  };
  const Part parts[] = {{"Kick", {{4, 12}, {13, 20}}}, {"Snare", {{4, 12}, {13, 20}}}, {"Hats", {{4, 12}, {13, 20}}}, {"Bass", {{4, 12}, {14, 20}}}, {"Pad", {{0, 20}}},
                        {"Keys", {{2, 14}}}, {"Lead", {{8, 16}}}, {"Vocal", {{8, 20}}}, {"Double", {{12, 20}}}, {"Texture", {{0, 4}, {10, 16}}}, {"Reverb", {{2, 20}}}};
  constexpr auto kFrames = static_cast<size_t>(vtest::kBarSec * vtest::kRate);  // of a bar
  vtest::Sound out;
  out.l.assign(static_cast<size_t>(b - a) * kFrames, 0.0f), out.r = out.l;
  for (const Part& p : parts) {
    const vtest::Sound& s = vtest::instrument(p.name);
    for (int bar = a; bar < b; ++bar) {
      if (std::none_of(p.bars.begin(), p.bars.end(), [bar](const auto& x) { return bar >= x.first && bar < x.second; })) continue;
      for (size_t i = 0; i < kFrames; ++i) {
        const size_t from = (static_cast<size_t>(bar) * kFrames + i) % s.l.size(), at = static_cast<size_t>(bar - a) * kFrames + i;
        out.l[at] += s.l[from], out.r[at] += s.r[from];
      }
    }
  }
  return out;
}

// What the engine's detector makes of it for this band: its share, frame by frame.
std::vector<float> shareOf(const vtest::Sound& s, const doc::PaintBand& b) {
  dsp::StateInit init;
  init.sampleRate = vtest::kRate;
  init.lanes = 1;
  AlignedBuffer<float> state(dsp::stateBytes(dsp::Atom::BandDynamics, init) / sizeof(float));
  dsp::initState(dsp::Atom::BandDynamics, state.data(), init);
  constexpr uint32_t kSplats = 0x3FCu, kBlock = 128;
  const dsp::KernelFn fn = dsp::findKernel(dsp::Atom::BandDynamics, 1, kSplats);
  REQUIRE(fn != nullptr);
  const double v[8] = {b.frequency.at(0.0), b.q.at(0.0), std::pow(10.0, b.gain.at(0.0) / 20.0), b.threshold.at(0.0), doc::kBandRatio, 0.010 * vtest::kRate, 0.100 * vtest::kRate, static_cast<double>(b.type)};
  AlignedBuffer<float> held(64), l(kBlock), r(kBlock), o(kBlock);
  for (size_t i = 0; i < 8; ++i) held[8 * i] = static_cast<float>(v[i]);
  std::vector<float> out(s.l.size());
  for (size_t at = 0; at + kBlock <= s.l.size(); at += kBlock) {
    std::copy_n(s.l.data() + at, kBlock, l.data()), std::copy_n(s.r.data() + at, kBlock, r.data());
    const float* ins[10] = {l.data(), r.data()};
    for (size_t i = 0; i < 8; ++i) ins[2 + i] = held.data() + 8 * i;
    float* outs[1] = {o.data()};
    fn(dsp::KernelArgs{ins, outs, state.data(), nullptr, kBlock, 10, 1, kSplats});
    std::copy_n(o.data(), kBlock, out.data() + at);
  }
  return out;
}

}  // namespace

TEST_CASE("VS.11 3D view: a dynamic band in the front edge: faint the most it does, strong what it does now; its node is dragged at the full Gain") {
  Turning s;
  s.song();
  s.show(6, 14);
  s.ctx.setStartMarker(9 * kBar);
  const doc::DeviceId id = s.line(1000.0);
  REQUIRE(s.eq().bands[0].gain.at(0.0) == doctest::Approx(-12.0));
  Moves m;
  s.w->turn().setMotion(&m);
  s.to("front");
  s.d.leave();
  const auto picture = [&] {
    s.w->turn().wake();
    s.settle(0.2);
    return s.picture();
  };
  const Image rest = picture();
  const std::optional<Vec2> node = s.w->turn().nodeOf(id);
  REQUIRE(node.has_value());
  const auto y = [&](double hz, double db) { return s.w->turn().place(hz, db).y; };
  CHECK(node->y == doctest::Approx(y(1000.0, -12.0)).epsilon(0.01));
  const auto differ = [&](const Image& a, const Image& b, double hz, double db) {
    const Vec2 p = s.w->turn().place(hz, db);
    int most = 0;
    for (int dy = -2; dy <= 2; ++dy) {
      const auto px = static_cast<uint32_t>(p.x), py = static_cast<uint32_t>(p.y + static_cast<float>(dy));
      for (int c = 0; c < 3; ++c) most = std::max(most, std::abs(int{a.pixel(px, py)[c]} - int{b.pixel(px, py)[c]}));
    }
    return most;
  };
  m.all = {{id, -5.0f}}, ++m.stamped;
  const Image does = picture();
  CHECK(differ(rest, does, 1000.0, -5.0) > 40);
  CHECK(differ(rest, does, 1000.0, 0.0) > 40);
  // Beside the middle too it goes the way of the band that is heard: wider than a bell of 5 dB.
  const double share = dsp::bandDynamicsShare(5.0, -12.0), aside = 1500.0;
  std::complex<double> h = 1.0;
  timesBandAt(s.eq().bands[0], 0.0, s.ctx.sampleRate() * s.eq().oversample, std::span(&aside, 1), &h);
  const double heard = 20.0 * std::log10(std::abs(1.0 + share * (h - 1.0)));
  CHECK(differ(rest, does, aside, heard) > 40);
  CHECK(s.w->turn().nodeOf(id)->y == doctest::Approx(node->y).epsilon(0.001));
  // Its node is dragged: the Gain is the most it does.
  s.d.drag(*node, {node->x, y(1000.0, -6.0)});
  CHECK(s.eq().bands[0].gain.at(0.0) == doctest::Approx(-6.0).epsilon(0.05));
  CHECK(s.eq().bands[0].dynamic);
  s.w->turn().setMotion(nullptr);
}

TEST_CASE("VS.15 3D view: behind a Track Delay it has what a dynamic band did to the sound that is there") {
  struct Asked final : BandMotion {
    mutable std::vector<double> ticks;  // of the lanes
    size_t at(uint32_t, double tick, std::span<BandMove>) const override { return ticks.push_back(tick), 0; }
    uint64_t stamp() const noexcept override { return 1; }
  };
  std::optional<std::pair<double, double>> prompt;
  for (const double late : {0.0, 0.5, -0.5}) {  // seconds: a beat
    CAPTURE(late);
    Turning s;
    s.track("Bass", 0x4BB416, doc::TrackKind::Audio), s.track("Pad", 0x8499F0, doc::TrackKind::Audio);
    for (const VisualizerSource& x : s.port.list) vtest::print(s.port.store, x.source, 1, x.name, 0.0, 20 * 4.0);
    s.port.byName("Bass")->late = late;
    s.show(6, 14);
    for (size_t i = 0; i < s.w->legend().items().size(); ++i)
      if (s.w->legend().items()[i].name == "Bass") {
        s.d.click(centre(s.w->legend().itemRect(i)));
        break;
      }
    s.ctx.setStartMarker(9 * kBar);
    (void)s.line(100.0);
    Asked m;
    s.w->turn().setMotion(&m);
    s.to("front");
    REQUIRE_FALSE(m.ticks.empty());
    const auto [least, most] = std::minmax_element(m.ticks.begin(), m.ticks.end());
    if (!prompt) prompt = {*least, *most};
    CHECK(*least == doctest::Approx(prompt->first - late / vtest::kBarSec * kBarTicks).epsilon(1e-6));
    CHECK(*most == doctest::Approx(prompt->second - late / vtest::kBarSec * kBarTicks).epsilon(1e-6));
    s.w->turn().setMotion(nullptr);
  }
}

TEST_CASE("VS.11 3D view: Alt and the wheel over a dynamic shelf's node add no stage and say why; a static one's do") {
  Turning s;
  s.song();
  s.show(6, 14);
  s.ctx.setStartMarker(9 * kBar);
  const doc::DeviceId id = s.line(300.0);
  const auto type = doc::ops::setBandType(*s.ctx.doc(), id, 5);
  REQUIRE(type.ok());
  REQUIRE(s.ctx.store().dispatch(type->command).ok());
  s.to("front");
  REQUIRE(s.eq().bands[0].dynamic);
  REQUIRE(s.w->turn().nodeOf(id).has_value());
  const size_t steps = s.ctx.store().history().cursor();
  s.ctx.setStatus("");
  s.d.wheel(*s.w->turn().nodeOf(id), 1.0f, 0.0f, mod::kAlt);
  CHECK(s.eq().bands[0].stages == 1);
  CHECK(s.ctx.store().history().cursor() == steps);
  CHECK(s.ctx.status().find(doc::kBandOneStage) != std::string::npos);
  const auto still = doc::ops::setBandDynamic(*s.ctx.doc(), s.ctx.store().ids(), id, false);
  REQUIRE(still.ok());
  REQUIRE(s.ctx.store().dispatch(still->command).ok());
  s.settle(0.2);
  s.d.wheel(*s.w->turn().nodeOf(id), 1.0f, 0.0f, mod::kAlt);
  CHECK(s.eq().bands[0].stages == 2);
}

TEST_CASE("VS.11 3D view: what the master's dynamic band does is in the levels once, and only where it is known") {
  Turning s;
  s.song();
  s.show(6, 14);
  s.ctx.setStartMarker(9 * kBar);
  Moves m;
  s.to("front");
  s.w->turn().setMotion(&m);
  const std::vector<float> before = s.levels();
  s.press("flat");
  s.settle();
  const doc::DeviceId id = s.line(300.0);
  REQUIRE(s.w->lines().target().track == s.ctx.doc()->master->id);
  s.to("front");
  // Nothing known: as it was printed, in no part of the picture is it reckoned with.
  CHECK(s.levels() == before);
  // At its full Gain, and at half of it: as far down as that band is heard, once.
  const doc::PaintEq eq = s.eq();
  for (const float db : {-12.0f, -6.0f}) {
    CAPTURE(db);
    m.all = {{id, db}}, ++m.stamped;
    s.w->turn().wake();
    const std::vector<float> after = s.levels();
    const double share = dsp::bandDynamicsShare(-static_cast<double>(db), -12.0);
    int looked = 0;
    double worst = 0.0;
    for (uint32_t r = 0; r < dsp::SourceColumn::kRows; ++r) {
      const double hz = static_cast<double>(dsp::sourceRowHz(static_cast<float>(r) + 0.5f));
      std::complex<double> h = 1.0;
      timesBandAt(eq.bands[0], 0.0, s.ctx.sampleRate() * eq.oversample, std::span(&hz, 1), &h);
      if (before[r] <= 0.0f) continue;
      const double want = movedBy(r, before[r], 20.0 * std::log10(std::abs(1.0 + share * (h - 1.0))));
      if (want < 0.02) continue;
      ++looked;
      worst = std::max(worst, apartDb(static_cast<double>(after[r]), want));
    }
    MESSAGE(db << " dB: " << looked << " rows, at most " << worst << " dB from the band that is heard");
    CHECK(looked > 100);
    CHECK(worst < 0.2);
  }
  // With a Mix of a half and a still band in the same place: as far down as the whole EQ goes from where it is without it, and in the colour that
  // says so many dB, whatever makes them.
  std::vector<std::pair<double, float>> colour;  // dB, how strong
  for (const double mix : {1.0, 0.5}) {
    CAPTURE(mix);
    if (mix < 1.0) {
      doc::ops::PaintBandEdit e;
      e.hz = 350.0, e.gainDb = -9.0, e.q = 1.0;
      const auto r = doc::ops::paintBands(*s.ctx.doc(), s.ctx.store().ids(), s.w->lines().target(), std::span(&e, 1), "EQ Line");
      REQUIRE(r.ok());
      REQUIRE(s.ctx.store().dispatch(r->command).ok());
      const auto half = doc::ops::setGroupMix(*s.ctx.doc(), s.ctx.store().ids(), eq.id, mix);
      REQUIRE(half.ok());
      REQUIRE(s.ctx.store().dispatch(half->command).ok());
    }
    const doc::PaintEq both = s.eq();
    REQUIRE(both.bands.size() == (mix < 1.0 ? 2 : 1));
    m.all.clear(), ++m.stamped;
    s.w->turn().wake();
    const std::vector<float> without = s.levels();
    m.all = {{id, -12.0f}}, ++m.stamped;
    s.w->turn().wake();
    TurnView::Coat coat;
    const std::vector<float> with = s.levels(&coat);
    double worst = 0.0, off = 0.0;
    int looked = 0;
    for (uint32_t r = 0; r < dsp::SourceColumn::kRows; ++r) {
      const double hz = static_cast<double>(dsp::sourceRowHz(static_cast<float>(r) + 0.5f));
      std::complex<double> still = 1.0, all = 1.0;
      for (const doc::PaintBand& b : both.bands) {
        std::complex<double> h = 1.0;
        timesBandAt(b, 0.0, s.ctx.sampleRate() * both.oversample, std::span(&hz, 1), &h);
        all *= h;
        if (!b.dynamic) still *= h;
      }
      const double db = 20.0 * std::log10(std::abs(1.0 + mix * (all - 1.0)) / std::abs(1.0 + mix * (still - 1.0)));
      constexpr uint32_t kCell = dsp::SourceColumn::kRows / TurnView::kMaskCells;
      if (r % kCell == kCell / 2) {
        const float strong = coat.strong[r / kCell];
        if (mix == 1.0) colour.push_back({std::fabs(db), strong});
        else if (const auto x = std::min_element(colour.begin(), colour.end(), [&](const auto& a, const auto& b) { return std::fabs(a.first - std::fabs(db)) < std::fabs(b.first - std::fabs(db)); });
                 std::fabs(x->first - std::fabs(db)) < 0.05)
          off = std::max(off, static_cast<double>(std::fabs(x->second - strong)));
      }
      if (without[r] <= 0.0f) continue;
      const double want = movedBy(r, without[r], db);
      if (want < 0.02) continue;
      ++looked, worst = std::max(worst, apartDb(static_cast<double>(with[r]), want));
    }
    MESSAGE("Mix " << mix << ": " << looked << " rows, at most " << worst << " dB from the EQ; its colour at most " << off << " off");
    CHECK(looked > 100);
    CHECK(worst < 0.2);
    CHECK(off < 0.01);
  }
  // Stopped, now is a sixteenth note from the marker on: a band that comes a little after the hit is seen.
  const auto from = [&](double bar) {
    m.from = bar * kBarTicks, ++m.stamped;
    s.w->turn().wake();
    s.settle(0.1);
    return s.picture();
  };
  const Image later = from(9.1);
  CHECK(from(9.2).rgba == later.rgba);
  CHECK(from(9.02).rgba != later.rgba);
  s.w->turn().setMotion(nullptr);
}

TEST_CASE("VS.11 3D view pictures" * doctest::test_suite("slow")) {
  constexpr int kFrom = 6, kTo = 14;
  constexpr uint32_t kEach = 1600;
  const vtest::Sound sound = mixOf(kFrom, kTo);
  Turning s(1500, 700);
  s.song();
  s.show(kFrom, kTo);
  s.ctx.setStartMarker(13 * kBar);
  const doc::DeviceId id = s.line(150.0);
  s.d.press({key::kEscape});
  s.d.leave();
  const std::vector<float> none(kEach, 0.0f);
  std::vector<float> beat(kEach);
  int64_t frame = 0;
  double least = 0.0;
  for (const double db : {-3.0, -9.0}) {
    CAPTURE(db);
    s.gain(id, db);
    s.settle(0.1);
    const doc::PaintEq eq = s.eq();
    const std::vector<float> share = shareOf(sound, eq.bands[0]);
    // Played once, as the engine writes the tap.
    REQUIRE(s.w->bands().following());
    devices::SpectrumFeed* f = s.ctx.analysisFeed(eq.bands[0].share, doc::tapPath(doc::ElementTap::Signal, doc::kBandShareOutput));
    REQUIRE(f != nullptr);
    for (size_t at = 0; at + kEach <= share.size(); at += kEach) {
      for (uint32_t i = 0; i < kEach; ++i) beat[i] = static_cast<float>(kFrom * vtest::kBeatsPerBar + static_cast<double>(at + i) / vtest::kRate * vtest::kBpm / 60.0);
      const float* ch[4] = {beat.data(), none.data(), share.data() + at, share.data() + at};
      s.ring->write(ch, 4, kEach);
      frame += kEach;
      bool settled = false;
      for (int k = 0; k < 2000 && f->scopeEnd(settled) < static_cast<uint64_t>(frame); ++k) std::this_thread::sleep_for(std::chrono::milliseconds(1));
      s.d.advance(1.0 / 25.0);
    }
    std::array<BandMove, 4> out;
    double most = 0.0;
    int does = 0, columns = 0;
    for (double t = kFrom * kBarTicks; t < kTo * kBarTicks; t += static_cast<double>(dsp::PrintStore::kColumnTicks), ++columns)
      if (s.w->bands().at(BandMotion::kMaster, t, out) == 1) most = std::min(most, static_cast<double>(out[0].db)), does += out[0].db < 0.25 * db ? 1 : 0;
    MESSAGE(db << " dB of Gain at " << eq.bands[0].frequency.at(0.0) << " Hz, threshold " << eq.bands[0].threshold.at(0.0) << " dB: at most " << most << " dB, a quarter of its Gain or more in "
               << 100 * does / columns << " % of the bars");
    CHECK(most < 0.4 * db);
    CHECK(most < least);
    least = most;
    // At a moment when it does half of it, so that both curves are seen: the front edge is a sixteenth note.
    double marker = 13.0 * kBarTicks, off = 1e9;
    for (double t = 12.5 * kBarTicks; t < 13.75 * kBarTicks; t += static_cast<double>(dsp::PrintStore::kColumnTicks)) {
      double is = 0.0;
      for (double u = t; u < t + kBarTicks / 16.0; u += static_cast<double>(dsp::PrintStore::kColumnTicks))
        if (s.w->bands().at(BandMotion::kMaster, u, out) == 1) is = std::min(is, static_cast<double>(out[0].db));
      if (std::fabs(is - 0.5 * db) < off) off = std::fabs(is - 0.5 * db), marker = t;
    }
    MESSAGE("the pictures: at bar " << marker / kBarTicks + 1.0 << ", " << off << " dB from half of it");
    s.ctx.setStartMarker(static_cast<Ticks>(marker));
    for (const char* view : {"3d", "front"}) {
      s.to(view[0] == '3' ? "turned" : "front");
      s.d.leave();
      s.settle(0.2);
      s.save("dynamic_" + std::to_string(-static_cast<int>(db)) + "_" + view);
    }
    s.to("flat");
  }
}

TEST_CASE("VS.11 3D view costs (perf)" * doctest::test_suite("perf")) {
  using Clock = std::chrono::steady_clock;
  // Four bands that come and go with every beat; read 30 times a second.
  struct Pumping final : BandMotion {
    std::vector<doc::DeviceId> bands;
    uint64_t stamped = 1;
    size_t at(uint32_t, double tick, std::span<BandMove> out) const override {
      const double beat = kBarTicks / 4.0, since = std::fmod(tick, beat) / beat;
      for (size_t i = 0; i < bands.size(); ++i) out[i] = {bands[i], static_cast<float>(-9.0 * std::exp(-3.0 * since))};
      return bands.size();
    }
    uint64_t stamp() const noexcept override { return stamped; }
  } m;
  Turning s(2560, 1440);
  s.many(16);
  s.show(0, 15);
  s.ctx.setStartMarker(8 * kBar);
  std::vector<doc::ops::PaintBandEdit> lines(4);
  for (size_t i = 0; i < 4; ++i) lines[i].hz = 100.0 * std::pow(5.0, static_cast<double>(i) * 0.8), lines[i].gainDb = -9.0, lines[i].dynamic = true;
  const auto r = doc::ops::paintBands(*s.ctx.doc(), s.ctx.store().ids(), s.ctx.doc()->master->id, lines, "EQ Lines");
  REQUIRE(r.ok());
  REQUIRE(s.ctx.store().dispatch(r->command).ok());
  for (const char* view : {"turned", "front"})
    for (const bool moves : {false, true}) {
      s.to(view);
      m.bands.clear();
      if (moves)
        for (const doc::PaintBand& b : s.eq().bands) m.bands.push_back(b.id);
      s.w->turn().setMotion(&m);
      s.ctx.play();
      std::vector<double> ms;
      for (int f = 0; f < 576; ++f) {
        s.transport.setPlayheadTick(static_cast<Ticks>((8.0 + f / 288.0) * kBarTicks));
        if (f % 5 == 0) ++m.stamped;
        const auto t0 = Clock::now();
        s.d.advance(1.0 / 144.0);
        ms.push_back(std::chrono::duration<double, std::milli>(Clock::now() - t0).count());
        if (f % 8 == 7) REQUIRE(s.d.render().ok());
      }
      s.ctx.togglePlay();
      std::sort(ms.begin(), ms.end());
      MESSAGE("16 sources, " << std::string(view) << ", four dynamic bands " << (moves ? "at work" : "at rest") << ": UI thread per frame p50 " << ms[ms.size() / 2] << " ms, p95 " << ms[ms.size() * 95 / 100] << " ms");
    }
  s.w->turn().setMotion(nullptr);
}
