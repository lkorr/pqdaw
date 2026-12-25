// The Visualizer's stereo image of a song that does not play: its prints through every EQ as it is now, as the spectrogram draws
// them. What it shows of a sound that was printed before an edit is held against the same sound printed through that EQ: playing it
// again changes nothing. (How it follows what plays: test_visualizer_response.cpp.)

#include <doctest/doctest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "../../src/views/src/visualizer/band_level.h"
#include "../../src/views/src/visualizer/eq_shape.h"
#include "../../src/views/src/visualizer/print_weights.h"
#include "../../src/views/src/visualizer/visualizer_window.h"
#include "../ui/thread_cpu.h"
#include "pq/core/aligned_buffer.h"
#include "pq/document/commands.h"
#include "pq/document/paint_eq.h"
#include "pq/document/paint_mixer.h"
#include "visualizer_stage.h"
#include "visualizer_sum.h"

using namespace pq;
using namespace pq::ui;
using namespace pq::views;
using namespace pq::views::visualizer;
using pq::dsp::PrintStore;
using pq::views::vtest::Stage;

namespace {

constexpr auto kBeat = static_cast<double>(kPpq);

// A gain given as dB at a row and a tick.
class Drawn final : public RowGain {
public:
  using Db = std::function<double(double row, double tick)>;
  Drawn(Db db, bool moves) : db_(std::move(db)), moves_(moves), still_(kRows) {
    if (!moves_)
      for (uint32_t r = 0; r < kRows; ++r) still_.data()[r] = factor(r, 0.0);
  }
  const float* still() const noexcept override { return moves_ ? nullptr : still_.data(); }
  uint32_t over(double tick0, double tick1, float* out) const noexcept override {
    ++asked;
    for (uint32_t r = 0; r < kRows; ++r) {
      double sum = 0.0;
      for (int k = 0; k < 8; ++k) sum += static_cast<double>(factor(r, tick0 + (tick1 - tick0) * (k + 0.5) / 8.0));
      out[r] = static_cast<float>(sum / 8.0);
    }
    return kRows;
  }
  mutable int asked = 0;

private:
  float factor(uint32_t r, double tick) const { return static_cast<float>(std::pow(10.0, 0.1 * db_(static_cast<double>(r), tick))); }
  Db db_;
  bool moves_;
  AlignedBuffer<float> still_;
};
double bell(double row, double hz, double db, double octaves) {
  const double x = (row - vtest::rowOf(hz)) / (octaves * (vtest::rowOf(2000.0) - vtest::rowOf(1000.0)));
  return db * std::exp(-0.5 * x * x);
}
std::shared_ptr<const Drawn> still(Drawn::Db db) { return std::make_shared<const Drawn>(std::move(db), false); }
std::shared_ptr<const Drawn> moving(Drawn::Db db) { return std::make_shared<const Drawn>(std::move(db), true); }

// An instrument as it is printed when it is played through `g`.
void printThrough(PrintStore& store, uint32_t source, uint32_t revision, const std::string& name, double from, double to, const RowGain* g, const doc::SideGains& sides = {}) {
  const vtest::Analysed& a = vtest::analysed(name);
  const double step = a.hop * vtest::kTicksPerFrame, t0 = from * kBeat, t1 = to * kBeat;
  alignas(32) std::array<float, kRows> f{};
  for (auto i = static_cast<int64_t>(std::floor(t0 / step)); static_cast<double>(i) * step < t1 + step; ++i) {
    const double a0 = std::max(t0, (static_cast<double>(i) - 0.5) * step), a1 = std::min(t1, (static_cast<double>(i) + 0.5) * step);
    if (!(a1 > a0)) continue;
    dsp::SourceColumn c = a.columns[static_cast<size_t>(i % static_cast<int64_t>(a.columns.size()))];
    if (g != nullptr) {
      (void)g->over(a0, a1, f.data());
      for (uint32_t r = 0; r < kRows; ++r) c.power[r] *= f[r], c.side[r] *= f[r];
    }
    for (uint32_t r = 0; r < kRows; ++r) {
      const float left = sides.left * 0.5f * (c.power[r] - c.side[r]), right = sides.right * 0.5f * (c.power[r] + c.side[r]);
      if (!sides.one()) c.power[r] = left + right, c.side[r] = right - left;
    }
    store.write(source, a0, a1, revision, c);
  }
  store.flush(source);
}

struct Now : Stage {
  VisualizerWindow* w = nullptr;
  Now() : Stage(1280, 800) {
    stereo = true;
    w = &open({0.0f, 0.0f, 1280.0f, 800.0f});
    d.advance(0.2);
  }
  StereoPane& pane() { return w->stereo(); }
  static PrintPicture::Source source(uint32_t number, uint32_t revision = 1, RowGainPtr now = nullptr, PrintedGains then = {}) {
    PrintPicture::Source s;
    s.number = number, s.revision = revision;
    s.now = std::move(now);
    if (!then.empty()) s.then = std::make_shared<const PrintedGains>(std::move(then));
    return s;
  }
  void at(double beat) {
    ctx.setStartMarker(static_cast<Ticks>(beat * kBeat));
    d.advance(1.5);  // (it glides there)
  }
  void over(double beat0, double beat1) {
    pane().setRange(GridColumns{static_cast<int64_t>(beat0 * kBeat) / PrintStore::kColumnTicks, static_cast<int64_t>(beat1 * kBeat) / PrintStore::kColumnTicks});
    d.advance(1.5);
  }
  void show(std::vector<PrintPicture::Source> s, RowGainPtr all = nullptr, const PrintPicture::Chain& chain = {}) {
    pane().setSources(s, std::move(all), chain);
    d.advance(1.5);
  }
  // The furthest two sources are from each other, in opacity, and in place and width where they can be seen.
  struct Apart {
    double level = 0.0, pos = 0.0, width = 0.0;
    int seen = 0;
  };
  Apart apart(uint32_t a, uint32_t b) {
    Apart out;
    for (double hz = 25.0; hz < 18000.0; hz *= 1.03) {
      const StereoPane::Shown x = pane().shown(a, static_cast<float>(hz)), y = pane().shown(b, static_cast<float>(hz));
      out.level = std::max(out.level, std::fabs(static_cast<double>(x.level - y.level)));
      if (std::min(x.level, y.level) < 0.15f) continue;
      ++out.seen;
      out.pos = std::max(out.pos, std::fabs(static_cast<double>(x.pos - y.pos)));
      out.width = std::max(out.width, std::fabs(static_cast<double>(x.width - y.width)));
    }
    return out;
  }
  void same(uint32_t a, uint32_t b, double level = 0.03) {
    const Apart x = apart(a, b);
    CHECK(x.level < level);
    CHECK(x.pos < 0.06);
    CHECK(x.width < 0.06);
    CHECK(x.seen > 15);
  }
};

const auto kCurve = [](double row, double) { return bell(row, 500.0, 9.0, 0.5) + bell(row, 2500.0, -14.0, 0.6); };
const auto kSweep = [](double row, double tick) { return bell(row, 250.0 * std::exp2(tick / (4.0 * kBeat)), -16.0, 0.5); };

}  // namespace

TEST_CASE("visualizer stereo now: an EQ that is drawn shows at the start marker as it will after it was played") {
  Now s;
  const RowGainPtr eq = still(kCurve);
  for (const char* name : {"Pad", "Vocals"}) {
    CAPTURE(name);
    printThrough(s.port.store, 1, 1, name, 0.0, 16.0, nullptr);
    printThrough(s.port.store, 2, 1, name, 0.0, 16.0, eq.get());
    s.show({Now::source(1), Now::source(2)});
    s.at(6.0);
    CHECK(s.apart(1, 2).level > 0.15);  // (that much it does)
    s.show({Now::source(1, 1, eq, {{1, nullptr}}), Now::source(2)});
    s.same(1, 2);
    // The mean of eight bars' worth of highlighted time.
    s.over(2.0, 14.0);
    s.same(1, 2);
    s.pane().setRange({});
    s.port.store.clear(1), s.port.store.clear(2);
  }
}

TEST_CASE("visualizer stereo now: half of it was played before the edit, half after it") {
  Now s;
  const RowGainPtr eq = still(kCurve);
  printThrough(s.port.store, 1, 1, "Pad", 0.0, 8.0, nullptr);
  printThrough(s.port.store, 1, 2, "Pad", 8.0, 16.0, eq.get());
  printThrough(s.port.store, 2, 1, "Pad", 0.0, 16.0, eq.get());
  printThrough(s.port.store, 3, 1, "Pad", 0.0, 16.0, nullptr);
  const PrintedGains then{{1, nullptr}, {2, eq}};
  s.show({Now::source(1, 2, eq, then), Now::source(2)});
  s.over(4.0, 12.0);
  s.same(1, 2);
  s.pane().setRange({});
  s.at(10.0);  // (it is in that print: not twice)
  s.same(1, 2);
  s.at(8.0 - 4.0 / 48.0);  // (its eight columns: four and four)
  s.same(1, 2, 0.05);
  // The line is taken away again: as it was without.
  s.show({Now::source(1, 3, nullptr, then), Now::source(3)});
  s.at(10.0);
  s.same(1, 3);
}

TEST_CASE("visualizer stereo now: an EQ that moves, over a long time and at the marker") {
  Now s;
  const RowGainPtr eq = moving(kSweep);
  printThrough(s.port.store, 1, 1, "Pad", 0.0, 64.0, nullptr);
  printThrough(s.port.store, 2, 1, "Pad", 0.0, 64.0, eq.get());
  s.show({Now::source(1, 1, eq, {{1, nullptr}}), Now::source(2)});
  for (const double beat : {2.0, 9.0, 15.0}) {
    CAPTURE(beat);
    s.at(beat);
    s.same(1, 2);
  }
  s.over(0.0, 16.0);
  s.same(1, 2);
  s.over(0.0, 64.0);  // (levels of 16 columns, an EQ for each two beats of it)
  s.same(1, 2, 0.06);
}

TEST_CASE("visualizer stereo now: the group's or the master's EQ is on all of them, with their own") {
  Now s;
  const RowGainPtr own = still(kCurve), all = moving(kSweep), both = gainProduct({own, all});
  printThrough(s.port.store, 1, 1, "Pad", 0.0, 16.0, nullptr);
  printThrough(s.port.store, 2, 1, "Pad", 0.0, 16.0, both.get());
  printThrough(s.port.store, 3, 1, "Vocals", 0.0, 16.0, nullptr);
  printThrough(s.port.store, 4, 1, "Vocals", 0.0, 16.0, all.get());
  // What it is to look like: these alone.
  std::map<int, StereoPane::Shown> want;
  s.at(7.0);
  s.show({Now::source(2), Now::source(4)});
  for (int k = 0; k < 90; ++k) {
    const auto hz = static_cast<float>(25.0 * std::pow(1.075, k));
    want[k] = s.pane().shown(2, hz), want[100 + k] = s.pane().shown(4, hz);
  }
  s.show({Now::source(1, 1, own, {{1, nullptr}}), Now::source(3)}, all);
  for (int k = 0; k < 90; ++k) {
    const auto hz = static_cast<float>(25.0 * std::pow(1.075, k));
    CAPTURE(hz);
    CHECK(std::fabs(s.pane().shown(1, hz).level - want[k].level) < 0.03f);
    CHECK(std::fabs(s.pane().shown(3, hz).level - want[100 + k].level) < 0.03f);
  }
}

TEST_CASE("visualizer stereo now: After: as it leaves the chain, at the volume and with the edits since") {
  Now s;
  using vtest::sine;
  VisualizerChain c;
  c.before = 100, c.after = 101, c.gain = 102, c.added = 103;
  vtest::Signal in(16.0), out(16.0);
  in.add(sine(200.0, 0.02)).add(sine(900.0, 0.02)).add(sine(4000.0, 0.02));
  out.mix(in, 0.4f);  // (a fader at -8 dB)
  vtest::print(s.port.store, c, in, out);
  const RowGainPtr edit = still([](double row, double) { return bell(row, 900.0, -9.0, 0.4); });
  PrintPicture::Chain chain;
  chain.gain = c.gain, chain.added = c.added, chain.after = c.after;
  s.at(6.0);
  s.show({Now::source(c.before), Now::source(c.after)});
  const double without = s.pane().shown(c.before, 900.0f).level;
  REQUIRE(without > s.pane().shown(c.after, 900.0f).level + 0.05);
  std::map<int, float> want;
  const float hz[3] = {200.0f, 900.0f, 4000.0f};
  for (int k = 0; k < 3; ++k) want[k] = s.pane().shown(c.after, hz[k]).level;
  s.show({Now::source(c.before)}, nullptr, chain);
  for (int k = 0; k < 3; ++k) {
    CAPTURE(hz[k]);
    CHECK(s.pane().shown(c.before, hz[k]).level == doctest::Approx(want[k]).epsilon(0.03));
  }
  // An edit of the chain's EQ since: on top.
  chain.now = edit;
  chain.then = std::make_shared<const PrintedGains>(PrintedGains{{1, nullptr}});
  s.show({Now::source(c.before)}, nullptr, chain);
  CHECK(s.pane().shown(c.before, 200.0f).level == doctest::Approx(want[0]).epsilon(0.03));
  CHECK(s.pane().shown(c.before, 900.0f).level < want[1] - 0.05f);
  CHECK_FALSE(s.pane().shown(c.before, 200.0f).outdated);
  // It was edited so that its print is not right any more: faded, as in the spectrogram.
  chain.revision = 2;
  s.show({Now::source(c.before)}, nullptr, chain);
  CHECK(s.pane().shown(c.before, 200.0f).outdated);
}

TEST_CASE("visualizer stereo now: After a Track Delay it is what is heard at the marker") {
  Now s;
  printThrough(s.port.store, 1, 1, "Pad", 4.0, 5.0, nullptr);
  vtest::print(s.port.store, 1, 1, "Pad", 0.0, 4.0, false);
  vtest::print(s.port.store, 1, 1, "Pad", 5.0, 12.0, false);
  dsp::SourceColumn one;
  one.silent = false, one.power.fill(std::pow(10.0f, 0.1f * VisualizerChain::kGainDb));
  s.port.store.write(102, 0.0, 12.0 * kBeat, 1, one);
  s.port.store.flush(102);
  PrintPicture::Chain chain;
  chain.gain = 102;
  const auto loudest = [&] {
    float m = 0.0f;
    for (float hz = 100.0f; hz < 4000.0f; hz *= 1.05f) m = std::max(m, s.pane().shown(1, hz).level);
    return m;
  };
  s.show({Now::source(1)}, nullptr, chain);
  s.at(4.5);
  CHECK(loudest() > 0.3f);
  s.at(6.5);
  CHECK(loudest() == 0.0f);
  chain.late = LaneTime(s.ctx.doc()->timeline, 2.0 * 60.0 / s.ctx.doc()->timeline->tempoMap.bpmAt(0));  // (two beats)
  s.show({Now::source(1)}, nullptr, chain);
  CHECK(loudest() > 0.3f);
  s.at(4.5);
  CHECK(loudest() == 0.0f);
}

TEST_CASE("visualizer stereo now: what was cut away and is let through again is faded: it is not known") {
  Now s;
  const RowGainPtr cut = still([](double row, double) { return bell(row, 1000.0, -60.0, 0.5); });
  printThrough(s.port.store, 1, 1, "Pad", 0.0, 16.0, cut.get());
  const PrintedGains then{{1, cut}};
  s.at(6.0);
  s.show({Now::source(1, 1, cut, then)});
  CHECK_FALSE(s.pane().shown(1, 1000.0f).outdated);
  CHECK(s.pane().shown(1, 1000.0f).level < 0.05f);
  s.show({Now::source(1, 1, nullptr, then)});
  CHECK(s.pane().shown(1, 1000.0f).outdated);
  CHECK_FALSE(s.pane().shown(1, 150.0f).outdated);
  s.show({Now::source(1, 1, cut, then)});
  CHECK_FALSE(s.pane().shown(1, 1000.0f).outdated);
}

TEST_CASE("visualizer stereo now: only an edit of an EQ, another place or a new print is read, and only of whose it is") {
  Now s;
  printThrough(s.port.store, 1, 1, "Pad", 0.0, 16.0, nullptr);
  printThrough(s.port.store, 2, 1, "Vocals", 0.0, 16.0, nullptr);
  const auto a = moving(kSweep), b = moving([](double row, double tick) { return bell(row, 3000.0, -6.0 * tick / kBeat, 0.4); });
  const auto then = std::make_shared<const PrintedGains>(PrintedGains{{1, nullptr}});
  const auto source = [&](uint32_t number, uint32_t revision, RowGainPtr now) {
    PrintPicture::Source x = Now::source(number, revision, std::move(now));
    x.then = then;
    return x;
  };
  s.at(6.0);
  s.show({source(1, 1, a), source(2, 1, b)});
  const uint32_t reads = s.pane().printReads();
  const int asked = b->asked;
  // A fader that is dragged: another revision every frame, the same EQs.
  for (uint32_t r = 2; r < 8; ++r) s.show({source(1, r, a), source(2, 1, b)});
  CHECK(s.pane().printReads() == reads);
  CHECK(s.pane().shown(1, 400.0f).outdated);
  // An EQ of the one is dragged: the other's is not asked again.
  s.show({source(1, 8, still(kCurve)), source(2, 1, b)});
  CHECK(s.pane().printReads() == reads + 1);
  CHECK(b->asked == asked);
  // It rests: nothing is drawn or asked.
  const int before = b->asked;
  s.d.advance(2.0);
  CHECK(b->asked == before);
  CHECK_FALSE(s.pane().moving());
}

TEST_CASE("visualizer stereo now: while it plays it is what sounds, whatever the EQs say; stopped, both") {
  Now s;
  printThrough(s.port.store, 1, 1, "Pad", 0.0, 16.0, nullptr);
  dsp::SourceColumn c = vtest::analysed("Pad").columns[600];
  REQUIRE_FALSE(c.silent);
  const auto shows = [&](RowGainPtr eq) {
    std::vector<float> out;
    s.ctx.setStartMarker(static_cast<Ticks>(6.0 * kBeat));
    s.show({eq != nullptr ? Now::source(1, 1, std::move(eq), {{1, nullptr}}) : Now::source(1)});
    s.transport.setPlayheadTick(static_cast<Ticks>(6.0 * kBeat));
    s.ctx.play();
    for (int k = 0; k < 240; ++k) {
      c.centre += 512.0;
      s.port.live[1] = c;
      s.d.advance(1.0 / 60.0);
      if (k < 220) continue;  // (it comes from what was shown before)
      for (float hz = 60.0f; hz < 9000.0f; hz *= 1.3f) out.push_back(s.pane().shown(1, hz).level);
    }
    REQUIRE(s.pane().playing());
    s.ctx.togglePlay();
    s.port.live.clear();
    s.d.advance(2.0);
    REQUIRE_FALSE(s.pane().playing());
    out.push_back(s.pane().shown(1, 2500.0f).level);
    return out;
  };
  const std::vector<float> with = shows(still(kCurve)), without = shows(nullptr);
  REQUIRE(with.size() == without.size());
  for (size_t i = 0; i + 1 < with.size(); ++i) CHECK(with[i] == doctest::Approx(without[i]).epsilon(0.001));
  CHECK(with.back() < without.back() - 0.05f);
}

TEST_CASE("visualizer stereo now: the card counts what the image shows, in both views alike") {
  // Two tracks of two tones; the one's upper tone is cut by 12 dB after it was played. A box around both, over all of the width.
  const auto tones = [](float low, float high, float pan) {
    dsp::SourceColumn c;
    for (const auto& [hz, db] : {std::pair{300.0f, low}, std::pair{2000.0f, high}}) {
      const auto row = static_cast<uint32_t>(dsp::sourceRowOf(hz));
      c.power[row] = std::pow(10.0f, 0.1f * db), c.side[row] = pan * c.power[row];
    }
    c.frames = 512.0, c.silent = false;
    return c;
  };
  Stage s(1280, 800);
  s.stereo = true;
  ViewPrefs strong = s.ctx.viewPrefs();
  strong.visualizerLineDb = 12.0f;  // (the EQ Line starts at 6)
  s.ctx.setViewPrefs(strong);
  const doc::TrackId one = s.track("One", 0xEF7B7B, doc::TrackKind::Audio);
  s.track("Two", 0x4BB416, doc::TrackKind::Audio);
  for (VisualizerSource& v : s.port.list) v.paint = std::make_shared<const PaintLog>(PaintLog{{1, {}}});
  s.port.store.write(0, 0.0, 16.0 * kBeat, 1, tones(-30.0f, -20.0f, -0.4f)), s.port.store.flush(0);
  s.port.store.write(1, 0.0, 16.0 * kBeat, 1, tones(-30.0f, -20.0f, 0.4f)), s.port.store.flush(1);
  VisualizerWindow& w = s.open({0, 0, 1280, 800});
  s.bars(w, 0, 4);
  s.d.advance(1.0);
  const auto drawn = [&](float hz) { return w.stereo().shown(0, hz).level; };
  const float before = drawn(2000.0f), beside = w.stereo().shown(1, 2000.0f).level;
  REQUIRE(before == doctest::Approx(beside).epsilon(0.02));
  s.d.click(vtest::centre(w.legend().itemRect(0)));
  s.d.click(vtest::centre(w.tools().find("eq-line")->rect()));
  s.d.drag({w.print().xOfTick(4.0 * kBeat), w.print().yOfRow(vtest::rowOf(2000.0))}, {w.print().xOfTick(4.0 * kBeat), w.print().yOfRow(vtest::rowOf(2000.0))}, 2);
  s.d.click(vtest::centre(w.tools().find("find")->rect()));
  s.d.click(vtest::centre(w.legend().itemRect(0)));
  s.port.changed();
  s.d.advance(1.0);
  const std::optional<doc::PaintEq> eq = doc::paintEq(*s.ctx.doc(), {one, {}, false});
  REQUIRE(eq);
  const EqShape shape(*eq, s.ctx.sampleRate());
  REQUIRE(shape.still() != nullptr);
  const double cut = static_cast<double>(shape.still()[static_cast<uint32_t>(dsp::sourceRowOf(2000.0f))]), low = static_cast<double>(shape.still()[static_cast<uint32_t>(dsp::sourceRowOf(300.0f))]);
  REQUIRE(std::fabs(10.0 * std::log10(cut)) > 3.0);
  CHECK(std::fabs(drawn(2000.0f) - before) > 0.02f);  // the image has it at once
  CHECK(w.stereo().shown(1, 2000.0f).level == doctest::Approx(beside).epsilon(0.02));
  // A fader that is dragged is not a reason to read it again, with an EQ neither.
  const uint32_t reads = w.stereo().printReads();
  for (int k = 0; k < 5; ++k) {
    ++s.port.list[0].revision;
    s.port.changed();
    s.d.advance(1.0 / 60.0);
  }
  CHECK(w.stereo().printReads() == reads);
  CHECK(w.stereo().shown(0, 2000.0f).outdated);
  s.port.list[0].revision -= 5;
  s.port.changed();
  s.d.advance(0.1);
  const auto share = [&] {
    for (const SourceShare& r : w.readout().shares().rows)
      if (r.source == 0) return static_cast<double>(r.share);
    return -1.0;
  };
  const double a = 0.001 * low + 0.01 * cut, want = a / (a + 0.011);
  s.d.drag({w.stereo().plot().xOf(-1.0f), w.stereo().plot().yOf(100.0f)}, {w.stereo().plot().xOf(1.0f), w.stereo().plot().yOf(8000.0f)}, 6, mod::kShift);
  s.d.advance(0.2);
  REQUIRE(w.readout().on() == HighlightReadout::On::Stereo);
  CHECK(share() == doctest::Approx(want).epsilon(0.02));
  s.d.press("Escape");
  s.d.drag({w.print().xOfTick(1.0 * kBeat), w.print().yOfRow(vtest::rowOf(100.0))}, {w.print().xOfTick(7.0 * kBeat), w.print().yOfRow(vtest::rowOf(8000.0))}, 6, mod::kShift);
  s.d.advance(0.2);
  REQUIRE(w.readout().on() == HighlightReadout::On::Song);
  CHECK(share() == doctest::Approx(want).epsilon(0.02));
}

TEST_CASE("visualizer stereo now costs (perf)" * doctest::test_suite("perf")) {
  Now s;
  static constexpr const char* kNames[8] = {"Kick", "Hats", "Bass", "Pad", "Keys", "Lead", "Vocal", "Snare"};
  for (uint32_t i = 0; i < 16; ++i) vtest::print(s.port.store, i, 1, kNames[i % 8], 0.0, 128.0);
  const RowGainPtr all = moving(kSweep);
  std::vector<PrintPicture::Source> plain, edited;
  for (uint32_t i = 0; i < 16; ++i) plain.push_back(Now::source(i)), edited.push_back(Now::source(i, 1, still(kCurve), {{1, nullptr}}));
  const auto cost = [&](const std::vector<PrintPicture::Source>& src, RowGainPtr g) {
    double best = 1e9;
    for (int k = 0; k < 20; ++k) {
      s.pane().setSources(src, g);
      s.port.store.write(99, 0.0, kBeat, static_cast<uint32_t>(k + 1), dsp::SourceColumn{}), s.port.store.flush(99);
      s.pane().printsChanged();
      const double t = test::threadCpuUs();
      s.pane().onFrame(0.0);
      best = std::min(best, 0.001 * (test::threadCpuUs() - t));
    }
    return best;
  };
  for (const bool range : {false, true}) {
    if (range) s.over(0.0, 128.0);
    else s.at(6.0);
    MESSAGE((range ? "32 bars" : "the marker") << ": 16 sources as printed " << cost(plain, nullptr) << " ms, each its own EQ " << cost(edited, nullptr) << " ms, a moving one over all as well "
                                               << cost(edited, all) << " ms");
  }
}

// ---- VS.34: another pan -------------------------------------------------------------------------------------------------------------

namespace {
doc::SideGains panned(float pan, float db = 0.0f, doc::PanMode law = doc::PanMode::Balance) { return doc::PaintMixer{db, false, true, pan, law, true}.sides(); }
struct Pans {
  doc::SideGains was, is;
};
const Pans kPans[] = {{panned(0.0f), panned(0.6f)},
                      {panned(0.5f, -6.0f), panned(-0.4f)},
                      {panned(0.0f, 0.0f, doc::PanMode::ConstantPower), panned(-1.0f)},
                      {panned(-0.7f, 0.0f, doc::PanMode::Linear), panned(0.0f, -3.0f)}};
}  // namespace

TEST_CASE("VS.34 pan: the stereo image shows a sound at the pan of now as it will after it was played there, with the group's too") {
  Now s;
  for (const char* name : {"Pad", "Vocals"})
    for (const Pans& p : kPans) {
      CAPTURE(name);
      CAPTURE(&p - kPans);
      printThrough(s.port.store, 1, 1, name, 0.0, 16.0, nullptr, p.was);
      printThrough(s.port.store, 2, 1, name, 0.0, 16.0, nullptr, p.is);
      s.show({Now::source(1), Now::source(2)});
      s.at(6.0);
      CHECK(s.apart(1, 2).pos > 0.1);
      const PrintedGains then{{1, gainFlat(p.was)}};
      s.show({Now::source(1, 1, gainFlat(p.is), then), Now::source(2)});
      s.same(1, 2);
      s.over(2.0, 14.0);
      s.same(1, 2);
      s.pane().setRange({});
      // The same from outside: a group's mixer over it, and one that all of them go through.
      const doc::SideGains by = p.is.without(p.was);
      PrintPicture::Source in = Now::source(1);
      in.over = by;
      s.show({in, Now::source(2)});
      s.same(1, 2);
      s.port.store.clear(1), s.port.store.clear(2);
    }
}

TEST_CASE("VS.34 pan: the picture, the front edge, the pointer's and the highlight's numbers are those of the sound printed at the pan of now") {
  vtest::TestVisualizerPort port;
  constexpr double kColumn = static_cast<double>(PrintStore::kColumnTicks);
  std::vector<uint16_t> sum(kRows), each(kRows), sum2(kRows), each2(kRows);
  double worst = 0.0;
  const RowHeights law;  // (the pictures' own)
  // dB between two pictures' heights, where the brighter one is to be seen.
  const auto apartDb = [&](const uint16_t* a, const uint16_t* b) {
    REQUIRE(a != nullptr);
    REQUIRE(b != nullptr);
    double out = 0.0;
    int seen = 0;
    for (uint32_t r = 0; r < kRows; ++r) {
      const float is = law.levelDb(r, static_cast<float>(a[r]) / 65535.0f), was = law.levelDb(r, static_cast<float>(b[r]) / 65535.0f);
      const float hz = dsp::sourceRowHz(static_cast<float>(r) + 0.5f);
      if (std::max(is, was) < floorDbAt(hz) - kTiltDb * std::log2(hz / 1000.0f) + kSettleDb) continue;
      ++seen, out = std::max(out, std::fabs(static_cast<double>(is - was)));
    }
    CHECK(seen > 20);
    worst = std::max(worst, out);
    return out;
  };
  for (const Pans& p : kPans) {
    CAPTURE(&p - kPans);
    PrintStore& prints = port.store;
    printThrough(prints, 1, 1, "Pad", 0.0, 16.0, nullptr, p.was);
    printThrough(prints, 2, 1, "Pad", 0.0, 16.0, nullptr, p.is);
    // One that was played at both, in turns of a sixth of a beat: a wide picture has both in one column.
    for (int k = 0; k < 96; ++k) printThrough(prints, 3, k % 2 == 0 ? 1 : 2, "Pad", k / 6.0, (k + 1) / 6.0, nullptr, k % 2 == 0 ? p.was : p.is);
    const doc::SideGains by = p.is.without(p.was);
    const PrintPicture::Source plain = Now::source(2), mine = Now::source(1, 1, gainFlat(p.is), {{1, gainFlat(p.was)}});
    PrintPicture::Source under = Now::source(1);
    under.over = by;
    const PrintPicture::Source both = Now::source(3, 1, gainFlat(p.is), {{1, gainFlat(p.was)}, {2, gainFlat(p.is)}});
    PrintPicture::Chain all, sums, summed, sumsAll;
    all.sides = by;
    sums.sum = 1, summed.sum = 2, sumsAll.sum = 1, sumsAll.sides = by;
    struct Way {
      const char* what;
      PrintPicture::Source source;
      PrintPicture::Chain chain, plain;
    };
    for (const Way& w : {Way{"its own pan", mine, {}, {}}, Way{"its group's", under, {}, {}}, Way{"all of theirs", Now::source(1), all, {}}, Way{"both in a column", both, {}, {}},
                         Way{"the sum, edited in one part", mine, sums, summed}, Way{"the sum of what is panned after its print", under, summed, summed}, Way{"the sum itself", Now::source(1), sumsAll, summed}}) {
      CAPTURE(w.what);
      for (const double columns : {1.0, 1.0 / 16.0}) {  // pixels to a grid column: one of the song's, 16 in one
        CAPTURE(columns);
        const PrintPicture::Span span{0.0, columns / kColumn, 0.0f, static_cast<float>(700.0 * columns)};
        PrintPicture is, was;
        for (PrintPicture* x : {&is, &was}) {
          x->keepHeights(true);
          x->setChain(x == &is ? w.chain : w.plain);
          x->setSources(std::span(x == &is ? &w.source : &plain, 1));
          while (x->sync(nullptr, prints, span, PrintPicture::Look::All).more) {}
        }
        REQUIRE(is.columnTicks() == was.columnTicks());
        const double each1 = is.columnTicks();
        for (const double beat : {2.0, 5.5, 9.0, 12.25}) {
          const auto node = static_cast<int64_t>(beat * kBeat / each1);
          CHECK(apartDb(is.heights(node), was.heights(node)) < 1.2);
        }
        if (columns < 1.0) continue;
        (void)is.front(prints, 5.0 * kBeat, kBeat, sum.data(), each.data());
        (void)was.front(prints, 5.0 * kBeat, kBeat, sum2.data(), each2.data());
        CHECK(apartDb(sum.data(), sum2.data()) < 1.2);
      }
    }
    // The highlight's sums, over all pans and over part of them.
    const PrintStore::View view = prints.view(false);
    PrintWeights weights(port);
    const auto energy = [&](const PrintPicture::Source& s, const PrintPicture::Chain& chain, float p0, float p1) {
      (void)weights.setSources(std::span(&s, 1)), (void)weights.setAll(nullptr, chain);
      weights.begin();
      const PrintStore::Region g{static_cast<Ticks>(kBeat), static_cast<Ticks>(15.0 * kBeat), 80.0f, 8000.0f, p0, p1};
      double out = 0.0;
      weights.pieces(view, 0, s.number, {0, static_cast<int64_t>(16.0 * kBeat / kColumn)}, 1 << 20, [&](GridColumns t, const float* w) {
        PrintStore::Region x = g;
        x.from = std::max<Ticks>(x.from, t.c0 * PrintStore::kColumnTicks), x.to = std::min<Ticks>(x.to, t.c1 * PrintStore::kColumnTicks);
        if (x.to > x.from) out += view.energy(s.number, {&x, 1}, w, weights.lean());
      });
      return out;
    };
    const double whole = energy(plain, {}, -1.0f, 1.0f);
    for (const auto& [p0, p1] : {std::pair{-1.0f, 1.0f}, std::pair{-1.0f, -0.05f}, std::pair{0.15f, 1.0f}}) {
      CAPTURE(p0);
      const double want = energy(plain, {}, p0, p1);
      for (const PrintPicture::Source& s : {mine, under, both}) CHECK(std::fabs(energy(s, {}, p0, p1) - want) < 0.04 * whole);
      CHECK(std::fabs(energy(Now::source(1), all, p0, p1) - want) < 0.04 * whole);
    }
    for (const uint32_t n : {1u, 2u, 3u}) prints.clear(n);
  }
  MESSAGE("the pictures are at most " << worst << " dB apart where something is seen");
}

TEST_CASE("VS.34 pan: a line's Threshold is of what comes into the EQ, wherever the track was panned") {
  PrintStore store;
  const LevelBand band{dsp::BandHears::Bell, 400.0, 1.0, {}};
  printThrough(store, 1, 1, "Pad", 0.0, 16.0, nullptr);
  const std::optional<Loudness> want = loudUnder(store, std::array{LevelSource{1, nullptr, nullptr, {}}}, band, 0.0, 16.0 * kBeat, 48000.0);
  REQUIRE(want);
  for (const float pan : {-0.7f, 0.3f, 0.6f}) {
    CAPTURE(pan);
    const doc::SideGains was = panned(pan, -9.0f);
    printThrough(store, 2, 1, "Pad", 0.0, 16.0, nullptr, was);
    const auto then = std::make_shared<const PrintedGains>(PrintedGains{{1, gainFlat(was)}});
    const std::optional<Loudness> is = loudUnder(store, std::array{LevelSource{2, nullptr, then, {}}}, band, 0.0, 16.0 * kBeat, 48000.0);
    REQUIRE(is);
    CHECK(std::fabs(is->loud - want->loud) < 0.4);
    CHECK(std::fabs(is->typical - want->typical) < 0.4);
    store.clear(2);
  }
}
