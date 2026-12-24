// VS.12 (docs/plans/VS.md): the Visualizer's Summed | After (src/views/src/visualizer/sum_compose.h, visualizer_window.h).
//   the colours    one part keeps its own, shares are the known powers and what phases make of them, nothing jumps, nothing turns grey
//   the sum        two tracks in antiphase are nothing in it (and marked, if wanted), two partials 2 Hz apart beat, in Flat and in Front
//   after          what the chain does to all, once; what it adds, as one more name, turned up when it is alone, with its true dB; its
//                  EQ's edits seen at once and never twice
//   the window     whose sum it is (the master's, a group's, nobody's), solo, the buttons by real dispatch, remembered, the narrowest
//                  window; Separate and Before are the picture they always were
// "visualizer sum pictures" (slow) leaves visualizer_sum_*.png for a person to look at; "visualizer sum costs" (perf) prints costs.

#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

#include "../../src/views/src/visualizer/eq_brush_tool.h"
#include "../../src/views/src/visualizer/print_lift.h"
#include "../../src/views/src/visualizer/print_pane.h"
#include "../../src/views/src/visualizer/sum_compose.h"
#include "../../src/views/src/visualizer/turn_view.h"
#include "../../src/views/src/visualizer/visualizer_window.h"
#include "../ui/thread_cpu.h"
#include "pq/document/commands.h"
#include "pq/document/edit_eq_brush.h"
#include "pq/document/paint_eq.h"
#include "pq/ui/image.h"
#include "pq/views/visualizer.h"
#include "visualizer_stage.h"
#include "visualizer_sum.h"

using namespace pq;
using namespace pq::ui;
using namespace pq::views;
using namespace pq::views::visualizer;
using pq::dsp::PrintStore;
using pq::views::vtest::centre;
using pq::views::vtest::kBar;
using pq::views::vtest::rowOf;
using pq::views::vtest::Signal;
using pq::views::vtest::sine;
using pq::views::vtest::Stage;

namespace {

using Sound = VisualizerWindow::Sound;

// The byte a power is printed as, and what it says.
uint8_t byteOf(const PrintStore& s, double power) {
  uint8_t best = 1;
  for (uint32_t k = 1; k < 192; ++k)
    if (std::fabs(std::log(s.levelPower(static_cast<uint8_t>(k)) / power)) < std::fabs(std::log(s.levelPower(best) / power))) best = static_cast<uint8_t>(k);
  return best;
}
Oklch rgbLab(uint32_t packedRgb) { return oklchOf((packedRgb & 255u) << 16 | (packedRgb & 0xFF00u) | (packedRgb >> 16 & 255u)); }

// Parts of flat levels in flat colours.
struct Mixing {
  PrintStore store;
  std::vector<std::vector<uint8_t>> levels;
  std::vector<std::vector<float>> colours;
  std::vector<SumMixer::Part> parts;
  std::vector<uint8_t> whole = std::vector<uint8_t>(kRows);
  std::vector<uint16_t> outLevels = std::vector<uint16_t>(kRows);
  std::vector<uint32_t> out = std::vector<uint32_t>(kRows);
  std::vector<float> shares;
  void part(uint32_t rgb, const std::function<double(uint32_t)>& power) {
    levels.emplace_back(kRows), colours.emplace_back(4 * size_t{kRowGroups});
    for (uint32_t r = 0; r < kRows; ++r) levels.back()[r] = power(r) > 0.0 ? byteOf(store, power(r)) : uint8_t{0};
    const Rgbf c = rgbOf(oklchOf(rgb));
    for (uint32_t g = 0; g < kRowGroups; ++g) {
      const auto m = mixable(c.r, c.g, c.b);
      std::copy(m.begin(), m.end(), colours.back().begin() + 4 * static_cast<ptrdiff_t>(g));
    }
  }
  void mix(const std::function<double(uint32_t)>& sum) {
    parts.clear();
    for (size_t i = 0; i < levels.size(); ++i) parts.push_back({levels[i].data(), nullptr, colours[i].data(), false});
    for (uint32_t r = 0; r < kRows; ++r) whole[r] = sum(r) > 0.0 ? byteOf(store, sum(r)) : uint8_t{0};
    shares.assign(levels.size() * kRows, 0.0f);
    SumMixer m;
    (void)m.column(parts, store.levelPowers(), whole.data(), nullptr, nullptr, outLevels.data(), out.data(), shares.data());
  }
};

struct Summing : Stage {
  VisualizerWindow* w = nullptr;
  std::vector<Signal> signals;
  explicit Summing(uint32_t wide = 1000, uint32_t high = 520) : Stage(wide, high) {}
  // An audio track that sounds like `s`, heard without an EQ.
  uint32_t add(const char* name, uint32_t rgb, const Signal& s, doc::TrackId parent = {}, bool print = true) {
    (void)track(name, rgb, doc::TrackKind::Audio, parent);
    VisualizerSource& v = port.list.back();
    v.paint = std::make_shared<const PaintLog>(PaintLog{PaintState{1, {}}});
    if (print) vtest::print(port.store, v.source, 1, s);
    signals.push_back(s);
    return v.source;
  }
  // The chain of `t` (invalid: the master's) over those `members`; what it makes of their sum: `f`, or nothing.
  VisualizerChain& chain(doc::TrackId t, const std::vector<uint32_t>& members, const std::function<Signal(const Signal&)>& f = {}) {
    VisualizerChain c;
    c.track = t.valid() ? t : ctx.doc()->master->id;
    c.before = next, c.gain = next + 1, c.added = next + 2, c.after = next + 3;
    next += 4;
    c.members = members;
    c.paint = std::make_shared<const PaintLog>(PaintLog{PaintState{1, {}}});
    Signal sum = signals.at(members.front());
    std::fill(sum.l.begin(), sum.l.end(), 0.0f), std::fill(sum.r.begin(), sum.r.end(), 0.0f);
    for (const uint32_t m : members) sum.mix(signals[m]);
    vtest::print(port.store, c, sum, f ? f(sum) : sum);
    return port.chains[c.track.value] = c;
  }
  uint32_t next = 100;
  // What leaves a chain that does nothing, printed where it is heard: `late` columns after `sum`.
  void heardLater(const VisualizerChain& c, const Signal& sum, int late) {
    const double shift = late * static_cast<double>(PrintStore::kColumnTicks), end = static_cast<double>(sum.size()) * vtest::kTicksPerFrame;
    port.store.clear(c.after);
    dsp::SourceAnalyzer x(vtest::kernelOf(), 0.0);
    const auto sink = [&](const dsp::SourceColumn& k) {
      const double from = std::max(0.0, (k.centre - 0.5 * k.frames) * vtest::kTicksPerFrame), to = std::min(end, (k.centre + 0.5 * k.frames) * vtest::kTicksPerFrame);
      if (to > from && to + shift > 0.0) port.store.write(c.after, std::max(from + shift, 0.0), to + shift, c.afterRevision, k);
    };
    x.push(sum.l.data(), sum.r.data(), static_cast<uint32_t>(sum.size()), sink);
    x.pushSilence(vtest::kernelOf().delayFrames() + vtest::kernelOf().hopFrames(), sink);
    port.store.flush(c.after);
  }
  void show(double a, double b) {
    w = &open({0, 0, static_cast<float>(d.tree().width()) / d.tree().scale(), static_cast<float>(d.tree().height()) / d.tree().scale()});
    bars(*w, a, b);
    w->print().turn().setMode(TurnMode::Flat, false);
  }
  Vec2 at(double beat, double hz) const { return {w->print().xOfTick(beat * static_cast<double>(kPpq)), w->print().yOfRow(rowOf(hz))}; }
  // How light the lightest pixel near a place of the picture is, 0 … 255.
  static int luma(const std::array<int, 3>& c) { return (3 * c[0] + 6 * c[1] + c[2]) / 10; }
  int light(const Image& img, double beat, double hz, int reach = 3) const { return luma(most(img, beat, hz, reach)); }
  std::array<int, 3> most(const Image& img, double beat, double hz, int reach = 3) const {
    const Vec2 p = at(beat, hz);
    std::array<int, 3> best{};
    for (int y = -reach; y <= reach; ++y) {
      const uint8_t* q = img.pixel(static_cast<uint32_t>(std::lround(p.x)), static_cast<uint32_t>(std::lround(p.y) + y));
      const std::array<int, 3> c{q[0], q[1], q[2]};
      if (luma(c) > luma(best)) best = c;
    }
    return best;
  }
  Oklch colour(const Image& img, double beat, double hz) const {
    const auto c = most(img, beat, hz);
    return oklchOf(static_cast<uint32_t>(c[0] << 16 | c[1] << 8 | c[2]));
  }
  void press(const char* name) { d.click(centre(w->find(name)->rect())); }
  void pick(const std::string& name) {
    const auto& items = w->legend().items();
    for (size_t i = 0; i < items.size(); ++i)
      if (items[i].name == name) {
        d.click(centre(w->legend().itemRect(i)));
        return;
      }
    FAIL("no " << name);
  }
  bool named(const std::string& name) const {
    return std::any_of(w->legend().items().begin(), w->legend().items().end(), [&](const Legend::Item& i) { return i.name == name; });
  }
};

int mostApart(const Image& a, const Image& b, const IRect& r) {
  int most = 0;
  for (int32_t y = r.y; y < r.bottom(); ++y)
    for (int32_t x = r.x; x < r.right(); ++x)
      for (uint32_t k = 0; k < 3; ++k)
        most = std::max(most, std::abs(int{a.pixel(static_cast<uint32_t>(x), static_cast<uint32_t>(y))[k]} - int{b.pixel(static_cast<uint32_t>(x), static_cast<uint32_t>(y))[k]}));
  return most;
}
double hueApart(float a, float b) { return std::fabs(std::remainder(static_cast<double>(a) - static_cast<double>(b), 360.0)); }

constexpr uint32_t kRed = 0xEF7B7B, kGreen = 0x4BB416, kBlue = 0x8499F0, kYellow = 0xE0B32A, kCyan = 0x18ADC4, kPink = 0xE86CC4;

}  // namespace

// ---- the colours -------------------------------------------------------------------------------------------------------------

TEST_CASE("visualizer sum: one part keeps its colour, whatever it is and however loud") {
  for (const uint32_t rgb : {kRed, kGreen, kBlue, kYellow, kCyan, kPink, 0xC4C4C4u}) {
    CAPTURE(rgb);
    Mixing m;
    m.part(rgb, [](uint32_t r) { return std::pow(10.0, -2.0 - 0.01 * r); });
    m.mix([](uint32_t r) { return std::pow(10.0, -2.0 - 0.01 * r); });
    const Rgbf c = rgbOf(oklchOf(rgb));
    for (const uint32_t r : {0u, 9u, 200u, kRows - 1}) {
      const uint32_t x = m.out[r];
      CHECK(std::fabs(static_cast<float>(x & 255u) - 255.0f * c.r) <= 1.01f);
      CHECK(std::fabs(static_cast<float>(x >> 8 & 255u) - 255.0f * c.g) <= 1.01f);
      CHECK(std::fabs(static_cast<float>(x >> 16 & 255u) - 255.0f * c.b) <= 1.01f);
      CHECK(m.shares[r] == doctest::Approx(1.0f).epsilon(1e-4));
    }
  }
}

TEST_CASE("visualizer sum: shares are the known powers, and with phases what the sum says of them") {
  // Weights: the squares of the shares, over their sum.
  const auto weight = [](double a, double b) { return a * a / (a * a + b * b); };
  struct Case {
    const char* what;
    double pa, pb, sum, share;  // of a; powers in thousandths
  };
  const Case cases[] = {
      {"apart in phase, 3 : 1", 0.3, 0.1, 0.4, 0.75},
      {"in phase, amplitudes 2 : 1", 0.4, 0.1, 0.9, 2.0 / 3.0},
      {"alike", 0.2, 0.2, 0.4, 0.5},
      {"alike and in phase", 0.2, 0.2, 0.8, 0.5},
  };
  for (const Case& c : cases) {
    CAPTURE(std::string(c.what));
    Mixing m;
    m.part(kRed, [&](uint32_t) { return 1e-3 * c.pa; });
    m.part(kBlue, [&](uint32_t) { return 1e-3 * c.pb; });
    m.mix([&](uint32_t) { return 1e-3 * c.sum; });
    CHECK(m.shares[192] == doctest::Approx(weight(c.share, 1.0 - c.share)).epsilon(0.03));  // (a print's byte is ± 0.2 dB)
    CHECK(m.shares[192] + m.shares[kRows + 192] == doctest::Approx(1.0).epsilon(1e-3));
  }
  // Against each other, 2 : 1: what is left is all the louder one's.
  Mixing m;
  m.part(kRed, [](uint32_t) { return 4e-4; });
  m.part(kBlue, [](uint32_t) { return 1e-4; });
  m.mix([](uint32_t) { return 1e-4; });
  CHECK(m.shares[192] > 0.99f);
}

TEST_CASE("visualizer sum: no colour jumps, at a hard border of rows or as one part takes over from another") {
  Mixing m;
  m.part(kRed, [](uint32_t r) { return r < 192 ? 1e-4 : 0.0; });
  m.part(kBlue, [](uint32_t r) { return r >= 192 ? 1e-4 : 0.0; });
  m.mix([](uint32_t) { return 1e-4; });
  const float whole = distance(rgbLab(m.out[100]), rgbLab(m.out[300]));
  float most = 0.0f;
  for (uint32_t r = 180; r < 204; ++r) most = std::max(most, distance(rgbLab(m.out[r]), rgbLab(m.out[r + 1])));
  CHECK(whole > 0.15f);
  CHECK(most < 0.8f * whole);  // (over three rows, a semitone, which the picture draws as one gradient)
  CHECK(m.out[186] == m.out[100]);  // (and three rows from it all is as if there were none)
  CHECK(m.out[198] == m.out[300]);
  // From all of the one to all of the other in steps of a decibel: never a leap, always the same way.
  Mixing k;
  k.part(kRed, [](uint32_t r) { return std::pow(10.0, -2.0 - 0.1 * (static_cast<double>(r) / 8.0)); });
  k.part(kBlue, [](uint32_t r) { return std::pow(10.0, -2.0 - 0.1 * (48.0 - static_cast<double>(r) / 8.0)); });
  k.mix([](uint32_t r) { return std::pow(10.0, -2.0 - 0.1 * (static_cast<double>(r) / 8.0)) + std::pow(10.0, -2.0 - 0.1 * (48.0 - static_cast<double>(r) / 8.0)); });
  float leap = 0.0f;
  for (uint32_t r = 0; r + 8 < kRows; r += 8) {
    leap = std::max(leap, distance(rgbLab(k.out[r]), rgbLab(k.out[r + 8])));
    CHECK(k.shares[r + 8] <= k.shares[r] + 1e-3f);
  }
  CHECK(leap < 0.3f * whole);  // (all of the way in 16 dB)
}

TEST_CASE("visualizer sum: a mix is no mud: as light as its parts, never a third hue, and the stronger one is seen") {
  const uint32_t all[] = {kRed, kGreen, kBlue, kYellow, kCyan, kPink};
  for (const uint32_t a : all)
    for (const uint32_t b : all) {
      if (a == b) continue;
      CAPTURE(a);
      CAPTURE(b);
      const Oklch ca = oklchOf(a), cb = oklchOf(b);
      for (const double share : {0.5, 0.75, 0.9}) {
        CAPTURE(share);
        Mixing m;
        m.part(a, [&](uint32_t) { return 1e-4 * share; });
        m.part(b, [&](uint32_t) { return 1e-4 * (1.0 - share); });
        m.mix([](uint32_t) { return 1e-4; });
        const Oklch is = rgbLab(m.out[192]);
        CHECK(is.L > std::min(ca.L, cb.L) - 0.02f);
        CHECK(is.L < std::max(ca.L, cb.L) + 0.02f);
        if (is.C > 0.04f) CHECK(std::min(hueApart(is.h, ca.h), hueApart(is.h, cb.h)) <= 0.5 * hueApart(ca.h, cb.h) + 1.0);
        if (share == 0.75) CHECK(hueApart(is.h, ca.h) < 25.0);
        if (share == 0.9) CHECK(distance(is, ca) < 0.035f);
      }
    }
}

TEST_CASE("visualizer sum: what is in it and in no part is grey and as bright as it is, never black") {
  Mixing m;
  m.part(kRed, [](uint32_t r) { return r < 192 ? 1e-4 : 0.0; });
  m.mix([](uint32_t) { return 1e-4; });
  CHECK(distance(rgbLab(m.out[100]), oklchOf(kRed)) < 0.01f);
  const Oklch other = rgbLab(m.out[300]);
  CHECK(other.C < 0.02f);
  CHECK(other.L > 0.6f);
  CHECK(m.shares[100] == doctest::Approx(1.0f).epsilon(1e-3));
  // As loud as parts in phase can be is all theirs.
  Mixing k;
  k.part(kRed, [](uint32_t) { return 1e-4; }), k.part(kRed, [](uint32_t) { return 1e-4; }), k.part(kRed, [](uint32_t) { return 1e-4; });
  k.mix([](uint32_t) { return 9e-4; });
  CHECK(distance(rgbLab(k.out[200]), oklchOf(kRed)) < 0.01f);
}

// ---- the sum ------------------------------------------------------------------------------------------------------------------

TEST_CASE("visualizer sum: a track that was changed and played soloed: nothing is marked beside a sum from before it") {
  Summing s;
  s.add("One", kRed, Signal(16).add(sine(500.0, 0.2))), s.add("Other", kBlue, Signal(16).add(sine(1500.0, 0.2)));
  VisualizerChain& c = s.chain({}, {0, 1});
  vtest::print(s.port.store, 0, 2, Signal(16).add(sine(700.0, 0.2)));
  s.port.list[0].revision = 2, c.beforeRevision = 2;
  s.show(1, 3);
  s.press("summed");
  const Image plain = s.picture();
  CHECK(s.light(plain, 8.0, 500.0) > 60);  // (its old note is still in the sum: nobody's now, not black)
  // The pointer's card has a word for the grey.
  const auto says = [&](double hz) {
    (void)s.d.move(s.at(8.0, hz));
    std::string out;
    for (const PointerLine& l : s.w->print().pointerLines()) out += (out.empty() ? "" : ", ") + l.text;
    return out.substr(0, out.rfind(", "));  // (the last line says where)
  };
  CHECK(says(500.0) == "Sum, Other sound");
  CHECK(says(1500.0) == "Sum, Other");
  (void)s.d.move({2.0f, 2.0f});
  s.press("cancelled");
  CHECK(mostApart(s.picture(), plain, s.w->print().plotRect()) == 0);
}

TEST_CASE("visualizer sum: an older print that is right all the same looks so, and where an edit acts it does not") {
  Summing s;
  s.add("One", kRed, Signal(16).add(sine(500.0, 0.2)));
  s.add("Other", kBlue, Signal(16).add(sine(2000.0, 0.2)));
  s.chain({}, {0, 1});
  const auto say = [&](uint32_t revision, const StillRights& still) {
    VisualizerChain& c = s.port.chains.at(s.ctx.doc()->master->id.value);
    c.beforeRevision = c.afterRevision = revision;
    c.beforeStill = c.afterStill = still.empty() ? nullptr : std::make_shared<const StillRights>(still);
    s.w->refresh();
    s.d.advance(0.1);
    return s.picture();
  };
  s.show(0, 4);
  s.press("summed");
  for (const bool after : {false, true}) {
    CAPTURE(after);
    s.w->setSound(Sound::After, after);
    // The parts of the picture between two beats.
    const auto apart = [&](const Image& a, const Image& b, double from, double to) {
      const IRect r = s.w->print().plotRect();
      const auto x0 = static_cast<int32_t>(std::ceil(s.at(from, 500.0).x)) + 2, x1 = static_cast<int32_t>(s.at(to, 500.0).x) - 2;
      return mostApart(a, b, {x0, r.y, x1 - x0, r.h});
    };
    const Image right = say(1, {}), old = say(3, {});
    CHECK(apart(right, old, 1, 15) > 60);
    constexpr double kBeat = static_cast<double>(kPpq);
    const Image undone = say(3, {{1, 3, 0.0, 0.0}});
    CHECK(apart(right, undone, 0, 16) == 0);
    const Image stroke = say(3, {{1, 3, 4 * kBeat, 8 * kBeat}});
    CHECK(apart(right, stroke, 0, 4) == 0);
    CHECK(apart(old, stroke, 4, 8) == 0);
    CHECK(apart(right, stroke, 8, 16) == 0);
    // Later, and of a revision that nothing is known about.
    const Image unknown = say(3, {{2, 3, 0.0, 0.0}});
    CHECK(apart(old, unknown, 0, 16) == 0);
    CHECK(apart(right, say(1, {}), 0, 16) == 0);
  }
}

TEST_CASE("visualizer sum: two tracks in antiphase: both in Separate, nothing in Summed, marked if that is wanted") {
  Summing s;
  const Signal a = Signal(16).add(sine(1350.0, 0.2)).add(sine(300.0, 0.1));
  Signal b = Signal(16).add(sine(1350.0, -0.2));
  s.add("One", kRed, a), s.add("Other", kBlue, b);
  s.chain({}, {0, 1});
  s.show(0, 4);
  const Image separate = s.picture();
  const int black = s.light(separate, 8.0, 4000.0);
  CHECK(s.light(separate, 8.0, 1350.0) > 150);
  s.press("summed");
  const Image summed = s.picture();
  CHECK(s.w->print().picture().summed());
  CHECK(s.light(summed, 8.0, 1350.0, 8) <= black + 3);  // gone
  CHECK(s.light(summed, 8.0, 300.0) > 100);             // what only one has is there, in its colour
  CHECK(distance(s.colour(summed, 8.0, 300.0), s.colour(separate, 8.0, 300.0)) < 0.02f);
  // The marks: a hatched patch with an edge where they cancel, nothing else moves.
  s.press("cancelled");
  const Image marked = s.picture();
  int inked = 0, clean = 0;
  const Vec2 p = s.at(8.0, 1350.0);
  for (int x = -20; x <= 20; ++x)
    for (int y = -3; y <= 3; ++y) {
      const uint8_t* q = marked.pixel(static_cast<uint32_t>(std::lround(p.x) + x), static_cast<uint32_t>(std::lround(p.y) + y));
      (q[1] > black + 40 ? inked : clean) += 1;
    }
  CHECK(inked > 30);
  CHECK(clean > 60);
  CHECK(s.light(marked, 8.0, 300.0) == s.light(summed, 8.0, 300.0));
  // What the pointer says there: how much is missing, and of whose.
  (void)s.d.move(s.at(8.0, 1350.0));
  const auto lines = s.w->print().pointerLines();
  REQUIRE(lines.size() == 4);
  CHECK(lines[0].text == "Cancelled");
  CHECK(std::atof(lines[0].value.c_str() + (lines[0].value.starts_with("\xE2\x88\x92") ? 3 : 0)) > 10.0);
  CHECK((lines[1].text == "One" || lines[1].text == "Other"));
  CHECK((lines[2].text == "One" || lines[2].text == "Other"));
  CHECK(lines[1].text != lines[2].text);
  (void)s.d.move(s.at(8.0, 300.0));
  CHECK(s.w->print().pointerLines()[0].text == "Sum");
  s.d.leave();
  // It goes with the sum it is seen in, and brings it.
  s.press("summed");
  CHECK_FALSE(s.w->soundToggle(Sound::Marks).on());
  CHECK(mostApart(s.picture(), separate, s.w->print().plotRect()) == 0);
  s.press("cancelled");
  CHECK(s.w->soundToggle(Sound::Summed).on());
  CHECK(mostApart(s.picture(), marked, s.w->print().plotRect()) == 0);
  // One track alone is no sum.
  s.pick("One");
  CHECK_FALSE(s.w->soundToggle(Sound::Marks).enabled());
  CHECK(s.w->soundToggle(Sound::Marks).visible());
}

TEST_CASE("visualizer sum: what cancels is a patch that can be seen, however short or low it is, and its edge goes round it") {
  constexpr uint32_t kReach = SumMixer::kReach;
  std::array<uint8_t, kRows> now{}, before{};
  std::array<SumMixer::Patch, kRows> out;
  now[100] = 200, now[104] = 200, now[200] = 200, now[300] = SumMixer::kPatchFrom - 1;
  // A single row is 2 * kReach + 1 high; two that are near each other are one; too little is none.
  SumMixer::patches(now.data(), nullptr, out.data());
  const auto on = [&](uint32_t r) { return out[r] != SumMixer::Patch::None; };
  for (uint32_t r = 0; r < kRows; ++r) CHECK(on(r) == ((r + kReach >= 100 && r <= 104 + kReach) || (r + kReach >= 200 && r <= 200 + kReach)));
  CHECK(out[100 - kReach] == SumMixer::Patch::Edge);
  CHECK(out[104 + kReach] == SumMixer::Patch::Edge);
  CHECK(out[102] == SumMixer::Patch::Inside);
  // Where it begins or ends in time there is an edge from top to bottom.
  SumMixer::patches(now.data(), before.data(), out.data());
  for (uint32_t r = 100; r <= 104; ++r) CHECK(out[r] == SumMixer::Patch::Edge);
  SumMixer::patches(before.data(), now.data(), out.data());
  for (uint32_t r = 100; r <= 104; ++r) CHECK(out[r] == SumMixer::Patch::Edge);
  // In the picture: two short clicks against each other, at several zooms.
  Summing s;
  const auto blip = [](double sign) { return [sign](double t) { return std::fmod(t, 2.0) < 0.03 ? sign * 0.3 * std::sin(vtest::kTau * 1350.0 * t) : 0.0; }; };
  s.add("One", kRed, Signal(16).add(blip(1.0))), s.add("Other", kBlue, Signal(16).add(blip(-1.0)));
  s.chain({}, {0, 1});
  s.show(1.0, 2.0);
  for (const double many : {1.0, 4.0}) {
    CAPTURE(many);
    s.bars(*s.w, 1.0, 1.0 + many);
    s.w->setSound(Sound::Summed, true), s.w->setSound(Sound::Marks, false);
    const Image plain = s.picture();
    s.w->setSound(Sound::Marks, true);
    const Image marked = s.picture();
    const IRect in = s.w->print().plotRect();
    int32_t x0 = in.right(), x1 = in.x, y0 = in.bottom(), y1 = in.y;
    const Vec2 p = s.at(4.0, 1350.0);
    for (int32_t y = in.y; y < in.bottom(); ++y)
      for (int32_t x = static_cast<int32_t>(p.x) - 20; x < static_cast<int32_t>(p.x) + 60; ++x) {
        if (x < in.x || x >= in.right()) continue;
        const uint8_t *a = plain.pixel(static_cast<uint32_t>(x), static_cast<uint32_t>(y)), *b = marked.pixel(static_cast<uint32_t>(x), static_cast<uint32_t>(y));
        if (std::abs(a[0] - b[0]) + std::abs(a[1] - b[1]) + std::abs(a[2] - b[2]) > 60) x0 = std::min(x0, x), x1 = std::max(x1, x + 1), y0 = std::min(y0, y), y1 = std::max(y1, y + 1);
      }
    MESSAGE("a click of 30 ms, " << many << " bars in view: marked " << x1 - x0 << " x " << y1 - y0 << " px");
    CHECK(x1 - x0 >= 8);
    CHECK(y1 - y0 >= 6);
  }
}

TEST_CASE("visualizer sum: After says after what it is, and what is still to be done for it") {
  Summing s;
  const doc::TrackId drums = s.track("Drums", kRed, doc::TrackKind::Group);
  s.signals.push_back(Signal(16));
  s.add("Kick", kRed, Signal(16).add(sine(200.0, 0.2)), drums), s.add("Snare", kBlue, Signal(16).add(sine(900.0, 0.2)), drums);
  s.chain(drums, {1, 2});
  VisualizerChain& master = s.chain({}, {0});
  s.show(0, 4);
  CHECK(s.w->whereAfter() == "Master");
  CHECK(s.w->print().note().empty());
  s.press("after");
  CHECK(s.w->print().note() == "Each track is an estimate.");
  s.w->legend().onPick(drums, true);
  s.d.advance(0.1);
  CHECK(s.w->whereAfter() == "Drums");
  s.press("summed");
  CHECK(s.w->print().note().empty());
  // Nothing of it was printed yet.
  s.press("summed");
  s.w->back().onBack();
  s.port.store.clear(master.after);
  s.w->refresh();
  s.d.advance(0.1);
  CHECK(s.w->print().note() == "After Master: play the song once.");
}

TEST_CASE("visualizer window: in a narrow one the sounds and the marks are in the menu of one button") {
  Summing s;
  s.add("One", kRed, Signal(16).add(sine(500.0, 0.2))), s.add("Other", kBlue, Signal(16).add(sine(500.0, -0.2)));
  s.chain({}, {0, 1});
  s.show(0, 4);
  s.w->setGeometry({0, 0, 480.0f, 400.0f});
  s.d.tree().layoutNow();
  for (const char* gone : {"cancelled", "summed", "after", "marks", "marks-look", "eq-plane"}) CHECK(s.w->find(gone)->rect().empty());
  const auto choose = [&](const std::string& label) {
    s.press("view");
    auto* m = dynamic_cast<Menu*>(s.layer->top());
    REQUIRE(m != nullptr);
    for (int32_t i = 0; i < static_cast<int32_t>(m->items().size()); ++i)
      if (m->items()[static_cast<size_t>(i)].label == label) {
        const bool was = m->items()[static_cast<size_t>(i)].checked;
        s.d.click(centre(m->itemRect(i)));
        return was;
      }
    FAIL("no item " << label);
    return false;
  };
  CHECK_FALSE(choose("Cancelled"));
  CHECK(s.w->soundToggle(Sound::Summed).on());
  CHECK(s.w->print().picture().summed());
  CHECK(choose("Summed"));
  CHECK_FALSE(s.w->soundToggle(Sound::Marks).on());
  CHECK_FALSE(choose("After Master"));
  CHECK(s.w->soundToggle(Sound::After).on());
  s.press("turned");
  CHECK(choose("EQ Plane"));
  CHECK_FALSE(s.ctx.viewPrefs().visualizerPlane);
  s.press("flat");
  // In a wide one they are buttons again, as they were left.
  s.w->setGeometry({0, 0, 1000.0f, 400.0f});
  s.d.tree().layoutNow();
  CHECK(s.w->find("view")->rect().empty());
  s.press("after");
  CHECK_FALSE(s.w->soundToggle(Sound::After).on());
}

TEST_CASE("visualizer sum: two partials 2 Hz apart beat, in level and in colour; in Separate they do not") {
  Summing s;
  s.add("One", kRed, Signal(16).add(sine(400.0, 0.2)));
  s.add("Other", kGreen, Signal(16).add(sine(402.0, 0.12)));
  s.chain({}, {0, 1});
  s.show(0.5, 2.5);  // 4 s: 8 beats
  const auto swing = [&](const Image& img) {
    int lo = 255, hi = 0;
    for (double beat = 3.0; beat < 9.0; beat += 0.05) lo = std::min(lo, s.light(img, beat, 401.0, 1)), hi = std::max(hi, s.light(img, beat, 401.0, 1));
    return hi - lo;
  };
  const int still = swing(s.picture());
  s.press("summed");
  CHECK(swing(s.picture()) > 3 * std::max(still, 4));
  // How high it stands and whose it is, moment by moment.
  auto& picture = const_cast<PrintPicture&>(s.w->print().picture());
  const auto row = static_cast<size_t>(rowOf(401.0));
  const auto at = [&](double beat) {
    std::vector<uint16_t> sum(kRows), each(2 * size_t{kRows});
    REQUIRE(picture.front(s.port.store, beat * static_cast<double>(kPpq), 0.0, sum.data(), each.data()) > 0.0);
    CHECK(int{each[row]} + int{each[kRows + row]} == doctest::Approx(65535).epsilon(0.001));
    return std::pair{static_cast<int>(sum[row]), static_cast<double>(each[row]) / 65535.0};
  };
  std::vector<std::pair<int, double>> v;
  for (double beat = 3.0; beat < 9.0; beat += 0.05) v.push_back(at(beat));
  const auto [lo, hi] = std::minmax_element(v.begin(), v.end());
  const int mid = (lo->first + hi->first) / 2;
  int rises = 0;
  for (size_t i = 1; i < v.size(); ++i) rises += v[i - 1].first < mid && v[i].first >= mid ? 1 : 0;
  CHECK(rises == 6);  // 3 s, 2 a second
  // Where they add up both are in it (amplitudes 5 : 3); where they cancel, what is left is the louder one's.
  CHECK(lo->second > 0.97);
  CHECK(hi->second < 0.8);
  CHECK(hi->second > 0.6);
}

// ---- after the chain ----------------------------------------------------------------------------------------------------------

TEST_CASE("visualizer sum: After is what the chain does to all, once: a volume and an EQ, nothing added") {
  Summing s;
  s.add("One", kRed, Signal(16).add(sine(500.0, 0.2)));
  s.add("Other", kBlue, Signal(16).add(sine(2000.0, 0.2)));
  s.chain({}, {0, 1}, [](const Signal& in) {
    Signal out = in;
    for (float& v : out.l) v *= 0.25f;
    for (float& v : out.r) v *= 0.25f;
    return out;
  });
  s.show(1, 3);
  CHECK_FALSE(s.port.chainsAsked.at(s.ctx.doc()->master->id.value));  // (what leaves the chain is not listened to for nobody)
  const Image before = s.picture();
  s.press("after");
  CHECK(s.port.chainsAsked.at(s.ctx.doc()->master->id.value));
  const Image after = s.picture();
  CHECK(s.named("Added"));
  PrintPicture& p = const_cast<PrintPicture&>(s.w->print().picture());
  {
    const PrintStore::View view = s.port.store.view(false);
    doc::SideGains sides;
    for (const double hz : {500.0, 2000.0}) CHECK(p.chainDb(s.port.store, view, 300, 340, static_cast<uint32_t>(rowOf(hz)), sides) == doctest::Approx(-12.04).epsilon(0.03));
  }
  // The same as tracks that were printed that much quieter.
  Summing q;
  q.add("One", kRed, Signal(16).add(sine(500.0, 0.05)));
  q.add("Other", kBlue, Signal(16).add(sine(2000.0, 0.05)));
  q.show(1, 3);
  CHECK(mostApart(before, after, s.w->print().plotRect()) > 40);
  for (const double hz : {500.0, 2000.0}) CHECK(std::abs(s.light(after, 8.0, hz) - q.light(q.picture(), 8.0, hz)) <= 4);
  // Summed: the real one, which is the same.
  s.press("summed");
  const Image summed = s.picture();
  for (const double hz : {500.0, 2000.0}) CHECK(std::abs(s.light(after, 8.0, hz) - s.light(summed, 8.0, hz)) <= 4);
}

TEST_CASE("visualizer sum: what the chain adds has a name, is there only After, and can be seen alone") {
  Summing s;
  s.add("One", kRed, Signal(16).add(sine(500.0, 0.2)));
  s.add("Other", kBlue, Signal(16).add(sine(800.0, 0.2)));
  s.chain({}, {0, 1}, [](const Signal& in) { return Signal(in).add(sine(3000.0, 0.05)); });
  s.show(1, 3);
  const Image before = s.picture();
  CHECK_FALSE(s.named("Added"));
  const int black = s.light(before, 8.0, 3000.0);
  s.press("after");
  const Image after = s.picture();
  CHECK(s.light(after, 8.0, 3000.0) > black + 60);
  CHECK(s.colour(after, 8.0, 3000.0).C < 0.02f);  // no track's colour
  CHECK(distance(s.colour(after, 8.0, 500.0), s.colour(before, 8.0, 500.0)) < 0.02f);
  // Its swatch is a frame, a track's is full: in the middle of the one is what is beside it.
  for (size_t i = 0; i < s.w->legend().items().size(); ++i) {
    const Legend::Item& it = s.w->legend().items()[i];
    CAPTURE(it.name);
    const IRect r = s.w->legend().itemRect(i);
    const auto y = static_cast<uint32_t>(r.y + r.h / 2), x = static_cast<uint32_t>(r.x + s.d.tree().scale() * 11.0f), beside = static_cast<uint32_t>(r.x + s.d.tree().scale() * 18.0f);
    const auto lumaAt = [&](uint32_t px) { return Summing::luma({after.pixel(px, y)[0], after.pixel(px, y)[1], after.pixel(px, y)[2]}); };
    const bool added = it.track == kAddedTrack;
    CHECK((std::abs(lumaAt(x) - lumaAt(beside)) <= 2) == added);
    CHECK(lumaAt(static_cast<uint32_t>(r.x + s.d.tree().scale() * 6.5f)) > lumaAt(beside) + 30);
  }
  s.pick("Added");
  const Image alone = s.picture();
  CHECK(s.light(alone, 8.0, 3000.0) == s.light(after, 8.0, 3000.0));
  CHECK(s.light(alone, 8.0, 500.0) <= black + 2);
  CHECK_FALSE(s.w->target().track.valid());  // nothing to draw on
  CHECK(s.w->drawn().empty());
  (void)s.d.press({key::kEscape});
  CHECK(mostApart(s.picture(), after, s.w->print().plotRect()) == 0);
  // In the sum it is what it is of it.
  s.press("summed");
  const Image summed = s.picture();
  CHECK(s.colour(summed, 8.0, 3000.0).C < 0.02f);
  CHECK(distance(s.colour(summed, 8.0, 500.0), s.colour(before, 8.0, 500.0)) < 0.03f);
  s.press("after");
  CHECK_FALSE(s.named("Added"));
  CHECK(s.light(s.picture(), 8.0, 3000.0) <= black + 2);
}

TEST_CASE("visualizer sum: of a chain that adds nothing the picture says so, alone and among the tracks") {
  Summing s;
  // Hits on a held chord, through a bell and a compressor (30 ms, 300 ms) that turns them down by some 8 dB.
  const auto hit = [](double t) { const double u = std::fmod(t, 0.5); return u < 0.2 ? std::exp(-u * 25.0) * (std::sin(vtest::kTau * 60.0 * u) + 0.3 * std::sin(vtest::kTau * 1700.0 * u * u)) : 0.0; };
  s.add("One", kRed, Signal(32).add([&](double t) { return 0.6 * hit(t); }));
  s.add("Other", kBlue, Signal(32).add(sine(330.0, 0.05)).add(sine(495.0, 0.04)).add(sine(2640.0, 0.01)));
  int wet = 0;
  const auto through = [&wet, &hit](const Signal& in) {
    Signal out = in;
    const double w = vtest::kTau * 2000.0 / vtest::kRate, A = std::pow(10.0, 6.0 / 40.0), al = std::sin(w) / 2.0, a0 = 1.0 + al / A;
    const double b0 = (1.0 + al * A) / a0, b1 = -2.0 * std::cos(w) / a0, b2 = (1.0 - al * A) / a0, a2 = (1.0 - al / A) / a0;
    double x1 = 0.0, x2 = 0.0, y1 = 0.0, y2 = 0.0, env = 0.0;
    for (size_t i = 0; i < out.size(); ++i) {
      const double x = out.l[i], y = b0 * x + b1 * x1 + b2 * x2 - b1 * y1 - a2 * y2;
      x2 = x1, x1 = x, y2 = y1, y1 = y;
      const double p = std::fabs(y);
      env += (p > env ? 0.0007 : 0.00007) * (p - env);
      out.l[i] = out.r[i] = static_cast<float>(env > 0.05 ? y * std::pow(env / 0.05, -0.7) : y);
    }
    if (wet > 0)  // one hit is thrown into a delay: five echoes, each 4 dB quieter
      for (size_t i = 0; i < out.size(); ++i) {
        const double t = static_cast<double>(i) / vtest::kRate - 8.0;
        for (int k = 1; k <= 5; ++k)
          if (const double u = t - 0.19 * k; u >= 0.0 && u < 0.2) {
            const auto v = static_cast<float>(0.15 * std::pow(0.63, k) * hit(u));
            out.l[i] += v, out.r[i] += v;
          }
      }
    return out;
  };
  s.chain({}, {0, 1}, through);
  s.show(0, 8);
  const Image before = s.picture();
  s.press("after");
  const Image after = s.picture();
  s.pick("Added");
  CHECK(s.w->print().lift().state() == PrintLift::State::Nothing);
  CHECK(s.w->print().lift().text() == "Nothing added");
  CHECK(s.w->print().liftDb() == 0);
  s.d.move(Vec2{1.0f, 1.0f});
  const Image alone = s.picture();
  // Black, but for the words in the middle and the lines of the time.
  const IRect r = s.w->print().plotRect();
  int bright = 0;
  for (int32_t y = r.y + 4; y < r.bottom() - 4; ++y)
    for (int32_t x = r.x + 4; x < r.right() - 4; ++x) {
      const uint8_t* p = alone.pixel(static_cast<uint32_t>(x), static_cast<uint32_t>(y));
      bright += Summing::luma({p[0], p[1], p[2]}) > 70;
    }
  CHECK(bright > 40);  // the words
  CHECK(bright < 600);
  // One throw, two beats of thirty-two: it is there.
  wet = 1;
  s.chain({}, {0, 1}, through);
  s.port.changed();
  s.pick("Added");
  s.d.advance(0.5);
  s.pick("Added");
  s.d.advance(0.5);
  CHECK(s.w->print().lift().state() == PrintLift::State::There);
  CHECK(s.w->print().liftDb() > 0);
  CHECK(mostApart(before, after, r) > 10);
}

TEST_CASE("visualizer sum: what the chain adds is turned up while it is alone and keeps its dB") {
  Summing s;
  s.add("One", kRed, Signal(16).add(sine(500.0, 0.2)));
  s.add("Other", kBlue, Signal(16).add(sine(800.0, 0.2)));
  s.chain({}, {0, 1}, [](const Signal& in) { return Signal(in).add(sine(3000.0, 0.0015)); });
  s.ctx.setStartMarker(2 * kBar);  // (now, from the front; its line is on beat 8)
  s.show(1, 3);
  const auto told = [&](Vec2 at) {  // the dB beside the pointer
    s.d.move(at);
    s.d.advance(0.1);
    for (const PointerLine& l : s.w->print().turn().on() ? s.w->print().turn().pointerLines() : s.w->print().pointerLines())
      if (l.text == "Added") return l.value;
    return std::string("none");
  };
  s.press("after");
  s.d.move(Vec2{1.0f, 1.0f});
  const Image after = s.picture();
  const std::string among = told(s.at(10.0, 3000.0));
  CHECK(among != "none");
  CHECK(s.w->print().liftDb() == 0);
  s.pick("One");  // (alone, but a track)
  CHECK(s.w->print().liftDb() == 0);
  s.pick("One");
  s.pick("Added");
  const int lift = s.w->print().liftDb();
  CHECK(lift >= 18);
  CHECK(lift <= static_cast<int>(PrintLift::kMostDb));
  s.d.move(Vec2{1.0f, 1.0f});
  const Image alone = s.picture();
  CHECK(s.light(alone, 10.0, 3000.0) > s.light(after, 10.0, 3000.0) + 40);
  CHECK(told(s.at(10.0, 3000.0)) == among);
  // From the front it stands higher, with the same number.
  s.press("front");
  s.d.advance(0.8);
  CHECK(s.w->print().liftDb() == lift);
  const auto row = static_cast<size_t>(rowOf(3000.0));
  const float high = s.w->turn().fallen()[row];
  const std::string front = told(s.w->turn().place(3000.0, 0.0));
  s.pick("Added");
  s.d.advance(0.2);
  CHECK(front != "none");
  CHECK(told(s.w->turn().place(3000.0, 0.0)) == front);
  CHECK(s.w->print().liftDb() == 0);
  CHECK(s.w->turn().fallen()[row] < 0.7f * high);
  s.press("flat");
  s.d.advance(0.8);
  s.d.move(Vec2{1.0f, 1.0f});
  CHECK(mostApart(s.picture(), after, s.w->print().plotRect()) == 0);
  // Its name explains it, also when the pointer comes from another name; the others say what they did.
  struct Told final : TreeObserver {
    int times = 0;
    void onInfoChanged(Widget*) override { ++times; }
  } seen;
  s.d.tree().addObserver(&seen);
  const auto over = [&](const char* n) {
    for (size_t i = 0; i < s.w->legend().items().size(); ++i)
      if (s.w->legend().items()[i].name == n) s.d.move(centre(s.w->legend().itemRect(i)));
    return s.w->legend().info();
  };
  CHECK(over("One").title == "Sources");
  const int before = seen.times;
  const InfoText info = over("Added");
  CHECK(seen.times == before + 1);
  CHECK(info.title == "Added");
  CHECK(info.body.find("held notes") != std::string::npos);
  s.d.tree().removeObserver(&seen);
}

TEST_CASE("visualizer sum: what is turned up goes to another loudness slowly while it plays") {
  Summing s;
  s.add("One", kRed, Signal(32).add(sine(500.0, 0.2)));
  s.add("Other", kBlue, Signal(32).add(sine(800.0, 0.2)));
  // Sixteen quiet beats, then loud ones: 1 – 4 stay in view for a while.
  s.chain({}, {0, 1}, [](const Signal& in) {
    return Signal(in).add([](double t) { return (t * vtest::kBpm / 60.0 < 16.0 ? 0.0015 : 0.02) * std::sin(vtest::kTau * 3000.0 * t); });
  });
  s.show(0, 4);
  s.press("after");
  s.pick("Added");
  const int quiet = s.w->print().liftDb();
  CHECK(quiet >= 18);
  s.ctx.play();
  s.d.setFrameRate(60.0);
  int last = quiet, most = 0;
  double at = 14.0;  // beats
  for (int i = 0; i < 60 * 9; ++i) {
    at += vtest::kBpm / 3600.0;
    s.transport.setPlayheadTick(static_cast<Ticks>(at * static_cast<double>(kPpq)));
    s.d.advance(1.0 / 60.0);
    const int now = s.w->print().liftDb();
    if (at < 16.0) CHECK(now == quiet);
    most = std::max(most, std::abs(now - last));
    CHECK(now <= last);
    last = now;
  }
  CHECK(most == 1);
  CHECK(last <= quiet - 10);
  s.ctx.togglePlay();
  s.d.advance(6.0);
  const uint64_t frames = s.d.framesDrawn();
  CHECK_FALSE(s.d.tree().needsFrame());
  s.d.advance(5.0);
  CHECK(s.d.framesDrawn() == frames);
}

TEST_CASE("visualizer sum: what is turned up does not breathe with the music") {
  PrintStore store;
  const auto db = [](double d) { return std::pow(10.0, d / 20.0); };
  // Bars: 1 – 4 at −60 dB with every other beat 2 dB lower, 5 – 8 12 dB louder, 9 – 12 loud, the rest nothing.
  vtest::print(store, 7, 1, Signal(64).add([&](double t) {
    const double beat = t * vtest::kBpm / 60.0, level = beat < 16.0 ? (std::fmod(beat, 2.0) < 1.0 ? -60.0 : -62.0) : beat < 32.0 ? -48.0 : beat < 48.0 ? -12.0 : -400.0;
    return db(level) * std::sin(vtest::kTau * 1000.0 * t);
  }));
  const auto look = [&](PrintLift& l, double a, double b, bool playing) { return l.look(store, a * static_cast<double>(kPpq), b * static_cast<double>(kPpq), playing); };
  PrintLift l;
  CHECK_FALSE(look(l, 0, 16, false));
  CHECK_FALSE(l.on());
  l.show(7u, 7u);
  CHECK(l.state() == PrintLift::State::Unknown);
  CHECK(l.db() == 0);
  CHECK(l.text().empty());
  CHECK(l.gain() == nullptr);
  // Playing, a moment of it is not enough to tell from.
  CHECK_FALSE(look(l, -7.8, 0.1, true));
  CHECK(l.db() == 0);
  // The first look counts at once, up to the most there is.
  CHECK(look(l, 8, 16, true));
  CHECK(l.db() == static_cast<int>(PrintLift::kMostDb));
  CHECK_FALSE(l.moving());
  CHECK(l.text() == "Added, shown +24 dB");
  REQUIRE(l.gain() != nullptr);
  CHECK(l.gain()->still()[100] == doctest::Approx(std::pow(10.0, 2.4)).epsilon(0.001));
  // Louder: it goes there slowly, and never back and forth.
  const int before = l.db();
  double seconds = 0.0;
  int last = before, turns = 0;
  for (double beat = 16.0; beat < 32.0; beat += 0.5) {  // a quarter of a second each
    CHECK_FALSE(look(l, beat - 8.0, beat, true));
    for (int k = 0; k < 25; ++k) {
      const bool other = l.move(0.01);
      CHECK(other == (l.db() != last));
      CHECK(std::abs(l.db() - last) <= 1);
      turns += l.db() > last;
      last = l.db();
      seconds += l.moving() ? 0.01 : 0.0;
    }
  }
  CHECK(turns == 0);
  CHECK(l.db() < before - 5);
  CHECK(l.db() > 0);
  CHECK(seconds >= static_cast<double>(before - l.db() - 1) / PrintLift::kPerSecond);
  // Loud enough by itself: not turned up any more, and never down.
  for (int k = 0; k < 40; ++k) (void)look(l, 40, 48, false), (void)l.move(0.1);
  CHECK(l.db() == 0);
  CHECK(l.gain() == nullptr);
  // Where nothing is it stays as it is; another one begins anew.
  CHECK_FALSE(look(l, 60, 64, false));
  CHECK_FALSE(l.moving());
  l.show(std::nullopt);
  CHECK_FALSE(l.on());
}

TEST_CASE("visualizer sum: whether anything was added is not said anew with every page while it plays") {
  PrintStore store;
  const auto beats = [](double t) { return t * vtest::kBpm / 60.0; };
  vtest::print(store, 8, 1, Signal(32).add(sine(300.0, 0.2)));  // all of it
  vtest::print(store, 7, 1, Signal(32).add([&](double t) { return beats(t) < 16.0 && std::fmod(beats(t), 6.0) < 2.0 ? 0.003 * std::sin(vtest::kTau * 1000.0 * t) : 0.0; }));
  const auto look = [&](PrintLift& l, double a, double b, bool playing) { return l.look(store, a * static_cast<double>(kPpq), b * static_cast<double>(kPpq), playing); };
  PrintLift l;
  l.show(7u, 8u);
  std::string said;  // four a second, a page is a beat: two beats with it, four without (a look sees the page before, too)
  for (double beat = 0.5; beat < 32.0; beat += 0.5) {
    const double page = std::floor(beat - 0.01);
    (void)look(l, page, page + 1.0, true);
    said += l.state() == PrintLift::State::There ? '+' : '-';
  }
  CHECK(said.substr(0, 28) == std::string(28, '+'));
  CHECK(said.substr(48) == std::string(said.size() - 48, '-'));
  CHECK(said.find("-+") == std::string::npos);
  // Standing still it is said at once, of what is in view.
  (void)look(l, 1, 2, false);
  CHECK(l.state() == PrintLift::State::There);
  (void)look(l, 22, 23, false);
  CHECK(l.state() == PrintLift::State::Nothing);
}

TEST_CASE("visualizer sum: the stereo image of a time that was played before and after an edit that was undone is of before it") {
  Summing s;
  s.stereo = true;
  const uint32_t bus = s.add("Bus", kBlue, Signal(16).add(sine(500.0, 0.2)));
  vtest::print(s.port.store, bus, 2, Signal(4).add(sine(500.0, 0.05)));  // the first bar was played with the edit
  const auto say = [&](uint32_t revision, const StillRights& still) {
    s.port.list.back().revision = revision;
    s.port.list.back().still = still.empty() ? nullptr : std::make_shared<const StillRights>(still);
    s.w->refresh();
    s.d.advance(1.0);
    return s.w->stereo().shown(bus, 500.0f).outdated;
  };
  s.show(0, 16);
  s.w->stereo().setRange(StereoPane::Columns{0, 16 * 48});  // (both of them)
  CHECK(say(3, {}));
  CHECK(say(3, {{1, 2, 0.0, 0.0}}));  // (the oldest of it is right again, that bar is not)
  CHECK_FALSE(say(3, {{1, 3, 0.0, 0.0}}));
  CHECK_FALSE(say(1, {}));
}

TEST_CASE("visualizer sum: the highlight counts what is after the chain, and what it added with it") {
  Summing s;
  s.add("One", kRed, Signal(16).add(sine(500.0, 0.2)));
  s.add("Other", kBlue, Signal(16).add(sine(600.0, 0.1)));
  // A quarter of the amplitude, and a tone as loud as what is left of the first.
  s.chain({}, {0, 1}, [](const Signal& in) {
    Signal out = in;
    for (float& v : out.l) v *= 0.25f;
    for (float& v : out.r) v *= 0.25f;
    return out.add(sine(3000.0, 0.05));
  });
  s.show(1, 3);
  s.d.drag(s.at(5.0, 300.0), s.at(11.0, 5000.0), 5, mod::kShift);
  s.d.advance(0.6);
  const HighlightReadout& card = s.w->readout();
  const auto shareOf = [&](const char* name) {
    for (const HighlightReadout::Row& r : card.rows())
      if (r.name == name) return static_cast<double>(r.share);
    return -1.0;
  };
  CHECK(shareOf("One") == doctest::Approx(0.8).epsilon(0.03));
  CHECK(shareOf("Added") == -1.0);
  s.press("after");
  s.d.advance(0.6);
  CHECK(shareOf("One") == doctest::Approx(4.0 / 9.0).epsilon(0.06));
  CHECK(shareOf("Other") == doctest::Approx(1.0 / 9.0).epsilon(0.08));
  CHECK(shareOf("Added") == doctest::Approx(4.0 / 9.0).epsilon(0.06));
  // Its row shows it alone, as its name does. It has no EQ, so no button for one.
  for (size_t i = 0; i < card.rows().size(); ++i)
    if (card.rows()[i].name == "Added") {
      CHECK(card.eqRect(i).empty());
      CHECK_FALSE(card.eqRect(i == 0 ? 1 : 0).empty());
      s.d.click(centre(card.rowRect(i)));
      break;
    }
  CHECK(s.w->drawn().empty());
  CHECK(s.w->print().sources().size() == 1);
  CHECK(s.w->tools().mode() == PlotMode::Find);
}

TEST_CASE("visualizer sum: an EQ edit is seen at once, before and after the chain, and never counted twice") {
  Summing s;
  s.add("One", kRed, Signal(16).add(sine(500.0, 0.2)));
  s.add("Other", kBlue, Signal(16).add(sine(2000.0, 0.2)));
  s.chain({}, {0, 1});
  s.show(1, 3);
  const auto reading = [&](double hz) {
    (void)s.d.move(s.at(8.0, hz));
    for (const PointerLine& l : s.w->print().pointerLines())
      if (l.text == "Sum") return l.value;
    return std::string("none");
  };
  const auto db = [](const std::string& v) { return v.size() > 3 ? -std::stod(v.substr(3)) : 0.0; };  // ("−14 dB")
  s.press("summed");
  (void)s.picture();
  const double was = db(reading(500.0)), other = db(reading(2000.0));
  REQUIRE(was < -5.0);
  doc::ops::PaintBandEdit e;
  e.hz = 500.0, e.gainDb = -12.0, e.q = 1.0;
  const doc::TrackId master = s.ctx.doc()->master->id;
  const auto r = doc::ops::paintBands(*s.ctx.doc(), s.ctx.store().ids(), master, std::span(&e, 1), "EQ Line");
  REQUIRE(r.ok());
  REQUIRE(s.ctx.store().dispatch(r->command).ok());
  for (const bool after : {false, true}) {
    CAPTURE(after);
    s.w->setSound(Sound::After, after);
    (void)s.picture();
    CHECK(db(reading(500.0)) == doctest::Approx(was - 12.0).epsilon(0.06));
    CHECK(std::fabs(db(reading(2000.0)) - other) <= 1.0);
  }
  const Image told = s.picture();
  // Played again behind it: printed as it is heard now, with the EQ it was heard through.
  VisualizerChain& c = s.port.chains.at(master.value);
  auto log = std::make_shared<PaintLog>(*c.paint);
  PaintState now{2, {}};
  for (const doc::PaintEq& q : doc::paintEqs(*s.ctx.doc(), master)) now.eqs.push_back(std::make_shared<const doc::PaintEq>(q));
  log->push_back(now);
  c.paint = log;
  VisualizerChain again = c;
  again.afterRevision = 2;
  Signal in = Signal(16).add(sine(500.0, 0.2)).add(sine(2000.0, 0.2)), out = Signal(16).add(sine(500.0, 0.2 * std::pow(10.0, -0.6))).add(sine(2000.0, 0.2));
  vtest::print(s.port.store, again, in, out);
  s.w->refresh();
  s.w->print().printsChanged();
  s.d.advance(0.1);
  const Image heard = s.picture();
  for (const double hz : {500.0, 2000.0}) CHECK(std::abs(s.light(told, 8.0, hz) - s.light(heard, 8.0, hz)) <= 8);
  // … and by itself, times what the chain does.
  s.press("summed");
  const Image each = s.picture();
  for (const double hz : {500.0, 2000.0}) CHECK(std::abs(s.light(each, 8.0, hz) - s.light(heard, 8.0, hz)) <= 8);
}

// VS.13: a stroke of the brush goes to the EQ that is named, is in the picture once, and its mark is where it is.
TEST_CASE("visualizer sum: painting before and after the chain, on tracks and on their sum") {
  struct Shown {
    bool summed, after;
    const char* alone;  // whose EQ it is then
  };
  for (const Shown& how : {Shown{false, false, nullptr}, Shown{true, false, nullptr}, Shown{false, true, nullptr}, Shown{true, true, nullptr}, Shown{false, true, "One"}, Shown{true, true, "One"}}) {
    CAPTURE(how.summed);
    CAPTURE(how.after);
    CAPTURE(how.alone != nullptr);
    Summing s;
    s.add("One", kRed, Signal(16).add(sine(500.0, 0.2)));
    s.add("Other", kBlue, Signal(16).add(sine(2000.0, 0.2)));
    s.chain({}, {0, 1}, [](const Signal& in) {
      Signal out = in;
      for (float& v : out.l) v *= 0.5f;
      for (float& v : out.r) v *= 0.5f;
      return out;
    });
    s.show(1, 3);
    s.w->setSound(Sound::Summed, how.summed), s.w->setSound(Sound::After, how.after);
    if (how.alone != nullptr) s.pick(how.alone);
    s.d.advance(0.1);
    const bool sum = how.summed && how.alone == nullptr;
    const auto reading = [&](double hz) {  // dB at bar 3
      (void)s.d.move(s.at(8.0, hz));
      for (const PointerLine& l : s.w->print().pointerLines())
        if (l.text == (sum ? "Sum" : hz < 1000.0 ? "One" : "Other") && l.value.size() > 3) return -std::stod(l.value.substr(3));  // ("−14 dB")
      return 0.0;
    };
    (void)s.picture();
    const double was = reading(500.0), other = how.alone == nullptr ? reading(2000.0) : 0.0;
    REQUIRE(was < -5.0);
    const int before = s.light(s.picture(), 8.0, 500.0);
    s.d.click(centre(s.w->tools().find("eq-brush")->rect()));
    s.d.tree().layoutNow();
    REQUIRE(s.w->tools().mode() == PlotMode::EqBrush);
    s.w->setMarks(MarkLook::Outline);  // (a cloud is as bright as what the cut leaves)
    PaintSettings brush = s.w->tools().settings();
    brush.strength = 12.0, brush.size = 24.0, brush.softness = 0.3, brush.boost = false, brush.dynamic = false;
    s.w->tools().setSettings(brush);
    const doc::TrackId whose = how.alone != nullptr ? s.port.byName(how.alone)->track : s.ctx.doc()->master->id;
    CHECK(s.w->target().track == whose);
    CHECK(s.w->tools().eq().text().track == (how.alone != nullptr ? how.alone : "Master"));
    s.d.down(s.at(6.0, 500.0));
    for (int i = 1; i <= 16; ++i) s.d.move(s.at(6.0 + 0.25 * i, 500.0));
    s.d.advance(0.1);
    EqMarks& marks = const_cast<PrintPicture&>(s.w->print().picture()).marking();
    const auto markAt = [&](double beat, double hz) { return marks.at(beat * static_cast<double>(kPpq), static_cast<uint32_t>(rowOf(hz))); };
    CHECK(marks.size() == 1);
    CHECK(markAt(8.0, 500.0) > 0.8f);
    const int held = s.light(s.picture(), 8.0, 500.0);
    s.d.up(s.at(10.0, 500.0));
    for (int i = 0; i < 100000 && s.w->brush().waiting() != 0; ++i) s.d.advance(0.016);
    REQUIRE(s.w->brush().waiting() == 0);
    s.d.advance(0.1);
    const auto eq = doc::paintEq(*s.ctx.doc(), whose);
    REQUIRE(eq.has_value());
    CHECK(doc::paintedStrokes(*eq).size() == 1);
    CHECK_FALSE(doc::paintEq(*s.ctx.doc(), how.alone != nullptr ? s.ctx.doc()->master->id : s.port.byName("One")->track).has_value());
    CHECK(marks.size() == 1);
    CHECK(markAt(8.0, 500.0) > 0.8f);
    CHECK(markAt(5.0, 500.0) < 0.1f);
    CHECK(markAt(8.0, 2000.0) < 0.1f);
    const int landed = s.light(s.picture(), 8.0, 500.0);
    CHECK(landed < before - 40);
    CHECK(held < before - 0.7 * (before - landed));  // (held it was in the picture as well, once: what was found for it is a little more)
    CHECK(held > landed - 0.35 * (before - landed));  // (twice would be about as much again; the mark is a little darker while it grows)
    CHECK(reading(500.0) == doctest::Approx(was - 12.0).epsilon(0.07));  // (once)
    if (how.alone == nullptr) CHECK(std::fabs(reading(2000.0) - other) <= 1.0);
    // The marks off: the sound is what it was with them.
    const double told = reading(500.0);
    s.press("marks");
    s.d.advance(0.1);
    CHECK(marks.size() == 0);
    CHECK(reading(500.0) == told);
    // One undo takes the stroke and its mark away.
    s.press("marks");
    REQUIRE(s.ctx.store().undo());
    s.d.advance(0.1);
    CHECK(marks.size() == 0);
    CHECK(std::fabs(reading(500.0) - was) <= 0.01);
  }
}

// ---- the window ----------------------------------------------------------------------------------------------------------------

TEST_CASE("visualizer sum: a stroke on the land goes to the EQ of the group or the master that is shown, and is in the picture once") {
  for (const bool group : {false, true})
    for (const int how : {1, 2, 3}) {  // Summed, After, both
      CAPTURE(group);
      CAPTURE(how);
      Summing s(1100, 600);
      const Signal tone = Signal(16).add(sine(500.0, 0.1));
      const doc::TrackId g = s.track("Group", kGreen, doc::TrackKind::Group);
      vtest::print(s.port.store, 0, 1, Signal(16).add(sine(500.0, 0.2)));
      s.port.list.back().paint = std::make_shared<const PaintLog>(PaintLog{PaintState{1, {}}});
      s.signals.push_back(Signal(16).add(sine(500.0, 0.2)));
      s.add("In One", kRed, tone, g), s.add("In Other", kBlue, tone, g);
      s.add("Out", kYellow, Signal(16).add(sine(3000.0, 0.1)));
      const auto half = [](const Signal& in) {
        Signal out = in;
        for (float& v : out.l) v *= 0.5f;
        for (float& v : out.r) v *= 0.5f;
        return out;
      };
      s.chain({}, {0, 3}, half), s.chain(g, {1, 2}, half);
      s.ctx.setStartMarker(4 * kBar);
      s.show(0, 4);
      REQUIRE(s.d.enableGpu().ok());
      s.w->setSound(Sound::Summed, (how & 1) != 0), s.w->setSound(Sound::After, (how & 2) != 0);
      if (group) s.w->legend().onPick(g, true);
      s.d.advance(0.1);
      const doc::TrackId whose = group ? g : s.ctx.doc()->master->id;
      const auto reading = [&] {  // of the loudest that is named, at bar 3
        (void)s.d.move(s.at(8.0, 500.0));
        for (const PointerLine& l : s.w->print().pointerLines())
          if (l.value.size() > 3) return -std::stod(l.value.substr(3));
        return 0.0;
      };
      (void)s.picture();
      const double was = reading();
      REQUIRE(was < -5.0);
      s.d.click(centre(s.w->tools().find("eq-brush")->rect()));
      s.d.tree().layoutNow();
      PaintSettings brush = s.w->tools().settings();
      brush.strength = 12.0, brush.size = 30.0, brush.softness = 0.2, brush.boost = false, brush.dynamic = false;
      s.w->tools().setSettings(brush);
      s.press("turned");
      s.d.advance(0.8);
      (void)s.picture();
      CHECK(s.w->target().track == whose);
      REQUIRE(s.w->tools().mode() == PlotMode::EqBrush);
      Vec2 p = s.w->turn().onLand(8.0 * static_cast<double>(kPpq), 500.0);
      p.y += 4.0f;  // (on the ridge, not past its crest)
      REQUIRE(s.w->turn().spotAt(p).has_value());
      CHECK(s.w->turn().spotAt(p)->tick == doctest::Approx(8.0 * static_cast<double>(kPpq)).epsilon(0.05));
      s.d.down(p);
      s.d.move({p.x + 1.0f, p.y});
      s.d.up({p.x + 1.0f, p.y});
      for (int i = 0; i < 100000 && s.w->brush().waiting() != 0; ++i) s.d.advance(0.016);
      REQUIRE(s.w->brush().waiting() == 0);
      s.d.advance(0.1);
      const auto eq = doc::paintEq(*s.ctx.doc(), whose);
      REQUIRE(eq.has_value());
      CHECK(doc::paintedStrokes(*eq).size() == 1);
      for (const doc::TrackId other : {group ? s.ctx.doc()->master->id : g, s.port.byName("In One")->track, s.port.byName("Out")->track}) CHECK_FALSE(doc::paintEq(*s.ctx.doc(), other).has_value());
      const EqMarks& marks = const_cast<PrintPicture&>(s.w->print().picture()).marking();
      CHECK(marks.size() == 1);
      s.press("flat");
      s.d.advance(0.8);
      (void)s.picture();
      const double now = reading();
      MESSAGE(std::string(group ? "group" : "master") << ", " << how << ": " << was << " dB, " << now << " dB");
      CHECK(now == doctest::Approx(was - 12.0).epsilon(0.07));
    }
}

TEST_CASE("visualizer sum: whose it is: the master's, a group's, nobody's; solo") {
  Summing s;
  const Signal tone = Signal(16).add(sine(500.0, 0.1));
  const doc::TrackId g = s.track("Group", kGreen, doc::TrackKind::Group);
  vtest::print(s.port.store, 0, 1, Signal(16).add(sine(500.0, 0.2)));
  s.signals.push_back(Signal(16).add(sine(500.0, 0.2)));
  s.add("In One", kRed, tone, g), s.add("In Other", kBlue, tone, g);
  s.add("Out", kYellow, Signal(16).add(sine(3000.0, 0.1)));
  s.chain({}, {0, 3}), s.chain(g, {1, 2});
  s.show(1, 3);
  const uint32_t whole = s.ctx.doc()->master->id.value;
  const auto drawn = [&] { return s.w->print().picture().chain().sum; };
  s.press("summed");
  CHECK(drawn() == s.port.chains.at(whole).before);
  CHECK_FALSE(s.port.chainsAsked.contains(g.value));
  CHECK(s.port.shown.value == whole);
  // The group opened: its own.
  s.w->legend().onPick(g, true);
  CHECK(s.port.shown == g);
  CHECK(drawn() == s.port.chains.at(g.value).before);
  CHECK_FALSE(s.port.chainsAsked.at(g.value));
  // One alone: it is its own sum. The switch says so and stays where it was.
  s.pick("In One");
  CHECK(drawn() == PrintPicture::Chain::kNone);
  CHECK_FALSE(s.w->soundToggle(Sound::Summed).enabled());
  CHECK(s.w->soundToggle(Sound::Summed).on());
  CHECK(s.w->soundToggle(Sound::Summed).info().body.find("own sum") != std::string::npos);
  (void)s.d.press({key::kEscape}), (void)s.d.press({key::kEscape});
  CHECK(drawn() == s.port.chains.at(whole).before);
  // Two of three soloed: nobody hears just their sum on its own.
  const auto solo = [&](doc::TrackId t, bool on) {
    REQUIRE(s.ctx.store().dispatch(doc::SetTrackSolo{t, on}).ok());
    s.d.advance(0.05);
  };
  const doc::TrackId one = s.port.byName("In One")->track, out = s.port.byName("Out")->track;
  solo(one, true), solo(out, true);
  CHECK(drawn() == PrintPicture::Chain::kNone);
  CHECK_FALSE(s.w->soundToggle(Sound::Summed).enabled());
  CHECK(s.w->soundToggle(Sound::Summed).info().body.find("no whole group") != std::string::npos);
  CHECK_FALSE(s.w->soundToggle(Sound::After).enabled());
  solo(one, false), solo(out, false);
  CHECK(drawn() == s.port.chains.at(whole).before);
  // The group soloed: what is in it, and its sum.
  solo(g, true);
  CHECK(drawn() == s.port.chains.at(g.value).before);
}

TEST_CASE("visualizer sum: a stroke on a group with a Track Delay: on what goes in, and in the sum behind its chain where that is heard (VS.15)") {
  Summing s;
  const Signal tone = Signal(16).add(sine(500.0, 0.1));
  const doc::TrackId g = s.track("Group", kGreen, doc::TrackKind::Group);
  vtest::print(s.port.store, 0, 1, tone);
  s.signals.push_back(tone);
  s.port.list.back().late = 0.5;  // seconds: a beat
  s.add("In One", kRed, tone, g), s.add("In Other", kBlue, tone, g);
  s.chain(g, {1, 2});
  s.show(0, 4);
  s.w->legend().onPick(g, true);
  s.w->tools().setMode(PlotMode::EqBrush);
  s.w->brush().turnMs = std::numeric_limits<double>::infinity();
  PaintSettings brush = s.w->tools().settings();
  brush.strength = 24.0, brush.size = 24.0;
  s.w->tools().setSettings(brush);
  double beat = 2.0;
  for (const auto& [summed, after] : {std::pair{false, false}, std::pair{true, false}, std::pair{true, true}, std::pair{false, true}}) {
    CAPTURE(summed);
    CAPTURE(after);
    s.w->setSound(Sound::Summed, summed), s.w->setSound(Sound::After, after);
    s.d.advance(0.05);
    REQUIRE(s.w->brush().target().track == g);
    const Image before = s.picture();
    s.d.click(s.at(beat, 500.0));
    s.d.advance(0.05);
    // On the lane: the last one that was painted.
    const doc::PaintEq eq = doc::paintEq(*s.ctx.doc(), g).value();
    const std::vector<doc::PaintedStroke> strokes = doc::paintedStrokes(eq);
    REQUIRE(!strokes.empty());
    const doc::PaintedStroke& k = strokes.back();
    CHECK(0.5 * static_cast<double>(k.from + k.to) / static_cast<double>(kPpq) == doctest::Approx(summed && after ? beat - 1.0 : beat).epsilon(0.01));
    const Image now = s.picture();
    CHECK(s.light(now, beat, 500.0) < s.light(before, beat, 500.0) - 40);
    for (const double beside : {beat - 1.0, beat + 1.0}) CHECK(std::abs(s.light(now, beside, 500.0) - s.light(before, beside, 500.0)) <= 2);
    beat += 3.5;
  }
}

TEST_CASE("visualizer sum: a stroke that is painted on the land over a group with a Track Delay, its mark and the pointer's box are at the hit in the sum (VS.13, VS.15)") {
  for (const int late : {48, -48}) {  // columns: a beat
    CAPTURE(late);
    Summing s(1000, 549);  // (the names have 29 px under the picture; how light it is goes by its height)
    const Signal hit = Signal(48.0).add([](double t) { return t >= 10.0 && t < 10.5 ? 0.05 * std::sin(vtest::kTau * 500.0 * t) : 0.0; });  // beat 20
    const doc::TrackId g = s.track("Group", kGreen, doc::TrackKind::Group);
    s.signals.push_back(hit);
    s.port.list.back().late = late / 96.0;  // seconds
    const Signal other = Signal(48.0).add(sine(4000.0, 0.02));
    s.add("In", kRed, hit, g), s.add("Other", kBlue, other, g);
    const VisualizerChain c = s.chain(g, {1, 2});
    Signal sum = hit;
    s.heardLater(c, sum.mix(other), late);
    s.show(2, 8);
    s.ctx.setStartMarker(8 * kBar);
    s.w->legend().onPick(g, true);
    s.w->setSound(Sound::Summed, true), s.w->setSound(Sound::After, true);
    s.w->tools().setMode(PlotMode::EqBrush);
    s.w->brush().turnMs = std::numeric_limits<double>::infinity();
    PaintSettings brush = s.w->tools().settings();
    brush.strength = 24.0, brush.size = 12.0;
    s.w->tools().setSettings(brush);
    s.press("turned");
    s.d.advance(1.0);
    (void)s.picture();
    REQUIRE(s.w->print().picture().chain().sum == c.after);
    REQUIRE(s.w->brush().target().track == g);

    const double hitAt = 20.5 + late / 48.0;  // beats
    const Vec2 top = s.w->turn().onLand(hitAt * static_cast<double>(kPpq), 500.0), at{top.x, top.y + 4.0f};  // (under its crest)
    const auto spot = s.w->turn().spotAt(at);
    REQUIRE(spot.has_value());
    const double heard = spot->tick / static_cast<double>(kPpq), lane = heard - late / 48.0;
    REQUIRE(std::fabs(heard - hitAt) < 0.2);  // (within the hit)
    s.d.move(at);
    s.d.advance(0.2);
    std::vector<std::string> told;
    for (const PointerLine& l : s.w->turn().pointerLines()) told.push_back(l.text);
    REQUIRE(told.size() == 3);  // the sum, whose it is, where
    CHECK(told[0] == "Sum");
    CHECK(told[1] == "In");
    EqMarks& m = const_cast<PrintPicture&>(s.w->print().picture()).marking();
    const auto marked = [&](double beat) { return m.at(beat * static_cast<double>(kPpq), static_cast<uint32_t>(rowOf(500.0))); };
    s.d.down(at);
    s.d.advance(0.1);
    CHECK(marked(heard) > 0.9f);  // (while it grows)
    CHECK(marked(lane) < 0.02f);
    s.d.up(at);
    s.d.advance(0.1);
    const std::vector<doc::PaintedStroke> strokes = doc::paintedStrokes(doc::paintEq(*s.ctx.doc(), g).value());
    REQUIRE(strokes.size() == 1);
    CHECK(0.5 * static_cast<double>(strokes[0].from + strokes[0].to) / static_cast<double>(kPpq) == doctest::Approx(lane).epsilon(0.003));
    for (const char* view : {"turned", "flat"}) {
      CAPTURE(std::string(view));
      s.press(view);
      s.d.advance(1.0);
      CHECK(marked(heard) > 0.9f);
      for (const double beside : {heard - 1.0, heard + 1.0}) CHECK(marked(beside) < 0.02f);
    }
    // And what it does is seen there: the hit is darker by it, in the picture without the marks.
    s.press("marks");
    s.d.leave();
    s.d.advance(0.3);
    const Image with = s.picture();
    REQUIRE(s.ctx.store().undo());
    s.d.advance(0.3);
    const Image without = s.picture();
    CHECK(s.light(without, heard, 500.0) > 60);
    CHECK(4 * s.light(without, heard, 500.0) > 5 * s.light(with, heard, 500.0));  // (by a fifth at least, however light its colour is)
    CHECK(std::abs(s.light(with, lane, 500.0) - s.light(without, lane, 500.0)) <= 1);
  }
}

TEST_CASE("visualizer sum: behind a Track Delay the colours, the marks and the numbers are of the sound that is heard there (VS.15)") {
  constexpr int kColumnsABar = 192;
  constexpr double kSong = 64.0;  // beats
  for (const int late : {kColumnsABar, -kColumnsABar, 7, -7}) {
    CAPTURE(late);
    Summing s;
    // A hit a beat, of the one or of the other without any order, and a third track takes some of them away.
    const auto one = [](int beat) { return (0x9D2B4E71u >> (beat & 31) & 1u) != 0; };
    const auto gone = [](int beat) { return beat % 5 == 3; };
    const auto hits = [](auto when, double amp) {
      return [=](double t) { return when(static_cast<int>(t / 0.5)) && std::fmod(t, 0.5) < 0.25 ? amp * std::sin(vtest::kTau * 500.0 * t) : 0.0; };
    };
    const Signal parts[3] = {Signal(kSong).add(hits(one, 0.03)), Signal(kSong).add(hits([&](int b) { return !one(b); }, 0.03)), Signal(kSong).add(hits(gone, -0.03))};
    const doc::TrackId g = s.track("Group", kGreen, doc::TrackKind::Group);
    s.signals.push_back(parts[0]);
    s.port.list.back().late = late / 96.0;  // seconds
    s.add("One", kRed, parts[0], g), s.add("Other", kBlue, parts[1], g), s.add("Against", kYellow, parts[2], g);
    const VisualizerChain c = s.chain(g, {1, 2, 3});  // it does nothing
    Signal sum = parts[0];
    sum.mix(parts[1]).mix(parts[2]);
    s.heardLater(c, sum, late);
    s.show(2.5, 5.5);
    s.w->legend().onPick(g, true);
    s.press("summed");
    s.w->setSound(Sound::Marks, true);
    const double bars = std::abs(late) == kColumnsABar ? late / kColumnsABar : 0.0, beats = late / 48.0;
    // Each hit in the colour of the track it is of, from its first to its last column.
    s.w->setSound(Sound::After, true);
    REQUIRE(s.w->print().picture().chain().sum == c.after);
    const Image img = s.picture();
    for (int beat = 11; beat < 21; ++beat) {
      CAPTURE(beat);
      const int from = beat - static_cast<int>(bars) * 4;
      if (gone(from)) continue;
      for (const double in : {0.08, 0.25, 0.42}) {
        CAPTURE(in);
        const double x = from + beats + in;
        CHECK(s.light(img, x, 500.0) > 60);
        CHECK(hueApart(s.colour(img, x, 500.0).h, oklchOf(one(from) ? kRed : kBlue).h) < 15.0);
      }
    }
    // With a delay of a bar, every pixel and number is that of the sum before the chain a bar away: from above, from the front, and
    // far out, where a place in the picture is several columns.
    if (bars == 0.0) continue;
    const auto both = [&](double a, double b, const std::string& what, int most) {
      CAPTURE(what);
      std::array<Image, 2> out;
      std::array<std::vector<PointerLine>, 2> lines;
      std::array<std::vector<HighlightReadout::Row>, 2> rows;
      for (const int after : {1, 0}) {
        s.w->setSound(Sound::After, after != 0);
        const double on = after != 0 ? 0.0 : -bars;  // bars
        s.bars(*s.w, a + on, b + on);
        s.ctx.setStartMarker(static_cast<Ticks>((3.5 + on) * static_cast<double>(kBar)));  // the front edge: while nothing plays
        s.d.advance(1.0);
        out[after] = s.picture();
        if (s.w->print().turn().mode() != TurnMode::Flat) continue;
        const Vec2 at = s.at(16.25 + 4.0 * on, 500.0);
        s.d.move(at);
        s.d.advance(0.2);
        lines[after].assign(s.w->print().pointerLines().begin(), s.w->print().pointerLines().end());
        s.d.drag(s.at(14.0 + 4.0 * on, 300.0), s.at(18.4 + 4.0 * on, 900.0), 5, mod::kShift);
        s.d.advance(0.6);
        rows[after].assign(s.w->readout().rows().begin(), s.w->readout().rows().end());
        s.d.press("Escape");
        s.d.move({2.0f, 2.0f});
        s.d.advance(0.2);
      }
      CHECK(mostApart(out[0], out[1], s.w->print().plotRect()) <= most);
      if (s.w->print().turn().mode() != TurnMode::Flat) return;
      REQUIRE(lines[0].size() >= 3);  // the sum, whose it is, where
      REQUIRE(lines[1].size() == lines[0].size());
      for (size_t i = 0; i + 1 < lines[0].size(); ++i) CHECK((lines[0][i].text == lines[1][i].text && lines[0][i].value == lines[1][i].value));
      for (const HighlightReadout::Row& x : rows[0]) {
        CAPTURE(x.name);
        const auto y = std::find_if(rows[1].begin(), rows[1].end(), [&](const HighlightReadout::Row& r) { return r.name == x.name; });
        REQUIRE(y != rows[1].end());
        CHECK(y->share == doctest::Approx(x.share).epsilon(0.01));
      }
      CHECK(rows[0].size() >= 2);
    };
    both(2.5, 5.5, "near", 2);
    both(2.5, 14.5, "far", 2);
    CHECK(s.w->print().picture().level() > 0);
    s.w->print().turn().setMode(TurnMode::Front, false);
    both(2.5, 5.5, "front", 2);
    s.w->print().turn().setMode(TurnMode::Flat, false);
    // What a member prints while one looks at the sum colours the place where it is heard, and no other.
    s.w->setSound(Sound::After, true);
    s.bars(*s.w, 2.5, 5.5);
    const Image was = s.picture();
    int beat = 13 - static_cast<int>(bars) * 4;
    while (!one(beat) || gone(beat)) ++beat;
    const dsp::SourceColumn nothing;
    s.port.store.write(1, beat * static_cast<double>(kPpq), (beat + 1) * static_cast<double>(kPpq), 1, nothing);
    s.port.store.flush(1);
    s.w->print().printsChanged();
    s.d.advance(0.1);
    const Image now = s.picture();
    CHECK(s.colour(was, beat + beats + 0.25, 500.0).C > 0.05f);
    CHECK(s.colour(now, beat + beats + 0.25, 500.0).C < 0.03f);  // nobody's
    for (int x = 11; x < 21; ++x)
      if (x != beat + static_cast<int>(beats)) CHECK(std::abs(s.light(now, x + 0.25, 500.0) - s.light(was, x + 0.25, 500.0)) <= 1);
  }
}

TEST_CASE("visualizer sum: a track that does not go into the chain is not in its sum") {
  Summing s;
  s.add("One", kRed, Signal(16).add(sine(500.0, 0.2)));
  s.add("Two", kBlue, Signal(16).add(sine(900.0, 0.2)));
  s.add("Elsewhere", kYellow, Signal(16).add(sine(3000.0, 0.2)));
  s.chain({}, {0, 1});
  s.show(1, 3);
  s.press("summed");
  CHECK(s.w->print().sources().size() == 2);
  CHECK_FALSE(s.w->legend().items()[2].sounds);
  s.press("summed");
  CHECK(s.w->print().sources().size() == 3);
  CHECK(s.w->legend().items()[2].sounds);
}

TEST_CASE("visualizer sum: the switches are remembered, there in every window and in nobody's way") {
  Summing s;
  s.add("One", kRed, Signal(16).add(sine(500.0, 0.2)));
  s.add("Two", kBlue, Signal(16).add(sine(900.0, 0.2)));
  s.chain({}, {0, 1});
  s.show(1, 3);
  s.press("summed"), s.press("after"), s.press("cancelled");
  CHECK(s.ctx.viewPrefs().visualizerSummed);
  CHECK(s.ctx.viewPrefs().visualizerAfter);
  CHECK(s.ctx.viewPrefs().visualizerCancelled);
  for (const float wide : {VisualizerWindow::kMinW, 500.0f, 530.0f, 560.0f, VisualizerWindow::kViewBelow - 1.0f, VisualizerWindow::kViewBelow, 640.0f, 700.0f, 1000.0f}) {
    CAPTURE(wide);
    s.w->setGeometry({0, 0, wide, VisualizerWindow::kMinH});
    s.d.tree().layoutNow();
    std::vector<IRect> places = vtest::placesOf(s.w->tools());
    places.insert(places.end(), {s.w->legend().rect(), s.w->print().rect()});
    CHECK(s.w->print().rect().h >= 105);
    CHECK(s.w->legend().rect().w >= 170);  // (names are to be read there)
    CHECK(s.w->print().rect().bottom() <= s.w->rect().bottom());
    const bool tight = wide < VisualizerWindow::kViewBelow;
    for (const char* name : tight ? std::vector{"view", "flat", "turned", "front", "show-stereo", "show-spectrogram"}
                                  : std::vector{"cancelled", "summed", "after", "marks", "eq-plane", "flat", "turned", "front", "show-stereo", "show-spectrogram"}) {
      CAPTURE(std::string(name));
      const IRect r = s.w->find(name)->rect();
      CHECK(r.w >= 20);
      CHECK(r.x >= s.w->rect().x);
      CHECK(r.right() <= s.w->rect().right());
      for (const IRect& o : places) CHECK(intersect(r, o).empty());
      places.push_back(r);
    }
  }
  toggleVisualizer(*s.from, s.ctx);
  s.d.advance(0.1);
  VisualizerWindow& again = s.open();
  s.w = &again;
  for (const Sound k : {Sound::Summed, Sound::After, Sound::Marks}) CHECK(again.soundToggle(k).on());
  CHECK(again.print().picture().summed());
  CHECK(s.named("Added"));
}

TEST_CASE("visualizer sum: in Front one line in the blend of the colours, as high as the sum; in 3D the sum's terrain") {
  Summing s(900, 600);
  s.add("One", kRed, Signal(16).add(sine(500.0, 0.2)).add(sine(1500.0, 0.1)));
  s.add("Other", kBlue, Signal(16).add(sine(500.0, -0.2)).add(sine(4000.0, 0.1)));
  s.chain({}, {0, 1});
  s.ctx.setStartMarker(2 * kBar);
  s.show(0, 4);
  REQUIRE(s.d.enableGpu().ok());
  s.w->setSound(Sound::Summed, true);
  for (const char* view : {"front", "turned"}) {
    CAPTURE(std::string(view));
    s.press(view);
    s.d.advance(0.8);
    const Image img = s.picture();
    if (std::string(view) == "front")  // The line as it is drawn: the lightest there, the EQ's own line at 0 dB aside.
      for (const auto& [hz, rgb] : {std::pair{1500.0, kRed}, std::pair{4000.0, kBlue}}) {
        CAPTURE(hz);
        const Vec2 zero = s.w->turn().place(hz, 0.0);
        std::array<int, 3> best{};
        for (int32_t y = s.w->print().plotRect().y + 4; y < s.w->print().plotRect().bottom() - 4; ++y) {
          if (std::fabs(static_cast<float>(y) - zero.y) < 5.0f) continue;
          const uint8_t* q = img.pixel(static_cast<uint32_t>(std::lround(zero.x)), static_cast<uint32_t>(y));
          if (const std::array<int, 3> c{q[0], q[1], q[2]}; Summing::luma(c) > Summing::luma(best)) best = c;
        }
        const Oklch drawn = oklchOf(static_cast<uint32_t>(best[0] << 16 | best[1] << 8 | best[2])), own = oklchOf(rgb);
        CHECK(drawn.L > 0.5f);
        CHECK(drawn.C > 0.6f * own.C);
        CHECK(hueApart(drawn.h, own.h) < 12.0);
      }
    std::vector<uint16_t> sum(kRows), each(2 * size_t{kRows});
    auto& picture = const_cast<PrintPicture&>(s.w->print().picture());
    REQUIRE(picture.front(s.port.store, 8.0 * static_cast<double>(kPpq), 0.0, sum.data(), each.data()) > 0.0);
    const auto row = [](double hz) { return static_cast<size_t>(rowOf(hz)); };
    CHECK(sum[row(500.0)] < 200);  // gone
    CHECK(sum[row(1500.0)] > 20000);
    CHECK(each[row(1500.0)] > 65000);
    CHECK(each[kRows + row(4000.0)] > 65000);
    CHECK(picture.heights(static_cast<int64_t>(8.0 * static_cast<double>(kPpq) / picture.columnTicks())) != nullptr);
  }
}

TEST_CASE("visualizer sum: in Front what no track explains is grey and called so") {
  Summing s(900, 600);
  s.add("One", kRed, Signal(16).add(sine(500.0, 0.2))), s.add("Other", kBlue, Signal(16).add(sine(4000.0, 0.2)));
  s.chain({}, {0, 1});
  s.port.list[0].revision = 2;  // (changed since, not played: its share is not known)
  vtest::print(s.port.store, 0, 2, Signal(16));
  s.ctx.setStartMarker(2 * kBar);
  s.show(0, 4);
  REQUIRE(s.d.enableGpu().ok());
  s.w->setSound(Sound::Summed, true);
  s.press("front");
  s.d.advance(0.8);
  (void)s.picture();
  const auto says = [&](double hz) {
    (void)s.d.move(s.w->turn().place(hz, 3.0));
    s.d.advance(0.05);
    std::string out;
    for (const PointerLine& l : s.w->turn().pointerLines()) out += (out.empty() ? "" : ", ") + l.text;
    return out.substr(0, out.rfind(", "));
  };
  CHECK(says(500.0) == "Sum, Other sound");
  CHECK(says(4000.0) == "Sum, Other");
  const auto drawn = [&](double hz) {
    const Image img = s.picture();
    const Vec2 zero = s.w->turn().place(hz, 0.0);
    std::array<int, 3> best{};
    for (int32_t y = s.w->print().plotRect().y + 4; y < s.w->print().plotRect().bottom() - 4; ++y) {
      if (std::fabs(static_cast<float>(y) - zero.y) < 5.0f) continue;
      const uint8_t* q = img.pixel(static_cast<uint32_t>(std::lround(zero.x)), static_cast<uint32_t>(y));
      if (const std::array<int, 3> c{q[0], q[1], q[2]}; Summing::luma(c) > Summing::luma(best)) best = c;
    }
    return oklchOf(static_cast<uint32_t>(best[0] << 16 | best[1] << 8 | best[2]));
  };
  (void)s.d.move({2.0f, 2.0f});
  s.d.advance(0.5);
  CHECK(drawn(500.0).C < 0.03f);
  CHECK(drawn(500.0).L > 0.5f);
  CHECK(drawn(4000.0).C > 0.6f * oklchOf(kBlue).C);
}

TEST_CASE("visualizer sum: Separate and Before are the picture they always were") {
  Summing s;
  s.song();
  std::vector<uint32_t> top;
  for (const VisualizerSource& v : s.port.list)
    if (!v.parent.valid()) top.push_back(v.source);
  s.show(4, 16);
  const Image never = s.picture();
  VisualizerChain c;
  c.track = s.ctx.doc()->master->id, c.members = top;
  c.before = 100, c.gain = 101, c.added = 102, c.after = 103;
  const Signal x = Signal(48).add(sine(500.0, 0.2));
  vtest::print(s.port.store, c, x, x);
  s.port.chains[c.track.value] = c;
  s.w->refresh();
  CHECK(mostApart(s.picture(), never, s.w->print().plotRect()) == 0);
  // (With both off the sum of what is shown is asked for, so that it is recorded; what leaves the chain only with After.)
  const doc::TrackId master = s.ctx.doc()->master->id;
  CHECK(s.port.shown == master);
  CHECK_FALSE(s.port.shownAfter);
  CHECK(s.port.chainsAsked == std::map<uint32_t, bool>{{master.value, false}});
  s.press("summed");
  CHECK_FALSE(s.port.shownAfter);
  CHECK_FALSE(s.port.chainsAsked[master.value]);
  s.press("after");
  CHECK(s.port.shownAfter);
  CHECK(s.port.chainsAsked[master.value]);
  CHECK(mostApart(s.picture(), never, s.w->print().plotRect()) > 60);
  s.press("after");
  CHECK_FALSE(s.port.shownAfter);
  s.press("summed");
  CHECK(s.port.shown == master);
  (void)s.d.move(Vec2{1.0f, 1.0f});
  CHECK(mostApart(s.picture(), never, s.w->print().plotRect()) == 0);
}

TEST_CASE("visualizer sum: a sum that was never played says what to do, until its first sound is there") {
  Summing s;
  s.add("One", kRed, Signal(16).add(sine(500.0, 0.2)));
  s.add("Two", kBlue, Signal(16).add(sine(900.0, 0.2)));
  VisualizerChain c;
  c.track = s.ctx.doc()->master->id, c.members = {s.port.list[0].source, s.port.list[1].source};
  c.before = 100, c.gain = 101, c.added = 102, c.after = 103;
  s.port.chains[c.track.value] = c;
  s.show(1, 3);
  const auto says = [&] { return std::string(s.w->print().hint().first != nullptr ? s.w->print().hint().first : ""); };
  CHECK(says() == "");
  const Image tracks = s.picture();
  s.press("after");
  CHECK(says() == "");
  CHECK(mostApart(s.picture(), tracks, s.w->print().plotRect()) > 30);  // (the tracks are there, faded: what they are behind the effects is not known)
  s.press("after"), s.press("summed");
  CHECK(says().find("added up") != std::string::npos);
  const Image empty = s.picture();
  // It is played: the text is gone, whole, though only the first columns are new.
  const Signal x = Signal(16).add(sine(500.0, 0.2)).add(sine(900.0, 0.2));
  vtest::print(s.port.store, c, x, x);
  s.w->print().printsChanged();
  s.d.advance(0.1);
  CHECK(says() == "");
  const Image played = s.picture();
  s.press("summed"), s.press("summed");  // (all of it painted anew)
  (void)s.d.move(Vec2{1.0f, 1.0f});
  CHECK(mostApart(played, empty, s.w->print().plotRect()) > 60);
  CHECK(mostApart(s.picture(), played, s.w->print().plotRect()) == 0);
}

// ---- pictures and costs ------------------------------------------------------------------------------------------------------

TEST_CASE("visualizer sum pictures" * doctest::test_suite("slow")) {
  const auto save = [](Summing& s, const std::string& name) {
    for (const bool summed : {false, true})
      for (const bool after : {false, true}) {
        s.w->setSound(Sound::Summed, summed), s.w->setSound(Sound::After, after);
        s.save("sum_" + name + (summed ? "_summed" : "_separate") + (after ? "_after" : ""));
        if (!summed) continue;
        s.w->setSound(Sound::Marks, true);
        s.save("sum_" + name + "_cancelled" + (after ? "_after" : ""));
        s.w->setSound(Sound::Marks, false);
      }
  };
  {  // Eight instruments; the chain turns the highs up and adds echoes.
    Summing s(1400, 760);
    std::vector<uint32_t> all;
    constexpr uint32_t kColours[] = {kRed, kGreen, kBlue, kCyan, kYellow, kPink, 0x19B394, 0xE0B87A};
    const char* const kNames[] = {"Drums", "Bass", "Pad", "Keys", "Lead", "Vocals", "Texture", "Reverb"};
    for (size_t i = 0; i < std::size(kNames); ++i) {
      const vtest::Sound& x = vtest::instrument(kNames[i]);
      Signal sound(32);
      for (size_t f = 0; f < sound.size(); ++f) sound.l[f] = x.l[f % x.l.size()], sound.r[f] = x.r[f % x.r.size()];
      all.push_back(s.add(kNames[i], kColours[i], sound));
    }
    s.chain({}, all, [](const Signal& in) {
      Signal out = in;
      for (std::vector<float>* c : {&out.l, &out.r}) {
        const std::vector<float> dry = *c;
        for (size_t f = 1; f < c->size(); ++f) (*c)[f] = 0.7f * dry[f] - 0.3f * dry[f - 1] + (f >= 18000 ? 0.12f * (*c)[f - 18000] : 0.0f);
      }
      return out;
    });
    s.show(0, 8);  // bars
    for (const auto& [mode, name] : {std::pair{TurnMode::Flat, "song_flat"}, std::pair{TurnMode::Turned, "song_3d"}, std::pair{TurnMode::Front, "song_front"}}) {
      s.w->turn().setMode(mode, false);
      save(s, name);
    }
  }
  {  // One track turns over halfway.
    Summing s;
    const auto chord = [](double t) { return std::fmod(t, 1.0) < 0.9 ? 0.1 * (std::sin(vtest::kTau * 220.0 * t) + std::sin(vtest::kTau * 660.0 * t) + std::sin(vtest::kTau * 1540.0 * t)) : 0.0; };
    const uint32_t one = s.add("One", kRed, Signal(16).add(chord)), other = s.add("Other", kBlue, Signal(16).add([&](double t) { return t < 4.0 ? chord(t) : -chord(t); }));
    s.chain({}, {one, other});
    s.show(0, 4);
    save(s, "antiphase");
    s.w->setSound(Sound::After, false);
    s.press("cancelled");
    (void)s.d.move(s.at(9.6, 690.0));  // (it says how much is missing, and of whose)
    s.save("sum_antiphase_pointed");
    s.d.leave();
  }
  {  // Summed for the first time, over what was played without it.
    Summing s;
    const uint32_t one = s.add("One", kRed, Signal(16).add(sine(500.0, 0.2)));
    VisualizerChain& c = s.port.chains[s.ctx.doc()->master->id.value];
    c.track = s.ctx.doc()->master->id, c.members = {one}, c.before = 100, c.gain = 101, c.added = 102, c.after = 103;
    (void)s.add("Two", kBlue, Signal(16).add(sine(900.0, 0.2)));
    c.members.push_back(s.port.list.back().source);
    s.show(0, 4);
    save(s, "unplayed");
    s.w->turn().setMode(TurnMode::Turned, false);
    save(s, "unplayed_3d");
  }
  {  // Partials 2 Hz apart.
    Summing s;
    const uint32_t one = s.add("One", kRed, Signal(16).add(sine(100.0, 0.2)).add(sine(400.0, 0.1)).add(sine(1000.0, 0.05)));
    const uint32_t other = s.add("Other", kGreen, Signal(16).add(sine(102.0, 0.15)).add(sine(402.0, 0.06)).add(sine(1002.0, 0.05)));
    s.chain({}, {one, other});
    s.show(0.5, 2.5);
    save(s, "beating");
  }
}

TEST_CASE("visualizer sum costs (perf)" * doctest::test_suite("perf")) {
  Summing s(1400, 700);
  s.many(16);
  std::vector<uint32_t> all;
  for (const VisualizerSource& v : s.port.list) all.push_back(v.source);
  VisualizerChain c;
  c.track = s.ctx.doc()->master->id, c.members = all;
  c.before = 100, c.gain = 101, c.added = 102, c.after = 103;
  Signal x(64);
  for (int k = 0; k < 16; ++k) x.add(sine(80.0 * std::pow(1.4, k), 0.05));
  vtest::print(s.port.store, c, x, x);
  s.port.chains[c.track.value] = c;
  s.show(0, 16);
  for (const auto& [name, summed, after, marks] : {std::tuple{"separate, before", false, false, false}, std::tuple{"separate, after", false, true, false}, std::tuple{"summed, before", true, false, false},
                                                   std::tuple{"summed, after", true, true, false}, std::tuple{"summed, after, marked", true, true, true}}) {
    s.w->setSound(Sound::Summed, summed), s.w->setSound(Sound::After, after), s.w->setSound(Sound::Marks, marks);
    PrintPicture p;
    std::vector<PrintPicture::Source> sources(s.w->print().sources().begin(), s.w->print().sources().end());
    p.setChain(s.w->print().picture().chain());
    p.setSources(sources);
    PrintPicture::Span span{0.0, 1400.0 / (16.0 * static_cast<double>(kBar)), 0.0f, 1400.0f};
    double best = 1e9;
    uint64_t columns = 0;
    for (int round = 0; round < 5; ++round) {
      p.reset();
      const uint64_t had = p.stats().columns;
      const double t0 = test::threadCpuUs();
      while (p.sync(nullptr, s.port.store, span, PrintPicture::Look::All).more) {}
      best = std::min(best, test::threadCpuUs() - t0);
      columns = p.stats().columns - had;
    }
    std::printf("%s, 16 sources: %.1f us a column (%llu of them, %.1f ms)\n", name, best / static_cast<double>(columns), static_cast<unsigned long long>(columns), best / 1000.0);
  }
}

// A fader is dragged: each step is a document of its own, and the picture follows at the display's rate.
TEST_CASE("VS.34 costs: a drag of a fader among 30 tracks (perf)" * doctest::test_suite("perf")) {
  Summing s(1400, 700);
  s.many(30);
  std::vector<uint32_t> all;
  for (VisualizerSource& v : s.port.list) {
    all.push_back(v.source);
    v.paint = std::make_shared<const PaintLog>(PaintLog{{1, {}}});
  }
  VisualizerChain c;
  c.track = s.ctx.doc()->master->id, c.members = all;
  c.before = 100, c.gain = 101, c.added = 102, c.after = 103;
  Signal x(64);
  for (int k = 0; k < 16; ++k) x.add(sine(80.0 * std::pow(1.4, k), 0.05));
  vtest::print(s.port.store, c, x, x);
  s.port.chains[c.track.value] = c;
  s.show(0, 16);
  for (const auto& [name, summed, after] : {std::tuple{"separate", false, false}, std::tuple{"summed", true, false}, std::tuple{"summed, after", true, true}}) {
    s.w->setSound(Sound::Summed, summed), s.w->setSound(Sound::After, after);
    s.d.advance(1.0);
    constexpr int kSteps = 60;
    const auto steps = [&](bool turned) {  // us of this thread for each 60th of a second
      double us = 0.0;
      for (int i = 0; i < kSteps; ++i) {
        const double t0 = test::threadCpuUs();
        if (turned) REQUIRE(s.ctx.store().dispatch(doc::SetTrackVolume{s.port.list[3].track, -0.2f * static_cast<float>(i + 1)}).ok());
        s.d.advance(1.0 / 60.0);
        us += test::threadCpuUs() - t0;
      }
      return us / kSteps;
    };
    const double still = steps(false);
    const uint64_t had = s.w->print().picture().stats().columns;
    const double turned = steps(true);
    const double columns = static_cast<double>(s.w->print().picture().stats().columns - had) / kSteps;
    std::printf("%s: %.0f us a step (%.0f with nothing turned), %.0f columns composed in it\n", name, turned, still, columns);
    CHECK(columns > 0.0);
  }
}
