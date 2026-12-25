// VS.3: what somebody draws around in the Visualizer (src/views/src/visualizer/highlight*.h) and who sounds in it. Pure: the
// shape (winding, strips), whole percents, the card's place, the last second. Through the real pointer and key dispatch:
// loop, box, move, click, Esc in the spectrogram and in the stereo image over sources of known power, so their shares are
// known; the card (hover, click, folding, what it says about parts that were never printed or are outdated); a running song
// is never moved; live numbers. Also what the box beside the pointer says, and the line over outdated parts.
// "visualizer highlight pictures" (slow) leaves visualizer_highlight_*.png in the test's working directory for a person to look
// at; "visualizer highlight costs" (perf) prints what an event costs.

#include <doctest/doctest.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <map>
#include <string>
#include <utility>
#include <vector>

#include "../../src/views/src/visualizer/highlight.h"
#include "../../src/views/src/visualizer/highlight_readout.h"
#include "../../src/views/src/visualizer/visualizer_window.h"
#include "../ui/golden_check.h"
#include "../ui/thread_cpu.h"
#include "visualizer_stage.h"

using namespace pq;
using namespace pq::ui;
using namespace pq::views;
using namespace pq::views::visualizer;
using pq::dsp::PrintStore;
using pq::views::vtest::centre;
using pq::views::vtest::kBar;
using pq::views::vtest::Stage;

namespace {

constexpr auto kBeat = static_cast<double>(kPpq);
constexpr auto kBarTicks = static_cast<double>(kBar);

struct Tone {
  float hz = 0.0f, db = 0.0f, pan = 0.0f, width = 0.0f;
};
// A column with all of each tone's power in one row. Levels in steps of 0.5 dB are printed exactly.
dsp::SourceColumn column(std::initializer_list<Tone> tones) {
  dsp::SourceColumn c;
  for (const Tone& t : tones) {
    const auto row = static_cast<uint32_t>(dsp::sourceRowOf(t.hz));
    c.power[row] = std::pow(10.0f, 0.1f * t.db);
    c.side[row] = t.pan * c.power[row];
    c.width[row / dsp::SourceColumn::kWidthRows] = t.width;
  }
  c.frames = 512.0;
  c.silent = tones.size() == 0;
  return c;
}
void print(Stage& s, const char* name, double beat0, double beat1, const dsp::SourceColumn& c) {
  const VisualizerSource& v = *s.port.byName(name);
  s.port.store.write(v.source, beat0 * kBeat, beat1 * kBeat, v.revision, c);
  s.port.store.flush(v.source);
}
// What a tone counts: its power, at any frequency (the picture tilts, the shares do not).
double counted(float db) { return std::pow(10.0, 0.1 * static_cast<double>(db)); }

Vec2 at(const VisualizerWindow& w, double beat, float hz) { return {w.print().xOfTick(beat * kBeat), w.print().yOfRow(static_cast<double>(dsp::sourceRowOf(hz)))}; }
Vec2 at(const StereoPane& p, float pos, float hz) { return {p.plot().xOf(pos), p.plot().yOf(hz)}; }

void loop(Stage& s, const std::vector<Vec2>& way) {
  s.d.move(way.front());
  s.d.down(way.front());
  for (size_t i = 1; i < way.size(); ++i)
    for (int k = 1; k <= 8; ++k) {
      const float u = static_cast<float>(k) / 8.0f;
      s.d.move({way[i - 1].x + u * (way[i].x - way[i - 1].x), way[i - 1].y + u * (way[i].y - way[i - 1].y)});
    }
  s.d.up(way.back());
}
std::map<std::string, float> shares(Stage& s, const VisualizerWindow& w) {
  std::map<std::string, float> out;
  for (const SourceShare& r : w.readout().shares().rows) out[w.legend().items()[r.source].name] = r.share;
  (void)s;
  return out;
}
std::string rowNames(const VisualizerWindow& w) {
  std::string out;
  for (const HighlightReadout::Row& r : w.readout().rows()) out += (out.empty() ? "" : ", ") + r.name + " " + r.percent;
  return out;
}
bool says(const VisualizerWindow& w, std::string_view text) {
  return std::any_of(w.readout().remarks().begin(), w.readout().remarks().end(), [&](const std::string& r) { return r.find(text) != std::string::npos; });
}
HighlightShape polygon(std::initializer_list<HighlightPoint> points) {
  HighlightShape s;
  bool first = true;
  for (const HighlightPoint& p : points) {
    if (std::exchange(first, false)) s.begin(p);
    else (void)s.extend(p, 1000.0, 1000.0);
  }
  return s;
}

}  // namespace

// ---- pure ------------------------------------------------------------------------------------------------------------------

TEST_CASE("visualizer highlight: a shape is what its line goes around, in strips too") {
  // A square drawn twice around has no hole; one with a second one cut out of it by a line that goes back has.
  const HighlightShape twice = polygon({{0, 0}, {10, 0}, {10, 10}, {0, 10}, {0, 0}, {10, 0}, {10, 10}, {0, 10}});
  CHECK(twice.contains({5.0, 5.0}));
  CHECK_FALSE(twice.contains({11.0, 5.0}));
  const HighlightShape u = polygon({{0, 0}, {10, 0}, {10, 10}, {7, 10}, {7, 3.5}, {3, 3.5}, {3, 10}, {0, 10}});
  CHECK(u.contains({1.0, 8.0}));
  CHECK_FALSE(u.contains({5.0, 8.0}));
  CHECK(u.contains({5.0, 1.0}));
  std::vector<HighlightShape::Stretch> cut;
  u.cut(HighlightShape::Cut::Rows, 0.0, 2.0, -100.0, 100.0, cut);
  REQUIRE(cut.size() == 8);  // the middle lines at 1 and 3 are under the notch: one stretch each; those at 5, 7 and 9 have two
  double area = 0.0;
  for (const HighlightShape::Stretch& c : cut) {
    CHECK(u.contains({0.5 * (c.lo + c.hi), 0.5 * (c.a + c.b)}));
    area += (c.b - c.a) * (c.hi - c.lo);
  }
  CHECK(area == doctest::Approx(u.area()).epsilon(0.03));  // (the strip over the notch's floor is taken at its middle)
  // As far as asked, and no further than the shape.
  u.cut(HighlightShape::Cut::X, 0.0, 4.0, 1.0, 6.0, cut);
  REQUIRE_FALSE(cut.empty());
  CHECK(cut.front().a == 1.0);
  CHECK(cut.back().b == 6.0);
  // However long it is drawn, it stays that many points, and goes through where it was drawn.
  HighlightShape circle;
  for (int i = 0; i < 20000; ++i) {
    const double a = 6.283185307179586 * i / 20000.0;
    const HighlightPoint p{1000.0 * std::cos(a), 1000.0 * std::sin(a)};
    if (i == 0) circle.begin(p);
    else (void)circle.extend(p, 1.0, 1.0);
  }
  CHECK(circle.points().size() <= HighlightShape::kMaxPoints);
  CHECK(circle.area() == doctest::Approx(3.14159265 * 1.0e6).epsilon(0.002));
}

TEST_CASE("visualizer highlight: whole percents sum to a hundred") {
  auto whole = [](std::vector<float> parts) {
    std::vector<int> out(parts.size());
    percents(parts, out);
    return out;
  };
  CHECK(whole({0.6f, 0.4f}) == std::vector<int>{60, 40});
  CHECK(whole({1.0f / 3, 1.0f / 3, 1.0f / 3}) == std::vector<int>{34, 33, 33});
  CHECK(whole({0.996f, 0.004f}) == std::vector<int>{100, 0});
  CHECK(whole({0.4135f, 0.5824f, 0.0041f}) == std::vector<int>{42, 58, 0});  // never more than it is
  CHECK(whole({0.0f, 0.0f}) == std::vector<int>{0, 0});
}

TEST_CASE("visualizer highlight: energy with a factor for every row") {
  // (What a paint EQ's preview needs, HighlightMeasure::rowWeights.)
  dsp::PrintStore store;
  store.write(0, 0.0, 16.0 * kBeat, 1, column({{200.0f, -20.0f}, {3000.0f, -30.0f}}));
  store.flush(0);
  std::vector<float> weight(kRows, 1.0f);
  const PrintStore::Region all{0, 16 * kPpq, 20.0f, 20000.0f};
  const auto view = store.view(false);
  const double plain = view.energy(0, {&all, 1});
  CHECK(view.energy(0, {&all, 1}, weight.data()) == plain);
  weight[static_cast<uint32_t>(dsp::sourceRowOf(200.0f))] = 0.25f;
  CHECK(view.energy(0, {&all, 1}, weight.data()) / plain == doctest::Approx((0.25 * counted(-20.0f) + counted(-30.0f)) / (counted(-20.0f) + counted(-30.0f))).epsilon(0.0001));
}

TEST_CASE("visualizer highlight: the card goes beside the region, and only over it where there is no room") {
  const IRect area{0, 0, 1000, 600};
  CardSide side = CardSide::None;
  CHECK(placeCard({400, 100, 100, 100}, 200, 150, area, 10, side) == IRect{510, 100, 200, 150});
  CHECK(side == CardSide::Right);
  CHECK(placeCard({700, 100, 100, 100}, 200, 150, area, 10, side) == IRect{490, 100, 200, 150});  // no room any more
  CHECK(side == CardSide::Left);
  CHECK(placeCard({400, 550, 100, 40}, 200, 150, area, 10, side) == IRect{190, 450, 200, 150});  // it stays there
  CHECK(side == CardSide::Left);
  CHECK(placeCard({50, 20, 900, 100}, 200, 150, area, 10, side) == IRect{50, 130, 200, 150});
  CHECK(placeCard({50, 450, 900, 140}, 200, 150, area, 10, side) == IRect{50, 290, 200, 150});
  const IRect none = placeCard({20, 20, 900, 560}, 200, 150, area, 10, side);
  CHECK(none.right() == 1000);  // the corner that covers least of it
  CHECK(side == CardSide::None);
}

TEST_CASE("visualizer highlight: what was played lately, over a loop's end and a jump") {
  PlayedLately p;
  constexpr double kRate = 100.0;  // ticks a second
  auto spans = [&](double from, double to) {
    std::vector<std::pair<double, double>> out;
    p.spans(from, to, [&](double a, double b, uint32_t) {
      if (!out.empty() && std::fabs(out.back().second - a) < 1e-6) out.back().second = b;
      else out.push_back({a, b});
    });
    return out;
  };
  for (int i = 0; i <= 10; ++i) p.push(0.1 * i, 400.0 + 10.0 * i, kRate, {}, 1);
  REQUIRE(spans(0.25, 0.75).size() == 1);
  CHECK(spans(0.25, 0.75)[0].first == doctest::Approx(425.0));
  CHECK(spans(0.25, 0.75)[0].second == doctest::Approx(475.0));
  p.push(1.1, 505.0, kRate, {450.0, 550.0}, 2);
  // The loop's end is reached after 0.05 s more … the brace from 450 to 510 now.
  p.push(1.2, 455.0, kRate, {450.0, 510.0}, 3);
  const auto wrapped = spans(1.1, 1.2);
  REQUIRE(wrapped.size() == 2);
  CHECK(wrapped[0].second == 510.0);
  CHECK(wrapped[1] == std::pair<double, double>{450.0, 455.0});
  p.push(1.3, 9000.0, kRate, {}, 4);  // a jump: nothing was played in between
  CHECK(spans(1.2, 1.3).empty());
}

// ---- the spectrogram -------------------------------------------------------------------------------------------------------

TEST_CASE("visualizer highlight: a box says whose the power in it is") {
  Stage s;
  const doc::TrackId drums = s.track("Drums", 0xEF7B7B, doc::TrackKind::Group);
  s.track("Kick", 0xEF7B7B, doc::TrackKind::Midi, drums);
  s.track("Pad", 0x8499F0);
  s.track("Keys", 0x18ADC4);
  s.track("Bass", 0x4BB416);
  print(s, "Drums", 0.0, 32.0, column({{300.0f, -40.0f}}));
  print(s, "Kick", 0.0, 32.0, column({{300.0f, -40.0f}}));  // in the group's sound: counted once
  print(s, "Pad", 0.0, 32.0, column({{300.0f, -20.0f}, {5000.0f, -10.0f}}));
  print(s, "Keys", 0.0, 16.0, column({{600.0f, -19.0f}}));
  print(s, "Keys", 16.0, 32.0, dsp::SourceColumn{});
  print(s, "Bass", 0.0, 32.0, column({{60.0f, -6.0f}}));
  VisualizerWindow& w = s.open({0, 0, 1280, 640});
  s.bars(w, 0, 8);
  s.d.step();
  s.transport.calls.clear();
  CHECK(w.readout().card().empty());
  s.d.drag(at(w, 4.0, 200.0f), at(w, 12.0, 1000.0f), 6, mod::kShift);
  s.d.advance(0.1);
  // Around 300 and 600 Hz only: neither the Bass nor the Pad's highs.
  const double pad = counted(-20.0f), keys = counted(-19.0f), kick = counted(-40.0f), all = pad + keys + kick;
  auto got = shares(s, w);
  CHECK(got.size() == 4);
  CHECK(got.count("Kick") == 0);
  CHECK(static_cast<double>(got["Pad"]) == doctest::Approx(pad / all).epsilon(0.001));
  CHECK(static_cast<double>(got["Keys"]) == doctest::Approx(keys / all).epsilon(0.001));
  CHECK(static_cast<double>(got["Drums"]) == doctest::Approx(kick / all).epsilon(0.001));
  CHECK(got["Bass"] == 0.0f);
  CHECK(w.readout().shares().power == doctest::Approx(all).epsilon(0.001));
  CHECK(w.readout().range() == "200 Hz \xE2\x80\x93 1 kHz");
  CHECK(w.readout().rows().size() == 3);  // (who is silent there has no row; the only small one is itself)
  CHECK(w.readout().rows()[0].name == "Keys");
  CHECK(w.readout().rows()[0].below == "0 dB");
  CHECK(w.readout().rows()[2].percent == "<1 %");
  CHECK(w.readout().remarks().empty());
  CHECK(w.readout().when() == "Bars 2 \xE2\x80\x93 4");
  // Half of it where the Keys rest.
  s.d.drag(at(w, 12.0, 200.0f), at(w, 20.0, 1000.0f), 6, mod::kShift);
  s.d.advance(0.1);
  got = shares(s, w);
  CHECK(static_cast<double>(got["Keys"]) == doctest::Approx(0.5 * keys / (pad + 0.5 * keys + kick)).epsilon(0.01));
  // The start marker went to its left edge, and nothing was played.
  CHECK(std::fabs(static_cast<double>(s.ctx.startMarker()) - 12.0 * kBeat) <= 2.0 / w.print().devicePxPerTick());
  CHECK(std::none_of(s.transport.calls.begin(), s.transport.calls.end(), [](const FakeTransport::Record& c) { return c.call == FakeTransport::Call::Play || c.call == FakeTransport::Call::Continue; }));
  // The stereo image shows that stretch of the song.
  const StereoPane::Columns time = w.stereo().shownTime();
  CHECK(std::abs(time.c0 - 12 * 48) <= 1);
  CHECK(std::abs(time.c1 - 20 * 48) <= 1);
}

TEST_CASE("visualizer highlight: a loop leaves out what it does not go around") {
  Stage s;
  s.track("Low", 0x4BB416);
  s.track("High", 0xE0B32A);
  s.track("Late", 0x8499F0);
  print(s, "Low", 0.0, 16.0, column({{200.0f, -30.0f}}));
  print(s, "High", 0.0, 16.0, column({{3000.0f, -30.0f}}));
  print(s, "Late", 0.0, 8.0, dsp::SourceColumn{});
  print(s, "Late", 8.0, 16.0, column({{800.0f, -20.0f}}));
  VisualizerWindow& w = s.open({0, 0, 1280, 640});
  s.bars(w, 0, 4);
  s.d.step();
  // A triangle: at the left as high as the box, at the right only its lower corner. The High sounds in half of it …
  loop(s, {at(w, 0.0, 100.0f), at(w, 0.0, 10000.0f), at(w, 8.0, 100.0f)});
  s.d.advance(0.1);
  const double y0 = static_cast<double>(dsp::sourceRowOf(100.0f)), y1 = static_cast<double>(dsp::sourceRowOf(10000.0f));
  auto part = [&](float hz) { return (y1 - static_cast<double>(static_cast<uint32_t>(dsp::sourceRowOf(hz))) - 0.5) / (y1 - y0); };  // of the time: how far the line is out at that height
  const double low = counted(-30.0f) * part(200.0f), high = counted(-30.0f) * part(3000.0f);
  auto got = shares(s, w);
  CHECK(static_cast<double>(got["Low"]) == doctest::Approx(low / (low + high)).epsilon(0.02));
  CHECK(static_cast<double>(got["High"]) == doctest::Approx(high / (low + high)).epsilon(0.02));
  CHECK(got["Late"] == 0.0f);
  // … a box over the same corners has all of both.
  s.d.drag(at(w, 0.0, 100.0f), at(w, 8.0, 10000.0f), 5, mod::kShift);
  s.d.advance(0.1);
  got = shares(s, w);
  // As strong at 200 Hz as at 3 kHz: half each, though the picture shows the upper one brighter.
  CHECK(got["Low"] == doctest::Approx(0.5f).epsilon(0.001));
  CHECK(got["High"] == doctest::Approx(0.5f).epsilon(0.001));
}

TEST_CASE("visualizer highlight: press, drag, move, click, Esc") {
  Stage s;
  s.track("Tone", 0x4BB416);
  print(s, "Tone", 0.0, 64.0, column({{500.0f, -30.0f}}));
  VisualizerWindow& w = s.open({0, 0, 1280, 640});
  s.bars(w, 0, 16);
  s.d.step();
  const HighlightTool& tool = w.readout().tool(HighlightReadout::On::Song);
  // A shaky click is a click.
  const Vec2 p = at(w, 8.0, 500.0f);
  s.d.down(p);
  s.d.move({p.x + 2.0f, p.y + 1.0f});
  CHECK(s.ctx.startMarker() == 0);
  s.d.up({p.x + 2.0f, p.y + 1.0f});
  CHECK(s.ctx.startMarker() == 2 * kBar);
  CHECK_FALSE(tool.has());
  // A loop, seen while it is drawn.
  s.d.down(at(w, 16.0, 200.0f));
  s.d.move(at(w, 16.0, 2000.0f));
  s.d.move(at(w, 24.0, 2000.0f));
  s.d.move(at(w, 24.0, 200.0f));
  s.d.step();
  CHECK(tool.drawing());
  CHECK_FALSE(w.readout().card().empty());
  s.d.up(at(w, 24.0, 200.0f));
  s.d.step();
  REQUIRE(tool.has());
  CHECK_FALSE(tool.shape().isBox());
  CHECK(tool.shape().bounds().x1 == doctest::Approx(24.0 * kBeat).epsilon(0.002));
  // Esc in the middle of the next one: the first is there again; what is left of the press does nothing.
  const HighlightShape first = tool.shape();
  s.d.down(at(w, 40.0, 200.0f), PointerButton::Left, mod::kShift);
  s.d.move(at(w, 48.0, 900.0f), mod::kShift);
  CHECK(tool.shape().isBox());
  s.d.press("Escape");
  CHECK(tool.shape() == first);
  s.d.move(at(w, 50.0, 900.0f));
  s.d.up(at(w, 50.0, 900.0f));
  CHECK(tool.shape() == first);
  CHECK_FALSE(tool.drawing());
  const Ticks marker = s.ctx.startMarker();
  CHECK(std::fabs(static_cast<double>(marker) - 16.0 * kBeat) <= 2.0 / w.print().devicePxPerTick());
  // A press inside moves it, the marker with it.
  s.d.drag(at(w, 20.0, 500.0f), at(w, 28.0, 500.0f), 5);
  s.d.step();
  CHECK(tool.shape().bounds().x0 == doctest::Approx(first.bounds().x0 + 8.0 * kBeat).epsilon(0.002));
  CHECK(tool.shape().points().size() == first.points().size());
  CHECK(std::fabs(static_cast<double>(s.ctx.startMarker() - marker) - 8.0 * kBeat) <= 2.0 / w.print().devicePxPerTick());
  // Not before the song's start.
  s.d.drag(at(w, 28.0, 500.0f), at(w, 0.0, 500.0f), 5);
  CHECK(tool.shape().bounds().x0 >= 0.0);
  s.d.drag(at(w, 2.0, 500.0f), at(w, 26.0, 500.0f), 5);
  s.d.step();
  // A click inside places the marker and leaves it; one beside it takes it away too.
  s.d.click(centre(s.d.tree().root()->rect()));  // (somewhere, whatever is there: not on it)
  loop(s, {at(w, 16.0, 200.0f), at(w, 16.0, 2000.0f), at(w, 24.0, 2000.0f), at(w, 24.0, 200.0f)});
  s.d.click(at(w, 20.0, 500.0f));
  CHECK(tool.has());
  CHECK(s.ctx.startMarker() == 5 * kBar);
  s.d.click(at(w, 40.0, 500.0f));
  CHECK_FALSE(tool.has());
  CHECK(s.ctx.startMarker() == 10 * kBar);
  s.d.step();
  CHECK(w.readout().card().empty());
  // Esc takes it away, and only then does it do what it does without one.
  loop(s, {at(w, 16.0, 200.0f), at(w, 16.0, 2000.0f), at(w, 24.0, 2000.0f), at(w, 24.0, 200.0f)});
  s.d.click(centre(w.legend().itemRect(0)));
  REQUIRE(tool.has());
  CHECK(w.stereo().shownTime().c0 != 4 * 4 * 48 + 1000);
  s.d.press("Escape");
  CHECK_FALSE(tool.has());
  CHECK(visualizerOpen(*s.from));
  // A line there and back is nothing.
  loop(s, {at(w, 16.0, 200.0f), at(w, 24.0, 200.0f), at(w, 16.0, 200.0f)});
  CHECK_FALSE(tool.has());
  // The window loses the pointer in the middle of one.
  s.d.down(at(w, 16.0, 200.0f));
  s.d.move(at(w, 24.0, 2000.0f));
  s.d.tree().cancelInteraction();
  CHECK_FALSE(tool.drawing());
  CHECK_FALSE(tool.has());
}

TEST_CASE("visualizer highlight: nothing it does moves what plays, and the view stays with it") {
  Stage s;
  s.track("Tone", 0x4BB416);
  print(s, "Tone", 0.0, 64.0, column({{500.0f, -30.0f}}));
  s.stereo = true;
  VisualizerWindow& w = s.open({0, 0, 1280, 640});
  s.bars(w, 0, 4);
  s.d.step();
  s.ctx.play();
  s.transport.setPlayheadTick(kBar);
  s.d.advance(0.1);
  s.transport.calls.clear();
  s.d.drag(at(w, 8.0, 200.0f), at(w, 12.0, 1000.0f), 4, mod::kShift);  // box
  s.d.drag(at(w, 10.0, 500.0f), at(w, 9.0, 600.0f), 4);                // moved
  s.d.drag(at(w.stereo(), -0.5f, 200.0f), at(w.stereo(), 0.5f, 1000.0f), 4, mod::kShift);
  s.d.click(at(w.stereo(), 0.9f, 100.0f));
  CHECK(s.transport.calls.empty());
  CHECK(s.transport.playhead().playing);
  CHECK(s.ctx.startMarker() > 0);
  // The playhead leaves the view: it does not page away from the highlight, and does once that is gone.
  const double origin = w.print().originTick();
  s.transport.setPlayheadTick(5 * kBar);
  s.d.advance(0.3);
  CHECK(w.print().originTick() == origin);
  s.d.press("Escape");
  s.transport.setPlayheadTick(5 * kBar + 100);
  s.d.advance(0.3);
  CHECK(w.print().originTick() != origin);
}

TEST_CASE("visualizer highlight: it ends with the project") {
  Stage s;
  s.stereo = true;
  s.track("Tone", 0x4BB416);
  print(s, "Tone", 0.0, 32.0, column({{500.0f, -30.0f}}));
  VisualizerWindow& w = s.open({0, 0, 1280, 640});
  s.bars(w, 0, 8);
  s.d.step();
  s.d.drag(at(w.stereo(), -0.5f, 200.0f), at(w.stereo(), 0.5f, 1000.0f), 4, mod::kShift);
  s.d.drag(at(w, 8.0, 200.0f), at(w, 16.0, 1000.0f), 4, mod::kShift);
  // … and one half drawn.
  s.d.down(at(w, 20.0, 200.0f));
  s.d.move(at(w, 24.0, 1000.0f));
  s.ctx.store().reset(std::make_shared<const doc::Project>(*s.ctx.doc()));
  s.d.step();
  for (const auto on : {HighlightReadout::On::Song, HighlightReadout::On::Stereo}) {
    CHECK_FALSE(w.readout().tool(on).has());
    CHECK_FALSE(w.readout().tool(on).drawing());
  }
  CHECK(w.readout().on() == HighlightReadout::On::None);
  CHECK(w.readout().card().empty());
  s.d.up(at(w, 24.0, 1000.0f));
  CHECK_FALSE(w.readout().tool(HighlightReadout::On::Song).has());
}

// ---- the stereo image ------------------------------------------------------------------------------------------------------

TEST_CASE("visualizer highlight: around a place in the stereo image, by pan and frequency") {
  Stage s(1280, 800);
  s.stereo = true;
  s.track("Left", 0xEF7B7B);
  s.track("Right", 0x4BB416);
  s.track("Wide", 0x8499F0);
  s.track("High", 0xE0B32A);
  print(s, "Left", 0.0, 8.0, column({{300.0f, -30.0f, -0.6f, 0.0f}}));
  print(s, "Right", 0.0, 8.0, column({{300.0f, -20.0f, 0.6f, 0.0f}}));
  print(s, "Wide", 0.0, 8.0, column({{310.0f, -26.0f, 0.0f, 0.8f}}));
  print(s, "High", 0.0, 8.0, column({{4000.0f, -10.0f, -0.6f, 0.0f}}));
  VisualizerWindow& w = s.open({0, 0, 1280, 800});
  s.d.advance(1.0);
  const HighlightTool& tool = w.readout().tool(HighlightReadout::On::Stereo);
  // "Something panned left at 300 Hz": the Left, and what of the Wide's ribbon reaches there.
  s.d.drag(at(w.stereo(), -1.0f, 200.0f), at(w.stereo(), -0.4f, 450.0f), 6, mod::kShift);
  s.d.advance(0.1);
  REQUIRE(tool.has());
  CHECK(w.readout().on() == HighlightReadout::On::Stereo);
  auto got = shares(s, w);
  CHECK(got["Right"] == 0.0f);
  CHECK(got["High"] == 0.0f);
  const double reach = -tool.shape().bounds().x1;  // where the box ends, left of the middle
  const double left = counted(-30.0f), wide = counted(-26.0f) * (0.8 - reach) / 1.6;
  CHECK(static_cast<double>(got["Left"]) == doctest::Approx(left / (left + wide)).epsilon(0.02));
  CHECK(static_cast<double>(got["Wide"]) == doctest::Approx(wide / (left + wide)).epsilon(0.02));
  CHECK(w.readout().when().find("At the start marker, 1") == 0);
  // All of the width at that height: everybody's whole power.
  s.d.drag(at(w.stereo(), -1.0f, 200.0f), at(w.stereo(), 1.0f, 450.0f), 6, mod::kShift);
  s.d.advance(0.1);
  got = shares(s, w);
  const double all = counted(-30.0f) + counted(-20.0f) + counted(-26.0f);
  CHECK(static_cast<double>(got["Right"]) == doctest::Approx(counted(-20.0f) / all).epsilon(0.01));
  // A click on the song's time goes elsewhere, the highlight stays: now it is about there.
  print(s, "Left", 16.0, 24.0, column({{300.0f, -10.0f, -0.6f, 0.0f}}));
  s.d.click(at(w, 16.0, 5000.0f));
  s.d.advance(1.0);
  REQUIRE(tool.has());
  CHECK(shares(s, w)["Left"] == doctest::Approx(1.0f));
  // A click beside it in its own picture takes it away.
  s.d.click(at(w.stereo(), 0.0f, 5000.0f));
  CHECK_FALSE(tool.has());
  CHECK(w.readout().on() == HighlightReadout::On::None);
  // Both together: left, at 300 Hz, in these bars. Esc takes the last one away first.
  s.d.drag(at(w, 0.0, 100.0f), at(w, 8.0, 10000.0f), 5, mod::kShift);
  s.d.advance(1.0);
  s.d.drag(at(w.stereo(), -1.0f, 200.0f), at(w.stereo(), -0.4f, 450.0f), 6, mod::kShift);
  s.d.advance(0.1);
  got = shares(s, w);
  CHECK(static_cast<double>(got["Left"]) == doctest::Approx(left / (left + wide)).epsilon(0.02));
  CHECK(w.readout().when().find("Bars 1") == 0);
  s.d.press("Escape");
  CHECK(w.readout().on() == HighlightReadout::On::Song);
  s.d.advance(0.1);
  CHECK(shares(s, w)["High"] > 0.5f);
  s.d.press("Escape");
  CHECK(w.readout().on() == HighlightReadout::On::None);
}

TEST_CASE("visualizer highlight: while it plays the stereo image is about the last second") {
  Stage s(1280, 800);
  s.stereo = true;
  s.track("One", 0xEF7B7B);
  s.track("Two", 0x4BB416);
  s.track("Muted", 0x8499F0);
  // From the last time it was played: all three. The Muted is silenced by now, and its print stays.
  for (const char* n : {"One", "Two", "Muted"}) print(s, n, 0.0, 32.0, column({{500.0f, -10.0f}}));
  VisualizerWindow& w = s.open({0, 0, 1280, 800});
  s.d.advance(0.5);
  s.ctx.play();
  s.d.drag(at(w.stereo(), -0.5f, 200.0f), at(w.stereo(), 0.5f, 1000.0f), 4, mod::kShift);
  // 120 BPM: two beats a second, printed as they pass. After two seconds the Two goes quiet.
  double beat = 0.0;
  auto play = [&](double seconds, float two) {
    for (int i = 0; i < static_cast<int>(seconds * 50.0); ++i) {
      const double next = beat + 0.04;
      print(s, "One", beat, next, column({{500.0f, -20.0f}}));
      print(s, "Two", beat, next, column({{500.0f, two}}));
      beat = next;
      s.transport.setPlayheadTick(static_cast<Ticks>(beat * kBeat));
      s.d.advance(0.02);
    }
  };
  play(2.0, -20.0f);
  CHECK(w.readout().when().find("The last second") == 0);
  auto got = shares(s, w);
  CHECK(got["One"] == doctest::Approx(0.5f).epsilon(0.02));
  CHECK(got["Muted"] == 0.0f);
  const uint32_t read = w.readout().slicesRead();
  play(1.0, -40.0f);
  CHECK(w.readout().slicesRead() - read < 3 * 60);  // (24 slices a source; what stays is not read again)
  play(1.0, -40.0f);
  got = shares(s, w);
  CHECK(got["One"] == doctest::Approx(1.0f / 1.01f).epsilon(0.01));
  // It stops: the start marker's print again.
  s.ctx.togglePlay();
  s.d.advance(1.0);
  CHECK(w.readout().when().find("At the start marker") == 0);
  CHECK(shares(s, w)["Muted"] > 0.5f);
}

TEST_CASE("visualizer highlight: in the spectrogram the numbers follow what is printed while it plays") {
  Stage s;
  s.track("One", 0xEF7B7B);
  s.track("Two", 0x4BB416);
  print(s, "One", 0.0, 16.0, column({{500.0f, -20.0f}}));
  print(s, "Two", 0.0, 16.0, column({{500.0f, -20.0f}}));
  VisualizerWindow& w = s.open({0, 0, 1280, 640});
  s.bars(w, 0, 4);
  s.d.step();
  s.d.drag(at(w, 0.0, 200.0f), at(w, 4.0, 1000.0f), 4, mod::kShift);
  s.d.advance(0.1);
  CHECK(shares(s, w)["One"] == doctest::Approx(0.5f).epsilon(0.001));
  s.ctx.play();
  print(s, "Two", 0.0, 4.0, column({{500.0f, -40.0f}}));
  s.d.advance(0.3);
  CHECK(shares(s, w)["One"] == doctest::Approx(1.0f / 1.01f).epsilon(0.001));
  // Stopped: when the port says so.
  s.ctx.togglePlay();
  s.d.advance(0.3);
  print(s, "Two", 0.0, 4.0, column({{500.0f, -20.0f}}));
  s.port.changed();
  s.d.advance(0.1);
  CHECK(shares(s, w)["One"] == doctest::Approx(0.5f).epsilon(0.001));
  // And then nothing more is drawn.
  const uint64_t frames = s.d.framesDrawn();
  s.d.advance(3.0);
  CHECK(s.d.framesDrawn() == frames);
}

// ---- the card --------------------------------------------------------------------------------------------------------------

TEST_CASE("visualizer highlight: the card's rows: pointed at, clicked, folded") {
  Stage s;
  std::vector<doc::TrackId> ids;
  static constexpr float kDb[14] = {-20, -22, -24, -25, -26, -27, -28, -29, -30, -31, -32, -33, -50, -52};
  for (int i = 0; i < 14; ++i) {
    ids.push_back(s.track("T" + std::to_string(i), 0x8499F0));
    print(s, ("T" + std::to_string(i)).c_str(), 0.0, 16.0, column({{500.0f, kDb[i]}}));
  }
  VisualizerWindow& w = s.open({0, 0, 1280, 640});
  s.bars(w, 0, 4);
  s.d.step();
  s.d.drag(at(w, 2.0, 200.0f), at(w, 6.0, 1000.0f), 4, mod::kShift);
  s.d.advance(0.1);
  HighlightReadout& card = w.readout();
  REQUIRE(card.rows().size() == HighlightReadout::kMostRows);
  CHECK(card.rows().front().name == "T0");
  CHECK(card.rows().back().name == "5 others");
  CHECK(card.rows().back().source == -1);
  int sum = 0;
  for (const HighlightReadout::Row& r : card.rows()) sum += std::stoi(r.percent);
  CHECK(sum == 100);
  // Beside the box, not on it.
  const HighlightShape::Bounds& b = card.tool(HighlightReadout::On::Song).shape().bounds();
  const float x0 = w.print().xOfTick(b.x0), x1 = w.print().xOfTick(b.x1);
  CHECK((static_cast<float>(card.card().x) > x1 || static_cast<float>(card.card().right()) < x0));
  // Pointed at: the others step back in both pictures; nothing else changes.
  const uint64_t columns = w.print().picture().stats().columns;
  s.d.move(centre(card.rowRect(2)));
  s.d.advance(0.2);
  CHECK(w.print().picture().stats().columns > columns);
  CHECK(w.drawn().size() == 14);
  CHECK_FALSE(s.ctx.selectedTrack() == ids[2]);
  // Its place does not move under the pointer.
  s.port.store.write(0, 0.0, 16.0 * kBeat, 1, column({{500.0f, -60.0f}}));
  s.port.store.flush(0);
  s.port.changed();
  s.d.advance(0.1);
  CHECK(card.rows()[2].name == "T2");
  // Clicked: selected and alone, the numbers are still about all of them; again: all.
  const float before = shares(s, w)["T2"];
  s.d.click(centre(card.rowRect(2)));
  s.d.advance(0.1);
  CHECK(s.ctx.selectedTrack() == ids[2]);
  REQUIRE(w.drawn().size() == 1);
  CHECK(s.port.list[w.drawn()[0]].name == "T2");
  CHECK(shares(s, w)["T2"] == before);
  CHECK(card.tool(HighlightReadout::On::Song).has());
  s.d.click(centre(card.rowRect(2)));
  CHECK(w.drawn().size() == 14);
  // The others are no track: a click there does nothing, not even in the picture under it.
  const Ticks marker = s.ctx.startMarker();
  s.d.click(centre(card.rowRect(card.rows().size() - 1)));
  CHECK(w.drawn().size() == 14);
  CHECK(s.ctx.startMarker() == marker);
  CHECK(card.tool(HighlightReadout::On::Song).has());
}

TEST_CASE("visualizer highlight: it says what it does not know") {
  Stage s;
  s.track("Pad", 0x8499F0);
  s.track("Lead", 0xE0B32A);
  s.track("New", 0x4BB416);
  print(s, "Pad", 0.0, 16.0, column({{500.0f, -20.0f}}));
  print(s, "Lead", 0.0, 16.0, column({{500.0f, -20.0f}}));
  print(s, "New", 0.0, 4.0, column({{500.0f, -20.0f}}));
  s.port.byName("Lead")->revision = 2;  // edited since, but for what is played now:
  print(s, "Lead", 12.0, 16.0, column({{500.0f, -20.0f}}));
  VisualizerWindow& w = s.open({0, 0, 1280, 640});
  s.bars(w, 0, 8);
  s.d.step();
  auto box = [&](double a, double b, float lo = 200.0f, float hi = 1000.0f) {
    (void)w.readout().clear();  // (its card may lie where the next one begins)
    s.d.drag(at(w, a, lo), at(w, b, hi), 4, mod::kShift);
    s.d.advance(0.1);
  };
  box(4.0, 8.0);
  CHECK(says(w, "Not heard here yet, so not counted: New"));
  CHECK(says(w, "From before the last edit: Lead"));
  CHECK(rowNames(w) == "Pad 50 %, Lead 50 %");
  box(12.5, 15.5);
  CHECK_FALSE(says(w, "last edit"));
  // A part nobody was ever printed in.
  box(12.0, 20.0);
  CHECK(says(w, "50 % of this time has not been played yet."));
  box(20.0, 28.0);
  CHECK(w.readout().rows().empty());
  CHECK(says(w, "Not played yet"));
  // Silence is silence, whatever is around it.
  box(4.0, 8.0, 3000.0f, 9000.0f);
  CHECK(w.readout().rows().empty());
  CHECK(says(w, "Nothing sounds here."));
  // Faint and high: the picture, brighter there, still shows it.
  print(s, "Pad", 24.0, 32.0, column({{10000.0f, -85.0f}}));
  s.port.changed();
  box(25.0, 30.0, 8000.0f, 12000.0f);
  CHECK(rowNames(w) == "Pad 100 %");
  CHECK_FALSE(says(w, "Nothing sounds"));
  // Next to nothing: the percents are right and mean little.
  print(s, "Pad", 24.0, 32.0, column({{2000.0f, -70.0f}}));
  print(s, "Lead", 24.0, 32.0, dsp::SourceColumn{});
  print(s, "New", 24.0, 32.0, dsp::SourceColumn{});
  s.port.changed();
  box(25.0, 30.0, 1000.0f, 4000.0f);
  CHECK(rowNames(w) == "Pad 100 %");
  CHECK(says(w, "Very quiet"));
}

TEST_CASE("visualizer highlight: 64 tracks are all counted; with one more the card says that it is not") {
  Stage s;
  auto add = [&](int i) {
    s.track("T" + std::to_string(i), 0x8499F0);
    print(s, ("T" + std::to_string(i)).c_str(), 0.0, 8.0, column({{500.0f, -30.0f}}));
  };
  for (int i = 0; i < 64; ++i) add(i);
  VisualizerWindow& w = s.open({0, 0, 1280, 640});
  s.bars(w, 0, 4);
  s.d.step();
  s.d.drag(at(w, 1.0, 200.0f), at(w, 6.0, 1000.0f), 6, mod::kShift);
  s.d.advance(0.5);
  REQUIRE_FALSE(w.readout().card().empty());
  CHECK_FALSE(says(w, "are counted"));
  add(64);
  s.port.changed();
  s.d.advance(0.5);
  CHECK(says(w, "Only the first 64 tracks are counted"));
}

TEST_CASE("visualizer highlight: the card stays while a track is edited, step after step") {
  // More tracks and bars than one frame measures: a measurement is always going on while a fader is dragged.
  Stage s;
  for (int i = 0; i < 40; ++i) {
    s.track("T" + std::to_string(i), 0x8499F0);
    print(s, ("T" + std::to_string(i)).c_str(), 0.0, 64.0, column({{500.0f, -20.0f - static_cast<float>(i)}}));
  }
  VisualizerWindow& w = s.open({0, 0, 1280, 640});
  s.bars(w, 0, 16);
  s.d.step();
  s.d.drag(at(w, 8.0, 200.0f), at(w, 40.0, 1000.0f), 6, mod::kShift);
  s.d.advance(0.5);
  const IRect card = w.readout().card();
  const std::string rows = rowNames(w);
  REQUIRE_FALSE(card.empty());
  s.d.move(centre(w.readout().rowRect(1)));
  int gone = 0, moved = 0;
  for (int f = 0; f < 40; ++f) {
    ++s.port.byName("T3")->revision;
    s.port.changed();
    s.d.advance(1.0 / 144.0);
    gone += w.readout().card().empty();
    moved += rowNames(w) != rows;
  }
  CHECK(gone == 0);
  CHECK(moved == 0);
  s.d.advance(0.2);
  CHECK(says(w, "From before the last edit: T3"));  // (it got there)
  // Another track there: the row that was pointed at is nobody's, and nothing stays dimmed for it.
  s.track("New", 0x4BB416);
  s.port.changed();
  s.d.advance(0.2);
  s.d.move(at(w, 60.0, 5000.0f));
  s.d.advance(0.2);
  const uint64_t columns = w.print().picture().stats().columns;
  s.d.move(centre(w.legend().itemRect(1)));
  s.d.advance(0.2);
  CHECK(w.print().picture().stats().columns > columns);  // (0 more: the others were dimmed still)
}

TEST_CASE("visualizer highlight: the wheel and the middle button go through the card") {
  Stage s;
  s.track("Tone", 0x4BB416);
  print(s, "Tone", 0.0, 256.0, column({{500.0f, -30.0f}}));
  VisualizerWindow& w = s.open({0, 0, 1280, 640});
  s.bars(w, 20, 36);
  s.d.step();
  s.d.drag(at(w, 88.0, 200.0f), at(w, 96.0, 1000.0f), 6, mod::kShift);
  s.d.advance(0.1);
  // The song scrolls under a pointer that stands still, and the card with it.
  const Vec2 p{static_cast<float>(w.readout().card().right()) + 200.0f, centre(w.readout().card()).y};
  s.d.move(p);
  int over = 0;
  for (int i = 0; i < 12; ++i) {
    const double origin = w.print().originTick();
    over += w.readout().card().contains(p);
    s.d.wheel(p, 1.0f, 0.0f, mod::kShift);
    s.d.step();
    CHECK(w.print().originTick() < origin);
  }
  CHECK(over > 0);
  s.bars(w, 20, 36);
  s.d.step();
  const Vec2 c = centre(w.readout().card());
  const double scale = w.print().pxPerTick(), origin = w.print().originTick();
  s.d.drag(c, {c.x - 200.0f, c.y}, 4, mod::kNone, PointerButton::Middle);
  CHECK(w.print().originTick() - origin == doctest::Approx(200.0 / w.print().devicePxPerTick()).epsilon(0.01));
  s.d.step();
  s.d.wheel(centre(w.readout().card()), 1.0f, 0.0f, mod::kCtrl);
  CHECK(w.print().pxPerTick() > scale);
  CHECK(w.readout().tool(HighlightReadout::On::Song).has());
}

TEST_CASE("visualizer highlight: an eight has two halves; a slip of the hand is a click") {
  Stage s;
  s.track("Left", 0x4BB416);
  s.track("Right", 0x8499F0);
  print(s, "Left", 0.0, 16.0, column({{500.0f, -30.0f}}));
  print(s, "Left", 16.0, 64.0, dsp::SourceColumn{});
  print(s, "Right", 0.0, 16.0, dsp::SourceColumn{});
  print(s, "Right", 16.0, 64.0, column({{500.0f, -30.0f}}));
  VisualizerWindow& w = s.open({0, 0, 1280, 640});
  s.bars(w, 0, 16);
  s.d.step();
  const HighlightTool& tool = w.readout().tool(HighlightReadout::On::Song);
  // Its line goes around one half to the left, around the other to the right.
  const Vec2 a = at(w, 16.0, 500.0f);
  std::vector<Vec2> way;
  for (int i = 0; i < 40; ++i) {
    const double t = 6.283185307179586 * i / 40.0;
    way.push_back({a.x + 150.0f * static_cast<float>(std::sin(t)), a.y + 60.0f * static_cast<float>(std::sin(2.0 * t))});
  }
  loop(s, way);
  s.d.advance(0.1);
  REQUIRE(tool.has());
  CHECK(shares(s, w)["Left"] == doctest::Approx(0.5f).epsilon(0.05));
  CHECK(shares(s, w)["Right"] == doctest::Approx(0.5f).epsilon(0.05));
  // A press that slips a little further than a click does: the marker goes there, as with one.
  const Vec2 p = at(w, 48.0, 500.0f);
  s.d.down(p);
  s.d.move({p.x + 5.0f, p.y + 1.0f});
  s.d.up({p.x + 6.0f, p.y + 1.0f});
  CHECK(s.ctx.startMarker() == 12 * kBar);
}

TEST_CASE("visualizer highlight: hiding a view leaves the card to the one that is shown") {
  Stage s(1280, 800);
  s.stereo = true;
  s.track("One", 0x4BB416);
  print(s, "One", 0.0, 64.0, column({{500.0f, -30.0f}}));
  VisualizerWindow& w = s.open({0, 0, 1280, 800});
  s.bars(w, 0, 16);
  s.d.advance(0.5);
  using On = HighlightReadout::On;
  s.d.drag(at(w, 8.0, 200.0f), at(w, 24.0, 1000.0f), 6, mod::kShift);
  s.d.drag(at(w.stereo(), -0.5f, 200.0f), at(w.stereo(), 0.5f, 1000.0f), 6, mod::kShift);
  s.d.advance(0.2);
  REQUIRE(w.readout().on() == On::Stereo);
  w.setShown(VisualizerWindow::View::Stereo, false);
  s.d.advance(0.2);
  CHECK(w.readout().on() == On::Song);
  REQUIRE_FALSE(w.readout().card().empty());
  CHECK(w.print().rect().contains(centre(w.readout().card())));
  // Esc takes what can be seen, and nothing after it.
  s.d.press("Escape");
  CHECK_FALSE(w.readout().tool(On::Song).has());
  CHECK_FALSE(w.readout().clear());
  w.setShown(VisualizerWindow::View::Stereo, true);
  s.d.advance(0.2);
  CHECK(w.readout().tool(On::Stereo).has());  // (it was only hidden)
  CHECK_FALSE(w.readout().card().empty());
}

TEST_CASE("visualizer highlight: a card in a small window, long names") {
  for (const float scale : {1.0f, 2.0f}) {
    Stage s(static_cast<uint32_t>(620.0f * scale), static_cast<uint32_t>(480.0f * scale), scale);
    for (int i = 0; i < 12; ++i) {
      const std::string name = "Track number " + std::to_string(i);
      s.track(name, 0x8499F0);
      print(s, name.c_str(), 0.0, i < 6 ? 64.0 : 12.0, column({{500.0f, -20.0f - static_cast<float>(i)}}));
    }
    for (size_t i = 3; i < 9; ++i) ++s.port.list[i].revision;
    VisualizerWindow& w = s.open({100, 100, 380, 230});
    s.bars(w, 0, 20);
    s.d.step();
    s.d.drag(at(w, 8.0, 200.0f), at(w, 70.0, 1000.0f), 6, mod::kShift);
    s.d.advance(0.3);
    const IRect card = w.readout().card(), views = w.readout().rect();
    REQUIRE_FALSE(card.empty());
    CHECK(intersect(card, views) == card);
    // The others are more than the loudest one together.
    REQUIRE(w.readout().rows().size() == 2);
    CHECK(w.readout().rows()[0].below == "0 dB");
    CHECK(w.readout().rows()[1].below.front() == '+');
  }
  // Names that begin alike get the room to be told apart, and the card is no wider than they need.
  std::map<std::string, int32_t> wide;
  for (const char* name : {"Bass", "Lead Vocal Double L"}) {
    Stage s;
    s.track(name, 0x4BB416);
    print(s, name, 0.0, 64.0, column({{500.0f, -30.0f}}));
    VisualizerWindow& w = s.open({0, 0, 1280, 640});
    s.bars(w, 0, 16);
    s.d.step();
    s.d.drag(at(w, 8.0, 200.0f), at(w, 24.0, 1000.0f), 6, mod::kShift);
    s.d.advance(0.1);
    wide[name] = w.readout().card().w;
  }
  CHECK(wide["Bass"] == 300);
  CHECK(wide["Lead Vocal Double L"] > 318);
  CHECK(wide["Lead Vocal Double L"] <= 300 + 82);  // (VS.19: 22 of them the S, that short names have room for)
}

TEST_CASE("visualizer highlight: an edit alone does not read the highlighted time again in the stereo image") {
  Stage s(1280, 800);
  s.stereo = true;
  s.track("One", 0x4BB416);
  print(s, "One", 0.0, 64.0, column({{500.0f, -30.0f, 0.5f}}));
  VisualizerWindow& w = s.open({0, 0, 1280, 800});
  s.bars(w, 0, 16);
  s.d.advance(0.5);
  s.d.drag(at(w, 8.0, 200.0f), at(w, 24.0, 1000.0f), 6, mod::kShift);
  s.d.advance(0.5);
  const auto there = [&] { return w.stereo().shown(0, 500.0f); };
  REQUIRE(there().level > 0.0f);
  CHECK_FALSE(there().outdated);
  const uint32_t reads = w.stereo().printReads();
  for (int i = 0; i < 5; ++i) {
    ++s.port.byName("One")->revision;
    s.port.changed();
    s.d.advance(1.0 / 60.0);
  }
  CHECK(w.stereo().printReads() == reads);
  CHECK(there().outdated);  // (known without reading)
  // Printed again: read, and new.
  print(s, "One", 0.0, 64.0, column({{500.0f, -30.0f, -0.5f}}));
  s.port.changed();
  s.d.advance(0.5);
  CHECK(w.stereo().printReads() == reads + 1);
  CHECK_FALSE(there().outdated);
  CHECK(there().pos == doctest::Approx(-0.5f).epsilon(0.03));
}

// ---- the pointer, the line over outdated parts -----------------------------------------------------------------------------

TEST_CASE("visualizer spectrogram: the box beside the pointer: who is strongest there, and who else") {
  Stage s;
  s.track("Pad", 0x8499F0);
  s.track("Lead", 0xE0B32A);
  s.track("Bass", 0x4BB416);
  print(s, "Pad", 0.0, 16.0, column({{500.0f, -30.0f}, {2000.0f, -30.0f}}));
  print(s, "Lead", 0.0, 16.0, column({{500.0f, -36.0f}, {2000.0f, -50.0f}}));
  print(s, "Bass", 0.0, 16.0, column({{500.0f, -40.0f}}));
  VisualizerWindow& w = s.open({0, 0, 1280, 640});
  s.bars(w, 0, 4);
  s.d.step();
  auto row = [](float hz) { return dsp::sourceRowHz(std::floor(dsp::sourceRowOf(hz)) + 0.5f); };
  auto text = [&] {
    std::string out;
    for (const PointerLine& l : w.print().pointerLines()) out += l.text + (l.value.empty() ? "" : " " + l.value) + "|";
    return out;
  };
  CHECK(text().empty());
  s.d.move(at(w, 5.0, row(500.0f)));
  s.d.advance(0.1);
  CHECK(text().find("Pad \xE2\x88\x92" "30 dB|Lead \xE2\x88\x92" "36 dB|") == 0);
  CHECK(text().find("   2.2|") != std::string::npos);
  CHECK(w.legend().lit() == s.port.byName("Pad")->track);
  // It stands still, nothing changes under it: nothing is drawn.
  uint64_t frames = s.d.framesDrawn();
  s.d.advance(2.0);
  s.port.changed();
  s.d.advance(0.5);
  CHECK(s.d.framesDrawn() == frames);
  // Something is printed elsewhere, then under it.
  s.ctx.play();
  s.transport.setPlayheadTick(3 * kBar);  // (in view: it does not page)
  s.d.advance(0.3);
  print(s, "Lead", 4.0, 8.0, column({{500.0f, -20.0f}}));
  s.transport.setPlayheadTick(2 * kBar);
  s.d.advance(0.5);
  CHECK(text().find("Lead \xE2\x88\x92" "20 dB|Pad \xE2\x88\x92" "30 dB|") == 0);
  CHECK(w.legend().lit() == s.port.byName("Lead")->track);
  s.ctx.togglePlay();
  // The runner-up is more than 12 dB down; nobody at all.
  s.d.move(at(w, 5.0, row(2000.0f)));
  CHECK(text().find("Pad \xE2\x88\x92" "30 dB|") == 0);
  CHECK(w.print().pointerLines().size() == 2);
  s.d.move(at(w, 5.0, row(8000.0f)));
  CHECK(w.print().pointerLines().size() == 1);
  CHECK_FALSE(w.legend().lit().valid());
  // What cannot be told from the ground has no name: in the lows that begins higher (floorDbAt). A level is some 0.2 dB off.
  print(s, "Bass", 0.0, 16.0, column({{100.0f, -82.0f}, {1500.0f, -78.0f}, {3000.0f, -96.0f}}));
  s.port.changed();
  s.d.advance(0.1);
  s.d.move(at(w, 5.0, row(100.0f)));
  CHECK(w.print().pointerLines().size() == 1);
  s.d.move(at(w, 5.0, row(1500.0f)));
  CHECK(text().find("Bass \xE2\x88\x92" "78 dB|") == 0);
  s.d.move(at(w, 5.0, row(3000.0f)));  // (a trace, and it is seen: VS.51)
  CHECK(text().find("Bass \xE2\x88\x92" "96 dB|") == 0);
  // Not while something is drawn, not when it has left.
  s.d.down(at(w, 5.0, row(2000.0f)));
  s.d.move(at(w, 7.0, row(600.0f)));
  CHECK(text().empty());
  s.d.up(at(w, 7.0, row(600.0f)));
  s.d.move(centre(w.print().axisRect()));
  s.d.advance(0.1);
  CHECK(text().empty());
  CHECK_FALSE(w.legend().lit().valid());
}

TEST_CASE("visualizer spectrogram: what is older than its track's last edit has a line over it") {
  Stage s;
  s.track("Pad", 0x8499F0);
  s.track("Lead", 0xE0B32A);
  print(s, "Pad", 0.0, 32.0, column({{500.0f, -30.0f}}));
  print(s, "Lead", 0.0, 32.0, column({{900.0f, -30.0f}}));
  VisualizerWindow& w = s.open({0, 0, 1280, 640});
  s.bars(w, 0, 8);
  s.d.advance(0.2);
  auto old = [&] {
    std::vector<std::pair<double, double>> out;
    const IRect r = w.print().plotRect();
    w.print().picture().outdated({w.print().originTick(), w.print().devicePxPerTick(), static_cast<float>(r.x), static_cast<float>(r.right())},
                                 [&](double a, double b) { out.push_back({a / kBeat, b / kBeat}); });
    return out;
  };
  CHECK(old().empty());
  s.port.byName("Lead")->revision = 2;
  s.port.changed();
  s.d.advance(0.2);
  CHECK(old() == std::vector<std::pair<double, double>>{{0.0, 32.0}});
  print(s, "Lead", 8.0, 16.0, column({{900.0f, -30.0f}}));  // played again
  s.port.changed();
  s.d.advance(0.2);
  CHECK(old() == std::vector<std::pair<double, double>>{{0.0, 8.0}, {16.0, 32.0}});
  s.d.click(centre(w.legend().itemRect(0)));  // the Pad alone: nothing of it is old
  s.d.advance(0.2);
  CHECK(old().empty());
}

// ---- pictures and costs ------------------------------------------------------------------------------------------------------

namespace {

// Around the vocals and what lies on them, bars 13 to 15; by hand, so to speak.
void around(Stage& s, const VisualizerWindow& w, double bar0, double bar1, float lo, float hi) {
  std::vector<Vec2> way;
  const Vec2 a = at(w, bar0 * 4.0, lo), b = at(w, bar1 * 4.0, hi);
  for (int i = 0; i <= 40; ++i) {
    const double t = 6.283185307179586 * i / 41.0, r = 1.0 + 0.07 * std::sin(3.0 * t + 1.0) + 0.04 * std::sin(5.0 * t);
    way.push_back({static_cast<float>(0.5 * static_cast<double>(a.x + b.x) + 0.5 * r * static_cast<double>(b.x - a.x) * std::cos(t)), static_cast<float>(0.5 * static_cast<double>(a.y + b.y) + 0.5 * r * static_cast<double>(b.y - a.y) * std::sin(t))});
  }
  loop(s, way);
  s.d.leave();
  s.d.advance(0.5);
}

}  // namespace

TEST_CASE("visualizer highlight goldens") {
  auto check = [](const std::string& name, const Image& img) {
    auto ref = readPng(std::string(PQ_TEST_DATA_DIR) + "/views/golden/" + name + ".png");
    if (!ref.ok()) {
      REQUIRE(writePng(name + ".actual.png", img).ok());
      FAIL_CHECK("no golden " << name << ": wrote " << name << ".actual.png");
      return;
    }
    CHECK(ui::test::matchesGolden(name, img, *ref));
  };
  {  // A loop in the song, the Lead partly from before its last edit.
    Stage s(900, 420);
    REQUIRE(s.d.enableGpu().ok());
    s.song();
    VisualizerWindow& w = s.open({0, 0, 900, 420});
    s.bars(w, 8, 16);
    around(s, w, 10.6, 13.4, 220.0f, 1800.0f);
    check("visualizer-highlight-song", s.picture());
  }
  {  // A box in the stereo image at the start marker, a row pointed at.
    Stage s(900, 560);
    s.stereo = true;
    REQUIRE(s.d.enableGpu().ok());
    s.song();
    VisualizerWindow& w = s.open({0, 0, 900, 560});
    s.bars(w, 8, 16);
    s.ctx.setStartMarker(9 * kBar);
    s.d.advance(1.0);
    s.d.drag(at(w.stereo(), -0.8f, 200.0f), at(w.stereo(), -0.15f, 1500.0f), 5, mod::kShift);
    s.d.advance(0.2);
    REQUIRE_FALSE(w.readout().rows().empty());
    s.d.move(centre(w.readout().rowRect(0)));
    s.d.advance(1.0);
    check("visualizer-highlight-stereo", s.picture());
  }
}

TEST_CASE("visualizer highlight pictures" * doctest::test_suite("slow")) {
  Stage s(1400, 860);
  s.stereo = true;
  REQUIRE(s.d.enableGpu().ok());
  s.song();
  VisualizerWindow& w = s.open({0, 0, 1400, 860});
  s.bars(w, 6, 20);
  s.d.move(at(w, 58.0, 330.0f));
  s.d.advance(1.0);
  s.save("highlight_pointer");
  around(s, w, 12.6, 15.4, 220.0f, 2600.0f);
  s.save("highlight_loop");
  MESSAGE(rowNames(w));
  s.d.move(centre(w.readout().rowRect(1)));
  s.d.advance(0.5);
  s.save("highlight_row");
  s.d.leave();
  s.d.drag(at(w.stereo(), -0.9f, 150.0f), at(w.stereo(), -0.2f, 900.0f), 5, mod::kShift);
  s.d.leave();
  s.d.advance(1.0);
  s.save("highlight_both");
  s.d.press("Escape");
  s.d.press("Escape");
  s.bars(w, 10, 24);
  s.d.step();
  around(s, w, 16.2, 21.6, 90.0f, 9000.0f);
  s.save("highlight_unplayed");
  s.d.press("Escape");
  s.bars(w, 6, 20);
  s.d.step();
  // A tall region of eight bars.
  s.d.drag(at(w, 32.0, 200.0f), at(w, 64.0, 5000.0f), 5, mod::kShift);
  s.d.advance(0.5);
  MESSAGE("200 Hz to 5 kHz, bars 9 to 17: " << rowNames(w));
}

TEST_CASE("visualizer highlight costs (perf)" * doctest::test_suite("perf")) {
  Stage s(2560, 1440);
  s.stereo = true;
  s.many(16);
  VisualizerWindow& w = s.open({0, 0, 2560, 1440});
  s.d.advance(1.0);
  (void)pq::test::threadCpuUs();  // (its first call measures the clock, some 10 ms)
  // One event with everything it leads to but drawing: the move, the frame's measuring and texts.
  auto drag = [&](const std::string& what, Vec2 from, Vec2 by, auto&& put) {
    std::vector<double> us;
    s.d.move(from);
    s.d.down(from);
    for (int i = 1; i <= 240; ++i) {
      const Vec2 p = put(from, by, static_cast<float>(i) / 240.0f);
      const double c0 = pq::test::threadCpuUs();
      s.d.move(p);
      w.readout().onFrame(s.d.tree().now());
      us.push_back(pq::test::threadCpuUs() - c0);
      if (i % 8 == 0) s.d.step();
    }
    s.d.up(put(from, by, 1.0f));
    s.d.advance(0.2);
    std::sort(us.begin(), us.end());
    const HighlightReadout::On on = w.readout().on();
    REQUIRE(on != HighlightReadout::On::None);
    const HighlightShape::Bounds& b = w.readout().tool(on).shape().bounds();
    MESSAGE(what << (on == HighlightReadout::On::Song ? " (" + std::to_string(std::lround((b.x1 - b.x0) / kBarTicks)) + " bars)" : std::string()) << ", " << w.readout().rows().size() << " rows: " << us[us.size() / 2] << " us median, " << us[us.size() * 95 / 100] << " us p95, " << us.back() << " us at most an event");
    return us[us.size() / 2];
  };
  auto straight = [](Vec2 a, Vec2 by, float u) { return Vec2{a.x + u * by.x, a.y + u * by.y}; };
  auto round = [](Vec2 a, Vec2 by, float u) { return Vec2{a.x + 0.5f * by.x * (1.0f - std::cos(6.0f * u)), a.y + 0.5f * by.y * std::sin(6.0f * u)}; };
  // `bars` of the song, from its second bar on; the drag's own width is checked, a press on the last one's card would move nothing.
  auto song = [&](const std::string& what, double view, double bars) {
    (void)w.readout().clear();
    s.bars(w, 0, view);
    s.d.advance(0.2);
    const auto wide = static_cast<float>(bars * kBarTicks * w.print().devicePxPerTick());
    const HighlightTool& tool = w.readout().tool(HighlightReadout::On::Song);
    CHECK(drag("a loop over " + what + " drawn", at(w, 4.0, 800.0f), {wide, 300.0f}, round) < 1000.0);
    const HighlightShape::Bounds drawn = tool.shape().bounds();
    CHECK((drawn.x1 - drawn.x0) / kBarTicks == doctest::Approx(bars).epsilon(0.02));
    CHECK(drag("the loop over " + what + " moved", at(w, 4.0 + 2.0 * bars, 800.0f), {0.1f * wide, 60.0f}, straight) < 1000.0);
    CHECK((tool.shape().bounds().x0 - drawn.x0) / kBarTicks == doctest::Approx(0.1 * bars).epsilon(0.05));
  };
  song("8 bars", 16.0, 8.0);
  // Longer than a frame's budget: the numbers come some frames later, no frame takes longer for it. (As loud everywhere: a cell
  // that is printed costs the same whatever is in it.)
  dsp::SourceColumn full;
  std::fill(full.power.begin(), full.power.end(), 1.0e-4f);
  full.frames = 512.0;
  full.silent = false;
  for (const VisualizerSource& v : s.port.list) {
    s.port.store.write(v.source, 64.0 * kBeat, 4.0 * 110.0 * kBeat, v.revision, full);
    s.port.store.flush(v.source);
  }
  s.port.changed();
  song("80 bars", 120.0, 80.0);
  (void)w.readout().clear();
  const Vec2 image = at(w.stereo(), -0.6f, 500.0f);
  CHECK(drag("a loop in the stereo image drawn", image, {600.0f, 160.0f}, round) < 1000.0);
  CHECK(drag("the loop in the stereo image moved", {image.x + 300.0f, image.y}, {300.0f, 20.0f}, straight) < 1000.0);
}
