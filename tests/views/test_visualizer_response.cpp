// VS.3: how the Visualizer's stereo image follows the sound (src/views/src/visualizer/response_card.h, StereoPane::setResponse),
// set by the user: the card by its button and by a right click through real dispatch, beside the picture and never over its
// middle, there while the user works elsewhere; its values reach the ballistics (rise and fall of a level step timed);
// presets; the range and the contrast at once, playing or not, and of the stereo image alone; hold; remembered by the next
// window; a right click and the highlight's gestures leave each other alone. "visualizer response pictures" (slow) leaves
// visualizer_response_*.png and visualizer_contrast_*.png for a person to look at.

#include <doctest/doctest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <functional>
#include <string>

#include "../../src/views/src/visualizer/response_card.h"
#include "../../src/views/src/visualizer/visualizer_window.h"
#include "visualizer_stage.h"

using namespace pq;
using namespace pq::ui;
using namespace pq::views;
using namespace pq::views::visualizer;
using pq::views::vtest::centre;
using pq::views::vtest::Stage;

namespace {

constexpr float kHz = 1000.0f;  // (no tilt there, and the floor is the range's own)

// How far up the usual range a level is.
constexpr float partOf(float db) { return (db - VisualizerResponse{}.floorDb) / (VisualizerResponse{}.ceilDb - VisualizerResponse{}.floorDb); }

dsp::SourceColumn tone(float db, float pos, float width, double at) {
  dsp::SourceColumn c;
  const auto row = static_cast<uint32_t>(dsp::sourceRowOf(kHz));
  c.power[row] = std::pow(10.0f, 0.1f * db);
  c.side[row] = pos * c.power[row];
  c.width[row / dsp::SourceColumn::kWidthRows] = width;
  c.centre = at, c.frames = 512.0;
  c.silent = false;
  return vtest::steady(c);
}
Vec2 at(const StereoPane& p, float pos, float hz) { return {p.plot().xOf(pos), p.plot().yOf(hz)}; }

ResponseCard* card(Stage& s) { return dynamic_cast<ResponseCard*>(s.d.find("overlay/response-card")); }
ResponseCard& openCard(Stage& s, VisualizerWindow& w) {
  s.d.click(centre(w.stereo().responseButton().rect()));
  s.d.tree().layoutNow();
  REQUIRE(card(s) != nullptr);
  return *card(s);
}
// Types a value (Ctrl+click) into one of the card's boxes.
void type(Stage& s, const char* row, const char* text) {
  s.d.click(s.d.center(std::string("overlay/response-card/") + row + "/value"), mod::kCtrl);
  s.d.type(text);
  s.d.press("Enter");
  s.d.step();
}
void press(Stage& s, const char* path) { s.d.click(s.d.center(std::string("overlay/response-card/") + path)); }

VisualizerResponse with(float attackMs, float releaseMs, float widthMs) {
  VisualizerResponse r;
  r.attackMs = attackMs, r.releaseMs = releaseMs, r.widthMs = widthMs;
  return r;
}

// Seconds from a step of the sound until what is drawn has gone 1 − 1/e of the way, at the readouts' pace.
double timeOf(Stage& s, const std::function<float()>& read, float from, float to, double most) {
  const double start = s.d.now();
  while (s.d.now() - start < most) {
    s.d.advance(1.0 / 120.0);
    if ((read() - from) / (to - from) >= 1.0f - std::exp(-1.0f)) return s.d.now() - start;
  }
  return most;
}

}  // namespace

TEST_CASE("visualizer response: the card, by its button and a right click, beside the picture") {
  Stage s(1600, 900);
  s.stereo = true;
  s.track("One", 0xEF7B7B);
  VisualizerWindow& w = s.open({200, 100, 1000, 640});
  s.d.advance(0.2);
  CHECK(card(s) == nullptr);
  // The button is on the pane, under the picture.
  const IRect b = w.stereo().responseButton().rect();
  CHECK(b.y >= static_cast<int32_t>(w.stereo().plot().plot.y1));
  CHECK(b.bottom() <= w.stereo().rect().bottom());
  // Room to the right of the window: there.
  IRect at0 = openCard(s, w).rect();
  CHECK(at0.x >= w.rect().right());
  CHECK(at0.right() <= 1600);
  CHECK(at0.y >= w.stereo().rect().y);
  // Esc in the window closes it, and only it.
  s.d.press("Escape");
  s.d.advance(0.05);
  CHECK(card(s) == nullptr);
  REQUIRE(findVisualizer(*s.from) != nullptr);
  // A right click opens it too. It stays while the user works: a click in the spectrogram is that click, the wheel over the
  // spectrogram zooms it, a highlight is drawn under it; another right click changes nothing.
  s.d.click(at(w.stereo(), 0.3f, 700.0f), mod::kNone, PointerButton::Right);
  s.d.tree().layoutNow();
  REQUIRE(card(s) != nullptr);
  CHECK(card(s)->rect() == at0);
  const Ticks marker = s.ctx.startMarker();
  const Vec2 below = centre(w.print().plotRect());
  s.d.click({below.x + 60.0f, below.y});
  s.d.advance(0.05);
  CHECK(card(s) != nullptr);
  CHECK(s.ctx.startMarker() > marker);
  auto shownTicks = [&] { return w.print().tickAtX(1000.0f) - w.print().tickAtX(500.0f); };
  const double zoom = shownTicks();
  s.d.move(below);
  CHECK(s.d.wheel(below, 2.0f, 0.0f, mod::kCtrl));
  CHECK(shownTicks() < zoom);
  s.d.drag(at(w.stereo(), -0.5f, 300.0f), at(w.stereo(), 0.5f, 3000.0f), 4, mod::kShift);
  CHECK(w.readout().tool(HighlightReadout::On::Stereo).has());
  s.d.click(at(w.stereo(), 0.8f, 100.0f), mod::kNone, PointerButton::Right);
  s.d.advance(0.05);
  REQUIRE(card(s) != nullptr);
  // The button again, or its mark: closed. The highlight is Esc's after it.
  s.d.click(centre(b));
  s.d.advance(0.05);
  CHECK(card(s) == nullptr);
  (void)openCard(s, w);
  press(s, "title/close");
  s.d.advance(0.05);
  CHECK(card(s) == nullptr);
  (void)openCard(s, w);
  s.d.press("Escape");
  s.d.advance(0.05);
  CHECK(card(s) == nullptr);
  CHECK(w.readout().tool(HighlightReadout::On::Stereo).has());
  s.d.press("Escape");
  CHECK_FALSE(w.readout().tool(HighlightReadout::On::Stereo).has());
  // Taken by its free ground it moves, and stays in the app.
  const IRect was = openCard(s, w).rect();
  const Vec2 grip = s.d.center("overlay/response-card/title/name");
  s.d.drag(grip, {grip.x - 200.0f, grip.y + 90.0f}, 4);
  s.d.tree().layoutNow();
  CHECK(card(s)->rect() == IRect{was.x - 200, was.y + 90, was.w, was.h});
  const Vec2 there = s.d.center("overlay/response-card/title/name");
  s.d.drag(there, {there.x + 3000.0f, there.y}, 4);
  s.d.tree().layoutNow();
  CHECK(card(s)->rect().right() == 1600);
  s.d.press("Escape");
  s.d.advance(0.05);
  CHECK(card(s) == nullptr);
  // The window at the right: the card is left of it. As wide as the app: over the right end, not over the middle.
  w.setGeometry({560, 100, 1000, 640});
  s.d.tree().layoutNow();
  CHECK(openCard(s, w).rect().right() <= w.rect().x);
  s.d.press("Escape");
  s.d.advance(0.05);
  w.setGeometry({0, 0, 1600, 900});
  s.d.tree().layoutNow();
  at0 = openCard(s, w).rect();
  CHECK(at0.right() <= w.stereo().rect().right());
  CHECK(static_cast<float>(at0.x) > w.stereo().plot().xOf(0.4f));
  // The window closed under it: both are gone.
  toggleVisualizer(*s.from, s.ctx);
  s.d.advance(0.05);
  CHECK(card(s) == nullptr);
  CHECK(findVisualizer(*s.from) == nullptr);
}

TEST_CASE("visualizer response: what is set is how long a step of the sound takes") {
  Stage s(1600, 900);
  s.stereo = true;
  s.track("One", 0xEF7B7B);
  VisualizerWindow& w = s.open({0, 0, 1200, 640});
  const StereoPane& p = w.stereo();
  s.d.setFrameRate(120.0);
  double at = 0.0;
  auto sound = [&](float db, float pos, float width) { s.port.live[0] = tone(db, pos, width, at += 512.0); };
  VisualizerResponse line;  // (a straight line: the level goes as the dB go)
  line.contrast = 0.0f;
  w.stereo().setResponse(line);
  auto level = [&] { return p.shown(0, kHz).level; };
  constexpr float quiet = partOf(-70.0f), loud = partOf(-30.0f);
  sound(-70.0f, 0.0f, 0.0f);
  s.ctx.play();
  s.d.advance(4.0);
  REQUIRE(level() == doctest::Approx(quiet).epsilon(0.02));
  auto rise = [&] {
    sound(-30.0f, 0.0f, 0.0f);
    const double t = timeOf(s, level, quiet, loud, 5.0);
    s.d.advance(3.0);
    CHECK(level() == doctest::Approx(loud).epsilon(0.02));
    return t;
  };
  auto fall = [&](double settle) {
    sound(-70.0f, 0.0f, 0.0f);
    const double t = timeOf(s, level, loud, quiet, 8.0);
    s.d.advance(settle);
    CHECK(level() == doctest::Approx(quiet).epsilon(0.05));
    return t;
  };
  // (A look every 33 ms: a step is seen up to so much later, and passes the mark up to so much later.)
  constexpr double kLook = 0.075;
  auto within = [&](double t, double tau) {
    CAPTURE(t);
    CAPTURE(tau);
    CHECK(t >= tau - 0.04);
    CHECK(t <= tau + kLook);
  };
  // As it was before there was anything to set: 60 and 400 ms.
  within(rise(), 0.060);
  within(fall(3.0), 0.400);
  // While it plays, by typing.
  (void)openCard(s, w);
  type(s, "attack", "300 ms");
  type(s, "release", "1000");
  VisualizerResponse typed = with(300.0f, 1000.0f, 400.0f);
  typed.contrast = 0.0f;
  CHECK(w.stereo().response() == typed);
  within(rise(), 0.300);
  within(fall(6.0), 1.0);
  // The presets: the first of them shows a step at the next look.
  press(s, "presets/Fast");
  CHECK(w.stereo().response().attackMs == 5.0f);
  CHECK(rise() <= 0.05);
  within(fall(2.0), 0.120);
  press(s, "presets/Slow");
  within(rise(), 0.200);
  within(fall(9.0), 1.5);
  // The width by its own time.
  press(s, "presets/Normal");
  CHECK(w.stereo().response() == line);
  type(s, "width", "1000");
  CHECK_FALSE(dynamic_cast<Toggle*>(s.d.find("overlay/response-card/presets/Normal"))->on());
  sound(-30.0f, 0.0f, 0.0f);
  s.d.advance(3.0);
  sound(-30.0f, 0.0f, 0.8f);
  within(timeOf(s, [&] { return p.shown(0, kHz).width; }, 0.0f, 0.8f, 5.0), 1.0);
}

TEST_CASE("visualizer response: the boxes: ranges, drag, wheel, double-click, undone by Esc") {
  Stage s(1600, 900);
  s.stereo = true;
  s.track("One", 0xEF7B7B);
  VisualizerWindow& w = s.open({0, 0, 1200, 640});
  ResponseCard& c = openCard(s, w);
  auto text = [&](const char* row) { return dynamic_cast<DragBox*>(s.d.find(std::string("overlay/response-card/") + row + "/value"))->valueText(); };
  CHECK(text("attack") == "60 ms");
  CHECK(text("release") == "400 ms");
  CHECK(text("width") == "400 ms");
  CHECK(text("floor") == "-82 dB");
  CHECK(text("ceiling") == "-18 dB");
  CHECK(text("contrast") == "60 %");
  CHECK(dynamic_cast<Toggle*>(s.d.find("overlay/response-card/presets/Normal"))->on());
  // The ends of the ranges are those of the Stereo Image module.
  type(s, "attack", "0.1");
  type(s, "release", "99999");
  type(s, "width", "1");
  type(s, "floor", "-300");
  type(s, "ceiling", "6 dB");
  type(s, "contrast", "130 %");
  VisualizerResponse ends = with(1.0f, 3000.0f, 10.0f);
  ends.floorDb = -120.0f, ends.ceilDb = 0.0f, ends.contrast = 100.0f;
  CHECK(c.response() == ends);
  CHECK(text("release") == "3000 ms");
  // The box opens with what it says, all of it selected: Enter leaves it as it is.
  s.d.click(s.d.center("overlay/response-card/release/value"), mod::kCtrl);
  CHECK(dynamic_cast<DragBox*>(s.d.find("overlay/response-card/release/value"))->editBuffer().text() == "3000 ms");
  s.d.press("Enter");
  CHECK(c.response() == ends);
  // What is no number changes nothing.
  type(s, "attack", "soon");
  CHECK(c.response().attackMs == 1.0f);
  // Double-click: the usual value. A drag is heard on the way, Esc takes it back and leaves the card open.
  const Vec2 box = s.d.center("overlay/response-card/release/value");
  s.d.doubleClick(box);
  CHECK(c.response().releaseMs == 400.0f);
  s.d.move(box);
  s.d.down(box);
  s.d.move({box.x, box.y + 20.0f});
  s.d.move({box.x, box.y + 40.0f});
  CHECK(w.stereo().response().releaseMs < 200.0f);
  CHECK(w.stereo().response() == c.response());
  s.d.press("Escape");
  s.d.up({box.x, box.y + 40.0f});
  CHECK(w.stereo().response().releaseMs == 400.0f);
  s.d.advance(0.05);
  REQUIRE(card(s) != nullptr);
  // A notch of the wheel: a dB; a step of a time.
  const Vec2 floor = s.d.center("overlay/response-card/floor/value");
  s.d.move(floor);
  CHECK(s.d.wheel(floor, 1.0f));
  CHECK(c.response().floorDb == -119.0f);
  const Vec2 width = s.d.center("overlay/response-card/width/value");
  s.d.move(width);
  CHECK(s.d.wheel(width, 5.0f));
  CHECK(c.response().widthMs > 14.0f);
}

TEST_CASE("visualizer response: contrast makes the loud brighter and the quiet fainter, without a step") {
  // The curve: a line at 0; else steady upwards, nothing at the floor, all at the ceiling, half in the middle.
  for (const float contrast : {0.0f, 20.0f, 60.0f, 100.0f}) {
    CAPTURE(contrast);
    CHECK(StereoPane::curve(0.0f, contrast) == 0.0f);
    CHECK(StereoPane::curve(1.0f, contrast) == 1.0f);
    CHECK(StereoPane::curve(0.5f, contrast) == doctest::Approx(0.5f).epsilon(1e-3));
    float before = 0.0f, steepest = 0.0f;
    for (int i = 1; i <= 1000; ++i) {
      const float x = static_cast<float>(i) / 1000.0f, y = StereoPane::curve(x, contrast);
      CHECK(y >= before);
      steepest = std::max(steepest, y - before), before = y;
      if (contrast == 0.0f) CHECK(y == doctest::Approx(x).epsilon(1e-3));
      else if (x < 0.45f) CHECK(y < x);
      else if (x > 0.55f && x < 0.99f) CHECK(y > x);
    }
    CHECK(steepest < 0.0042f);  // (four times a line's, at full contrast)
    if (contrast > 0.0f) CHECK(StereoPane::curve(0.01f, contrast) < 0.01f);  // it leaves the floor flat
  }
  // On the image, at once, playing or stopped; the loudest gains lightness too, where opacity ends.
  Stage s(1600, 900);
  s.stereo = true;
  s.track("Quiet", 0xEF7B7B);
  s.track("Loud", 0x4BB416);
  s.port.store.write(0, 0.0, 4.0 * static_cast<double>(kPpq), 1, tone(-68.0f, -0.5f, 0.0f, 0.0));
  s.port.store.write(1, 0.0, 4.0 * static_cast<double>(kPpq), 1, tone(-32.0f, 0.5f, 0.0f, 0.0));
  s.port.store.flush(0), s.port.store.flush(1);
  VisualizerWindow& w = s.open({0, 0, 1200, 640});
  const StereoPane& p = w.stereo();
  s.d.advance(1.0);
  (void)openCard(s, w);
  auto is = [&](float contrast) {
    CAPTURE(contrast);
    CHECK(p.shown(0, kHz).level == doctest::Approx(StereoPane::curve(partOf(-68.0f), contrast)).epsilon(0.02));
    CHECK(p.shown(1, kHz).level == doctest::Approx(StereoPane::curve(partOf(-32.0f), contrast)).epsilon(0.02));
  };
  is(60.0f);
  type(s, "contrast", "0");
  is(0.0f);
  type(s, "contrast", "100 %");
  is(100.0f);
  CHECK(p.shown(0, kHz).level < 0.02f);
  CHECK(p.shown(1, kHz).level > 0.99f);
  s.port.live[0] = tone(-68.0f, -0.5f, 0.0f, 1.0), s.port.live[1] = tone(-32.0f, 0.5f, 0.0f, 1.0);
  s.ctx.play();
  s.d.advance(3.0);
  is(100.0f);
  type(s, "contrast", "25");
  is(25.0f);
}

TEST_CASE("visualizer response: the ridge of a loud ribbon shines, of a quiet one it does not") {
  constexpr uint32_t n = 9;
  std::array<float, n> pos{}, half{}, level{};
  std::array<Rgba, n> red;
  red.fill(rgba(200, 40, 40));
  for (uint32_t i = 0; i < n; ++i) level[i] = static_cast<float>(i) / (n - 1);
  StereoImagePlot plot;
  plot.plot = {0.0f, 0.0f, 400.0f, 320.0f};
  auto green = [&](float shine, float opacity, float width) {  // the lightest vertex of each row
    half.fill(width);
    const std::array<stereo::RibbonStack::Ribbon, 1> one{{{pos.data(), half.data(), level.data(), red.data(), red.data(), opacity, shine}}};
    DrawList dl;
    dl.reset(400, 320);
    stereo::RibbonStack().draw(dl, plot, one, n, 1.0f);
    std::array<uint32_t, n> g{};
    for (const Vertex& v : dl.vertices()) {
      uint32_t& most = g[static_cast<size_t>(std::lround((320.0f - v.pos.y) / 40.0f))];
      most = std::max(most, greenOf(v.col));
    }
    return g;
  };
  const std::array<uint32_t, n> flat = green(0.0f, 1.0f, 0.0f), lit = green(0.8f, 1.0f, 0.0f), dimmed = green(0.8f, 0.3f, 0.0f), wide = green(0.8f, 1.0f, 0.9f);
  for (uint32_t i = 1; i < n; ++i) {
    CHECK(flat[i] == 40);
    CHECK(lit[i] >= lit[i - 1]);
    CHECK(dimmed[i] < 45);
  }
  CHECK(lit[2] < 45);
  CHECK(lit[n - 1] > 170);
  CHECK(wide[n - 1] < 80);  // (it keeps its colour: a wide one has opacity to gain)
}

TEST_CASE("visualizer response: the range is seen at once, and is the stereo image's alone") {
  Stage s(1600, 900);
  s.stereo = true;
  s.track("One", 0xEF7B7B);
  // Stopped, a print at the marker that is too quiet to be seen.
  s.port.store.write(0, 0.0, 4.0 * static_cast<double>(kPpq), 1, tone(-90.0f, -0.5f, 0.2f, 0.0));
  s.port.store.flush(0);
  VisualizerWindow& w = s.open({0, 0, 1200, 640});
  const StereoPane& p = w.stereo();
  s.d.advance(1.0);
  CHECK(p.shown(0, kHz).level == 0.0f);
  const uint64_t composed = w.print().picture().stats().columns;
  auto levelIs = [&](float part, double off) { CHECK(p.shown(0, kHz).level == doctest::Approx(StereoPane::curve(part, VisualizerResponse{}.contrast)).epsilon(off)); };
  (void)openCard(s, w);
  type(s, "floor", "-100");
  s.d.advance(0.5);
  levelIs(10.0f / 82.0f, 0.04);
  CHECK(p.shown(0, kHz).pos == doctest::Approx(-0.5f).epsilon(0.02));  // where it is, not where nothing was
  type(s, "contrast", "0");
  CHECK(p.sourceAt(at(p, -0.5f, kHz)) == std::optional<uint32_t>(0));
  type(s, "contrast", "60");
  // Playing, with the slowest release: the next frame has it.
  type(s, "release", "3000");
  s.port.live[0] = tone(-50.0f, 0.5f, 0.0f, 1.0);
  s.ctx.play();
  s.d.advance(3.0);
  levelIs(50.0f / 82.0f, 0.02);
  type(s, "ceiling", "-50");
  levelIs(1.0f, 0.02);
  type(s, "floor", "-60");
  levelIs(1.0f, 0.05);
  type(s, "ceiling", "0");
  levelIs(10.0f / 60.0f, 0.08);
  // The other way round: nothing breaks.
  type(s, "floor", "-20");
  type(s, "ceiling", "-60");
  CHECK(p.shown(0, kHz).level == 0.0f);
  s.d.advance(0.2);
  type(s, "floor", "-120");
  CHECK(p.shown(0, kHz).level == 1.0f);
  // The spectrogram has composed nothing anew for any of it.
  CHECK(w.print().picture().stats().columns == composed);
  // Silence stays black at the lowest floor there is.
  type(s, "ceiling", "0");
  s.port.live.clear();
  type(s, "release", "20");
  s.d.advance(1.0);
  for (const float hz : {20.0f, 60.0f, 300.0f, 1000.0f, 15000.0f}) CHECK(p.shown(0, hz).level == 0.0f);
}

TEST_CASE("visualizer response: hold position") {
  Stage s(1600, 900);
  s.stereo = true;
  s.track("One", 0xEF7B7B);
  VisualizerWindow& w = s.open({0, 0, 1200, 640});
  const StereoPane& p = w.stereo();
  s.port.live[0] = tone(-30.0f, 0.8f, 0.0f, 1.0);
  s.ctx.play();
  s.d.advance(3.0);
  auto silent = [&] {
    s.port.live.clear();
    s.d.advance(0.2);
    const StereoPane::Shown was = p.shown(0, kHz);
    REQUIRE(was.level > 0.0f);  // (still fading)
    s.port.live[0] = tone(-30.0f, 0.8f, 0.0f, 2.0);
    s.d.advance(3.0);
    return was.pos;
  };
  CHECK(silent() == doctest::Approx(0.8f).epsilon(0.02));
  (void)openCard(s, w);
  press(s, "hold");
  CHECK_FALSE(w.stereo().response().hold);
  CHECK(silent() < 0.6f);
}

TEST_CASE("visualizer response: remembered by the next window, not by the project") {
  Stage s(1600, 900);
  s.stereo = true;
  s.track("One", 0xEF7B7B);
  VisualizerWindow& w = s.open({0, 0, 1200, 640});
  const doc::Snapshot before = s.ctx.doc();
  (void)openCard(s, w);
  press(s, "presets/Fast");
  type(s, "floor", "-96");
  press(s, "hold");
  type(s, "contrast", "70");
  VisualizerResponse set = with(5.0f, 120.0f, 120.0f);
  set.floorDb = -96.0f, set.contrast = 70.0f, set.hold = false;
  CHECK(s.ctx.viewPrefs().visualizerResponse == set);
  CHECK(s.ctx.doc() == before);
  s.d.press("Escape");
  s.d.click(centre(w.closeButton().rect()));
  s.d.advance(0.1);
  REQUIRE(findVisualizer(*s.from) == nullptr);
  s.ctx.newProject();
  VisualizerWindow& next = s.open();
  s.d.tree().layoutNow();
  CHECK(next.stereo().response() == set);
  CHECK(openCard(s, next).response() == set);
  CHECK(dynamic_cast<Toggle*>(s.d.find("overlay/response-card/presets/Fast"))->on());
  // Its other settings are kept with these.
  s.d.press("Escape");
  next.setShown(VisualizerWindow::View::Spectrogram, false);
  CHECK(s.ctx.viewPrefs().visualizerResponse == set);
}

TEST_CASE("visualizer response: a right click and the highlight leave each other alone") {
  Stage s(1600, 900);
  s.stereo = true;
  s.track("One", 0xEF7B7B);
  s.port.store.write(0, 0.0, 8.0 * static_cast<double>(kPpq), 1, tone(-20.0f, 0.0f, 0.0f, 0.0));
  s.port.store.flush(0);
  VisualizerWindow& w = s.open({0, 0, 1200, 640});
  s.d.advance(0.5);
  const HighlightTool& tool = w.readout().tool(HighlightReadout::On::Stereo);
  // In the middle of a drag nothing opens, and the drag goes on.
  const Vec2 a = at(w.stereo(), -0.4f, 400.0f), b = at(w.stereo(), 0.4f, 3000.0f);
  s.d.move(a);
  s.d.down(a, PointerButton::Left, mod::kShift);
  s.d.move({0.5f * (a.x + b.x), 0.5f * (a.y + b.y)}, mod::kShift);
  s.d.down({0.5f * (a.x + b.x), 0.5f * (a.y + b.y)}, PointerButton::Right);
  s.d.up({0.5f * (a.x + b.x), 0.5f * (a.y + b.y)}, PointerButton::Right);
  s.d.tree().layoutNow();
  CHECK(card(s) == nullptr);
  CHECK(tool.drawing());
  s.d.move(b, mod::kShift);
  s.d.up(b, PointerButton::Left, mod::kShift);
  s.d.advance(0.2);
  REQUIRE(tool.has());
  CHECK(tool.shape().bounds().x1 == doctest::Approx(0.4).epsilon(0.02));
  const HighlightShape::Bounds bounds = tool.shape().bounds();
  // With a highlight there: inside it and beside it a right click opens the card, and the highlight stays as it is.
  for (const Vec2 where : {at(w.stereo(), 0.0f, 1000.0f), at(w.stereo(), -0.8f, 100.0f)}) {
    s.d.click(where, mod::kNone, PointerButton::Right);
    s.d.tree().layoutNow();
    REQUIRE(card(s) != nullptr);
    CHECK(tool.has());
    // Esc is the card's first (the focus is where the highlight was drawn).
    s.d.press("Escape");
    s.d.advance(0.05);
    CHECK(card(s) == nullptr);
    CHECK(tool.has());
  }
  CHECK(tool.shape().bounds() == bounds);
  // And the highlight works on.
  s.d.drag(at(w.stereo(), -0.9f, 100.0f), at(w.stereo(), -0.6f, 300.0f), 4, mod::kShift);
  CHECK(tool.shape().bounds().x1 == doctest::Approx(-0.6).epsilon(0.02));
}

TEST_CASE("visualizer response pictures" * doctest::test_suite("slow")) {
  Stage s(1600, 900);
  s.stereo = true;
  REQUIRE(s.d.enableGpu().ok());
  s.song();
  VisualizerWindow& w = s.open({150, 90, 1200, 700});
  s.bars(w, 6, 20);
  s.ctx.setStartMarker(9 * vtest::kBar);
  s.d.advance(1.0);
  (void)openCard(s, w);
  s.save("response_card");
  type(s, "floor", "-110");
  type(s, "ceiling", "-40");
  s.d.advance(0.5);
  s.save("response_range");
  s.d.press("Escape");
  w.setGeometry({0, 0, 1600, 900});
  s.d.tree().layoutNow();
  (void)openCard(s, w);
  s.save("response_wide");
}

TEST_CASE("visualizer contrast pictures" * doctest::test_suite("slow")) {
  auto each = [](Stage& s, VisualizerWindow& w, const std::string& name) {
    auto save = [&](float ceilDb, float contrast, const std::string& as) {
      VisualizerResponse r = w.stereo().response();
      r.ceilDb = ceilDb, r.contrast = contrast;
      w.stereo().setResponse(r);
      s.d.advance(0.2);
      s.save("contrast_" + name + "_" + as);
    };
    save(kCeilDb, 0.0f, "before");  // (the spectrogram's levels in a straight line: VS.2)
    for (const float contrast : {0.0f, 30.0f, 60.0f, 100.0f}) save(VisualizerResponse{}.ceilDb, contrast, std::to_string(static_cast<int>(contrast)));
  };
  {
    Stage s(1400, 760);
    s.stereo = true;
    REQUIRE(s.d.enableGpu().ok());
    s.song();
    VisualizerWindow& w = s.open({0, 0, 1400, 760});
    s.bars(w, 0, 24);
    s.ctx.setStartMarker(static_cast<Ticks>(12.5 * static_cast<double>(vtest::kBar)));
    s.d.advance(1.0);
    each(s, w, "song");
    s.ctx.setStartMarker(17 * vtest::kBar);
    s.d.advance(1.0);
    each(s, w, "song_c");
  }
  {  // Eight sources playing.
    static constexpr const char* kNames[8] = {"Kick", "Hats", "Bass", "Pad", "Keys", "Lead", "Vocal", "Snare"};
    Stage s(1400, 520);
    s.stereo = true;
    REQUIRE(s.d.enableGpu().ok());
    s.many(8);
    VisualizerWindow& w = s.open({0, 0, 1400, 520});
    w.setShown(VisualizerWindow::View::Spectrogram, false);
    s.d.setFrameRate(60.0);
    s.ctx.play();
    for (int f = 0; f < 240; ++f) {
      for (uint32_t i = 0; i < 8; ++i) {
        const auto& columns = vtest::analysed(kNames[i]).columns;
        s.port.live[i] = columns[(400 + static_cast<size_t>(f)) % columns.size()];
      }
      s.d.advance(1.0 / 60.0);
    }
    each(s, w, "eight");
  }
}
