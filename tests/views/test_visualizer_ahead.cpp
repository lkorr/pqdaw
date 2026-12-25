// VS.48 (docs/plans/VS.md): one stretch of the song in Flat, 3D, Front and on the ways between them (print_pane.h, turn_view.h), what moves it and what does
// not; and VS.23, "Ahead": what lies after the playhead.
//   one stretch   in every frame of every way it is the same one, by the same rules flat and turned: pages, Follow Playhead, a loop that has room, one that has
//                 none, a loop that is switched on, moved, switched off; under a held button nothing slides or turns a page; who scrolls has it
//   a loop        nothing moves where it goes back, only what is printed anew is uploaded, and the land is what it is without a loop
//   the way       between Flat and the land (VS.38): in no frame darker than both of its ends, no step out of line; by the buttons and by hand, forth and back
//   Ahead         comes and goes evenly, flat and turned; nothing is guessed; a pass shows nothing of the one before it up to now
//   the front edge  the EQ in it lies still under a hand and goes on with now after that; with now elsewhere in the song it is at the near end
//   the hand      by real dispatch: a stroke and a highlight after now, over a loop's end, and while the song jumps
// "visualizer ahead pictures" (slow) leaves visualizer_ahead_*.png in the working directory for a person to look at.

#include <doctest/doctest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "../../src/views/src/visualizer/highlight_readout.h"
#include "pq/document/panel.h"
#include "pq/ui/overlay.h"
#include "pq/ui/test_driver.h"
#include "pq/views/fake_transport.h"
#include "pq/views/visualizer.h"
#include "visualizer_turned.h"

using namespace pq;
using namespace pq::ui;
using namespace pq::views;
using namespace pq::views::visualizer;
using pq::dsp::PrintStore;
using pq::views::vtest::apart;
using pq::views::vtest::kBar;
using pq::views::vtest::Turned;

namespace {

constexpr double kB = static_cast<double>(kBar), kC = static_cast<double>(PrintStore::kColumnTicks);

// It plays, in a loop if there is one, as the engine does: at its end it goes back to its beginning.
struct Rounds : Turned {
  static constexpr double kStep = 1.0 / 120.0;  // bars a frame
  double at = 0.0, a = 0.0, b = 0.0;
  explicit Rounds(uint32_t w = 1000, uint32_t h = 560) : Turned(w, h) {}
  // The two tracks, printed in bars [0, printed), bars 4 to 12 in view, turned.
  void open(double printed = 16.0, const char* alone_ = nullptr) {
    for (const auto& [name, rgb] : {std::pair{"Pad", 0x8499F0u}, std::pair{"Bass", 0x4BB416u}}) {
      (void)track(name, rgb, doc::TrackKind::Audio);
      port.list.back().paint = std::make_shared<const PaintLog>(PaintLog{PaintState{1, {}}});
      vtest::print(port.store, port.list.back().source, 1, name, 0.0, 4.0 * printed);
    }
    show(4, 12);
    if (alone_ != nullptr) alone(alone_);
    to("turned");
  }
  void loop(double bar0, double bar1) {
    a = bar0, b = bar1;
    doc::LoopRegion l;
    if (bar1 > bar0) l.start = static_cast<Ticks>(bar0 * kB), l.end = static_cast<Ticks>(bar1 * kB), l.enabled = true;
    REQUIRE(ctx.store().dispatch(doc::SetLoop{l}).ok());
  }
  void tell(double bar) { transport.setPlayheadTick(static_cast<Ticks>(bar * kB)); }
  bool step() {  // a frame; true: it went back
    at += kStep;
    const bool back = b > a && at >= b && at - kStep < b;
    if (back) at -= b - a;
    tell(at);
    d.advance(1.0 / 60.0);
    return back;
  }
  void frames(int n) {
    for (int i = 0; i < n; ++i) {
      (void)step();
      if (i % 8 == 0) REQUIRE(d.render().ok());
    }
    REQUIRE(d.render().ok());
  }
  void play(double bar0, double bars) {
    at = bar0;
    tell(at);
    ctx.play();
    frames(static_cast<int>(std::lround(bars / kStep)));
  }
  PrintPane& pane() const { return w->print(); }
  std::pair<double, double> box() const { return {turn().window().t0, turn().window().t1}; }
  double origin() const { return pane().originTick() / kB; }  // bars
  double px() const { return 1.0 / (pane().devicePxPerTick() * kB); }  // bars
  float depth(double tick) const { return static_cast<float>(2.0 * (tick - turn().window().t0) / (turn().window().t1 - turn().window().t0) - 1.0); }
  double slice() const { return pane().picture().columnTicks() * static_cast<double>(turn().sliceColumns()); }
  // How high the land is there over its floor, across.
  std::array<float, 48> heights(double tick) const {
    std::array<float, 48> out;
    for (size_t i = 0; i < out.size(); ++i) out[i] = turn().ground().cloth(-0.97f + 1.94f * static_cast<float>(i) / 47.0f, depth(tick)) + turn::kHeight;
    return out;
  }
  // How light it is there, and which of the picture's columns lies there: of its rows, between the two around it.
  std::pair<float, float> light(double bar) const {
    const auto rows = turn().rows();
    const auto looks = turn().looks();
    const float T = depth(bar * kB);
    for (size_t i = 1; i < rows.size(); ++i)
      if (rows[i].T >= T && rows[i].T > rows[i - 1].T) {
        const float t = std::clamp((T - rows[i - 1].T) / (rows[i].T - rows[i - 1].T), 0.0f, 1.0f);
        return {looks[i - 1].alpha + (looks[i].alpha - looks[i - 1].alpha) * t, looks[i - 1].column + (looks[i].column - looks[i - 1].column) * t};
      }
    return {};
  }
  // The land at those bars: its heights, its light, and its colours' place (a column is 0.05); how far another one is from it.
  std::vector<float> land(std::span<const double> bars) const {
    std::vector<float> out;
    for (const double bar : bars) {
      const auto h = heights(bar * kB);
      out.insert(out.end(), h.begin(), h.end());
      const auto [bright, column] = light(bar);
      out.push_back(bright), out.push_back(0.05f * column);
    }
    return out;
  }
  static double apartOf(std::span<const float> x, std::span<const float> y) {
    REQUIRE(x.size() == y.size());
    double most = 0.0;
    for (size_t i = 0; i < x.size(); ++i) most = std::max(most, std::fabs(static_cast<double>(x[i]) - static_cast<double>(y[i])));
    return most;
  }
  float highest(double bar) const {
    const auto h = heights(bar * kB);
    return *std::max_element(h.begin(), h.end());
  }
  // Is a place of the song in sight?
  std::optional<Vec2> seen(double tick, double hz) const {
    const float F = turn().across().at(static_cast<double>(dsp::sourceRowOf(static_cast<float>(hz)))), T = depth(tick);
    const Vec2 p = turn().projector()(F, turn().ground().cloth(F, T), T);
    const auto under = turn().ground().under(p);
    return under && std::fabs(under->T - T) < 0.01f && std::fabs(under->F - F) < 0.01f ? std::optional(p) : std::nullopt;
  }
  // … the first frequency that is, there; flat they all are.
  std::pair<Vec2, double> place(double bar) const {
    for (double hz = 300.0; hz < 3000.0; hz *= 1.02)
      if (const auto p = turn().on() ? seen(bar * kB, hz) : std::optional(flatAt(bar * kB, hz))) return {*p, hz};
    FAIL("nothing is in sight there");
    return {};
  }
  // Where a pointer that was pressed there has to go for that place.
  Vec2 led(Vec2 press, double bar, double hz) { return turn().on() ? vtest::ledTo(*this, press, bar * kB, hz) : flatAt(bar * kB, hz); }
};

// An EQ that is another one at the end of bars 8 … 10 than at their beginning.
void paintedOn(Rounds& s) {
  s.to("flat");
  s.w->tools().setMode(PlotMode::EqBrush);
  const auto stroke = [&](double from, double to, double hz, double db, bool boost) {
    s.brushOf(db, 34.0, 0.5, boost);
    s.d.down(s.flatAt(from * kB, hz));
    for (int i = 1; i <= 16; ++i) s.d.move(s.flatAt((from + (to - from) * i / 16.0) * kB, hz));
    s.d.up(s.flatAt(to * kB, hz));
    s.landed();
  };
  stroke(8.0, 8.7, 500.0, 9.0, true);
  stroke(9.2, 10.0, 500.0, 12.0, false);
  stroke(9.6, 10.5, 3000.0, 6.0, true);
  s.w->tools().setMode(PlotMode::Find);
  s.to("turned");
}

double heardAt(const Rounds& s, double bar, double hz) {
  double db = 0.0;
  const auto e = doc::paintEq(*s.ctx.doc(), s.w->target());
  if (!e) return 0.0;
  for (const doc::PaintBand& b : e->bands) db += doc::bellDb(b.frequency.at(bar * kB), b.q.at(bar * kB), b.gain.at(bar * kB), hz);
  return db;
}


// How bright it is, 0 … 255.
double lightOf(const Image& a, const IRect& r) {
  double sum = 0.0;
  for (int32_t y = r.y; y < r.bottom(); ++y)
    for (int32_t x = r.x; x < r.right(); ++x)
      for (uint32_t k = 0; k < 3; ++k) sum += a.rgba[(static_cast<size_t>(y) * a.width + static_cast<size_t>(x)) * 4 + k];
  return sum / (3.0 * r.w * r.h);
}

}  // namespace

// ---- one stretch -----------------------------------------------------------------------------------------------------------------

TEST_CASE("VS.48 visualizer: Flat, 3D, Front and the ways between them show one stretch of the song, and a loop in it moves nothing") {
  for (const bool runs : {false, true}) {
    CAPTURE(runs);
    Rounds s(700, 420);
    s.open();
    s.pane().setRuns(runs);
    s.loop(8.0, 10.0);
    s.play(8.5, 0.2);
    const double origin = s.pane().originTick(), shown = s.box().second - s.box().first;
    int elsewhere = 0, turned = 0, back = 0, frames = 0;
    for (const char* to : {"front", "turned", "flat", "turned", "front", "flat"}) {
      s.press(to);
      for (int i = 0; i < 70; ++i, ++frames) {
        back += s.step() ? 1 : 0;
        elsewhere += s.pane().originTick() == origin ? 0 : 1;
        if (!s.turn().on()) continue;
        ++turned;
        elsewhere += s.box().first == origin && s.box().second - s.box().first == shown ? 0 : 1;
      }
      REQUIRE(s.d.render().ok());
    }
    CHECK(elsewhere == 0);
    CHECK(back >= 1);
    CHECK(turned > 250);
    s.ctx.togglePlay();
    s.settle();
    CHECK(s.pane().originTick() == origin);
  }
}

namespace {
// How it is played, and where the stretch is in each frame (bars).
struct Way {
  const char* name;
  bool runs, ahead;
  double from;
  std::array<double, 2> loop;
  int frames;
  std::function<void(Rounds&, int)> act = {};
};
std::vector<double> wentBy(const Way& w, const char* mode, std::vector<double>* now = nullptr) {
  Rounds s(700, 420);
  s.open();
  s.to(mode);
  s.pane().setRuns(w.runs), s.pane().setAhead(w.ahead);
  s.loop(w.loop[0], w.loop[1]);
  s.at = w.from;
  s.tell(s.at);
  s.ctx.play();
  std::vector<double> out;
  for (int i = 0; i < w.frames; ++i) {
    if (w.act) w.act(s, i);
    (void)s.step();
    if (i % 16 == 0) REQUIRE(s.d.render().ok());
    if (s.turn().on()) CHECK(s.turn().window().t0 == s.pane().originTick());
    out.push_back(s.origin());
    if (now != nullptr) now->push_back(s.at);
  }
  s.ctx.togglePlay();
  return out;
}
int movesOf(const std::vector<double>& way, size_t from = 1) {
  int n = 0;
  for (size_t i = std::max<size_t>(from, 1); i < way.size(); ++i) n += way[i] != way[i - 1] ? 1 : 0;
  return n;
}
}  // namespace

TEST_CASE("VS.48 visualizer: the stretch goes the same way flat and turned: pages, and Follow Playhead") {
  // (from bars 4 to 12)
  const auto loop = [](double a, double b, int at) { return [=](Rounds& s, int i) { if (i == at) s.loop(a, b); }; };
  const std::vector<Way> ways{
      {"in place", false, true, 11.0, {0.0, 0.0}, 200},
      {"in place, a loop in view", false, true, 9.5, {8.0, 10.0}, 300},
      {"in place, into a loop that has room", false, true, 11.0, {10.0, 14.0}, 700},
      {"in place, a loop that has none", false, true, 11.0, {3.0, 13.0}, 400},
      {"it runs", true, true, 8.5, {0.0, 0.0}, 300},
      {"it runs, without Ahead", true, false, 11.0, {0.0, 0.0}, 300},
      {"it runs into a loop that has room", true, true, 12.0, {14.0, 18.0}, 900},
      {"it runs, a loop that has none", true, true, 11.5, {3.0, 13.0}, 500},
      {"it runs, a loop is switched on round it", true, true, 14.0, {0.0, 0.0}, 200, loop(9.0, 16.0, 60)},
      {"it stands round a loop that is switched off", true, true, 14.5, {14.0, 16.0}, 400, loop(0.0, 0.0, 60)},
      {"it runs, and is put on a little", true, true, 8.5, {0.0, 0.0}, 300, [](Rounds& s, int i) { if (i == 200) s.at += 1.5; }},
  };
  for (const Way& w : ways) {
    CAPTURE(std::string(w.name));
    std::vector<double> now;
    const std::vector<double> flat = wentBy(w, "flat", &now), turned = wentBy(w, "turned"), front = wentBy(w, "front");
    double off = 0.0, step = 0.0;
    const double px = 8.0 / 640.0;  // bars, about
    for (size_t i = 3; i + 3 < flat.size(); ++i) {
      for (const std::vector<double>* other : {&turned, &front}) {  // (who looks first in a frame is another one)
        double least = 1e9;
        for (size_t k = i - 2; k < i + 2; ++k) {
          const double to = (*other)[i], lo = std::min(flat[k], flat[k + 1]), hi = std::max(flat[k], flat[k + 1]);
          least = std::min({least, std::fabs(to - flat[k]), std::fabs(to - flat[k + 1])});
          if (hi - lo < 0.25 && to > lo && to < hi) least = 0.0;  // (a slide that began between two of these frames lies between them; a page does not)
        }
        off = std::max(off, least);
      }
      step = std::max(step, std::fabs(turned[i] - turned[i - 1]));
    }
    const std::string name = w.name;
    MESSAGE(name << ": flat and turned are at most " << off / px << " px apart; it moves by up to " << step << " bars a frame, in " << movesOf(turned) << " of " << w.frames << "; at the end it is at " << turned.back() << ", now at " << now.back());
    CHECK(off < 2.0 * px);
    if (name == "in place") {
      CHECK(movesOf(turned) == 1);
      CHECK(turned.back() == doctest::Approx(12.0).epsilon(0.002));
    }
    if (name == "in place, a loop in view") CHECK(movesOf(turned) == 0);
    if (name == "in place, into a loop that has room") {
      CHECK(movesOf(turned) == 1);
      CHECK(turned.back() == doctest::Approx(10.0));
    }
    if (name == "in place, a loop that has none") CHECK(movesOf(turned) == 2);  // (a page, and back)
    if (name.starts_with("it runs") && w.loop[1] == 0.0 && !w.act) {
      // Now comes to its place by itself, and stays there.
      CHECK(step < 1.6 * Rounds::kStep);
      for (size_t i = 150; i < turned.size(); ++i) CHECK(now[i] - turned[i] == doctest::Approx(w.ahead ? 8.0 * 2.0 / 3.0 : 8.0).epsilon(0.004));
    }
    if (name == "it runs into a loop that has room") {
      CHECK(step < 0.25);
      CHECK(movesOf(turned, 480) == 0);  // (it is round twice from there on)
      CHECK(turned.back() <= 14.0);
      CHECK(turned.back() + 8.0 >= 18.0 - 1e-6);
    }
    if (name == "it runs, a loop is switched on round it") {
      CHECK(turned.back() == doctest::Approx(9.0));
      CHECK(step < 0.25);  // (it slides)
      CHECK(movesOf(turned, 100) == 0);
    }
    if (name == "it runs, and is put on a little") {
      CHECK(step < 0.25);  // (it slides)
      CHECK(now.back() - turned.back() == doctest::Approx(8.0 * 2.0 / 3.0).epsilon(0.004));
    }
    if (name == "it stands round a loop that is switched off") {
      CHECK(step < 0.25);
      CHECK(now.back() - turned.back() == doctest::Approx(8.0 * 2.0 / 3.0).epsilon(0.004));
    }
  }
}

TEST_CASE("VS.48 visualizer: a page that is turned comes in from the playhead on, over some frames, flat and turned") {
  for (const std::string mode : {"flat", "turned"}) {
    CAPTURE(std::string(mode));
    Rounds s(1400, 700);
    s.many(16);
    const auto print = [&](double from, double to) {  // (as many() did)
      for (const VisualizerSource& x : s.port.list) vtest::print(s.port.store, x.source, 1, x.name.substr(0, x.name.find(' ')), 4.0 * from, 4.0 * to, true, x.source < 8 ? 0 : 23, x.source < 8 ? 1.0f : 0.4f), s.port.store.follow(x.source);
    };
    print(16.0, 24.0);
    s.show(4, 12);
    s.to(mode.c_str());
    s.play(11.6, 0.3);
    const PrintPicture& picture = s.pane().picture();
    const double origin = s.pane().originTick(), wide = s.pane().tickAtX(static_cast<float>(s.pane().plotRect().right())) - origin;
    const double all = wide / picture.columnTicks();
    uint64_t columns = 0, slices = 0;  // the most of a frame
    int coming = 0, back = 0, looked = 0, uneven = 0;
    double to = 0.0, done = s.at - 0.07;
    for (int i = 0; i < 60; ++i) {
      // (What the song plays is printed meanwhile, right behind now: what lies between there and the page's end is not made again for that.)
      print(done, s.at - 0.07);
      done = s.at - 0.07;
      const auto one = [&](auto&& draw) {  // (a frame each: that of the clock's next tick, and that of the picture that is taken)
        const uint64_t composed = picture.stats().columns, uploaded = s.turn().terrain().slicesUploaded();
        draw();
        if (s.pane().originTick() != origin) columns = std::max(columns, picture.stats().columns - composed), slices = std::max(slices, s.turn().terrain().slicesUploaded() - uploaded);
      };
      s.at += Rounds::kStep, s.tell(s.at);
      one([&] { s.d.advance(1.0 / 144.0); });
      std::optional<Image> img;
      one([&] {
        auto is = s.d.render();
        REQUIRE(is.ok());
        img = std::move(*is);
      });
      if (s.pane().originTick() == origin) continue;
      const TickSpan there = picture.there();
      const double ends = mode == "flat" ? std::min(there.to, s.pane().originTick() + wide) : s.box().first + wide * 0.5 * (static_cast<double>(s.turn().rows().back().T) + 1.0);
      if (ends > s.pane().originTick() + 0.999 * wide) continue;
      ++coming;
      back += ends > std::exchange(to, ends) && there.from <= s.pane().originTick() ? 0 : 1;
      if (mode != "flat") continue;
      // What is still to come is the ground, not "never printed".
      const auto x = static_cast<size_t>(s.pane().xOfTick(there.to)) + 3;
      const IRect r = s.pane().plotRect();
      const auto at = [&](size_t px, int32_t py) { return img->rgba.data() + (static_cast<size_t>(py) * img->width + px) * 4; };
      for (const int32_t py : {r.y + r.h / 3, r.y + r.h / 2, r.y + 2 * r.h / 3})
        for (size_t px = x + 1; px < static_cast<size_t>(r.right()); ++px) ++looked, uneven += std::equal(at(px, py), at(px, py) + 3, at(px - 1, py)) ? 0 : 1;
    }
    MESSAGE(mode << ": " << all << " columns in view; a page took some " << 2 * (coming + 1) << " frames, the longest " << columns << " columns and " << slices << " slices");
    CHECK(s.pane().originTick() == doctest::Approx(12.0 * kB).epsilon(0.002));
    CHECK(coming >= 2);
    CHECK(coming <= 20);
    CHECK(back == 0);
    CHECK(uneven <= looked / 10);  // (the lines of the beats)
    CHECK(static_cast<double>(columns) < 0.25 * all);
    if (mode != "flat") CHECK(slices < 110);  // (the live curves of 16 tracks and what was printed meanwhile are some)
    CHECK(picture.there().to == TickSpan::all().to);
    if (mode != "flat") CHECK(s.turn().rows().back().T == doctest::Approx(1.0).epsilon(0.002));
  }
}

TEST_CASE("VS.48 visualizer: put far on with Follow Playhead the song's new place comes in over some frames, as a page does") {
  for (const std::string mode : {"flat", "turned"}) {
    CAPTURE(std::string(mode));
    Rounds s(1400, 700);
    s.many(16);
    for (const VisualizerSource& x : s.port.list) vtest::print(s.port.store, x.source, 1, x.name.substr(0, x.name.find(' ')), 64.0, 104.0, true, x.source < 8 ? 0 : 23, x.source < 8 ? 1.0f : 0.4f), s.port.store.follow(x.source);
    s.show(4, 12);
    s.to(mode.c_str());
    s.pane().setRuns(true);
    s.play(8.0, 0.3);
    const PrintPicture& picture = s.pane().picture();
    const double wide = s.pane().tickAtX(static_cast<float>(s.pane().plotRect().right())) - s.pane().originTick(), all = wide / picture.columnTicks();
    uint64_t columns = 0, slices = 0;  // the most of a frame
    s.at += 12.0;
    int coming = 0;
    for (int i = 0; i < 80; ++i) {
      s.at += Rounds::kStep, s.tell(s.at);
      for (const bool drawn : {false, true}) {
        const uint64_t composed = picture.stats().columns, uploaded = s.turn().terrain().slicesUploaded();
        if (drawn) REQUIRE(s.d.render().ok());
        else s.d.advance(1.0 / 144.0);
        columns = std::max(columns, picture.stats().columns - composed), slices = std::max(slices, s.turn().terrain().slicesUploaded() - uploaded);
      }
      coming += picture.comes() ? 1 : 0;
    }
    MESSAGE(mode << ": " << all << " columns in view, the longest frame composed " << columns << " and uploaded " << slices << " slices; it came in for " << coming << " steps");
    CHECK(s.at - s.origin() == doctest::Approx(wide / kB * 2.0 / 3.0).epsilon(0.004));
    CHECK(coming >= 2);
    CHECK_FALSE(picture.comes());
    CHECK(static_cast<double>(columns) < 0.25 * all);
    if (mode != "flat") {
      CHECK(slices < 110);
      CHECK(s.turn().rows().back().T == doctest::Approx(1.0).epsilon(0.002));
    }
    s.ctx.togglePlay();
  }
}

// While the view follows the playhead a zoom is about that; else, or with the playhead scrolled out of view, about the place under the pointer.
TEST_CASE("VS.48 visualizer: Ctrl + wheel is about the playhead with Follow Playhead, running and in a loop that stands; else about the pointer") {
  for (const std::string mode : {"flat", "turned", "front"}) {
    CAPTURE(std::string(mode));
    Rounds s(900, 500);
    s.open(24.0, "Pad");
    s.to(mode.c_str());
    s.pane().setRuns(true);
    s.play(14.0, 0.5);
    const auto wide = [&] { return s.pane().tickAtX(static_cast<float>(s.pane().plotRect().right())) - s.pane().originTick(); };
    const auto share = [&] { return (static_cast<double>(*s.pane().playhead()) - s.pane().originTick()) / wide(); };  // where the playhead is
    // A place of the song that is in sight, away from the playhead and from both ends.
    const auto somewhere = [&]() -> std::pair<Vec2, double> {
      if (mode == "front") return {s.middle(), 0.0};
      for (const double at : {0.85, 0.9, 0.8, 0.3, 0.25, 0.2, 0.4, 0.15}) {
        const double tick = s.pane().originTick() + at * wide();
        if (std::fabs(at - share()) < 0.12) continue;
        for (double hz = 300.0; hz < 3000.0; hz *= 1.02)
          if (const auto p = s.turn().on() ? s.seen(tick, hz) : std::optional(s.flatAt(tick, hz))) return {*p, tick};
      }
      FAIL("nothing is in sight");
      return {};
    };
    const auto notches = [&](float by, int n) {  // how far the playhead was moved by one, at most
      double most = 0.0;
      for (int i = 0; i < n; ++i) {
        const Vec2 p = somewhere().first;
        const double was = share(), zoom = s.pane().pxPerTick();
        s.d.wheel(p, by, 0.0f, mod::kCtrl);
        CHECK((by > 0.0f ? s.pane().pxPerTick() > zoom : s.pane().pxPerTick() < zoom));
        most = std::max(most, std::fabs(share() - was));
        (void)s.step();
        REQUIRE(s.d.render().ok());
      }
      return most;
    };
    for (const float by : {1.0f, -1.0f}) {
      CHECK(notches(by, 4) < 0.004);
      CHECK(share() == doctest::Approx(2.0 / 3.0).epsilon(0.01));
    }
    s.loop(s.at - 1.0, s.at + 2.0);
    s.frames(60);
    const double stood = s.origin();
    s.frames(10);
    REQUIRE(s.origin() == stood);  // (it fits)
    CHECK(notches(1.0f, 3) < 0.004);
    s.loop(0.0, 0.0);
    s.frames(120);
    if (mode == "front") continue;  // (there is no time to point at)
    const auto pointer = [&](const char* when) {
      CAPTURE(std::string(when));
      const auto [p, tick] = somewhere();
      const float x = s.pane().xOfTick(tick);
      const double zoom = s.pane().pxPerTick();
      s.d.wheel(p, 1.0f, 0.0f, mod::kCtrl);
      CHECK(s.pane().pxPerTick() > zoom);
      CHECK(std::fabs(s.pane().xOfTick(tick) - x) < 3.0f);
      s.d.wheel(p, -1.0f, 0.0f, mod::kCtrl);
    };
    s.d.wheel(s.middle(), 30.0f, 0.0f, mod::kShift);
    s.frames(2);
    REQUIRE(share() > 1.0);
    pointer("the playhead is out of view");
    s.pane().setRuns(false);
    s.bars(*s.w, s.at - 4.0, s.at + 4.0);
    s.frames(30);
    pointer("in place");
    s.pane().setRuns(true);
    s.ctx.togglePlay();
    s.settle(0.3);
    pointer("it is stopped");
  }
}

TEST_CASE("VS.48 visualizer: Follow Playhead waits for a hand, and who scrolls has the picture") {
  for (const char* mode : {"flat", "turned"}) {
    CAPTURE(std::string(mode));
    Rounds s(900, 500);
    s.open(24.0, "Pad");
    s.to(mode);
    s.pane().setRuns(true);
    s.w->tools().setMode(PlotMode::EqBrush);
    s.brushOf(6.0, 20.0, 0.5);
    s.play(14.0, 0.5);  // it runs: now is at two thirds
    const double wide = 8.0;
    CHECK(s.at - s.origin() == doctest::Approx(wide * 2.0 / 3.0).epsilon(0.004));
    // A button is held, and a loop is switched on that wants it somewhere else: nothing slides from under the hand.
    const Vec2 p = s.place(s.at + 1.0).first;
    s.d.move(p), s.d.down(p);
    const double was = s.origin();
    s.loop(s.origin() - 1.0, s.at + 1.0);
    int slid = 0;
    for (int i = 0; i < 60; ++i) (void)s.step(), slid += s.origin() != was ? 1 : 0;
    CHECK(slid == 0);
    s.d.up(p);
    double last = s.origin();
    double most = 0.0;
    for (int i = 0; i < 40; ++i) (void)s.step(), most = std::max(most, std::fabs(s.origin() - last)), last = s.origin();
    CHECK(s.origin() == doctest::Approx(s.a));
    CHECK(most > 0.0);
    CHECK(most < 0.15);
    s.landed();
    // Its brace is dragged: the same, a slide for all of it.
    s.loop(0.0, 0.0);
    s.frames(120);
    // The wheel takes it away. While now is out of view it stays there; else it comes back a little after the last notch.
    for (const float by : {-2.0f, 30.0f}) {
      CAPTURE(by);
      const double before = s.origin();
      s.d.wheel(s.middle(), by, 0.0f, mod::kShift);
      s.d.advance(0.02);
      const double there = s.origin();
      CHECK((by < 0.0f ? there > before : there < before));
      s.frames(24);
      CHECK(s.origin() == there);
      s.frames(180);
      if (by < 0.0f) CHECK(s.at - s.origin() == doctest::Approx(wide * 2.0 / 3.0).epsilon(0.02));
      else CHECK(s.origin() == there);
    }
    s.ctx.togglePlay();
  }
}

// ---- a loop ----------------------------------------------------------------------------------------------------------------------

TEST_CASE("VS.48 visualizer: where a loop goes back nothing of the land is another one, and only what is printed anew is uploaded") {
  Rounds s(900, 520);
  s.open();
  s.loop(8.0, 10.0);
  constexpr double kLate = 0.07;  // bars the analysis takes
  double done = 8.0;
  const auto print = [&](double bar) {
    for (const VisualizerSource& x : s.port.list) vtest::print(s.port.store, x.source, 1, x.name, 4.0 * done, 4.0 * bar), s.port.store.follow(x.source);
    done = bar;
  };
  const auto step = [&] {
    const bool back = s.step();
    const double to = s.at - kLate < 8.0 ? s.at - kLate + 2.0 : s.at - kLate;
    if (to < done - 1.0) print(10.0), done = 8.0;
    if (to > done) print(to);
    return back;
  };
  s.at = 8.0, s.tell(8.0);
  s.ctx.play();
  while (!step()) {}  // (one round: from here on it is there)
  while (s.at < 8.5) (void)step();
  const auto& terrain = s.turn().terrain();
  const uint64_t slices = terrain.slicesUploaded(), columns = s.pane().picture().stats().columns;
  uint64_t lives = 0, most = 0;
  int rounds = 0;
  double off = 0.0;
  std::vector<double> bars;  // (not right after now, where it is darker)
  for (double bar = 4.3; bar < 9.8; bar += 0.1)
    if (bar < 7.8 || bar > 9.2) bars.push_back(bar);
  REQUIRE(s.d.render().ok());
  std::vector<float> was = s.land(bars);
  // … and all that is seen, at the same places of two rounds: the wall stands where it stood.
  std::vector<std::pair<double, Image>> seen;
  double apart = 0.0;
  int looked = 0;
  const auto lies = s.box();
  while (rounds < 2 || s.at < 8.5) {
    const uint64_t sent = terrain.slicesUploaded();
    const bool back = step();
    REQUIRE(s.d.render().ok());
    std::vector<float> is = s.land(bars);
    const uint64_t live = 3;  // (the wall and the two tracks' lines in it, once a frame)
    lives += live, most = std::max(most, terrain.slicesUploaded() - sent - std::min(live, terrain.slicesUploaded() - sent));
    if (back) ++rounds, off = std::max(off, Rounds::apartOf(was, is));
    if (rounds == 0 && s.at > 9.0 && seen.size() < 4) seen.push_back({s.at, *s.d.render()});
    if (rounds == 1)
      for (const auto& [at, then] : seen)
        if (std::fabs(at - s.at) < 1e-6) ++looked, apart = std::max(apart, vtest::apart(then, *s.d.render(), s.pane().plotRect()).second);
    was = std::move(is);
  }
  CHECK(s.box() == lies);
  const double lines = 4.0 * kB / s.slice(), sent = static_cast<double>(terrain.slicesUploaded() - slices - lives), made = static_cast<double>(s.pane().picture().stats().columns - columns);
  MESSAGE("two rounds of " << lines / 2.0 << " slices: " << sent << " uploaded, at most " << most << " in a frame; " << made << " columns composed of " << 4.0 * kB / s.pane().picture().columnTicks() << "; the land where it goes back is off by " << off << ", the picture from round to round by " << apart << " of 255");
  CHECK(sent <= 1.25 * lines + 8.0);
  CHECK(most <= 8);
  CHECK(off < 0.02);
  CHECK(looked == 4);
  CHECK(apart < 1.0);
  s.ctx.togglePlay();
}

TEST_CASE("VS.48 visualizer: a playhead that is told a little late or a little early goes round as well") {
  for (const int early : {0, 1, 400}) {
    CAPTURE(early);
    Rounds s;
    s.open();
    s.loop(8.0, 10.0);
    s.play(9.0, 0.9);
    const auto tell = [&](double tick) {
      s.transport.setPlayheadTick(static_cast<Ticks>(tick));
      s.d.advance(1.0 / 60.0);
    };
    const auto lies = s.box();
    tell(10.0 * kB - 700.0);
    if (early != 0) {
      tell(10.0 * kB + early - 1.0);
      CHECK(s.turn().window().now == 10.0 * kB - 1.0);  // (it is not over it before it goes back)
    }
    tell(8.0 * kB + 900.0);
    CHECK(s.turn().window().now == 8.0 * kB + 900.0);
    CHECK(s.box() == lies);
    // From the front it goes on: what is over is the older the further it is back round the loop.
    s.to("front");
    s.play(9.9, 0.3);
    const auto rows = s.turn().rows();
    const auto looks = s.turn().looks();
    REQUIRE(s.turn().frontRow() + 1 == rows.size());
    for (size_t i = 1; i + 1 < rows.size(); ++i) CHECK(looks[i].alpha >= looks[i - 1].alpha - 1e-3f);
    s.ctx.togglePlay();
  }
}

TEST_CASE("visualizer ahead: the land in a loop is what it is without one, behind now and after it") {
  Rounds plain;
  plain.open();
  plain.play(11.5, 0.3);
  for (const auto& [from, to] : {std::pair{8.0, 11.0}, std::pair{5.0, 7.0}})
    for (const bool ahead : {true, false}) {
      CAPTURE(from); CAPTURE(ahead);
      Rounds s;
      s.open();
      s.loop(from, to);
      s.pane().setAhead(ahead);
      s.play(to - 0.5, 0.5 + 2.4 * (to - from));
      REQUIRE(s.box() == plain.box());
      CHECK(s.slice() == plain.slice());
      int behind = 0, after = 0;
      double worst = 0.0;
      for (double bar = 4.1; bar < 11.4; bar += 0.13) {
        if (std::fabs(bar - s.at) * kB < 2.5 * s.slice() || (bar > to - 0.1 && !ahead)) continue;
        const auto is = s.heights(bar * kB), was = plain.heights(bar * kB);
        for (size_t i = 0; i < is.size(); ++i) worst = std::max(worst, std::fabs(static_cast<double>(is[i]) - static_cast<double>(was[i])));
        ++(bar < s.at ? behind : after);
      }
      CHECK(behind > 10);
      CHECK(after > 5);  // (without Ahead what the loop has played is there up to its end)
      CHECK(worst < 0.02);
      const auto rows = s.turn().rows();
      for (size_t i = 1; i < rows.size(); ++i) CHECK(rows[i].T >= rows[i - 1].T);
      CHECK(rows.front().T == doctest::Approx(-1.0));
      CHECK(rows.back().T == doctest::Approx(ahead ? 1.0f : s.depth(to * kB)).epsilon(1e-3));
      s.ctx.togglePlay();
    }
  plain.ctx.togglePlay();
}

// VS.25: the plane is what it is there without a loop, slice by slice.
TEST_CASE("visualizer ahead: the plane lies over what was played and over what comes") {
  Rounds plain(1000, 589);
  plain.open(16.0, "Pad");
  paintedOn(plain);
  plain.play(11.5, 0.3);
  const EqPlane& there = plain.turn().eqPlane();
  Rounds s(1000, 589);
  s.open(16.0, "Pad");
  paintedOn(s);
  s.loop(8.0, 10.0);
  s.play(9.5, 0.5 + 2.0 + 1.3);
  const EqPlane& plane = s.turn().eqPlane();
  REQUIRE(plane.frame().each == there.frame().each);
  REQUIRE(s.turn().stand().there == 1.0f);
  CHECK(s.turn().stand().perDb == plain.turn().stand().perDb);
  int compared = 0, high = 0, after = 0;
  for (const EqPlane::Part& p : plane.frame().parts)
    for (int64_t n = p.first; n <= p.last; ++n) {
      const std::span<const float> is = plane.at(n), was = there.at(n);
      REQUIRE(!is.empty());
      if (was.empty()) continue;  // (now is there)
      CHECK(std::equal(is.begin(), is.end(), was.begin()));
      ++compared;
      if (std::any_of(is.begin(), is.end(), [](float db) { return std::fabs(db) > 5.0f; })) ++high, after += static_cast<double>(n) * plane.frame().each > s.turn().window().now ? 1 : 0;
    }
  CHECK(compared > 250);
  CHECK(high > 40);
  CHECK(after > 10);
  // A rib on every bar, wherever now is.
  for (double bar = 5.0; bar < 12.0; bar += 1.0)
    CHECK(std::any_of(plane.ribs().begin(), plane.ribs().end(), [&](const TerrainRow& r) { return std::fabs(r.T - s.depth(bar * kB)) < 1e-4f; }));
  s.ctx.togglePlay(), plain.ctx.togglePlay();
}

TEST_CASE("visualizer ahead: what a dynamic band has just done at a loop's end is in the plane, also when now has gone back") {
  struct Pumping final : BandMotion {
    uint64_t stamped = 1;
    doc::DeviceId band;
    double from = 0.0, to = 0.0;  // the song's ticks where it did it
    size_t at(uint32_t, double tick, std::span<BandMove> out) const override {
      out[0] = {band, tick >= from && tick < to ? -9.0f : 0.0f};
      return band.valid() ? 1 : 0;
    }
    uint64_t stamp() const noexcept override { return stamped; }
  } m;
  Rounds s;
  s.open(16.0, "Pad");
  m.band = s.bell("Pad", 1000.0, -9.0, 1.5);
  s.dynamic(s.w->target().track, m.band, -9.0);
  s.turn().setMotion(&m);
  s.loop(8.0, 10.0);
  s.play(9.5, 0.5 + 0.03);
  const EqPlane& plane = s.turn().eqPlane();
  const double each = plane.frame().each;
  const auto deep = [&](double song) {  // in all the places where it lies: the least
    float least = 0.0f;
    int n = 0;
    for (const EqPlane::Part& p : plane.frame().parts)
      if (const auto k = static_cast<int64_t>(std::floor(song / each)); k >= p.first && k <= p.last)
        if (const auto db = plane.at(k); !db.empty()) least = std::min(least, *std::min_element(db.begin(), db.end())), ++n;
    REQUIRE(n > 0);
    return least;
  };
  CHECK(deep(9.98 * kB) == 0.0f);
  m.from = 9.96 * kB, m.to = 10.0 * kB, ++m.stamped;  // it worked at the loop's end; that is told a little later
  s.frames(1);
  CHECK(deep(9.98 * kB) < -6.0f);
  CHECK(deep(9.90 * kB) == 0.0f);
  CHECK(deep(9.0 * kB) == 0.0f);
}

// VS.30: while a pass is played the store has the one before it from the place on that the analysis has come to.
TEST_CASE("visualizer ahead: a pass that is silent shows nothing of the one before it, at the front edge and behind it") {
  for (const char* mode : {"turned", "front"})
    for (const bool ahead : {false, true}) {
      CAPTURE(std::string(mode));
      CAPTURE(ahead);
      Rounds s;
      s.open();  // (both tracks sound, everywhere)
      s.loop(8.0, 10.0);
      s.pane().setAhead(ahead);
      s.to(mode);
      constexpr double kLate = 0.07;  // bars the analysis takes
      double done = 8.0;
      bool silent = false;
      const auto print = [&](double bar) {
        for (const VisualizerSource& x : s.port.list) {
          if (silent) s.port.store.write(x.source, done * kB, bar * kB, 1, dsp::SourceColumn{});
          else vtest::print(s.port.store, x.source, 1, x.name, 4.0 * done, 4.0 * bar);
          s.port.store.follow(x.source);
        }
        done = bar;
      };
      const auto step = [&] {
        s.frames(1);
        const double to = s.at - kLate < 8.0 ? s.at - kLate + 2.0 : s.at - kLate;
        if (to < done - 1.0) print(10.0), done = 8.0;
        if (to > done) print(to);
      };
      const auto edge = [&] { return *std::max_element(s.turn().nowHeights().begin(), s.turn().nowHeights().end()); };
      s.at = 8.0;
      s.transport.setPlayheadTick(static_cast<Ticks>(8.0 * kB));
      s.ctx.play();
      s.frames(9);
      done = 8.0;
      int without = 0;
      while (s.at < 9.9) {
        step();
        if (s.at > 8.2) without += edge() > 0 ? 0 : 1;
      }
      CHECK(without == 0);
      while (s.at > 9.0) step();
      while (s.at < 8.5) step();
      silent = true;  // (the clip is switched off)
      while (s.at < 9.9) step();
      while (s.at > 9.0) step();
      // (at the loop's beginning the land falls away from what sounds in the bar before it: it lies beside it)
      const double first = 8.0 + (static_cast<double>(LandEase::reach(s.turn().sliceColumns())) * s.pane().picture().columnTicks() + s.slice()) / kB;
      int frames = 0, loud = 0, land = 0, before = 0;
      while (s.at < 9.95) {
        step();
        const double now = s.turn().window().now;
        ++frames, loud += edge() > 0 ? 1 : 0;
        if (s.turn().mode() == TurnMode::Front) continue;
        if (s.at < first + kLate + s.slice() / kB) continue;  // (until then the last whole slice is one that looks back to before the loop, and it falls from there to now)
        for (double bar = first; bar < s.at - 0.02; bar += 0.05) land += s.highest(bar) > 1e-3f ? 1 : 0;
        if (s.at < 8.3) continue;
        // What was analysed ends a little before now. From there on the picture has the pass before: the land's last strip is not in its colours.
        const auto rows = s.turn().rows();
        const auto looks = s.turn().looks();
        size_t k = 1;
        while (k + 1 < rows.size() && rows[k].T < s.depth(now) - 1e-5f) ++k;
        const double column = s.w->print().picture().columnTicks(), box = s.turn().window().t1 - s.turn().window().t0;
        const double past = 0.5 * static_cast<double>(rows[k].T - rows[k - 1].T) * box / column - static_cast<double>(looks[k].column - looks[k - 1].column);  // columns
        before += past < 0.8 * kLate * kB / column ? 1 : 0;
      }
      CHECK(frames > 150);
      CHECK(loud == 0);
      CHECK(land == 0);
      CHECK(before == 0);
      s.ctx.togglePlay();
    }
}

TEST_CASE("visualizer ahead: nothing is guessed: where nothing was printed is the floor; without a loop what an earlier pass has printed is there") {
  for (const bool loops : {true, false}) {
    CAPTURE(loops);
    Rounds s;
    s.open(10.0);  // printed so far: ten bars
    if (loops) s.loop(6.0, 12.0);
    s.play(8.0, 0.5);
    CHECK(s.highest(9.0) > 0.2f);
    CHECK(s.highest(9.8) > 0.2f);
    CHECK(s.highest(10.2) < 1e-3f);
    CHECK(s.highest(11.0) < 1e-3f);
    // It is printed as it is played: there at once.
    for (const VisualizerSource& x : s.port.list) vtest::print(s.port.store, x.source, 1, x.name, 40.0, 48.0);
    s.at = 9.9;
    s.frames(30);
    CHECK(s.highest(10.05) > 0.2f);
    s.ctx.togglePlay();
  }
}

TEST_CASE("visualizer ahead: what is printed late at the end of a loop is there at once when now has gone back") {
  Rounds s;
  s.open(3.6);
  s.bars(*s.w, 0, 8);
  s.loop(0.0, 4.0);
  s.play(3.0, 1.05);  // just over its end
  CHECK(s.highest(3.95) < 0.01f);
  for (const VisualizerSource& x : s.port.list) vtest::print(s.port.store, x.source, 1, x.name, 14.4, 16.0);
  s.frames(3);
  CHECK(s.highest(3.95) > 0.2f);
  s.ctx.togglePlay();
}

// ---- the way between Flat and the land (VS.38) -----------------------------------------------------------------------------------

namespace {

// 21 pictures of a way: by its button all of it, by hand the 12 degrees before Flat, on which it changes.
std::vector<Image> wayOf(Rounds& s, bool toFlat, bool hand) {
  std::vector<Image> out;
  const auto shot = [&] { out.push_back(*s.d.render()); };
  const auto on = [&](double seconds) {
    if (s.transport.playhead().playing) {
      s.at += seconds * 60.0 * Rounds::kStep;
      if (s.b > s.a && s.at >= s.b) s.at -= s.b - s.a;
      s.tell(s.at);
    }
    s.d.advance(seconds);
  };
  if (!hand) {
    shot();
    s.press(toFlat ? "flat" : "turned");
    s.d.leave();
    for (int i = 0; i < 20; ++i) on(TurnView::kTurnSeconds / 20.0), shot();
    return out;
  }
  const float px = s.d.tree().scale() / TurnView::kTurn;
  Vec2 p = s.middle();
  const auto by = [&](float yaw, float pitch) { p.x += yaw * px, p.y += pitch * px, s.d.move(p); };
  s.d.move(p), s.d.down(p, PointerButton::Right);
  if (toFlat) by(78.0f - s.turn().pose().yaw, 78.0f - s.turn().pose().pitch), on(0.02);
  shot();
  for (int i = 0; i < 20; ++i) by(toFlat ? 0.65f : -0.65f, toFlat ? 0.65f : -0.65f), on(0.025), shot();
  s.d.up(p, PointerButton::Right);
  return out;
}

void ways(bool playing, bool ahead, bool hand) {
  CAPTURE(playing); CAPTURE(ahead); CAPTURE(hand);
  Rounds s(700, 420);
  s.open(16.0, hand ? "Pad" : nullptr);
  s.pane().setAhead(ahead);
  s.to("flat");
  if (hand) (void)s.bell("Pad", 700.0, 9.0), s.hold(PlotMode::EqLine);  // (a line that lies over all of it goes along)
  s.loop(10.0, 12.0);
  if (playing) s.play(11.6, 0.8);
  else s.ctx.setStartMarker(static_cast<Ticks>(10.4 * kB)), s.at = 10.4;
  s.settle();
  const IRect r = s.pane().rect();
  const double origin = s.pane().originTick();
  for (const bool back : {false, true}) {
    CAPTURE(back);
    if (back) s.settle();
    const std::vector<Image> is = wayOf(s, back, hand);
    REQUIRE(is.size() == 21);
    std::vector<double> light, step;
    for (size_t i = 0; i < is.size(); ++i) {
      light.push_back(lightOf(is[i], r));
      if (i > 0) step.push_back(apart(is[i - 1], is[i], r).second);
    }
    const double least = *std::min_element(light.begin(), light.end()), ends = std::min(light.front(), light.back());
    double jump = 0.0;  // over the larger one of its neighbours
    for (size_t i = 1; i + 1 < step.size(); ++i) jump = std::max(jump, step[i] / (std::max(step[i - 1], step[i + 1]) + 1.0));
    MESSAGE(std::string(playing ? "playing" : "stopped") << (ahead ? ", Ahead" : "") << (hand ? ", by hand" : "") << (back ? ", back" : "") << ": light " << light.front() << " to " << light.back() << ", at least " << least << "; a step at most " << *std::max_element(step.begin(), step.end())
            << ", " << jump << " of those beside it");
    CHECK(least > 0.85 * ends);
    CHECK(jump < 1.6);
    CHECK(s.pane().originTick() == origin);
  }
  if (playing) s.ctx.togglePlay();
}

}  // namespace

TEST_CASE("visualizer ahead: on the way between Flat and the land nothing goes dark and nothing jumps") {
  for (const bool hand : {false, true}) ways(true, true, hand);
}
TEST_CASE("visualizer ahead: all of those ways" * doctest::test_suite("slow")) {
  for (const bool playing : {false, true})
    for (const bool ahead : {false, true})
      for (const bool hand : {false, true})
        if (!(playing && ahead)) ways(playing, ahead, hand);
}

// ---- Ahead -----------------------------------------------------------------------------------------------------------------------

TEST_CASE("visualizer ahead: the switch: what lies after now comes and goes evenly, flat and turned, and it is remembered") {
  Rounds s;
  s.open();
  const auto* b = dynamic_cast<const Toggle*>(s.pane().find("ahead"));
  const auto* runs = dynamic_cast<const Toggle*>(s.pane().find("follow-playhead"));
  REQUIRE(b != nullptr);
  REQUIRE(runs != nullptr);
  CHECK(b->visible()); CHECK(b->on()); CHECK(runs->visible()); CHECK_FALSE(runs->on());
  // Apart from each other and from Tilt, in one row.
  const Widget* tilt = s.turn().find("tilt");
  REQUIRE(tilt != nullptr);
  CHECK(tilt->rect().right() < runs->rect().x);
  CHECK(runs->rect().right() < b->rect().x);
  CHECK(tilt->rect().y == b->rect().y);
  s.loop(8.0, 11.0);
  s.play(9.0, 0.5);
  const auto lies = s.box();
  CHECK(s.highest(10.5) > 0.2f);
  CHECK(s.turn().rows().back().T == doctest::Approx(1.0));
  const IRect plot = s.pane().plotRect();
  // How bright the flat picture is after now, to the end of the loop.
  const auto after = [&] {
    const auto x = static_cast<int32_t>(s.pane().xOfTick((s.at + 0.1) * kB)), x1 = static_cast<int32_t>(s.pane().xOfTick(11.0 * kB));
    return lightOf(*s.d.render(), {x, plot.y + plot.h / 4, x1 - x, plot.h / 2});
  };
  for (const char* mode : {"turned", "flat"}) {
    CAPTURE(std::string(mode));
    s.to(mode);
    const bool flat = !s.turn().on();
    while (s.at > 9.5) s.frames(1);
    const double lit = flat ? after() : 0.0;
    s.press("ahead");
    CHECK_FALSE(s.ctx.viewPrefs().visualizerAhead);
    float was = 1.0f;
    for (int i = 0; i < 24; ++i) {
      s.frames(1);
      const float is = s.pane().later();
      CHECK(is <= was);
      CHECK(was - is < 0.13f);
      was = is;
    }
    CHECK(was == 0.0f);
    if (flat) CHECK(after() < 0.35 * lit);
    else CHECK(s.turn().frontRow() + 1 == s.turn().rows().size());
    CHECK(s.pane().originTick() == lies.first);
    // Stopped all of it is there; and with it again.
    s.ctx.togglePlay();
    s.settle(0.5);
    CHECK(s.pane().later() == 1.0f);
    s.play(8.5, 0.5);
    CHECK(s.pane().later() == 0.0f);
    s.press("ahead");
    s.frames(24);
    CHECK(s.pane().later() == 1.0f);
    CHECK(s.ctx.viewPrefs().visualizerAhead);
    if (flat) CHECK(after() > 0.7 * lit);
  }
  s.to("front");
  CHECK_FALSE(b->visible());
  CHECK_FALSE(runs->visible());
  s.to("turned");
  CHECK(b->visible());
  s.press("follow-playhead");
  CHECK(s.ctx.viewPrefs().visualizerRuns);
  s.press("follow-playhead");
  CHECK_FALSE(s.ctx.viewPrefs().visualizerRuns);
  s.ctx.togglePlay();
}

TEST_CASE("VS.48 visualizer: without Ahead what a loop has played stands when it goes back, flat and turned; put elsewhere what comes goes") {
  for (const std::string mode : {"flat", "turned"}) {
    CAPTURE(std::string(mode));
    Rounds s;
    s.open();
    s.to(mode.c_str());
    s.pane().setAhead(false);
    s.loop(6.0, 10.0);
    const IRect plot = s.pane().plotRect();
    const auto part = [&](double bar0, double bar1) {
      const auto x = static_cast<int32_t>(s.pane().xOfTick(bar0 * kB)), x1 = static_cast<int32_t>(s.pane().xOfTick(bar1 * kB));
      return IRect{x, plot.y + plot.h / 4, x1 - x, plot.h / 2};
    };
    const auto picture = [&] {
      auto img = s.d.render();
      REQUIRE(img.ok());
      return std::move(*img);
    };
    // How much two pictures differ between those bars; how much of the last one is there.
    const auto differ = [&](const Image& a, const Image& b, double bar0, double bar1) {
      double sum = 0.0;
      const IRect r = part(bar0, bar1);
      for (int32_t y = r.y; y < r.bottom(); ++y)
        for (int32_t x = r.x; x < r.right(); ++x)
          for (size_t k = 0; k < 3; ++k) {
            const size_t at = (static_cast<size_t>(y) * a.width + static_cast<size_t>(x)) * 4 + k;
            sum += std::abs(int{a.rgba[at]} - int{b.rgba[at]});
          }
      return sum / (3.0 * r.w * r.h);
    };
    const auto last = [&] { return (s.box().first + (s.box().second - s.box().first) * 0.5 * (static_cast<double>(s.turn().rows().back().T) + 1.0)) / kB; };  // the land's end, bars
    s.play(8.0, 1.97);  // (from the middle of the loop on)
    CHECK(s.pane().later() == 0.0f);
    if (mode != "flat") CHECK(last() == doctest::Approx(s.at).epsilon(0.002));
    const Image before = picture();
    std::vector<double> bars;  // (what lies up to a bar after now is darker: here, once it has gone back, from bar 6 to 7.4)
    for (double bar = 4.3; bar < 9.8; bar += 0.1)
      if (bar < 5.9 || bar > 7.5) bars.push_back(bar);
    const std::vector<float> lay = mode != "flat" ? s.land(bars) : std::vector<float>{};
    while (!s.step()) {}
    double most = 0.0, land = 0.0;
    for (int i = 0; i < 40; ++i) {  // … a third of a bar, half a second and more
      const Image now = picture();
      if (mode == "flat") most = std::max(most, differ(before, now, 7.0, 9.8));
      else land = std::max(land, Rounds::apartOf(lay, s.land(bars)));
      if (mode != "flat") CHECK(last() == doctest::Approx(10.0).epsilon(0.002));
      (void)s.step();
    }
    const Image after = picture();
    MESSAGE(mode << ": after the loop has gone back what was played is another one by up to " << most << " of 255 in the picture, " << land << " of 1 on the land");
    CHECK(most < 1.0);
    CHECK(land < 0.02);
    if (mode == "flat") {
      CHECK(lightOf(after, part(7.0, 9.8)) > 10.0);
      CHECK(lightOf(after, part(10.1, 11.9)) < 0.35 * lightOf(after, part(7.0, 9.8)));  // it was never played
    }
    // The third round is as the second.
    while (!s.step()) {}
    CHECK(s.pane().stands() == doctest::Approx(10.0 * kB));
    // Out of the loop and back: what comes goes, in a while, and nothing else is seen meanwhile.
    s.loop(0.0, 0.0);
    s.at = 10.5;
    s.frames(4);
    s.at = 7.0, s.tell(s.at);
    for (int i = 0; i < 20 && s.pane().stands() > 7.5 * kB; ++i) s.d.advance(1.0 / 144.0);
    REQUIRE(s.pane().stands() < 7.5 * kB);
    const Image put = picture();  // (the very frame in which it is there)
    CHECK(s.pane().later() > 0.8f);
    CHECK(s.pane().goes() < 10.7 * kB);
    if (mode != "flat") CHECK(last() < s.pane().goes() / kB + 0.02);
    else CHECK(lightOf(put, part(11.0, 11.9)) < 0.35 * lightOf(after, part(7.0, 9.8)));
    s.frames(30);
    CHECK(s.pane().later() == 0.0f);
    CHECK(s.pane().stands() == doctest::Approx(s.at * kB).epsilon(0.001));
    if (mode != "flat") CHECK(last() == doctest::Approx(s.at).epsilon(0.002));
    else CHECK(lightOf(picture(), part(7.6, 9.8)) < 0.35 * lightOf(after, part(7.6, 9.8)));
    if (mode == "flat") {  // the pointer names nobody there, either
      const auto named = [&](double bar) {
        size_t names = 0;
        for (double hz = 300.0; hz < 3000.0; hz *= 1.2) {
          s.d.move(s.flatAt(bar * kB, hz));
          const auto& lines = s.pane().pointerLines();
          REQUIRE_FALSE(lines.empty());  // (the frequency and the bar)
          names = std::max(names, static_cast<size_t>(std::count_if(lines.begin(), lines.end(), [](const PointerLine& l) { return l.swatch != 0; })));
        }
        return names;
      };
      CHECK(named(5.0) > 0);
      CHECK(named(9.0) == 0);
      s.d.leave();
    }
    // It plays on past where it was then: what it has just played is there, what comes is not.
    s.at = 10.4;
    s.frames(60);
    REQUIRE(s.pane().stands() > s.pane().goes());
    if (mode != "flat") {
      CHECK(last() == doctest::Approx(s.at).epsilon(0.002));
    } else {
      const Image on = picture();
      CHECK(lightOf(on, part(10.6, 10.85)) > 0.5 * lightOf(after, part(7.0, 9.8)));
      CHECK(lightOf(on, part(11.1, 11.9)) < 0.35 * lightOf(after, part(7.0, 9.8)));
    }
    s.ctx.togglePlay();
  }
}

TEST_CASE("VS.48 visualizer: without Ahead the flat picture has no hatching and no yellow line where nothing is seen") {
  Rounds s;
  s.open(10.0);
  s.to("flat");
  for (VisualizerSource& x : s.port.list) x.revision = 2;  // (an edit since)
  s.port.changed();
  s.settle();
  s.play(8.0, 0.2);
  const IRect plot = s.pane().plotRect();
  const auto xOf = [&](double bar) { return static_cast<int32_t>(s.pane().xOfTick(bar * kB)); };
  const auto look = [&](bool ahead) {  // how light bars 10.3 … 11.7 are, where nothing was printed; how yellow it is along the top, at bars 5 and 9.5
    s.pane().setAhead(ahead);
    s.frames(30);
    const auto img = s.d.render();
    REQUIRE(img.ok());
    std::array<double, 3> out{lightOf(*img, {xOf(10.3), plot.y + plot.h / 4, xOf(11.7) - xOf(10.3), plot.h / 2})};
    for (const size_t i : {size_t{1}, size_t{2}}) {
      const uint8_t* p = img->rgba.data() + (static_cast<size_t>(plot.y) * img->width + static_cast<size_t>(xOf(i == 1 ? 5.0 : 9.5) + 3)) * 4;
      out[i] = static_cast<double>(p[0]) - static_cast<double>(p[2]);
    }
    return out;
  };
  const auto with = look(true), without = look(false);
  MESSAGE("never printed: " << with[0] << " with Ahead, " << without[0] << " without; the line: " << with[1] << ", " << with[2] << " and " << without[1] << ", " << without[2]);
  CHECK(with[0] > without[0] + 5.0);
  CHECK(with[1] > 80.0);
  CHECK(with[2] > 80.0);
  CHECK(without[1] > 80.0);
  CHECK(without[2] < 20.0);
  s.ctx.togglePlay();
}

TEST_CASE("VS.48 visualizer: what comes in asks for frames until it is there, and for none where nothing is to be drawn") {
  for (const bool empty : {true, false}) {
    CAPTURE(empty);
    Rounds s;
    if (empty) s.show(4, 12), s.to("turned");
    else s.open();
    for (const bool on : {false, true}) {
      s.pane().setAhead(on);
      s.settle(1.5);
      const uint64_t frames = s.turn().frames();
      for (int i = 0; i < 30; ++i) {
        s.d.advance(1.0 / 60.0);
        REQUIRE(s.d.render().ok());
      }
      CHECK(s.turn().frames() == frames);
    }
  }
}

TEST_CASE("visualizer ahead: what the window writes of itself is what its buttons show") {
  Rounds s;
  s.open();
  ViewPrefs p = s.ctx.viewPrefs();
  p.visualizerAhead = false, p.visualizerRuns = true;  // (another project's window, whose settings come over with the tab)
  s.ctx.setViewPrefs(p);
  s.press("summed");
  CHECK(s.pane().ahead() == s.ctx.viewPrefs().visualizerAhead);
  CHECK(s.pane().runs() == s.ctx.viewPrefs().visualizerRuns);
}

// ---- the front edge --------------------------------------------------------------------------------------------------------------

TEST_CASE("VS.48 visualizer: the EQ at now lies still under a hand, and goes on with now when it has let go") {
  Rounds s;
  s.open(16.0, "Pad");
  const doc::DeviceId id = s.bell("Pad", 1000.0, 6.0);
  s.loop(8.0, 12.0);
  s.play(8.5, 0.5);
  CHECK(s.turn().eqDepth() == doctest::Approx(s.depth(s.at * kB)).epsilon(1e-3));
  const Vec2 p = *s.turn().nodeOf(id);
  s.d.move(p), s.d.down(p);
  s.d.move({p.x, p.y - 12.0f});
  s.frames(1);
  const float held = s.turn().eqDepth();
  const Vec2 at = *s.turn().nodeOf(id);
  for (int i = 0; i < 40; ++i) {
    s.frames(1);
    CHECK(s.turn().eqDepth() == held);
    CHECK(std::hypot(s.turn().nodeOf(id)->x - at.x, s.turn().nodeOf(id)->y - at.y) < 0.5f);
  }
  CHECK(s.bandsOf("Pad").front().gain.at(0.0) > 7.0);
  s.d.up({p.x, p.y - 12.0f});
  float was = s.turn().eqDepth();
  for (int i = 0; i < 24; ++i) {
    s.frames(1);
    CHECK(std::fabs(s.turn().eqDepth() - was) < 0.16f);
    was = s.turn().eqDepth();
  }
  CHECK(was == doctest::Approx(s.depth(s.at * kB)).epsilon(1e-3));
  // Now is somewhere else in the song: it is at the near end, there to be taken, and no frame is drawn for a playhead nobody sees.
  s.loop(0.0, 0.0);
  s.bars(*s.w, 0, 4);
  s.settle();
  s.d.leave();
  s.at = 9.0;
  s.frames(20);
  CHECK_FALSE(s.turn().here());
  CHECK(s.turn().eqDepth() == 1.0f);
  REQUIRE(s.turn().nodeOf(id).has_value());
  const uint64_t frames = s.turn().frames(), renders = s.turn().terrain().renders();
  for (int i = 0; i < 60; ++i) (void)s.step();
  CHECK(s.turn().frames() - frames <= 2);
  CHECK(s.turn().terrain().renders() == renders);
  s.bars(*s.w, 8, 12);
  s.frames(2);
  CHECK(s.turn().here());
  s.ctx.togglePlay();
}

// ---- the hand --------------------------------------------------------------------------------------------------------------------

TEST_CASE("visualizer ahead: painted on what comes it is seen at once, and heard when the song gets there") {
  Rounds s(1500, 700);
  s.open(16.0, "Pad");
  s.loop(8.0, 12.0);
  s.w->tools().setMode(PlotMode::EqBrush);
  s.brushOf(18.0, 24.0, 0.3);
  s.play(11.5, 1.5 + 4.0);  // at 9
  // The first place in bar 11 that nothing stands before.
  double bar = 0.0, hz = 0.0;
  for (double b = s.at + 1.4; b < s.at + 2.0 && hz == 0.0; b += 0.05)
    for (double f = 300.0; f < 3000.0 && hz == 0.0; f *= 1.03)
      if (s.seen(b * kB, f)) bar = b, hz = f;
  REQUIRE(hz > 0.0);
  const Vec2 p = *s.seen(bar * kB, hz);
  const auto high = [&](double b) {  // the highest around there
    float most = 0.0f;
    const float F = s.turn().across().at(static_cast<double>(dsp::sourceRowOf(static_cast<float>(hz))));
    for (double x = b - 0.05; x < b + 0.05; x += 0.01)
      for (int k = -2; k <= 2; ++k) most = std::max(most, s.turn().ground().cloth(F + 0.01f * static_cast<float>(k), s.depth(x * kB)) + turn::kHeight);
    return most;
  };
  const float was = high(bar);
  CHECK(was > 0.05f);
  const size_t steps = s.steps();
  s.d.move(p), s.d.down(p);
  s.frames(24);
  const float under = high(bar);  // (held)
  const auto dent = [&] {  // of the plane there
    const EqPlane& plane = s.turn().eqPlane();
    const auto n = static_cast<int64_t>(std::floor((bar) * kB / plane.frame().each));
    for (const EqPlane::Part& p : plane.frame().parts)
      if (n >= p.first && n <= p.last) return plane.at(n)[static_cast<size_t>(dsp::sourceRowOf(static_cast<float>(hz)) * EqPlane::kCells / dsp::SourceColumn::kRows)];
    return 0.0f;
  };
  CHECK(dent() < -6.0f);
  s.d.up(p);
  s.landed();
  s.frames(1);
  CHECK(s.steps() == steps + 1);
  CHECK(heardAt(s, bar, hz) < -6.0);
  CHECK(std::fabs(heardAt(s, s.at, hz)) < 0.3);  // not yet
  CHECK(under < 0.8f * was);
  CHECK(high(bar) < 0.8f * was);
  // It comes, and there it is: the EQ in the front edge is what was painted.
  while (s.at < bar) s.frames(1);
  CHECK(s.turn().window().now == doctest::Approx(s.at * kB).epsilon(1e-4));
  CHECK(heardAt(s, s.at, hz) < -6.0);
  REQUIRE(s.ctx.store().undo());
  CHECK(s.strokesOf("Pad").empty());
}

TEST_CASE("VS.48 visualizer: a brush that is held still while the loop goes round paints the one place under it, flat and turned") {
  for (const char* mode : {"turned", "flat"})
    for (const bool runs : {false, true}) {
      CAPTURE(std::string(mode)); CAPTURE(runs);
      Rounds s(1500, 700);
      s.open(16.0, "Pad");
      s.to(mode);
      s.pane().setRuns(runs);
      s.loop(8.0, 10.0);
      s.w->tools().setMode(PlotMode::EqBrush);
      s.brushOf(18.0, 24.0, 0.3);
      s.play(9.0, 0.5);
      const auto [p, hz] = s.place(9.2);
      const size_t steps = s.steps();
      s.d.move(p), s.d.down(p);
      s.frames(150);  // (once round, and over it)
      s.d.up(p), s.landed(), s.frames(1);
      CHECK(s.steps() == steps + 1);
      CHECK(heardAt(s, 9.2, hz) < -6.0);
      for (double b = 6.0; b < 13.0; b += 0.05)
        if (std::fabs(b - 9.2) > 0.3) CHECK(std::fabs(heardAt(s, b, hz)) < 0.3);
      s.ctx.togglePlay();
    }
}

TEST_CASE("visualizer ahead: a highlight on what comes is lit there, the rest steps back") {
  Rounds s;
  s.open();
  s.to("flat");
  s.bars(*s.w, 4, 12);
  s.settle(0.2);
  const Vec2 p = s.flatAt(10.6 * kB, 300.0), q = s.flatAt(11.0 * kB, 3000.0);
  s.d.drag(p, q, 6, mod::kShift);  // (a box)
  s.to("turned");
  s.loop(8.0, 11.5);
  // How light the land behind now is.
  const auto light = [&] {
    const Image img = *s.d.render();
    const IRect r = s.w->print().rect();
    double sum = 0.0;
    for (int32_t y = r.y; y < r.y + r.h / 2; ++y)
      for (int32_t x = r.x; x < r.x + r.w / 2; ++x)
        for (int c = 0; c < 3; ++c) sum += std::max(0, int{img.pixel(static_cast<uint32_t>(x), static_cast<uint32_t>(y))[c]} - 40);  // (over the ground)
    return sum;
  };
  s.play(9.0, 0.5);  // it is 1.1 bars before now, in the box
  const double with = light();
  (void)s.w->readout().clear();
  s.frames(1);
  const double without = light();
  CHECK(without > 0.0);
  CHECK(with < 0.6 * without);
}

// VS.50: "Cut in this section" of two stretches of a loop is a stroke at each, always or when it gets loud, also while the song goes round between them; the
// rest of the song, in the loop and beside it, sounds as before.
TEST_CASE("visualizer ahead: two stretches of a loop are cut where they are and nowhere else, in one step, while it plays") {
  for (const bool loud : {false, true}) {
    CAPTURE(loud);
    Rounds s(1500, 700);
    s.open(16.0);
    s.loop(8.0, 12.0);
    s.press("find-brush");  // (with it Shift adds to what is there; a box is a new one)
    s.play(9.0, 4.3);  // at 9.3
    const HighlightReadout& card = s.w->readout();
    const HighlightTool& tool = card.tool(HighlightReadout::On::Song);
    const doc::TrackId pad = s.port.byName("Pad")->track;
    const auto mark = [&](double from, double to) {  // (a hand that is held goes on over the plane it was put down on, whatever stands before it)
      const auto [p, hz] = s.place(from);
      std::vector<Vec2> way;
      for (int i = 1; i <= 8; ++i) way.push_back(s.led(p, from + (to - from) * i / 8.0, hz * std::pow(1.5, i / 8.0)));
      s.d.move(p, mod::kShift), s.d.down(p, PointerButton::Left, mod::kShift);
      for (const Vec2 q : way) s.d.move(q, mod::kShift);
      s.d.up(way.back(), PointerButton::Left, mod::kShift);
    };
    s.w->readout().setVisible(false);  // (its card may lie where one paints)
    mark(11.4, 11.8), mark(8.3, 8.6);
    s.w->readout().setVisible(true);
    s.frames(10);
    const std::vector<HighlightShape::Time> times(tool.shape().times().begin(), tool.shape().times().end());
    REQUIRE(times.size() == 2);
    const size_t steps = s.steps();
    const auto choose = [&](const std::string& what) {
      for (size_t i = 0; i < card.rows().size(); ++i)
        if (card.rows()[i].name == "Pad") s.d.click(vtest::centre(card.eqRect(i)));
      auto* menu = dynamic_cast<Menu*>(s.layer->top());
      REQUIRE(menu != nullptr);
      CHECK(menu->items()[1].label == card.when());
      for (size_t i = 0; i < menu->items().size(); ++i)
        if (menu->items()[i].label == what) {
          REQUIRE(menu->items()[i].enabled);
          return s.d.click(vtest::centre(menu->itemRect(static_cast<int32_t>(i))));
        }
      FAIL("no item " << what);
    };
    const auto strokes = [&] {
      const auto eq = doc::paintEq(*s.ctx.doc(), pad);
      return eq ? doc::paintedStrokes(*eq) : std::vector<doc::PaintedStroke>{};
    };
    choose(loud ? "Cut in this section when it gets loud" : "Cut in this section");
    CHECK(s.steps() == steps + 1);
    const std::vector<doc::PaintedStroke> made = strokes();
    REQUIRE(made.size() == 2);
    for (const doc::PaintedStroke& k : made) {
      const auto at = std::ranges::find_if(times, [&](const HighlightShape::Time& t) { return std::fabs(static_cast<double>(k.from + kPpq / 8) - t.x0) <= 1.0; });
      REQUIRE(at != times.end());
      CHECK(std::fabs(static_cast<double>(k.to - kPpq / 8) - at->x1) <= 1.0);
      CHECK(k.threshold().has_value() == loud);
      CHECK(k.db() == doctest::Approx(-3.0).epsilon(0.01));
    }
    CHECK(made[0].from != made[1].from);
    const doc::PaintEq eq = *doc::paintEq(*s.ctx.doc(), pad);
    for (const doc::PaintBand& b : eq.bands) CHECK(b.gain.lane != nullptr);  // no line: nothing that lasts all the song
    // The other choice, named.
    choose(loud ? "Cut in the whole song when it gets loud" : "Cut in the whole song");
    CHECK(s.steps() == steps + 2);
    CHECK(strokes().size() == 2);
    REQUIRE(s.ctx.store().undo());
    REQUIRE(s.ctx.store().undo());
    CHECK(strokes().empty());
    CHECK(tool.has());
  }
}

// VS.19: the solo in the card is over when the card is about others; that the song goes back to the loop's beginning is no such thing.
TEST_CASE("visualizer ahead: a solo in the card of a highlight lasts from round to round") {
  Rounds s(1500, 700);
  s.open(16.0);
  s.loop(8.0, 10.0);
  s.play(8.0, 0.5);
  HighlightShape box;
  box.box({9.2 * kB, 90.0}, {9.6 * kB, 190.0});
  s.w->readout().put(box, {}, HighlightReadout::On::Song);
  s.frames(10);
  const HighlightReadout& card = s.w->readout();
  const doc::TrackId bass = s.port.byName("Bass")->track, pad = s.port.byName("Pad")->track;
  const auto heard = [&](doc::TrackId t) { return s.ctx.soloHeard(*doc::findTrackPtr(*s.ctx.doc(), t)); };
  for (size_t i = 0; i < card.rows().size(); ++i)
    if (card.rows()[i].name == "Bass") {
      s.d.click(vtest::centre(card.soloRect(i)));
      break;
    }
  s.frames(2);
  REQUIRE(heard(bass));
  REQUIRE_FALSE(heard(pad));
  int lost = 0;
  const auto lies = s.box();
  for (int i = 0; i < 600; ++i) (void)s.step(), lost += heard(bass) && !heard(pad) && s.box() == lies ? 0 : 1;
  CHECK(lost == 0);
  s.ctx.togglePlay();
}

// Another bar is clicked, or the song begins again, under a hand that holds something: what is under it stays under it.
TEST_CASE("visualizer ahead: the song jumps under a brush that is held, or a highlight that is drawn: the land stays, and what is held goes on there") {
  // (`on`: further on, but still in view; else to where the song begins.)
  for (const std::array<bool, 2> how : {std::array{true, false}, std::array{false, false}, std::array{true, true}})
    for (const char* mode : {"turned", "flat"})
      for (const bool runs : {false, true}) {
        const bool brush = how[0], on = how[1];
        CAPTURE(runs); CAPTURE(std::string(mode)); CAPTURE(brush); CAPTURE(on);
        Rounds s(1500, 700);
        s.open(16.0, "Pad");
        s.to(mode);
        s.pane().setRuns(runs);
        s.play(8.0, 1.0);
        s.hold(brush ? PlotMode::EqBrush : PlotMode::Find);
        s.brushOf(18.0, 24.0, 0.3);
        s.frames(10);
        const double bar = s.at + 0.8, origin = s.origin();
        const auto [p, hz] = s.place(bar);
        const ui::Mods m = brush ? mod::kNone : mod::kShift;
        s.d.move(p, m), s.d.down(p, PointerButton::Left, m);
        const Vec2 q{p.x + 40.0f, p.y + 40.0f};
        if (!brush) s.d.move(q, m);
        s.frames(4);
        const HighlightTool& highlight = s.w->readout().tool(HighlightReadout::On::Song);
        const HighlightShape::Bounds was = highlight.shape().bounds();
        s.at = !on ? 0.3 : runs ? s.at + 2.0 : 9.45;
        int moved = 0;
        for (int i = 0; i < 54; ++i) s.frames(1), moved += s.origin() != origin || (!brush && !(highlight.shape().bounds() == was)) ? 1 : 0;
        CHECK(moved == 0);
        const double let = s.at;
        s.d.up(brush ? p : q, PointerButton::Left, m);
        if (brush) {
          s.landed();
          CHECK(std::fabs(heardAt(s, bar, hz)) > 6.0);
          for (double b = 0.0; b < 12.0; b += 0.05)
            if (std::fabs(b - bar) > 0.35) CHECK(std::fabs(heardAt(s, b, hz)) < 0.3);
          s.frames(90);
          CHECK(s.origin() == doctest::Approx(on ? (runs ? s.at - 8.0 * 2.0 / 3.0 : origin) : runs ? 0.0 : let).scale(1.0).epsilon(0.03));  // (let go it is where now is: in place a page from there)
        } else {
          REQUIRE(highlight.has());
          CHECK(highlight.shape().bounds() == was);
        }
        s.ctx.togglePlay();
      }
}

// The page that waits for a hand moves on with the song near its end (PrintPane::stream), but not by what the song was put on.
TEST_CASE("VS.48 visualizer: in place the song is put on under a brush that is held: the page goes on with the song, it does not leap") {
  Rounds s(900, 500);
  s.open(16.0, "Pad");
  s.to("flat");
  s.hold(PlotMode::EqBrush);
  s.play(8.0, 1.0);
  const Vec2 p = s.flatAt(6.0 * kB, 1000.0);
  s.d.move(p), s.d.down(p);
  s.at = 10.9;
  const double from = s.origin();
  double most = 0.0;
  for (int i = 0; i < 20; ++i) {
    const double was = s.origin();
    (void)s.step();
    most = std::max(most, std::fabs(s.origin() - was));
  }
  MESSAGE("it moved by " << s.origin() - from << " bars, " << most << " in a frame");
  CHECK(s.origin() > from);
  CHECK(most < 2.0 * Rounds::kStep);
  s.d.up(p);
  s.ctx.togglePlay();
}

// VS.39: the line around it is worked out once and only moves along; how high it lies is looked up again as the song plays.
TEST_CASE("visualizer ahead: the light line around a highlight is there in every frame where a loop goes back") {
  Rounds s(1100, 560);
  s.open(16.0);
  s.loop(10.0, 12.0);
  s.play(11.6, 0.3 + 4.0);  // at 11.9
  s.w->readout().setVisible(false);
  HighlightShape box;
  box.box({11.1 * kB, 90.0}, {11.6 * kB, 190.0});
  const auto frame = [&] {
    REQUIRE(s.d.render().ok());
    return vtest::LightLine(s.d.drawList());
  };
  const auto put = [&](const HighlightShape& h, HighlightReadout::On on) {
    s.w->readout().put(h, {}, on);
    return frame();
  };
  (void)put(box, HighlightReadout::On::Song);
  double most = 0.0;
  int rounds = 0;
  for (int i = 0; i < 24; ++i) {
    CAPTURE(i);
    rounds += s.step() ? 1 : 0;
    const vtest::LightLine kept = frame();
    REQUIRE(put({}, HighlightReadout::On::None).points.empty());
    const vtest::LightLine anew = put(box, HighlightReadout::On::Song);  // (laid from the beginning)
    REQUIRE(anew.points.size() > 40);
    REQUIRE(kept.points.size() > 40);
    most = std::max(most, vtest::LightLine::apart(kept, anew));
  }
  MESSAGE(most << " px at most from the line laid anew");
  CHECK(most < 3.0);
  CHECK(rounds == 1);
  s.ctx.togglePlay();
}

TEST_CASE("VS.48 visualizer: a page that comes in is rationed by the frame, however often one looks in it") {
  PrintStore store;
  std::vector<PrintPicture::Source> sources;
  for (uint32_t source = 0; source < 16; ++source) {
    dsp::SourceColumn x;
    x.silent = false;
    x.power.fill(1e-4f);
    for (int64_t c = 0; c < 1500; ++c) store.write(source, static_cast<double>(c) * kC, static_cast<double>(c + 1) * kC, 1, x);
    store.flush(source);
    sources.push_back({source, 1, {0.75f, 0.15f, 20.0f * static_cast<float>(source)}});
  }
  PrintPicture picture;
  picture.setSources(sources);
  const PrintPicture::Span all{0.0, 1.0 / kC, 0.0f, 1400.0f};
  picture.comeFrom(200.0 * kC);
  const auto look = [&](double at) {  // columns
    const uint64_t before = picture.stats().columns;
    picture.inFrame(at);
    (void)picture.sync(nullptr, store, all, PrintPicture::Look::All);
    return picture.stats().columns - before;
  };
  // (All of them sound in every row, the most there can be: one tile of 64 columns is a frame's ration then.)
  const uint64_t first = look(1.0);
  CHECK(first >= 64);
  CHECK(first <= 128);
  CHECK(look(1.0) == 0);
  CHECK(look(1.0) == 0);
  CHECK(look(2.0) >= 64);
  CHECK(look(2.0) == 0);
  int frames = 2;
  while (picture.comes() && frames < 40) (void)look(1.0 + frames++);
  CHECK(frames <= 23);
  CHECK(picture.stats().columns >= 1400);
}

TEST_CASE("VS.48 visualizer: what changes at two places of the picture is told as two, not as all between them") {
  PrintStore store;
  const auto put = [&](int64_t c0, int64_t c1, float power) {
    for (int64_t c = c0; c < c1; ++c) {
      dsp::SourceColumn x;
      x.silent = false;
      x.power.fill(power);
      store.write(0, static_cast<double>(c) * kC, static_cast<double>(c + 1) * kC, 1, x);
    }
    store.flush(0);
  };
  put(0, 2000, 1e-4f);
  const std::vector<PrintPicture::Source> sources{{0, 1, {0.75f, 0.15f, 20.0f}}};
  PrintPicture picture;
  picture.setSources(sources);
  const PrintPicture::Span all{0.0, 1.0 / kC, 0.0f, 1000.0f};
  while (picture.sync(nullptr, store, all, PrintPicture::Look::All).more) {}
  // A loop's end and its beginning, in one look.
  put(110, 120, 1e-2f), put(890, 900, 1e-2f);
  const PrintPicture::Change c = picture.sync(nullptr, store, all, PrintPicture::Look::All);
  CHECK(c.from == doctest::Approx(110.0 * kC));
  CHECK(c.to == doctest::Approx(900.0 * kC));
  REQUIRE(picture.changes().size() == 2);
  CHECK(picture.changes()[0].to == doctest::Approx(120.0 * kC));
  CHECK(picture.changes()[1].from == doctest::Approx(890.0 * kC));
  // Side by side it is one.
  put(300, 420, 1e-3f);
  (void)picture.sync(nullptr, store, all, PrintPicture::Look::All);
  REQUIRE(picture.changes().size() == 1);
  CHECK(picture.changes()[0].from == doctest::Approx(300.0 * kC));
  CHECK(picture.changes()[0].to == doctest::Approx(420.0 * kC));
}

TEST_CASE("VS.48 visualizer: where a loop goes back the plane over the land is not another one either") {
  Rounds s(1000, 589);
  s.open(16.0, "Pad");
  paintedOn(s);
  s.loop(8.0, 10.0);
  s.play(9.0, 1.0 + 2.0);
  REQUIRE(s.turn().stand().there == 1.0f);
  std::vector<std::pair<double, Image>> seen;
  int rounds = 0, looked = 0;
  double apart = 0.0;
  uint64_t usual = 0, back = 0;  // the most lines of the plane in a step; in those where it goes back
  for (int i = 0; i < 480 && looked < 5; ++i) {
    const uint64_t sheets = s.turn().terrain().sheetsUploaded();
    const bool goes = s.step();
    const Image is = *s.d.render();
    rounds += goes ? 1 : 0;
    (goes ? back : usual) = std::max(goes ? back : usual, s.turn().terrain().sheetsUploaded() - sheets);
    for (const auto& [at, then] : seen)
      if (i >= 240 && std::fabs(at - s.at) < 1e-6) ++looked, apart = std::max(apart, vtest::apart(then, is, s.pane().plotRect()).second);
    if (i < 240 && i % 50 == 5) seen.push_back({s.at, is});
  }
  MESSAGE("from round to round the picture with the plane is another one by up to " << apart << " of 255; at most " << usual << " lines of the plane a step, " << back << " where the song goes back, " << rounds << " times");
  CHECK(rounds >= 1);
  CHECK(looked == 5);
  CHECK(apart < 1.0);
  CHECK(usual <= 2);  // (its front edge: the EQ at now is another one all the time)
  CHECK(back <= 2);
  s.ctx.togglePlay();
}

TEST_CASE("VS.48 visualizer: the plane is as easy to see over what comes as over what was played") {
  Rounds s(1500, 700);
  s.open(16.0, "Pad");
  s.to("flat");
  s.w->tools().setMode(PlotMode::EqBrush);
  s.brushOf(12.0, 34.0, 0.5, false);
  s.d.down(s.flatAt(8.4 * kB, 12000.0));
  for (int i = 1; i <= 16; ++i) s.d.move(s.flatAt((8.4 + 0.9 * i / 16.0) * kB, 12000.0));
  s.d.up(s.flatAt(9.3 * kB, 12000.0));
  s.landed();
  s.w->tools().setMode(PlotMode::Find);
  s.w->setMarks(MarkLook::Off);
  s.to("turned");
  s.d.leave();
  // The hill over the stroke, over the ground: with now before it, and after it.
  const auto hill = [&](double from) {
    s.play(from, 0.4);
    REQUIRE(s.origin() == doctest::Approx(4.0).epsilon(0.001));
    REQUIRE(s.turn().stand().there == 1.0f);
    const Image img = *s.d.render();
    const auto light = [&](Vec2 p) {
      const auto px = img.pixel(static_cast<uint32_t>(std::lround(p.x)), static_cast<uint32_t>(std::lround(p.y)));
      return (int{px[0]} + int{px[1]} + int{px[2]}) / 3.0;
    };
    const plane::Stand& stand = s.turn().stand();
    const float F = s.turn().across().at(static_cast<double>(dsp::sourceRowOf(12000.0f)));
    std::vector<double> out;
    for (double bar = 8.6; bar < 9.1; bar += 0.02) out.push_back(light(s.turn().projector()(F, stand.at - 10.0f * stand.perDb, s.depth(bar * kB))));
    std::nth_element(out.begin(), out.begin() + static_cast<std::ptrdiff_t>(out.size() / 2), out.end());
    const double dark = light(s.turn().projector()(0.98f, 0.3f, 0.95f));
    s.ctx.togglePlay();
    return out[out.size() / 2] - dark;
  };
  const double comes = hill(5.5), played = hill(11.0);
  MESSAGE("the hill over what comes: " << comes << " of 255 over the ground, over what was played: " << played);
  CHECK(played > 5.0);
  CHECK(comes > 0.7 * played);
  CHECK(comes < 1.4 * played);
}

TEST_CASE("VS.48 visualizer: what is drawn over a loop's end goes on in the song there, in one piece: a stroke, a quick one, a highlight") {
  enum { Slow, ToAndFro, Quick, Highlight };
  for (const char* mode : {"turned", "flat"})
    for (const int how : {Slow, ToAndFro, Quick, Highlight}) {
      CAPTURE(std::string(mode)); CAPTURE(how);
      Rounds s(1500, 700);
      s.open(16.0, "Pad");
      s.to(mode);
      s.loop(8.0, 10.0);
      if (how != Highlight) s.w->tools().setMode(PlotMode::EqBrush), s.brushOf(1.0, 24.0, 0.5);
      s.play(8.0, 2.6);  // at 8.6, in the second round
      const ui::Mods m = how == Highlight ? mod::kShift : mod::kNone;
      const auto [p, hz] = s.place(9.55);
      constexpr int kWay = 40;
      std::vector<Vec2> way{p};
      for (int i = 1; i <= kWay; ++i) way.push_back(s.led(p, 9.55 + 0.9 * i / kWay, hz * (how == Highlight ? std::pow(1.5, i / static_cast<double>(kWay)) : 1.0)));
      const size_t steps = s.steps();
      s.d.move(p, m), s.d.down(p, PointerButton::Left, m);
      if (how == Quick) s.d.move(way.back(), m);
      else for (int i = 1; i <= kWay; ++i) s.d.move(way[static_cast<size_t>(i)], m);
      if (how == Highlight) {  // (held, and the song goes back under it)
        const HighlightTool& tool = s.w->readout().tool(HighlightReadout::On::Song);
        const HighlightShape::Bounds was = tool.shape().bounds();
        s.frames(260);
        CHECK(tool.shape().bounds() == was);
        s.d.up(way.back(), PointerButton::Left, m);
        REQUIRE(tool.has());
        REQUIRE(tool.shape().times().size() == 1);
        CHECK(tool.shape().times()[0].x0 / kB == doctest::Approx(9.55).epsilon(0.01));
        CHECK(tool.shape().times()[0].x1 / kB == doctest::Approx(10.45).epsilon(0.01));
        s.ctx.togglePlay();
        continue;
      }
      for (int i = kWay - 1; how == ToAndFro && i >= 0; --i) s.d.move(way[static_cast<size_t>(i)]);
      s.d.up(how == ToAndFro ? p : way.back());
      s.landed(), s.frames(1);
      CHECK(s.steps() == steps + 1);
      CHECK(s.strokesOf("Pad").size() == 1);
      const double db = how == ToAndFro ? -2.0 : -1.0;
      for (double b = 9.75; b < 10.25; b += 0.02) CHECK(heardAt(s, b, hz) == doctest::Approx(db).epsilon(0.12));
      for (double b = 4.0; b < 12.0; b += 0.02) CHECK(heardAt(s, b, hz) > 1.15 * db);  // nowhere more
      for (double b = 7.0; b < 9.3; b += 0.02) CHECK(std::fabs(heardAt(s, b, hz)) < 0.1);  // nothing at the loop's beginning
      s.ctx.togglePlay();
    }
}

TEST_CASE("VS.48 visualizer: nothing moves under a hand when Ahead is switched, the loop is another one or the song jumps in it: a brush, a stroke that is moved") {
  for (const char* mode : {"turned", "flat"})
    for (const bool moved : {false, true}) {
      CAPTURE(std::string(mode)); CAPTURE(moved);
      Rounds s(1500, 700);
      s.open(16.0, "Pad");
      s.to(mode);
      s.loop(8.0, 11.0);
      s.w->tools().setMode(PlotMode::EqBrush);
      s.brushOf(moved ? 4.0 : 18.0, 24.0, 0.3);
      s.play(8.0, 0.4);
      const double bar = 9.6;
      auto [p, hz] = s.place(bar);
      Vec2 q = p;
      const ui::Mods m = moved ? mod::kCtrl : mod::kNone;
      if (moved) {
        s.d.move(p), s.d.down(p), s.d.up(p), s.landed(), s.frames(1);
        REQUIRE(s.strokesOf("Pad").size() == 1);
        std::optional<Vec2> on;  // (the land sank there)
        for (double f = 0.9 * hz; f < 1.1 * hz && !on; f *= 1.005) on = s.turn().on() ? s.seen(bar * kB, f) : std::optional(p);
        REQUIRE(on.has_value());
        p = *on, q = s.led(p, bar + 0.5, hz);
      }
      s.d.move(p, m), s.d.down(p, PointerButton::Left, m);
      if (moved) s.d.move(q, m);
      s.frames(6);
      const double origin = s.origin();
      int other = 0;
      const auto go = [&](int n) {
        for (int i = 0; i < n; ++i) s.frames(1), other += s.origin() != origin ? 1 : 0;
      };
      s.pane().setAhead(false), go(40);
      s.pane().setAhead(true), go(40);
      s.loop(7.0, 11.0), go(20);
      s.at = 10.8, go(40);  // (and round)
      CHECK(other == 0);
      const size_t steps = s.steps();
      s.d.up(q, PointerButton::Left, m), s.landed(), s.frames(1);
      CHECK(s.steps() == steps + 1);
      if (moved) {
        const auto k = s.strokesOf("Pad");
        REQUIRE(k.size() == 1);
        CHECK(0.5 * static_cast<double>(k[0].from + k[0].to) / kB == doctest::Approx(bar + 0.5).epsilon(0.01));  // where the hand is
      } else {
        CHECK(heardAt(s, bar, hz) < -6.0);
        for (double b = 4.0; b < 12.0; b += 0.05)
          if (std::fabs(b - bar) > 0.35) CHECK(std::fabs(heardAt(s, b, hz)) < 0.3);
      }
      s.ctx.togglePlay();
    }
}

// ---- what a loop's two ends beside one another were made of (without use since VS.48) -----------------------------------------------

TEST_CASE("visualizer ahead: several pieces of the song in one ring are what each is alone") {
  PrintStore store;
  const auto put = [&](int64_t c0, int64_t c1, float louder) {
    for (int64_t c = c0; c < c1; ++c) {
      dsp::SourceColumn x;
      x.silent = false;
      x.power.fill(1e-8f);
      for (uint32_t r = 0; r < 24; ++r) x.power[static_cast<size_t>((c * 7 + r) % static_cast<int64_t>(x.power.size()))] = 1e-3f * louder;
      store.write(0, static_cast<double>(c) * kC, static_cast<double>(c + 1) * kC, 1, x);
    }
    store.flush(0);
  };
  put(0, 4000, 1.0f);
  const std::vector<PrintPicture::Source> sources{{0, 1, {0.75f, 0.15f, 20.0f}}};
  PrintPicture together, one;
  for (PrintPicture* p : {&together, &one}) p->setSources(sources), p->keepHeights(true);
  // A loop of 3000 columns, 900 of them shown: its end, and its beginning after it. It has no room beside itself, so it is moved.
  const int64_t shift = PrintPicture::shiftFor(3000.0, 900.0);
  CHECK(shift >= 3000);
  CHECK(PrintPicture::shiftFor(300.0, 900.0) == 0);  // (that one has: it is there once)
  const std::vector<PrintPicture::Piece> pieces{{3500.0 * kC, 4000.0 * kC, 0}, {1000.0 * kC, 1400.0 * kC, shift}};
  while (together.sync(nullptr, store, pieces, 1.0 / kC, PrintPicture::Look::All, {}).more) {}
  const auto same = [&](const PrintPicture::Piece& p) {
    const PrintPicture::Span alone{p.from, 1.0 / kC, 0.0f, static_cast<float>((p.to - p.from) / kC)};
    while (one.sync(nullptr, store, alone, PrintPicture::Look::All).more) {}
    int wrong = 0;
    for (auto c = static_cast<int64_t>(p.from / kC); c < static_cast<int64_t>(p.to / kC); ++c) {
      together.lookAt(p.shift);
      const uint16_t *x = together.heights(c), *y = one.heights(c);
      wrong += x != nullptr && y != nullptr && std::equal(x, x + dsp::SourceColumn::kRows, y) ? 0 : 1;
    }
    together.lookAt(0);
    return wrong == 0;
  };
  for (const PrintPicture::Piece& p : pieces) CHECK(same(p));
  // Printed again: only that, and it says in which piece.
  const auto look = [&](std::vector<TickSpan> near) {
    const uint64_t before = together.stats().columns;
    (void)together.sync(nullptr, store, pieces, 1.0 / kC, PrintPicture::Look::Near, near);
    return together.stats().columns - before;
  };
  put(1010, 1020, 4.0f);
  CHECK(look({{3900.0 * kC, 4000.0 * kC}}) == 0);
  CHECK(look({{3900.0 * kC, 4000.0 * kC}, {1000.0 * kC, 1030.0 * kC}}) >= 10);
  REQUIRE(together.changes().size() == 2);
  CHECK(together.changes()[0].empty());
  CHECK(together.changes()[1].from == doctest::Approx(1010.0 * kC));
  CHECK(together.changes()[1].to == doctest::Approx(1020.0 * kC));
  CHECK(look({{1000.0 * kC, 1030.0 * kC}}) == 0);
  for (const PrintPicture::Piece& p : pieces) CHECK(same(p));
  // The next round: what stays in view is not composed again.
  const std::vector<PrintPicture::Piece> later{{3700.0 * kC, 4000.0 * kC, 0}, {1000.0 * kC, 1600.0 * kC, shift}};
  const uint64_t before = together.stats().columns;
  (void)together.sync(nullptr, store, later, 1.0 / kC, PrintPicture::Look::None, {});
  CHECK(together.stats().columns - before <= 201);
}

TEST_CASE("visualizer ahead: a highlight that goes round a loop is what was drawn, folded there") {
  const auto drawn = [](std::vector<HighlightPoint> way) {
    HighlightShape s;
    s.begin(way.front());
    for (size_t i = 1; i < way.size(); ++i) (void)s.extend(way[i], 1.0, 1.0);
    return s;
  };
  HighlightShape box;
  box.box({1500.0, 100.0}, {1700.0, 260.0});
  // One over the end of the loop, one with a waist there, a box, one that is longer than the loop, one from before it.
  const std::vector<HighlightShape> all{drawn({{1400.0, 50.0}, {1650.0, 40.0}, {1900.0, 120.0}, {1700.0, 300.0}, {1550.0, 200.0}, {1450.0, 280.0}}),
                                        drawn({{1450.0, 50.0}, {1600.0, 140.0}, {1800.0, 60.0}, {1800.0, 280.0}, {1600.0, 160.0}, {1450.0, 260.0}}),
                                        box,
                                        drawn({{1000.0, 50.0}, {2700.0, 90.0}, {2650.0, 200.0}, {1100.0, 280.0}}),
                                        drawn({{600.0, 50.0}, {1750.0, 90.0}, {1700.0, 200.0}, {700.0, 280.0}})};
  for (size_t n = 0; n < all.size(); ++n) {
    CAPTURE(n);
    const HighlightShape& raw = all[n];
    HighlightShape s = raw;
    s.goRound(800.0, 1600.0);
    REQUIRE(s.goesRound());
    std::vector<HighlightShape::Stretch> strips;
    s.cut(HighlightShape::Cut::X, 0.0, 10.0, 0.0, 3000.0, strips);
    int wrong = 0, inside = 0;
    for (double x = 5.0; x < 3000.0; x += 10.0)
      for (double row = 0.7; row < 300.0; row += 3.0) {
        bool is = x < 1600.0 && raw.contains({x, row}), cut = false, timed = false;
        for (double back = 800.0; x >= 800.0 && x < 1600.0 && back < 2500.0; back += 800.0) is = is || raw.contains({x + back, row});
        for (const auto& t : strips) cut = cut || (x > t.a && x < t.b && row > t.lo && row < t.hi);
        for (const auto& t : s.times()) timed = timed || (x >= t.x0 && x <= t.x1);
        wrong += (s.contains({x, row}) == is ? 0 : 1) + (cut == is ? 0 : 1) + (is && !timed ? 1 : 0);
        inside += is ? 1 : 0;
      }
    CHECK(wrong == 0);
    CHECK(s.area() == doctest::Approx(inside * 30.0).epsilon(0.02));
    CHECK(s.begins() == raw.bounds().x0);
    CHECK(s.ends() == doctest::Approx(raw.bounds().x1 - (n == 3 ? 1600.0 : 800.0)));
    CHECK(s.times().size() == (n < 3 ? 2 : 1));
    // Moved, all of it goes; unrolled it is what it was, there where it is held.
    HighlightShape moved = s;
    moved.moveBy(-300.0, 0.0);
    CHECK(moved.begins() == doctest::Approx(s.begins() - 300.0));
    CHECK(moved.area() == doctest::Approx(s.area()));
    const double at = 0.5 * (800.0 + std::min(s.ends(), 1500.0));
    double row = 0.7;
    while (row < 300.0 && !s.contains({at, row})) row += 3.0;
    if (n >= 3) continue;
    REQUIRE(row < 300.0);
    s.unroll({at, row});
    CHECK_FALSE(s.goesRound());
    CHECK(s.contains({at, row}));
    CHECK(s.bounds().x0 == doctest::Approx(raw.bounds().x0 - 800.0));
  }
}

TEST_CASE("visualizer ahead pictures" * doctest::test_suite("slow")) {
  Rounds s(1300, 760);
  s.song();
  s.show(7, 17);
  s.loop(8.0, 16.0);
  (void)s.bellOf(s.w->target().track, 900.0, -9.0);
  s.to("turned");
  s.play(12.0, 5.0);
  s.save("ahead_loop");
  s.pane().setAhead(false);
  s.frames(120);
  s.save("ahead_off");
  s.pane().setAhead(true), s.pane().setRuns(true);
  s.loop(0.0, 0.0);
  s.frames(360);
  s.save("ahead_runs");
  s.to("flat");
  s.save("ahead_flat");
}
