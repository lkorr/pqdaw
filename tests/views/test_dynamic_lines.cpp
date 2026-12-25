// VS.11: dynamic bands drawn in the Visualizer (eq_lines.h, eq_brush_tool.h, tool_strip.h, visualizer_window.h), through the real
// dispatch: mouse and keys on the window over a printed song.
//   a line       Static | Dynamic for the next one and for the selected one; its Threshold comes from the sound under it, also
//                while it is being placed, and is the user's from then on; one undo step each
//   sidechain    the menu in the strip: another track's sound, and a Threshold that fits it; None again. Without anything selected the
//                strip says what the next one gets, in words that fit at every width
//   at 0 Hz      a line whose Frequency was turned to its left end hears nothing: Dynamic and the sidechain take the fixed Threshold
//   a stroke     static and dynamic ones never share a band; the Threshold of a selected one; turned static and back
//   a late one   a dynamic stroke that is still worked out: undo takes it back, an edit finishes it, and its Threshold is of the sound it
//                was painted over, whatever is shown by then
//   the strip    has room for Threshold only while Dynamic is chosen
//   the window   however low and narrow it is: the spectrogram keeps 90 px of picture, at the stereo image's cost, then the window's
//   the picture  nothing is predicted for it; pointed at, it is as strong as what the band does now (nowDb), and only then drawn again
#include <doctest/doctest.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <functional>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include "../../src/views/src/visualizer/eq_brush_tool.h"
#include "../../src/views/src/visualizer/eq_lines.h"
#include "../../src/views/src/visualizer/visualizer_window.h"
#include "pq/core/tap_ring.h"
#include "pq/document/commands.h"
#include "pq/document/edit_devices.h"
#include "pq/document/edit_eq_brush.h"
#include "pq/document/modules_eq.h"
#include "pq/document/paint_eq.h"
#include "pq/document/panel.h"
#include "pq/dsp/band_dynamics.h"
#include "visualizer_stage.h"

using namespace pq;
using namespace pq::ui;
using namespace pq::views;
using namespace pq::views::visualizer;

namespace {

constexpr double kBeat = static_cast<double>(kPpq);

struct Song : vtest::Stage {
  doc::TrackId kick, bass, pad;
  VisualizerWindow* w = nullptr;
  Song() : vtest::Stage(1300, 600) {
    kick = track("Kick", 0xEF7B7B, doc::TrackKind::Audio), bass = track("Bass", 0x4BB416, doc::TrackKind::Audio), pad = track("Pad", 0x8499F0, doc::TrackKind::Audio);
    for (VisualizerSource& s : port.list) {
      s.paint = std::make_shared<const PaintLog>(PaintLog{{1, {}}});
      vtest::print(port.store, s.source, 1, s.name, 0.0, 32.0);
    }
    w = &open({0.0f, 0.0f, 1300.0f, 420.0f});
    d.tree().layoutNow();
    w->print().setTimeView(0.0, w->print().plotRect().w / (16.0 * kBeat));
    d.advance(0.1);
  }
  Widget& control(const char* name) {
    Widget* c = w->tools().find(name);
    REQUIRE(c != nullptr);
    return *c;
  }
  void press(const char* name) { d.click(vtest::centre(control(name).rect())); }
  void only(const char* n) {
    for (size_t i = 0; i < w->legend().items().size(); ++i)
      if (w->legend().items()[i].name == n) return d.click(vtest::centre(w->legend().itemRect(i)));
    FAIL("no name " << n);
  }
  Vec2 at(double hz, double beat = 8.0) {
    return {static_cast<float>(w->print().plotRect().x + w->print().plotRect().w * beat / 16.0), w->print().yOfRow(dsp::sourceRowOf(static_cast<float>(hz)))};
  }
  doc::PaintEq eq(doc::TrackId t) const {
    const auto e = doc::paintEq(*ctx.doc(), t);
    return e ? *e : doc::PaintEq{};
  }
  doc::PaintBand line(doc::TrackId t) const {
    const doc::PaintEq e = eq(t);
    REQUIRE(e.bands.size() == 1);
    return e.bands[0];
  }
  Vec2 over(float dy) {  // the Threshold's box, moved up or down
    const Vec2 c = vtest::centre(control("threshold").rect());
    return {c.x, c.y + dy};
  }
  size_t steps() { return ctx.store().history().cursor(); }
  // What the strip says beside Dynamic.
  std::string threshold() { return dynamic_cast<DragBox&>(control("threshold")).valueText(); }
  const EqChip& sidechain() { return dynamic_cast<EqChip&>(control("listens-to")); }
  void choose(const std::string& label) {
    auto* m = dynamic_cast<Menu*>(layer->top());
    REQUIRE(m != nullptr);
    for (int32_t i = 0; i < static_cast<int32_t>(m->items().size()); ++i)
      if (m->items()[static_cast<size_t>(i)].label == label) return d.click(vtest::centre(m->itemRect(i)));
    FAIL("no item " << label);
  }
};

}  // namespace

TEST_CASE("VS.11 lines: a dynamic line gets its threshold from the sound under it, while it is placed too; then it is the user's") {
  Song s;
  s.only("Bass");
  s.press("eq-line");
  CHECK_FALSE(s.control("threshold").visible());
  s.press("dynamic");
  CHECK(s.w->tools().settings().dynamic);
  CHECK(s.control("threshold").visible());
  CHECK_FALSE(s.control("threshold").enabled());  // (no line is selected: it is set from the sound, and says so)
  CHECK(s.threshold() == "Auto");
  CHECK_FALSE(s.control("listens-to").enabled());
  CHECK(s.sidechain().text().name == "No sidechain");

  // In the bass, then drawn on into the empty top: the threshold follows until it is let go.
  const size_t before = s.steps();
  s.d.down(s.at(100.0));
  const double low = s.line(s.bass).threshold.at(0.0);
  s.d.move(s.at(2000.0));
  const double middle = s.line(s.bass).threshold.at(0.0);
  s.d.move(s.at(120.0));
  s.d.up(s.at(120.0));
  CHECK(s.steps() == before + 1);
  doc::PaintBand b = s.line(s.bass);
  MESSAGE("bass at 100 Hz: " << low << " dB, at 2 kHz: " << middle << " dB, at 120 Hz " << b.threshold.at(0.0) << " dB");
  CHECK(b.dynamic);
  CHECK(low > -40.0);
  CHECK(middle < low - 10.0);
  CHECK(std::fabs(b.threshold.at(0.0) - low) < 6.0);
  CHECK(b.gain.at(0.0) == doctest::Approx(-6.0));
  CHECK_FALSE(b.known);
  CHECK_FALSE(b.moved);
  CHECK(s.w->tools().settings().threshold == doctest::Approx(b.threshold.at(0.0)).epsilon(0.01));
  CHECK(s.control("threshold").enabled());
  CHECK(s.threshold().ends_with(" dB"));
  CHECK(s.w->tools().eq().text().info.find("dynamic bands") != std::string::npos);

  // Taken hold of again it keeps what it has; the strip's Threshold is that line's, one step.
  const double was = b.threshold.at(0.0);
  s.d.drag(s.at(120.0), s.at(900.0));
  CHECK(s.line(s.bass).threshold.at(0.0) == doctest::Approx(was));
  const size_t steps = s.steps();
  s.d.drag(vtest::centre(s.control("threshold").rect()), s.over(-30.0f));
  b = s.line(s.bass);
  CHECK(s.steps() == steps + 1);
  CHECK(b.threshold.at(0.0) > was + 1.0);
  CHECK(b.gain.at(0.0) == doctest::Approx(-6.0));
  // Static and dynamic again: its own threshold is still there.
  s.press("static");
  CHECK_FALSE(s.line(s.bass).dynamic);
  CHECK(s.line(s.bass).known);
  CHECK_FALSE(s.control("threshold").visible());
  s.press("dynamic");
  CHECK(s.line(s.bass).dynamic);
  CHECK(s.line(s.bass).threshold.at(0.0) == doctest::Approx(b.threshold.at(0.0)));
  CHECK(s.steps() == steps + 3);
  for (int i = 0; i < 5; ++i) REQUIRE(s.ctx.store().undo());
  CHECK(s.eq(s.bass).bands.empty());
}

TEST_CASE("VS.11 lines: one drawn as a static line that is turned dynamic gets its threshold from the sound; one where nothing is printed the fixed one") {
  Song s;
  s.only("Pad");
  s.press("eq-line");
  s.d.click(s.at(400.0));
  CHECK_FALSE(s.line(s.pad).dynamic);
  s.press("dynamic");
  const double t = s.line(s.pad).threshold.at(0.0);
  CHECK(s.line(s.pad).dynamic);
  CHECK(t != doctest::Approx(doc::kBandThresholdDb));
  CHECK(t < -10.0);
  s.port.store.clear(2);
  REQUIRE(s.ctx.store().undo());
  REQUIRE(s.ctx.store().undo());
  if (!s.w->tools().settings().dynamic) s.press("dynamic");  // (the strip showed the line as the undo left it)
  s.d.click(s.at(400.0));
  CHECK(s.line(s.pad).dynamic);
  CHECK(s.line(s.pad).threshold.at(0.0) == doctest::Approx(doc::kBandThresholdDb));
}

TEST_CASE("VS.11 strip: Threshold takes room only while Dynamic is chosen, and then everything is still to be had") {
  Song s;
  ToolStrip& strip = s.w->tools();
  s.press("eq-line");
  // The narrowest strip that has all in one row, on this screen.
  const auto least = [&] {
    int32_t wide = 400;
    while (strip.heightFor(wide, 1.0f) > strip.heightFor(4000, 1.0f)) ++wide;
    return wide;
  };
  const int32_t still = least();
  s.press("dynamic");
  const int32_t moving = least();
  MESSAGE("one row from " << still << " px, with Dynamic from " << moving << " px");
  CHECK(moving >= still + 100);
  s.press("static");
  CHECK(least() == still);
  // In a window in between: one row, and with Dynamic one more.
  FloatingWindow::Geometry g = s.w->geometry();
  g.w += static_cast<float>((still + moving) / 2 - strip.rect().w);
  s.w->setGeometry(g);
  s.d.tree().layoutNow();
  REQUIRE(strip.rect().w >= still);
  REQUIRE(strip.rect().w < moving);
  const int32_t row = strip.rect().h;
  const IRect button = s.control("dynamic").rect();
  s.press("dynamic");
  s.d.tree().layoutNow();
  CHECK(strip.rect().h == 2 * row);
  CHECK(s.control("dynamic").rect() == button);
  CHECK(strip.rect().bottom() <= s.w->print().rect().y);
  for (const char* n : {"find", "eq-line", "eq-brush", "eq", "static", "dynamic", "cut", "boost", "width", "threshold", "listens-to"}) {
    CAPTURE(n);
    const IRect r = s.control(n).rect();
    CHECK(r.w >= 24);
    CHECK(r.right() <= strip.rect().right());
    CHECK(r.bottom() <= strip.rect().bottom());
  }
  s.press("static");
  s.d.tree().layoutNow();
  CHECK(strip.rect().h == row);
  // However wide it is: the two buttons, and what is before them, stay under the pointer.
  for (const float wide : {VisualizerWindow::kMinW, 640.0f, 700.0f, 800.0f, 900.0f, 1000.0f, 1100.0f, 1200.0f, 1290.0f}) {
    CAPTURE(wide);
    g.w = wide;
    s.w->setGeometry(g);
    s.d.tree().layoutNow();
    std::vector<IRect> was;
    for (const char* n : {"eq-line", "eq-brush", "eq", "static", "dynamic"}) was.push_back(s.control(n).rect());
    s.press("dynamic");
    s.d.tree().layoutNow();
    size_t i = 0;
    for (const char* n : {"eq-line", "eq-brush", "eq", "static", "dynamic"}) CHECK(s.control(n).rect() == was[i++]);
    for (const char* n : {"cut", "boost", "width", "threshold", "listens-to"}) {
      CAPTURE(n);
      const IRect r = s.control(n).rect();
      CHECK(r.w >= 24);
      CHECK(r.right() <= strip.rect().right());
      CHECK(r.bottom() <= strip.rect().bottom());
    }
    CHECK(strip.rect().bottom() <= s.w->print().rect().y);
    s.press("static");
    s.d.tree().layoutNow();
  }
}

TEST_CASE("VS.11 strip: the picture stays where it is under a pointer that picks up a dynamic line, or a static one") {
  for (const float wide : {400.0f, 600.0f, 700.0f, 860.0f, 1000.0f}) {  // (at 400, 700 and 860 Threshold has a row of its own)
    CAPTURE(wide);
    Song s;
    s.only("Pad");
    FloatingWindow::Geometry g = s.w->geometry();
    g.w = wide;
    s.w->setGeometry(g);
    s.d.tree().layoutNow();
    s.press("eq-line");
    s.press("dynamic");
    s.d.click(s.at(1000.0));
    (void)s.d.press("Escape");  // (it is let go of: the strip is for the next one)
    s.press("static");
    s.d.tree().layoutNow();
    s.d.click(s.at(200.0));
    s.d.tree().layoutNow();
    REQUIRE(s.eq(s.pad).bands.size() == 2);
    const IRect was = s.w->print().rect();
    for (const double hz : {1000.0, 200.0, 1000.0}) {
      CAPTURE(hz);
      const Vec2 on = s.at(hz);
      s.d.down(on);
      s.d.tree().layoutNow();
      CHECK(s.w->print().rect() == was);
      s.d.up(on);
      s.d.click(on);
      s.d.tree().layoutNow();
      CHECK(s.w->print().rect() == was);
      CHECK(s.eq(s.pad).bands.size() == 2);  // (clicked again it is the same line, not one more beside it)
    }
    // Without the dynamic one the row goes with the next button of the strip.
    s.d.click(s.at(1000.0), mod::kNone, PointerButton::Right);
    s.d.tree().layoutNow();
    CHECK(s.w->print().rect() == was);
    s.press("eq-line");
    s.press("eq-line");
    s.d.tree().layoutNow();
    CHECK(s.w->tools().rect().h == s.w->tools().heightFor(s.w->tools().rect().w, 1.0f));
    CHECK(s.w->print().rect().y <= was.y);
  }
}

TEST_CASE("VS.13 window: the picture that is painted in never vanishes: the stereo image makes way, then the window gets higher, and both come back") {
  Song s;
  s.d.resize(1400, 900);
  s.w->setShown(VisualizerWindow::View::Stereo, true);
  int gone = 0, grown = 0, shown = 0;
  for (const float high : {VisualizerWindow::kMinH, 300.0f, 340.0f, 420.0f, 600.0f})
    for (float wide = VisualizerWindow::kMinW; wide <= 1400.0f; wide += 20.0f) {
      CAPTURE(high);
      CAPTURE(wide);
      s.w->tools().setMode(PlotMode::Find);
      // (From a wide one: in the narrowest the controls of Find need a second row (VS.39), which makes it higher; what is asked for next is no less.)
      for (const float w : {1400.0f, wide}) {
        s.w->setGeometry({20.0f, 20.0f, w, high});
        s.d.tree().layoutNow();
      }
      const auto whole = [&] {
        const IRect w = s.w->rect(), p = s.w->print().rect();
        CHECK(s.w->print().plotRect().h >= 90);
        CHECK(p.y >= s.w->tools().rect().bottom());
        CHECK(p.bottom() <= w.bottom());
        CHECK(w.bottom() <= 900);
        const bool image = s.w->stereo().visible();
        CHECK(s.w->splitter().rect().h >= (image ? 214 : 130));
        CHECK(image == (s.w->splitter().rect().h >= 214));  // (it goes only where it has to)
        if (image) CHECK(s.w->stereo().rect().h >= 80);
        else CHECK(s.w->stereo().rect().empty());
        CHECK(s.w->find("show-stereo") != nullptr);
        CHECK(static_cast<const Toggle*>(s.w->find("show-stereo"))->on());
        if (w.h > static_cast<int32_t>(high)) CHECK(s.w->print().plotRect().h == 90);  // (no higher than it has to be)
        CHECK(s.w->geometry().h == high);
        return image;
      };
      const bool before = whole();
      const int32_t height = s.w->rect().h;
      for (const PlotMode m : {PlotMode::EqLine, PlotMode::EqBrush})
        for (const bool dynamic : {false, true}) {
          s.w->tools().setMode(m);
          PaintSettings p = s.w->tools().settings();
          p.dynamic = dynamic;
          s.w->tools().setSettings(p);
          s.d.tree().layoutNow();
          const bool image = whole();
          gone += before && !image ? 1 : 0, shown += image ? 1 : 0;
          grown += s.w->rect().h > height ? 1 : 0;
        }
      s.w->tools().setMode(PlotMode::Find);
      s.d.tree().layoutNow();
      CHECK(whole() == before);
      CHECK(s.w->rect().h == height);
    }
  MESSAGE("made way " << gone << ", stayed " << shown << ", the window higher " << grown);
  CHECK(gone > 0);
  CHECK(grown > 0);
  CHECK(s.ctx.viewPrefs().visualizerStereo);
}

TEST_CASE("VS.13 window: there is no room for the stereo image: its button says so, and a window that is pulled higher has it again") {
  Song s;
  s.d.resize(1400, 900);
  s.w->setShown(VisualizerWindow::View::Stereo, true);
  s.w->setGeometry({20.0f, 20.0f, 420.0f, VisualizerWindow::kMinH});
  s.d.tree().layoutNow();
  s.press("eq-line");
  s.d.tree().layoutNow();
  s.press("dynamic");
  s.d.tree().layoutNow();
  REQUIRE(s.w->tools().settings().dynamic);
  REQUIRE_FALSE(s.w->stereo().visible());
  Toggle& button = *static_cast<Toggle*>(s.w->find("show-stereo"));
  CHECK(button.info().body.find("no room") != std::string::npos);
  s.d.click(vtest::centre(button.rect()));  // (off)
  CHECK_FALSE(button.on());
  CHECK(button.info().body.find("no room") == std::string::npos);
  s.d.click(vtest::centre(button.rect()));
  CHECK(button.on());
  CHECK_FALSE(s.w->stereo().visible());
  CHECK(s.ctx.status().find("no room") != std::string::npos);
  CHECK(s.ctx.viewPrefs().visualizerStereo);
  // Its corner pulled up as far as it goes, and down.
  const auto pull = [&](float by) {
    const IRect r = s.w->rect();
    const Vec2 grip{static_cast<float>(r.right()) - 4.0f, static_cast<float>(r.bottom()) - 4.0f};
    s.d.drag(grip, {grip.x, grip.y + by});
    s.d.tree().layoutNow();
  };
  pull(-200.0f);
  CHECK(s.w->print().plotRect().h == 90);
  CHECK(s.w->print().rect().bottom() <= s.w->rect().bottom());
  CHECK(s.w->geometry().h == VisualizerWindow::kMinH);  // (it is as low as it goes: what was asked for stays)
  const int32_t high = s.w->rect().h;
  CHECK(high > static_cast<int32_t>(VisualizerWindow::kMinH));
  s.press("find");
  s.d.tree().layoutNow();
  // (It was the least height there is. VS.39: Find has controls of its own, in so narrow a window in a second row; a dynamic line has three.)
  CHECK(s.w->rect().h == std::max(static_cast<int32_t>(VisualizerWindow::kMinH), high - static_cast<int32_t>(visualizer::ToolStrip::kH)));
  s.press("eq-line");
  s.d.tree().layoutNow();
  CHECK(s.w->rect().h == high);
  // Moved while it is higher: it stays as it is seen, as every window (FloatingWindow::geometry).
  const Vec2 title{static_cast<float>(s.w->rect().x) + 200.0f, static_cast<float>(s.w->rect().y) + 10.0f};
  s.d.drag(title, {title.x + 30.0f, title.y + 20.0f});
  s.d.tree().layoutNow();
  CHECK(s.w->rect().h == high);
  CHECK(s.w->geometry().h == static_cast<float>(high));
  s.press("find");
  s.d.tree().layoutNow();
  CHECK(s.w->rect().h == high);
  s.press("eq-line");
  s.d.tree().layoutNow();
  pull(200.0f);
  CHECK(s.w->geometry().h == static_cast<float>(s.w->rect().h));
  CHECK(s.w->stereo().visible());
  CHECK(s.w->stereo().rect().h >= 80);
  CHECK(button.info().body.find("no room") == std::string::npos);
}

TEST_CASE("VS.11 lines: it can listen to another track, with a threshold that fits that one's sound") {
  Song s;
  s.only("Bass");
  s.press("eq-line");
  s.press("dynamic");
  s.d.click(s.at(60.0));
  const doc::PaintBand own = s.line(s.bass);
  REQUIRE(own.sidechain.valid());
  const EqChip* chip = &s.sidechain();
  CHECK(chip->enabled());
  CHECK(chip->text().name == "No sidechain");
  const size_t steps = s.steps();
  s.d.click(vtest::centre(chip->rect()));
  s.choose("Kick: Pre FX");
  CHECK(s.steps() == steps + 1);
  CHECK(chip->text().name == "Kick: Pre FX");
  const std::vector<doc::WireId> in = doc::ops::crossTrackWiresInto(*s.ctx.doc(), s.ctx.deviceLibrary(), own.sidechain, doc::kMainPort);
  REQUIRE(in.size() == 1);
  CHECK(doc::ops::sourceTrackOf(*s.ctx.doc(), *doc::findWire(*s.ctx.doc(), in[0]))->id == s.kick);
  const double kick = s.line(s.bass).threshold.at(0.0);
  CHECK(kick != doctest::Approx(own.threshold.at(0.0)));
  CHECK(s.line(s.bass).dynamic);
  s.d.click(vtest::centre(chip->rect()));
  s.choose("None");
  CHECK(chip->text().name == "No sidechain");
  CHECK(doc::ops::crossTrackWiresInto(*s.ctx.doc(), s.ctx.deviceLibrary(), own.sidechain, doc::kMainPort).empty());
  CHECK(s.line(s.bass).threshold.at(0.0) == doctest::Approx(own.threshold.at(0.0)).epsilon(0.02));
  REQUIRE(s.ctx.store().undo());
  CHECK(chip->text().name == "Kick: Pre FX");
  CHECK(s.line(s.bass).threshold.at(0.0) == doctest::Approx(kick));
  // Let go of, and with the other tool in hand: the next one has neither.
  (void)s.d.press("Escape");
  CHECK_FALSE(chip->enabled());
  CHECK(chip->text().name == "No sidechain");
  CHECK(s.threshold() == "Auto");
  s.d.click(s.at(60.0));
  CHECK(chip->text().name == "Kick: Pre FX");
  s.press("eq-brush");
  if (!s.w->tools().settings().dynamic) s.press("dynamic");
  CHECK_FALSE(chip->enabled());
  CHECK(chip->text().name == "No sidechain");
  CHECK(s.threshold() == "Auto");
  // A line taken in the turned view's front edge meanwhile: the strip stays the brush's, and tells of the line once that is in hand.
  s.d.click(vtest::centre(s.w->find("turned")->rect()));
  s.w->lines().select(own.id);
  CHECK(s.threshold() == "Auto");
  s.press("eq-line");
  REQUIRE(s.w->lines().selected() == own.id);
  CHECK(chip->enabled());
  CHECK(chip->text().name == "Kick: Pre FX");
  CHECK(s.threshold().ends_with(" dB"));
  // One without a gain has no Strength; the brush has.
  doc::ops::PaintBandEdit cut;
  cut.band = own.id, cut.type = 0;
  REQUIRE(s.w->lines().edit(cut, "Low Cut"));
  REQUIRE_FALSE(doc::bandTypeHasGain(s.line(s.bass).type));
  CHECK_FALSE(s.control("cut").visible());  // (gone, not grey: the slope is in its place, VS.42)
  s.press("eq-brush");
  CHECK((s.control("cut").visible() && s.control("cut").enabled()));
}

// (Both read the band as it is: where no row of the picture hears it loudUnder ended the program.)
TEST_CASE("VS.11 lines: one whose Frequency knob is at its left end can be made dynamic and listen to another track") {
  Song s;
  s.only("Bass");
  s.press("eq-line");
  REQUIRE_FALSE(s.w->tools().settings().dynamic);
  bool was = false;
  SUBCASE("made dynamic there") {}
  SUBCASE("dynamic before") { was = true; }
  if (was) s.press("dynamic");
  s.d.click(s.at(60.0));
  const auto turn = [&](double position) {
    REQUIRE(s.ctx.store().dispatch(doc::Command{doc::SetDeviceParam{s.line(s.bass).frequency.block, std::string(doc::kValueParam), position}}).ok());
    s.d.advance(0.05);
  };
  turn(0.0);
  REQUIRE(s.line(s.bass).frequency.at(0.0) == 0.0);
  REQUIRE(s.w->lines().selected() == s.line(s.bass).id);
  if (!was) s.press("dynamic");
  REQUIRE(s.line(s.bass).dynamic);
  const double threshold = s.line(s.bass).threshold.at(0.0);  // (nothing is heard: the fixed one, or what it was)
  CHECK((threshold == doctest::Approx(doc::kBandThresholdDb)) != was);
  const auto listen = [&](const char* to) {
    s.d.click(vtest::centre(s.sidechain().rect()));
    s.choose(to);
  };
  const size_t steps = s.steps();
  listen("Kick: Pre FX");
  CHECK(s.steps() == steps + 1);
  CHECK(s.sidechain().text().name == "Kick: Pre FX");
  CHECK(s.line(s.bass).threshold.at(0.0) == doctest::Approx(threshold));
  listen("None");
  CHECK(s.sidechain().text().name == "No sidechain");
  CHECK(s.line(s.bass).threshold.at(0.0) == doctest::Approx(threshold));
  // Back where something sounds, it fits that.
  turn(doc::paintPosition(doc::BandRole::Frequency, 60.0));
  listen("Kick: Pre FX");
  CHECK(std::fabs(s.line(s.bass).threshold.at(0.0) - threshold) > 1.0);
}

TEST_CASE("VS.13 strip: what is beside Dynamic is told in whole words, at every width and scale, whatever is selected") {
  Song s;
  REQUIRE(s.d.enableGpu().ok());
  s.only("Bass");
  for (const float scale : {1.0f, 1.25f, 1.5f, 2.0f}) {
    CAPTURE(scale);
    s.d.resize(static_cast<uint32_t>(1400.0f * scale), static_cast<uint32_t>(600.0f * scale), scale);
    const auto whole = [&] {
      const PaintResources& res = s.d.resources();
      const IRect chip = s.sidechain().rect(), box = s.control("threshold").rect();
      const auto px = [&](float v) { return static_cast<int32_t>(std::lround(v * scale)); };
      CHECK(res.text->measure(res.uiFonts->small, s.sidechain().text().name) <= chip.w - px(6.0f) - px(16.0f));
      CHECK(res.text->measure(res.uiFonts->numeric, s.threshold()) <= box.w - 2 * px(4.0f));
      CHECK(chip.right() <= s.w->tools().rect().right());
      CHECK(chip.x >= box.right());
      CHECK(chip.bottom() <= s.w->print().rect().y);
    };
    for (const float wide : {static_cast<float>(VisualizerWindow::kMinW), 440.0f, 500.0f, 530.0f, 560.0f, 600.0f, 640.0f, 780.0f, 900.0f, 1100.0f, 1200.0f, 1400.0f}) {
      CAPTURE(wide);
      s.w->setGeometry({0.0f, 0.0f, wide, 420.0f});
      for (const char* tool : {"eq-line", "eq-brush"}) {
        CAPTURE(std::string(tool));
        s.w->tools().setMode(tool[3] == 'l' ? PlotMode::EqLine : PlotMode::EqBrush);
        PaintSettings p = s.w->tools().settings();
        p.dynamic = true;
        s.w->tools().setSettings(p);
        s.d.tree().layoutNow();
        REQUIRE(s.control("listens-to").visible());
        CHECK(s.sidechain().text().name == "No sidechain");
        CHECK(s.threshold() == "Auto");
        whole();
      }
      s.w->tools().setMode(PlotMode::EqLine);
      s.d.tree().layoutNow();
      s.d.click(s.at(60.0));
      s.d.tree().layoutNow();
      CHECK(s.sidechain().enabled());
      CHECK(s.sidechain().text().name == "No sidechain");
      CHECK(s.threshold().ends_with(" dB"));
      whole();
      REQUIRE(s.ctx.store().undo());
    }
  }
}

TEST_CASE("VS.11 brush: dynamic strokes have bands of their own, with the threshold of the sound under each; nothing is predicted") {
  Song s;
  s.only("Pad");
  s.press("eq-brush");
  const auto stroke = [&](double hz, double b0, double b1) {
    s.d.drag(s.at(hz, b0), s.at(hz, b1));
    s.w->brush().finish();
  };
  stroke(400.0, 1.0, 3.0);
  REQUIRE(s.w->brush().strokes().size() == 1);
  CHECK_FALSE(s.w->brush().strokes()[0].threshold().has_value());
  s.press("dynamic");
  s.d.down(s.at(400.0, 6.0));
  s.d.move(s.at(400.0, 8.0));
  CHECK(s.w->brush().painting());
  CHECK(s.w->brush().preview() == nullptr);  // (the paint is there, what it will do is not claimed)
  const size_t steps = s.steps();
  s.d.up(s.at(400.0, 8.0));
  s.w->brush().finish();
  CHECK(s.steps() == steps + 1);
  stroke(400.0, 11.0, 13.0);  // (its band is free again)
  const doc::PaintEq e = s.eq(s.pad);
  REQUIRE(e.bands.size() == 2);
  CHECK(std::count_if(e.bands.begin(), e.bands.end(), [](const doc::PaintBand& b) { return b.dynamic; }) == 1);
  REQUIRE(s.w->brush().strokes().size() == 3);
  const doc::PaintedStroke first = s.w->brush().strokes()[1];
  REQUIRE(first.threshold().has_value());
  CHECK(*first.threshold() != doctest::Approx(doc::kBandThresholdDb));
  CHECK(*first.threshold() < -10.0);

  // Selected: its Threshold in the strip; the other stroke of the same band keeps its own.
  const double other = *s.w->brush().strokes()[2].threshold();
  const auto pick = [&](double hz, double beat) {
    s.d.click(s.at(hz, beat), mod::kCtrl);
  };
  pick(400.0, 7.0);
  REQUIRE(s.w->brush().selected() != nullptr);
  CHECK(s.w->brush().selected()->same(first));
  CHECK(s.w->tools().settings().dynamic);
  CHECK(s.control("threshold").enabled());
  CHECK(s.threshold().ends_with(" dB"));
  CHECK_FALSE(s.control("listens-to").enabled());
  CHECK(s.sidechain().text().name == "No sidechain");
  {  // Its band is given a sidechain in the EQ's own panel: the strip tells that too.
    const doc::PaintEq was = s.eq(s.pad);
    const auto band = std::find_if(was.bands.begin(), was.bands.end(), [](const doc::PaintBand& b) { return b.dynamic; });
    REQUIRE(band != was.bands.end());
    std::optional<doc::Wire> kick;
    for (const doc::ops::CableSource& c : doc::ops::cableSources(*s.ctx.doc(), s.pad, band->sidechain))
      if (c.track == s.kick && !c.post) kick = c.ends;
    REQUIRE(kick.has_value());
    const auto cable = doc::ops::setCableSource(*s.ctx.doc(), s.ctx.store().ids(), s.ctx.deviceLibrary(), band->sidechain, std::string(doc::kMainPort), kick);
    REQUIRE(cable.ok());
    REQUIRE(s.ctx.store().dispatch(cable->command).ok());
    s.d.advance(0.05);
    REQUIRE(s.w->brush().selected() != nullptr);
    CHECK(s.sidechain().text().name == "Kick: Pre FX");
    CHECK_FALSE(s.sidechain().enabled());
    // The next stroke is promised none, and has none: it takes another band. The first one, moved, still hears the kick.
    (void)s.d.press("Escape");
    if (s.w->brush().selected() != nullptr) (void)s.d.press("Escape");
    REQUIRE(s.w->brush().selected() == nullptr);
    CHECK(s.sidechain().text().name == "No sidechain");
    const size_t steps2 = s.steps();
    stroke(1500.0, 6.0, 8.0);
    CHECK(s.steps() == steps2 + 1);
    CHECK(s.eq(s.pad).bands.size() == 3);
    pick(1500.0, 7.0);
    REQUIRE(s.w->brush().selected() != nullptr);
    CHECK(s.w->brush().selected()->parts[0].band != band->id);
    CHECK(s.sidechain().text().name == "No sidechain");
    s.d.drag(s.at(400.0, 7.0), s.at(700.0, 7.0), 4, mod::kCtrl);
    CHECK(s.steps() == steps2 + 2);
    REQUIRE(s.w->brush().selected() != nullptr);
    CHECK(s.sidechain().text().name == "Kick: Pre FX");
    for (int i = 0; i < 3; ++i) REQUIRE(s.ctx.store().undo());
    s.d.advance(0.05);
    REQUIRE(s.eq(s.pad).bands.size() == 2);
    pick(400.0, 7.0);
    REQUIRE(s.w->brush().selected() != nullptr);
    CHECK(s.sidechain().text().name == "No sidechain");
  }
  const size_t now = s.steps();
  s.d.drag(vtest::centre(s.control("threshold").rect()), s.over(-40.0f));
  CHECK(s.steps() == now + 1);
  REQUIRE(s.w->brush().strokes().size() == 3);
  CHECK(*s.w->brush().strokes()[1].threshold() > *first.threshold() + 1.0);
  CHECK(*s.w->brush().strokes()[2].threshold() == doctest::Approx(other).epsilon(0.01));
  CHECK(s.w->brush().selected() != nullptr);
  // Static: into the static band, which is free there.
  s.press("static");
  REQUIRE(s.w->brush().strokes().size() == 3);
  CHECK_FALSE(s.w->brush().strokes()[1].threshold().has_value());
  CHECK(s.w->brush().strokes()[1].db() == doctest::Approx(first.db()).epsilon(0.01));
  CHECK(s.eq(s.pad).bands.size() == 2);
  REQUIRE(s.w->brush().selected() != nullptr);
  CHECK(s.w->brush().selected()->same(s.w->brush().strokes()[1]));
}

TEST_CASE("VS.15 brush: behind a Track Delay a dynamic stroke's threshold is of the sound it was painted over") {
  std::optional<double> loud;
  for (const double late : {0.0, 0.5, -0.5}) {  // seconds: a beat
    CAPTURE(late);
    Song s;
    const uint32_t source = s.port.byName("Pad")->source;
    // A tone that is loud for a beat in every four.
    for (int k = 0; k < 8; ++k)
      for (int beat = 0; beat < 4; ++beat) {
        dsp::SourceColumn c;
        c.silent = false;
        c.power[static_cast<size_t>(dsp::sourceRowOf(400.0f))] = beat == 2 ? 1e-2f : 1e-5f;
        s.port.store.write(source, (4.0 * k + beat) * kBeat, (4.0 * k + beat + 1.0) * kBeat, 1, c);
      }
    s.port.store.flush(source);
    s.port.byName("Pad")->late = late;
    s.port.changed();
    s.only("Pad");
    s.press("eq-brush");
    s.press("dynamic");
    s.d.drag(s.at(400.0, 6.4), s.at(400.0, 6.6));
    s.w->brush().finish();
    REQUIRE(s.w->brush().strokes().size() == 1);
    REQUIRE(s.w->brush().strokes()[0].threshold().has_value());
    const double t = *s.w->brush().strokes()[0].threshold();
    if (!loud) loud = t;
    CHECK(t == doctest::Approx(*loud).epsilon(0.01));
    CHECK(t > -30.0);
  }
}

TEST_CASE("VS.11 brush: a dynamic stroke that waits is a late edit, and its threshold is of the sound it was painted over") {
  Song s;
  s.only("Bass");
  s.press("eq-brush");
  s.press("dynamic");
  EqBrushTool& brush = s.w->brush();
  const auto paint = [&](double turnMs) {
    brush.turnMs = turnMs;
    s.d.drag(s.at(100.0, 2.0), s.at(100.0, 6.0));
  };
  paint(std::numeric_limits<double>::infinity());
  REQUIRE(brush.strokes().size() == 1);
  REQUIRE(brush.strokes()[0].threshold().has_value());
  const double was = *brush.strokes()[0].threshold();
  CHECK(was != doctest::Approx(doc::kBandThresholdDb));
  REQUIRE(s.ctx.store().undo());
  const size_t steps = s.steps();
  // Undone before it is there: nothing of it was in the document.
  paint(0.0);
  REQUIRE(brush.waiting() == 1);
  CHECK(s.eq(s.bass).bands.empty());
  CHECK(s.ctx.store().undoLabel() == "EQ Brush");
  REQUIRE(s.ctx.store().undo());
  CHECK(brush.waiting() == 0);
  CHECK(s.steps() == steps);
  // The next edit finds it done.
  paint(0.0);
  REQUIRE(brush.waiting() == 1);
  REQUIRE(s.ctx.store().dispatch(doc::SetTrackVolume{s.pad, -3.0f}).ok());
  CHECK(brush.waiting() == 0);
  CHECK(s.steps() == steps + 2);
  REQUIRE(brush.strokes().size() == 1);
  CHECK(brush.strokes()[0].threshold().value_or(0.0) == doctest::Approx(was).epsilon(0.001));
  REQUIRE(s.ctx.store().undo());
  REQUIRE(s.ctx.store().undo());
  // Another track is shown by the time it lands.
  paint(0.0);
  REQUIRE(brush.waiting() == 1);
  s.w->drawOn(s.pad, {});
  REQUIRE(brush.waiting() == 1);
  s.d.advance(0.1);
  brush.finish();
  CHECK(s.eq(s.pad).bands.empty());
  const std::vector<doc::PaintedStroke> strokes = doc::paintedStrokes(s.eq(s.bass));
  REQUIRE(strokes.size() == 1);
  CHECK(strokes[0].threshold().value_or(0.0) == doctest::Approx(was).epsilon(0.001));
}

TEST_CASE("VS.11 picture: a dynamic line is as strong as what its band does at the moment") {
  Song s;
  const auto ring = std::make_shared<TapRing>(4, 65536, 4096);
  s.ctx.setAnalysisSource([](doc::DeviceId) -> std::shared_ptr<TapRing> { return nullptr; }, 48000.0);
  s.ctx.setSignalTapSource([&](doc::DeviceId, std::string_view path) -> std::shared_ptr<TapRing> {
    return path == doc::tapPath(doc::ElementTap::Signal, doc::kBandShareOutput) ? ring : nullptr;
  });
  s.only("Bass");
  s.press("eq-line");
  PaintSettings twelve = s.w->tools().settings();
  twelve.strength = 12.0;
  s.w->tools().setSettings(twelve);
  s.d.click(s.at(3000.0));
  CHECK_FALSE(s.w->bands().following());
  CHECK_FALSE(ring->wanted());
  s.press("dynamic");
  CHECK(s.w->bands().following());
  s.d.advance(0.1);
  CHECK(ring->wanted());
  s.d.press({key::kEscape});  // (nothing selected, nothing under the pointer)
  s.d.move(s.at(100.0));
  const auto play = [&](float share) {
    std::vector<float> beat(4800), v(4800, share), zero(4800);
    for (size_t i = 0; i < beat.size(); ++i) beat[i] = 0.0f;
    const float* ch[4] = {beat.data(), zero.data(), v.data(), v.data()};
    for (size_t at = 0; at < beat.size(); at += 480) {
      const float* c[4] = {ch[0] + at, ch[1] + at, ch[2] + at, ch[3] + at};
      ring->write(c, 4, 480);
    }
    for (int i = 0; i < 40; ++i) {
      s.d.advance(1.0 / 60.0);
      if (std::fabs(s.w->bands().now(s.line(s.bass).id) - dsp::bandDynamicsGainDb(static_cast<double>(share), -12.0)) < 0.05) break;
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
  };
  s.d.click(vtest::centre(s.w->find("marks")->rect()));  // (off: with them the picture says when it did how much, eq_marks.h)
  s.d.move(s.at(3000.0));  // (VS.37: only one that is pointed at or selected is drawn)
  const Vec2 p = s.at(3150.0, 3.0);  // (in the line's band, not on it; nothing sounds there)
  const auto light = [&] {
    const Image i = s.picture();
    const uint8_t* c = i.pixel(static_cast<uint32_t>(p.x), static_cast<uint32_t>(p.y));
    return c[2] - c[0];
  };
  play(0.0f);
  CHECK(s.w->bands().now(s.line(s.bass).id) == doctest::Approx(0.0));
  const int rest = light();
  play(1.0f);
  CHECK(static_cast<double>(s.w->bands().now(s.line(s.bass).id)) == doctest::Approx(-12.0).epsilon(0.01));
  const int full = light();
  CHECK(full > rest + 5);
  play(0.0f);
  CHECK(light() == rest);
  s.d.move(s.at(100.0));
  const int gone = light();
  play(1.0f);
  CHECK(light() == gone);  // (nor is it drawn when nothing points at it, however much it does)
  s.d.click(s.at(3000.0));
  s.press("static");
  CHECK_FALSE(s.w->bands().following());
  s.d.advance(0.1);
  CHECK_FALSE(ring->wanted());
}
