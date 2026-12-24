// VS.23 (docs/plans/VS.md): the turned spectrogram while the song goes round in a loop, and "Ahead": what comes next lies before now.
//   the time      (land_time.h) which part of the song lies where: behind now what was played, before it what will be
//   the picture   several pieces of the song in one ring: each column as it is in a picture of its own, only what changed is made again
//   a seam        no frame there differs more from the one before it than any other, with Ahead and without, in short loops and long ones
//   what is where the land behind and before now, checked against the same bars played without a loop; empty where nothing was printed
//   the way       between Flat and the land (VS.38): in no frame darker than both of its ends, no step larger than without a loop, the stretch
//                 around now the same as without one; by the buttons and by hand, forth and back, left standing half way
//   the plane     (eq_plane.h) goes along with all of that: it is what it is without a loop, ribs over the seams too, no jump there
//   the hand      by real dispatch: a stroke and a highlight on what comes and over the seam, a line that stays on its side
//   a highlight   that goes over the seam lies at the loop's end and at its beginning, and is measured there
//   the switch    remembered; only in 3D; off: nothing before now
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
#include "../../src/views/src/visualizer/land_time.h"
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
  // The two tracks, printed in bars [0, printed), 8 bars in view, turned.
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
  void frames(int n) {
    for (int i = 0; i < n; ++i) {
      at += kStep;
      if (b > a && at >= b) at -= b - a;
      transport.setPlayheadTick(static_cast<Ticks>(at * kB));
      d.advance(1.0 / 60.0);
      if (i % 8 == 0) REQUIRE(d.render().ok());
    }
    REQUIRE(d.render().ok());
  }
  void play(double bar0, double bars) {
    at = bar0;
    transport.setPlayheadTick(static_cast<Ticks>(at * kB));
    ctx.play();
    frames(static_cast<int>(std::lround(bars / kStep)));
  }
  double songAt(double box) const { return turn().landTime().song(box); }
  float depth(double box) const { return static_cast<float>(2.0 * (box - turn().window().t0) / (turn().window().t1 - turn().window().t0) - 1.0); }
  // VS.30: nothing of the song stands there: what was there was heard again nearer to now, or it is out of the land.
  bool bare(double box) const {
    const float T = depth(box);
    const auto rows = turn().rows();
    size_t i = 0;
    while (i < rows.size() && rows[i].T <= T) ++i;
    return i == 0 || i == rows.size() || (turn().looks()[i - 1].alpha == 0.0f && turn().looks()[i].alpha == 0.0f);
  }
  // Was it heard again since, in this loop?
  bool again(double box) const { return b > a && box < turn().window().now - (b - a) * kB && turn().landTime().song(box) >= a * kB; }
  double slice() const { return w->print().picture().columnTicks() * static_cast<double>(turn().sliceColumns()); }
  // How high the land is there over its floor, across.
  std::array<float, 48> heights(double box) const {
    std::array<float, 48> out;
    for (size_t i = 0; i < out.size(); ++i) out[i] = turn().ground().cloth(-0.97f + 1.94f * static_cast<float>(i) / 47.0f, depth(box)) + turn::kHeight;
    return out;
  }
  // Is a place in sight that lies `box` ticks in the box?
  std::optional<Vec2> seen(double box, double hz) const {
    const float F = turn().across().at(static_cast<double>(dsp::sourceRowOf(static_cast<float>(hz)))), T = depth(box);
    const Vec2 p = turn().projector()(F, turn().ground().cloth(F, T), T);
    const auto under = turn().ground().under(p);
    return under && std::fabs(under->T - T) < 0.01f && std::fabs(under->F - F) < 0.01f ? std::optional(p) : std::nullopt;
  }
};

// An EQ that is another one at the end of bars 8 … 10 than at their beginning. `meets`: only between them, so that it is the same at both.
void paintedOn(Rounds& s, bool meets = false) {
  s.to("flat");
  s.w->tools().setMode(PlotMode::EqBrush);
  const auto stroke = [&](double from, double to, double hz, double db, bool boost) {
    s.brushOf(db, 34.0, 0.5, boost);
    s.d.down(s.flatAt(from * kB, hz));
    for (int i = 1; i <= 16; ++i) s.d.move(s.flatAt((from + (to - from) * i / 16.0) * kB, hz));
    s.d.up(s.flatAt(to * kB, hz));
    s.landed();
  };
  if (meets) {
    stroke(8.4, 8.9, 500.0, 9.0, true);
    stroke(9.1, 9.6, 500.0, 12.0, false);
  } else {
    stroke(8.0, 8.7, 500.0, 9.0, true);
    stroke(9.2, 10.0, 500.0, 12.0, false);
    stroke(9.6, 10.5, 3000.0, 6.0, true);
  }
  s.w->tools().setMode(PlotMode::Find);
  s.to("turned");
}

// Where the pointer has to go to take what was pressed at `p` so many bars on and so far across (Land::led).
Vec2 beside(const Rounds& s, Vec2 p, double bars, float up) {
  const auto from = s.turn().ground().under(p);
  REQUIRE(from.has_value());
  const float F = from->F + up, T = from->T + s.depth(bars * kB) - s.depth(0.0);
  const Vec2 want = s.turn().projector()(F, from->H, T);
  Vec2 q = want;
  for (int i = 0; i < 100; ++i) {
    const auto got = s.turn().ground().led(q, *from);
    const Vec2 there = s.turn().projector()(got.F, from->H, got.T);
    q = {q.x + want.x - there.x, q.y + want.y - there.y};
  }
  const auto got = s.turn().ground().led(q, *from);
  REQUIRE(std::fabs(got.F - F) < 0.004f);
  REQUIRE(std::fabs(got.T - T) < 0.004f);
  return q;
}

double heardAt(const Rounds& s, double bar, double hz) {
  double db = 0.0;
  const auto e = doc::paintEq(*s.ctx.doc(), s.w->target());
  if (!e) return 0.0;
  for (const doc::PaintBand& b : e->bands) db += doc::bellDb(b.frequency.at(bar * kB), b.q.at(bar * kB), b.gain.at(bar * kB), hz);
  return db;
}

}  // namespace

// ---- the time --------------------------------------------------------------------------------------------------------------------

TEST_CASE("visualizer ahead: behind now lies what was played, before it what will be") {
  LandTime t;
  CHECK(t.song(5.0) == 5.0);
  CHECK(std::isinf(t.at(5.0).to));
  t.play(100.0, 800.0, 1600.0);  // before the loop: through to its end, then round
  for (const auto& [box, song] : {std::pair{0.0, 0.0}, {1599.0, 1599.0}, {1600.0, 800.0}, {2399.0, 1599.0}, {2400.0, 800.0}}) CHECK(t.song(box) == song);
  t.play(1700.0, 800.0, 1600.0);  // behind it: on and on
  CHECK(t.song(2500.0) == 2500.0);
  std::vector<double> played;
  double now = 500.0;
  int wrong = 0;
  for (int n = 0; n < 4000; ++n) {
    t.play(now, 800.0, 1600.0);
    played.push_back(now);
    for (int k = 0; k <= n; k += 37) wrong += t.song(now - k) == played[static_cast<size_t>(n - k)] ? 0 : 1;
    wrong += t.song(now - n - 10) == 490.0 ? 0 : 1;
    double x = now;
    for (int k = 0; k < 2000; ++k) {
      if (k % 97 == 0) wrong += t.song(now + k) == x ? 0 : 1;
      if (++x == 1600.0) x = 800.0;
    }
    if (++now == 1600.0) {
      now = 800.0;
      CHECK(t.cross() == -800.0);
    }
  }
  CHECK(wrong == 0);
  // Its stretches lie side by side, and are what song() says.
  double end = now - 3000.0;
  int parts = 0;
  t.each(now - 3000.0, now + 1000.0, [&](const LandTime::Stretch& s) {
    CHECK(s.from == end);
    CHECK(t.song(s.from) == s.song(s.from));
    end = s.to, ++parts;
  });
  CHECK(end == now + 1000.0);
  CHECK(parts == 6);
  int places = 0;
  t.places(1000.0, now - 3000.0, now + 1000.0, [&](double box) {
    CHECK(t.song(box) == 1000.0);
    ++places;
  });
  CHECK(places >= 4);
  t.stop();
  CHECK(t.song(-3.0) == -3.0);
}

// ---- the picture -----------------------------------------------------------------------------------------------------------------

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

// ---- the way between Flat and the land (VS.38) -----------------------------------------------------------------------------------

namespace {

// How bright it is, 0 … 255.
double lightOf(const Image& a, const IRect& r) {
  double sum = 0.0;
  for (int32_t y = r.y; y < r.bottom(); ++y)
    for (int32_t x = r.x; x < r.right(); ++x)
      for (uint32_t k = 0; k < 3; ++k) sum += a.rgba[(static_cast<size_t>(y) * a.width + static_cast<size_t>(x)) * 4 + k];
  return sum / (3.0 * r.w * r.h);
}

// How far two pictures are from each other on the land between those bars (box), as it is seen now.
double apartOn(const Rounds& s, const Image& a, const Image& b, double bar0, double bar1) {
  double sum = 0.0;
  int n = 0;
  for (double bar = bar0; bar < bar1; bar += 0.02)
    for (double hz = 45.0; hz < 6000.0; hz *= 1.19) {
      const auto p = s.seen(bar * kB, hz);
      if (!p) continue;
      const size_t at = (static_cast<size_t>(p->y) * a.width + static_cast<size_t>(p->x)) * 4;
      if (p->x < 0.0f || p->y < 0.0f || at + 2 >= a.rgba.size() || at + 2 >= b.rgba.size()) continue;
      for (size_t k = 0; k < 3; ++k) sum += std::abs(int{a.rgba[at + k]} - int{b.rgba[at + k]});
      ++n;
    }
  REQUIRE(n > 60);
  return sum / (3.0 * n);
}

// 21 pictures of a way: by its button all of it, by hand the 12 degrees before Flat, on which it changes.
std::vector<Image> wayOf(Rounds& s, bool toFlat, bool hand, const std::function<void(size_t)>& at = {}) {
  std::vector<Image> out;
  const auto shot = [&] {
    out.push_back(*s.d.render());
    if (at) at(out.size() - 1);
  };
  const auto on = [&](double seconds) {
    if (s.transport.playhead().playing) {
      s.at += seconds * 60.0 * Rounds::kStep;
      if (s.b > s.a && s.at >= s.b) s.at -= s.b - s.a;
      s.transport.setPlayheadTick(static_cast<Ticks>(s.at * kB));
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

enum class Where { Loop, Far };  // what the flat picture and the land differ in: a loop is on; they have no stretch of the song in common

void ways(bool playing, bool ahead, bool hand, Where where) {
  CAPTURE(playing);
  CAPTURE(ahead);
  CAPTURE(hand);
  CAPTURE(static_cast<int>(where));
  struct One {
    std::vector<double> light, step;
    std::vector<Image> pictures;
  };
  std::array<One, 2> usual;  // to the land and back, without a loop
  for (const bool other : {false, true}) {
    Rounds s(700, 420);
    s.open(16.0, hand ? "Pad" : nullptr);
    if (ahead) s.press("ahead");
    s.to("flat");
    if (hand) (void)s.bell("Pad", 700.0, 9.0), s.hold(PlotMode::EqLine);  // (a line that lies over all of it goes along)
    s.w->print().setTimeView(6.0 * kB, s.w->print().pxPerTick());  // (bars 6 to 14: the playhead stays in it)
    if (other && where == Where::Far) s.w->print().setTimeView(0.0, 2.0 * s.w->print().pxPerTick());  // (bars 0 to 4)
    if (other && where == Where::Loop) s.loop(10.0, 12.0);
    if (playing) {
      // (the same place of the song in both; in the loop it has been round once)
      s.play(other && where == Where::Loop ? 11.6 : 9.6, 0.8);
    } else {
      s.ctx.setStartMarker(static_cast<Ticks>(10.4 * kB));
      s.at = 10.4;
    }
    s.settle();
    const IRect r = s.w->print().rect();
    for (const bool back : {false, true}) {
      if (back) s.settle();
      CAPTURE(back);
      One& u = usual[back ? 1 : 0];
      One is;
      double off = 0.0;
      size_t looks = 0;
      const auto look = [&](size_t i) {
        if (!other || where != Where::Loop || !s.turn().on() || i % 4 != 2) return;
        // (its middle: what is seen of it before the land rises before it)
        ++looks;
        if (const auto& t = s.turn().landTime(); t.at(s.turn().window().now).by == 0.0) off = std::max(off, apartOn(s, u.pictures[i], *s.d.render(), 10.1, 10.4));
      };
      is.pictures = wayOf(s, back, hand, look);
      REQUIRE(is.pictures.size() == 21);
      for (size_t i = 0; i < 21; ++i) {
        is.light.push_back(lightOf(is.pictures[i], r));
        if (i > 0) is.step.push_back(apart(is.pictures[i - 1], is.pictures[i], r).second);
      }
      const double least = *std::min_element(is.light.begin(), is.light.end()), ends = std::min(is.light.front(), is.light.back());
      CHECK(least > 0.85 * ends);
      if (!other) {
        u = std::move(is);
        continue;
      }
      for (size_t i = 0; i < 20; ++i) {
        CAPTURE(i);
        // (somewhere else it is another picture: none of its steps is larger than their largest)
        CHECK(is.step[i] < (where == Where::Far ? 1.1 * *std::max_element(u.step.begin(), u.step.end()) : 1.25 * u.step[i] + 1.0));
      }
      const std::string what = std::string(playing ? "playing" : "stopped") + (ahead ? ", Ahead" : "") + (hand ? ", by hand" : "") + (where == Where::Loop ? ", loop" : ", far") + (back ? ", back" : "");
      const double most = *std::max_element(is.step.begin(), is.step.end()), before = *std::max_element(u.step.begin(), u.step.end());
      MESSAGE(what << ": light " << is.light.front() << " to " << is.light.back() << ", at least " << least << "; a step at most " << most << " (without " << before << "); around now off by " << off);
      CHECK(off < 2.0);
      CHECK((where != Where::Loop || looks >= 3));
    }
  }
}

}  // namespace

TEST_CASE("visualizer ahead: on the way between Flat and the land nothing goes dark and nothing jumps, in a loop either") {
  for (const bool hand : {false, true}) ways(true, true, hand, Where::Loop);
}
TEST_CASE("visualizer ahead: nor does it where the flat picture was scrolled somewhere else") { ways(false, false, false, Where::Far); }
TEST_CASE("visualizer ahead: all of those ways" * doctest::test_suite("slow")) {
  for (const bool playing : {false, true})
    for (const bool ahead : {false, true})
      for (const bool hand : {false, true})
        for (const Where where : {Where::Loop, Where::Far})
          if (!(playing && ahead && where == Where::Loop) && !(playing && where == Where::Far)) ways(playing, ahead, hand, where);
}

TEST_CASE("visualizer ahead: left standing between Flat and the land it is all in the nearer one, and goes on from there") {
  Rounds s(700, 420);
  s.open(16.0);
  s.loop(10.0, 12.0);
  s.press("ahead");
  s.play(11.6, 0.8);
  const auto strong = [&] { return std::pair{s.turn().flatStrength(), s.turn().landStrength()}; };
  CHECK(strong() == std::pair{0.0f, 1.0f});
  const double after = 12.5 * kB;  // where the loop goes round again; Flat has bar 12 there
  for (const bool flat : {true, false}) {
    CAPTURE(flat);
    // By hand, a frame a move. (So near to Flat in both angles it would go there when it is let go of.)
    const cam3d::Pose to{flat ? 81.6f : 79.4f, flat ? 89.4f : 88.0f};
    const float px = s.d.tree().scale() / TurnView::kTurn;
    Vec2 p = s.middle();
    auto was = strong();
    float step = 0.0f;
    const auto frame = [&] {
      s.frames(1);
      const auto is = strong();
      CHECK(std::max(is.first, is.second) == 1.0f);
      step = std::max({step, std::fabs(is.first - was.first), std::fabs(is.second - was.second)});
      was = is;
    };
    const auto move = [&](float yaw, float pitch) { p.x += yaw * px, p.y += pitch * px, s.d.move(p), frame(); };
    s.d.move(p), s.d.down(p, PointerButton::Right);
    move(78.0f - s.turn().pose().yaw, 78.0f - s.turn().pose().pitch);
    for (int i = 0; i < 60; ++i) move(std::clamp(to.yaw - s.turn().pose().yaw, -0.4f, 0.4f), std::clamp(to.pitch - s.turn().pose().pitch, -0.4f, 0.4f));
    CHECK(step < 0.25f);
    CHECK(std::fabs(s.turn().pose().yaw - to.yaw) < 0.1f); CHECK(std::fabs(s.turn().pose().pitch - to.pitch) < 0.1f);
    // Held there both are seen; let go of, one of them goes, and where it stands nothing changes.
    for (int i = 0; i < 30; ++i) frame();
    CHECK(std::min(was.first, was.second) > 0.05f);
    const cam3d::Pose held = s.turn().pose();
    s.d.up(p, PointerButton::Right);
    step = 0.0f;
    for (int i = 0; i < 40; ++i) frame();
    CHECK(s.turn().pose() == held);
    CHECK(strong() == (flat ? std::pair{1.0f, 0.0f} : std::pair{0.0f, 1.0f}));
    CHECK(step < 0.15f);
    CHECK(s.songAt(after) == doctest::Approx(flat ? after : after - 2.0 * kB));  // (what a tool there acts on is what is seen there)
    // Taken again it goes on from there.
    step = 0.0f;
    s.d.down(p, PointerButton::Right);
    for (int i = 1; i <= 30; ++i) s.d.move({p.x, p.y - 4.0f - 0.1f * static_cast<float>(i)}), frame();
    CHECK(step < 0.15f);
    s.d.up({p.x, p.y - 7.0f}, PointerButton::Right);
    s.to("turned");
  }
  s.ctx.togglePlay();
}

TEST_CASE("visualizer ahead: a loop that is longer than the view looks as the song does, in every round") {
  Image without;
  for (const bool loop : {false, true}) {
    Rounds s(700, 420);
    s.open(16.0);
    s.to("flat");
    s.w->print().setTimeView(0.0, 2.0 * s.w->print().pxPerTick());
    s.to("turned");
    if (loop) s.loop(1.0, 9.0);
    s.play(loop ? 8.9 : 0.9, 2.1);
    CHECK(s.at == doctest::Approx(3.0));
    const Image is = *s.d.render();
    if (loop) {
      const double off = apartOn(s, without, is, 1.1, 2.9);
      MESSAGE("off by " << off);
      CHECK(off < 2.0);
    }
    without = is;
  }
}

// ---- a seam ----------------------------------------------------------------------------------------------------------------------

static void roundASeam(bool ahead, double from, double to, bool plane = false) {
  CAPTURE(ahead);
  CAPTURE(plane);
  CAPTURE(to - from);
  Rounds s(700, 420);
  s.open(16.0, plane ? "Pad" : nullptr);
  if (plane) paintedOn(s, true);  // (else the EQ is heard to jump there, and its curve does)
  s.loop(from, to);
  if (ahead) s.press("ahead");
  s.play(to - 1.0, 1.5 + (to - from < 4.0 ? 2.0 * (to - from) : 0.0));
  s.frames(static_cast<int>(std::lround((to - s.at) / Rounds::kStep)) - 135);
  // More than a bar before it, so that something begins there too as it does at a bar's beginning, and a little after it.
  const auto across = [&] {
    Image was = *s.d.render();
    double usual = 0.0, there = 0.0;
    uint64_t most = 0, lines = 0;
    CHECK(s.turn().stand().there == (plane ? 1.0f : 0.0f));
    const double room = s.turn().window().t1 - s.turn().window().now;
    for (int i = 0; i < 147; ++i) {
      const double song = s.at;
      const uint64_t up = s.turn().terrain().slicesUploaded(), sheets = s.turn().terrain().sheetsUploaded();
      s.at += Rounds::kStep;
      const bool now = s.at >= to;
      if (now) s.at -= to - from;
      s.transport.setPlayheadTick(static_cast<Ticks>(s.at * kB));
      s.d.advance(1.0 / 60.0);
      Image is = *s.d.render();
      const double moved = apart(was, is, s.w->print().rect()).second;
      (now ? there : usual) = std::max(now ? there : usual, moved);
      CHECK((s.at < song) == now);
      CHECK(s.turn().window().t1 - s.turn().window().now == doctest::Approx(room));
      most = std::max(most, s.turn().terrain().slicesUploaded() - up);
      lines = std::max(lines, s.turn().terrain().sheetsUploaded() - sheets);
      was = std::move(is);
    }
    return std::array{usual, there, static_cast<double>(most), static_cast<double>(lines)};
  };
  const auto [usual, there, uploads, sheets] = across();
  MESSAGE(std::string(ahead ? "Ahead, " : "") << to - from << " bars: a frame differs from the one before by up to " << usual << ", at the seam by " << there << "; at most " << uploads << " slices and " << sheets << " of the plane's lines a frame");
  CHECK(there > 0.0);
  CHECK(there <= 1.25 * usual);
  // (the wall's three, those that came and those that passed; and those with something of what now came to in their past, LandEase)
  CHECK(uploads <= 12.0 + static_cast<double>(LandEase::kSlices + (LandEase::kReach + s.turn().sliceColumns() - 1) / s.turn().sliceColumns()));
  CHECK(sheets <= 4.0);    // (its front edge, and what is new)
  // Where the song jumps without a loop it is seen to go somewhere else.
  s.loop(0.0, 0.0);
  s.at = from + 0.25;
  s.transport.setPlayheadTick(static_cast<Ticks>(s.at * kB));
  s.frames(60);
  const Image before = *s.d.render();
  s.at += to - from > 4.0 ? 3.3 : -3.3;
  s.frames(1);
  s.d.advance(0.3);
  CHECK(apart(before, *s.d.render(), s.w->print().rect()).second > 2.0 * usual);
  s.ctx.togglePlay();
}

TEST_CASE("visualizer ahead: nothing in the land jumps where a loop goes round") { roundASeam(true, 8.0, 10.0); }
TEST_CASE("visualizer ahead: nothing in the land jumps where a loop goes round, without it, and in a long one" * doctest::test_suite("slow")) {
  roundASeam(false, 8.0, 10.0);
  for (const bool ahead : {false, true}) roundASeam(ahead, 2.0, 13.0);
}

TEST_CASE("visualizer ahead: nor in the plane over it") { roundASeam(true, 8.0, 10.0, true); }
TEST_CASE("visualizer ahead: nor in the plane over it, without it, and in a long one" * doctest::test_suite("slow")) {
  roundASeam(false, 8.0, 10.0, true);
  for (const bool ahead : {false, true}) roundASeam(ahead, 2.0, 13.0, true);
}

TEST_CASE("visualizer ahead: a playhead that is told a little late or a little early goes round as well") {
  for (const int early : {0, 1, 400}) {
    CAPTURE(early);
    Rounds s;
    s.open();
    s.loop(8.0, 10.0);
    s.press("ahead");
    s.play(9.0, 0.9);
    const auto tell = [&](double tick) {
      s.transport.setPlayheadTick(static_cast<Ticks>(tick));
      s.d.advance(1.0 / 60.0);
    };
    tell(10.0 * kB - 700.0);
    if (early != 0) tell(10.0 * kB + early - 1.0);
    const double end = s.turn().window().t1;
    tell(8.0 * kB + 900.0);
    CHECK(s.turn().landTime().seams() == 1);
    CHECK(s.turn().window().now == 8.0 * kB + 900.0);
    CHECK(s.turn().window().t1 + 2.0 * kB - end == doctest::Approx(1600.0).epsilon(1.0));  // it went on, it did not glide there
    CHECK(s.turn().landTime().song(8.0 * kB - 100.0) == 10.0 * kB - 100.0);
  }
}

// ---- what is where ---------------------------------------------------------------------------------------------------------------

static void comparedToTheSong(const std::vector<std::array<double, 2>>& loops, const std::vector<bool>& with) {
  // What the bars are, played on and on: at `tick` across.
  Rounds plain;
  plain.open();
  plain.play(13.0, 1.0);
  const auto [t0, t1, there] = plain.turn().window();
  const auto shape = [&](double tick) {
    REQUIRE(tick > t0);
    REQUIRE(tick < there);
    return plain.heights(tick);
  };
  for (const auto& [from, to] : loops)
    for (const bool ahead : with) {
      CAPTURE(to - from);
      CAPTURE(ahead);
      Rounds s;
      s.open();
      s.loop(from, to);
      if (ahead) s.press("ahead");
      s.play(to - 0.5, 0.5 + 2.4 * (to - from));
      const TurnView::Window& w = s.turn().window();
      CHECK(s.slice() == plain.slice());
      CHECK(w.now == doctest::Approx(s.at * kB).epsilon(1e-4));
      CHECK((w.t1 - w.now) / (w.t1 - w.t0) == doctest::Approx(ahead ? 1.0 / 3.0 : 0.0));
      int behind = 0, before = 0, bare = 0;
      double worst = 0.0, thin = 1.0, bright = 0.0;
      for (double box = w.t0 + 0.05 * kB; box < w.t1 - 1.5 * s.slice(); box += 0.13 * kB) {
        const LandTime::Stretch on = s.turn().landTime().at(box);
        // (not over the seams, and not between the last slice that is whole and now; a slice's heights have a past, LandEase, which is another
        // one here where the song has just come back, and where it is now, each time it is in the box: an earlier pass begins there)
        const double past = LandEase::kReach * s.w->print().picture().columnTicks() + (1.5 + static_cast<double>(LandEase::kSlices)) * s.slice();
        if (box - on.from < past || on.to - box < 1.5 * s.slice() || std::fabs(box - w.now) < 2.5 * s.slice()) continue;
        if (std::isinf(on.from) && on.song(box) < from * kB) continue;  // (before the loop: it began to play there)
        if (const double by = on.song(box) - s.at * kB; by > -1.5 * s.slice() && by < past) continue;
        CHECK(s.bare(box) == s.again(box));
        if (s.again(box)) {  // each place is there once, where it was heard last
          ++bare;
          continue;
        }
        const auto is = s.heights(box), was = shape(on.song(box));
        const double rise = box < w.now ? 1.0 : 0.6;
        for (size_t i = 0; i < is.size(); ++i) worst = std::max(worst, std::fabs(static_cast<double>(is[i]) - rise * static_cast<double>(was[i])));
        ++(box < w.now ? behind : before);
        CHECK(on.song(box) >= from * kB - 1.0);
        CHECK(on.song(box) < to * kB + 1.0);
      }
      const double room = (w.now - w.t0) / kB, loop = to - from;
      CHECK(behind >= 0.7 * std::min(room, loop) / 0.13);
      CHECK((bare > 0) == (room > loop + 0.25));  // (a box of 8 bars has half a bar of it over a loop of 7.5)
      CHECK((ahead ? before >= 12 : before == 0));
      CHECK(worst < 0.02);
      // Over the seams too there is a land: its rows run from the box' far edge to its near one, one after the other.
      const auto rows = s.turn().rows();
      for (size_t i = 1; i < rows.size(); ++i) CHECK(rows[i].T >= rows[i - 1].T);
      CHECK(rows.front().T == doctest::Approx(room > loop && room < 3.4 * loop ? s.depth(w.now - loop * kB) : -1.0));  // (else what lies before the loop is in the box)
      CHECK(rows.back().T == doctest::Approx(1.0));
      // What comes is see-through, all of it.
      for (size_t i = 0; i < rows.size(); ++i)
        if (rows[i].T > s.depth(w.now) + 1e-4f) thin = std::min(thin, 1.0 - static_cast<double>(s.turn().looks()[i].alpha));
        else if (rows[i].T > s.depth(w.now) - 0.1f) bright = std::max(bright, static_cast<double>(s.turn().looks()[i].alpha));
      CHECK(bright > 0.95);
      CHECK(thin > 0.75);
    }
}

TEST_CASE("visualizer ahead: the land is what was played and what comes") { comparedToTheSong({{8.0, 11.0}}, {true}); }
TEST_CASE("visualizer ahead: the land is what was played and what comes, in other loops and without it" * doctest::test_suite("slow")) {
  comparedToTheSong({{8.0, 11.0}, {7.0, 9.0}, {6.25, 13.75}}, {false, true});
}

TEST_CASE("visualizer ahead: at the far edge of a loop a slope begins there: this pass, printed next to it in the song, has no say in it") {
  for (const bool ahead : {false, true}) {
    CAPTURE(ahead);
    Rounds s;
    s.open();
    s.loop(8.0, 11.0);
    if (ahead) s.press("ahead");
    s.play(10.5, 4.6);
    int other = 0, looked = 0;
    for (int k = 0; k < 12; ++k) {  // (over a bar: what sounds just before now, and by how much it would be seen, is another thing at each)
      s.frames(10);
      const int64_t per = s.turn().sliceColumns();
      const double each = s.slice(), song = s.turn().landTime().song(s.turn().window().now);
      const auto newest = static_cast<int64_t>(std::floor(song / each));
      for (int64_t n = newest + 1; n < newest + 5; ++n) {
        std::array<float, kRows> own, all;
        TurnView::Coat coat;
        (void)s.turn().slice(n, own.data(), coat, {newest * per}), (void)s.turn().slice(n, all.data(), coat);
        const double box = (static_cast<double>(n) + 0.5) * each - song + s.turn().window().now - 3.0 * kB;
        REQUIRE_FALSE(s.bare(box));
        for (uint32_t r = 0; r < kRows; ++r) {
          other += std::fabs(own[r] - all[r]) > 0.02f ? 1 : 0;
          // (what the land answers with is a cloth over the heights, turn_land.h: it lies on the peaks that no other one keeps it off)
          bool peak = own[r] > 0.05f;
          for (uint32_t q = 0; peak && q < kRows; ++q) peak = own[q] <= own[r] + 0.02f * std::max(std::fabs(static_cast<float>(q) - static_cast<float>(r)) - 24.0f, 0.0f);
          if (!peak) continue;
          const float is = s.turn().ground().cloth(s.turn().across().at(static_cast<double>(r) + 0.5), s.depth(box)) + turn::kHeight;
          CHECK(is == doctest::Approx(2.0f * turn::kHeight * own[r]).epsilon(0.02));
          ++looked;
        }
      }
    }
    CHECK(looked > 48);
    CHECK(other > 0);  // (it would have been another one)
    // Nothing is made again for it while nothing moves.
    const uint64_t sent = s.turn().terrain().slicesUploaded();
    s.turn().wake();
    REQUIRE(s.d.render().ok());
    CHECK(s.turn().terrain().slicesUploaded() == sent);
  }
}

// VS.25: the plane is what it is there without a loop, slice by slice; no part of the box is without one.
TEST_CASE("visualizer ahead: the plane lies over what was played and over what comes, and goes on over the seams") {
  Rounds plain(1000, 589);  // (high enough for a rib on every bar)
  plain.open(16.0, "Pad");
  paintedOn(plain);
  plain.play(13.0, 0.5);
  const EqPlane& there = plain.turn().eqPlane();
  for (const bool ahead : {true, false}) {
    CAPTURE(ahead);
    Rounds s(1000, 589);
    s.open(16.0, "Pad");
    paintedOn(s);
    s.loop(8.0, 10.0);
    if (ahead) s.press("ahead");
    s.play(9.5, 0.5 + 2.0 + 1.3);
    const EqPlane& plane = s.turn().eqPlane();
    const TurnView::Window& w = s.turn().window();
    const double each = plane.frame().each;
    REQUIRE(each == there.frame().each);
    REQUIRE(s.turn().stand().there == 1.0f);
    CHECK(s.turn().stand().at == plain.turn().stand().at);
    CHECK(s.turn().stand().perDb == plain.turn().stand().perDb);
    CHECK((w.t1 - w.now) / (w.t1 - w.t0) == doctest::Approx(ahead ? 1.0 / 3.0 : 0.0));
    double at = w.now - 2.0 * kB;  // (what was heard twice is there once: a loop behind now, but for what lies before the loop)
    size_t seams = 0;
    int compared = 0, high = 0, before = 0;
    const size_t older = plane.frame().parts.front().to < at - kB ? 1 : 0;
    if (older != 0) CHECK(plane.frame().parts.front().to + plane.frame().parts.front().by == doctest::Approx(8.0 * kB));
    const auto parts = plane.frame().parts.subspan(older);
    for (const EqPlane::Part& p : parts) {
      CHECK(p.from == doctest::Approx(at).epsilon(1e-9));
      at = p.to;
      seams += &p != &parts.front() && p.by != (&p - 1)->by;
      CHECK(p.by == s.turn().landTime().at(0.5 * (p.from + p.to)).by);
      // Up to a slice of it is not whole at either end.
      REQUIRE(p.last > p.first);
      CHECK(p.box(static_cast<double>(p.first) * each) - p.from <= each * 1.001);
      CHECK(p.to - p.box(static_cast<double>(p.last + 1) * each) <= each * 2.001);  // (before now: what has just been printed, too)
      for (int64_t n = p.first; n <= p.last; ++n) {
        const std::span<const float> is = plane.at(n, p.moved), was = there.at(n);
        REQUIRE(!is.empty());
        if (was.empty()) continue;  // (out of the box there)
        CHECK(std::equal(is.begin(), is.end(), was.begin()));
        ++compared;
        if (std::any_of(is.begin(), is.end(), [](float db) { return std::fabs(db) > 5.0f; })) ++high, before += p.from >= w.now;
      }
    }
    CHECK(at == doctest::Approx(ahead ? w.t1 : w.now).epsilon(1e-9));
    CHECK(seams == (ahead ? 2 : 1));
    CHECK(compared > (ahead ? 160 : 70));  // (all of a loop and of what comes: 38 slices a bar)
    CHECK(high > (ahead ? 50 : 20));
    CHECK((before > 20) == ahead);
    // A rib on every bar of the song (every half where there is room), wherever that lies; on a seam that of the loop's beginning.
    std::vector<float> want;
    REQUIRE(plane.spacing().bars == 1);
    const double gap = plane.spacing().halves > 0.0f ? 0.5 * kB : kB;
    s.turn().landTime().each(w.t0, ahead ? w.t1 : w.now, [&](const LandTime::Stretch& x) {
      for (double k = std::ceil(x.song(x.from) / gap) * gap; k < x.song(x.to); k += gap)
        if (!s.again(x.box(k) + 1.0)) want.push_back(s.depth(x.box(k)));
    });
    const auto ribs = plane.ribs();
    REQUIRE(ribs.size() == want.size());
    size_t onSeam = 0;
    for (size_t i = 0; i < ribs.size(); ++i) {
      CHECK(ribs[i].T == doctest::Approx(want[i]).epsilon(1e-6).scale(1.0));
      for (const EqPlane::Part& p : parts)
        if (p.by != parts.front().by && s.depth(p.from) == ribs[i].T) {
          CHECK(ribs[i].slotA == static_cast<float>(p.slot(p.first)));
          ++onSeam;
        }
    }
    CHECK(onSeam == seams);
  }
}

// The sound that comes is only what it was the last time, the EQ that comes is known: its hills and their threads down to the land are nearly as
// strong as over what was played, so that one can paint there, and a little weaker, so that now can still be told. Where nothing sounds.
TEST_CASE("visualizer ahead: the plane over what comes is far easier to see than the land there") {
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
  s.loop(8.0, 11.0);
  s.press("ahead");
  s.d.leave();
  s.play(8.0, 6.3);  // (bar 8.3 of the third round: the stroke comes at once, and was there three bars ago)
  const EqPlane& plane = s.turn().eqPlane();
  const auto& w = s.turn().window();
  REQUIRE(plane.waits() == false);
  const Image img = s.picture();
  const auto light = [&](Vec2 p) {
    const uint8_t* px = img.pixel(static_cast<uint32_t>(std::lround(p.x)), static_cast<uint32_t>(std::lround(p.y)));
    return static_cast<double>(px[0] + px[1] + px[2]) / 3.0;
  };
  const plane::Stand& stand = s.turn().stand();
  const float F = s.turn().across().at(static_cast<double>(dsp::sourceRowOf(12000.0f)));
  // Over the hill, and halfway down the thread that falls from it: how much lighter than the ground beside it.
  const auto hill = [&](double box) { return light(s.turn().projector()(F, stand.at - 10.0f * stand.perDb, s.depth(box))); };
  double sum[2]{}, thread[2]{};
  int n[2]{}, threads[2]{};
  const double dark = light(s.turn().projector()(0.98f, 0.3f, 0.95f));
  for (const EqPlane::Part& p : plane.frame().parts)
    for (int64_t k = p.first; k <= p.last; ++k) {
      const double box = p.box((static_cast<double>(k) + 0.5) * plane.frame().each);
      if (plane.at(k, p.moved).empty() || -plane.at(k, p.moved)[static_cast<size_t>(dsp::sourceRowOf(12000.0f) * EqPlane::kCells / kRows)] < 9.0f) continue;
      const size_t later = box > w.now ? 1 : 0;
      sum[later] += hill(box) - dark, ++n[later];
    }
  int64_t before = 0;
  std::vector<std::pair<int64_t, const EqPlane::Part*>> rows;
  for (const EqPlane::Part& p : plane.frame().parts) rows.push_back({before, &p}), before += p.lines();
  for (const plane::Plumb& x : plane.plumbs()) {
    const auto of = std::prev(std::find_if(rows.begin(), rows.end(), [&](const auto& r) { return r.first > x.row; }));
    const double box = of->second->box((static_cast<double>(of->second->first + x.row - of->first) + 0.5) * plane.frame().each);
    const float T = s.depth(box), at = s.turn().across().at((x.cell + 0.5) * kRows / EqPlane::kCells);
    const Vec2 mid = s.turn().projector()(at, 0.5f * (stand.at + x.db * stand.perDb - turn::kHeight), T);
    double best = 0.0;
    for (int dx = -1; dx <= 1; ++dx) best = std::max(best, light({mid.x + static_cast<float>(dx), mid.y}) - 0.5 * (light({mid.x - 6.0f, mid.y}) + light({mid.x + 6.0f, mid.y})));
    const size_t later = box > w.now ? 1 : 0;
    thread[later] += best, ++threads[later];
  }
  REQUIRE(n[0] > 5);
  REQUIRE(n[1] > 5);
  REQUIRE(threads[0] > 0);
  REQUIRE(threads[1] > 0);
  const double hills = sum[1] / n[1] / (sum[0] / n[0]), lines = thread[1] / threads[1] / (thread[0] / threads[0]);
  MESSAGE("the hill over what comes is " << hills << " of the one over what was played (" << sum[0] / n[0] << "), its thread " << lines << " (" << thread[0] / threads[0] << ")");
  CHECK(hills > 0.55);
  CHECK(hills < 0.95);
  CHECK(lines > 0.55);
}

TEST_CASE("visualizer ahead: what a dynamic band has just done is in the plane on either side of a seam, what comes is as it was") {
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
  s.press("ahead");
  s.play(9.5, 0.5 + 0.03);
  const EqPlane& plane = s.turn().eqPlane();
  const double each = plane.frame().each;
  const auto deep = [&](double song) {  // in all the places where it lies: the least
    float least = 0.0f;
    int n = 0;
    for (const EqPlane::Part& p : plane.frame().parts)
      if (const auto k = static_cast<int64_t>(std::floor(song / each)); k >= p.first && k <= p.last)
        if (const auto db = plane.at(k, p.moved); !db.empty()) least = std::min(least, *std::min_element(db.begin(), db.end())), ++n;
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
      CAPTURE(mode);
      CAPTURE(ahead);
      Rounds s;
      s.open();  // (both tracks sound, everywhere)
      s.loop(8.0, 10.0);
      if (ahead) s.press("ahead");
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
      int frames = 0, loud = 0, land = 0, before = 0;
      while (s.at < 9.95) {
        step();
        const double now = s.turn().window().now;
        ++frames, loud += edge() > 0 ? 1 : 0;
        if (s.turn().mode() == TurnMode::Front) continue;
        for (double bar = 8.05; bar < s.at - 0.02; bar += 0.05) {
          const auto h = s.heights(now - (s.at - bar) * kB);
          land += *std::max_element(h.begin(), h.end()) > 1e-3f ? 1 : 0;
        }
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

TEST_CASE("visualizer ahead: a loop's seams have nothing of what the song has on either side of it") {
  // A pixel spans several of the picture's columns. The loop is silent, the song beside it is not, or it is silent too: the same picture.
  const auto seen = [](bool ahead, bool beside) {
    Rounds s(640, 480);
    for (const auto& [name, rgb] : {std::pair{"Pad", 0x8499F0u}, std::pair{"Bass", 0x4BB416u}}) {
      (void)s.track(name, rgb, doc::TrackKind::Audio);
      const uint32_t source = s.port.list.back().source;
      vtest::print(s.port.store, source, 1, name, 0.0, 32.0, beside);
      vtest::print(s.port.store, source, 1, name, 32.0, 40.0, false);
      vtest::print(s.port.store, source, 1, name, 40.0, 64.0, beside);
    }
    s.show(6, 10);
    s.loop(8.0, 10.0);
    s.to("turned");
    if (ahead) s.press("ahead");
    s.play(8.0, 5.3);  // (more than the box holds: nothing in it was played before the loop)
    return s.picture();
  };
  for (const bool ahead : {false, true}) {
    CAPTURE(ahead);
    const Image silent = seen(ahead, false), loud = seen(ahead, true);
    REQUIRE(silent.rgba.size() == loud.rgba.size());
    const auto [most, mean] = apart(silent, loud, {0, 0, static_cast<int32_t>(silent.width), static_cast<int32_t>(silent.height)});
    MESSAGE("ahead " << ahead << ": mean " << mean << ", most " << most);
    CHECK(most <= 1);
  }
}

TEST_CASE("visualizer ahead: what is heard again leaves its old place empty, for the hand too") {
  Rounds s(1500, 700);
  s.open(16.0, "Pad");
  s.loop(8.0, 10.0);
  s.play(8.0, 4.7);  // at 8.7
  const double now = s.turn().window().now;
  for (double back = 0.05; back < 4.6; back += 0.1) {
    CAPTURE(back);
    CHECK(s.bare(now - back * kB) == (back > 2.0));
  }
  CHECK_FALSE(s.bare(now - 5.5 * kB));  // what was there before the loop was heard once
  // A brush does nothing on the empty floor. (The same bars, nearer to now, take it.)
  s.hold(PlotMode::EqBrush);
  s.brushOf(18.0, 24.0, 0.3);
  const auto stroke = [&](double back) {
    std::optional<Vec2> at;
    for (double hz = 300.0; hz < 6000.0 && !at; hz *= 1.02) at = s.seen(now - back * kB, hz);
    REQUIRE(at.has_value());
    const Vec2 p = *at;
    const size_t steps = s.steps();
    s.d.move(p), s.d.down(p);
    s.frames(12);
    s.d.up(p);
    s.landed();
    return s.steps() - steps;
  };
  CHECK(stroke(3.5) == 0);
  CHECK(s.strokesOf("Pad").empty());
  CHECK(stroke(0.4) == 1);
  s.ctx.togglePlay();
}

TEST_CASE("visualizer ahead: nothing is guessed: where nothing was printed is the floor; without a loop what an earlier pass has printed is there") {
  for (const bool loops : {true, false}) {
    CAPTURE(loops);
    Rounds s;
    s.open(10.0);  // printed so far: ten bars
    if (loops) s.loop(6.0, 12.0);
    s.press("ahead");
    s.play(8.0, 0.5);
    const auto highest = [&](double bar) {
      const auto h = s.heights(bar * kB);
      return *std::max_element(h.begin(), h.end());
    };
    CHECK(highest(9.0) > 0.2f);
    CHECK(highest(9.8) > 0.2f);
    CHECK(highest(10.2) < 1e-3f);
    CHECK(highest(11.0) < 1e-3f);
    // It is printed as it is played: there at once.
    for (const VisualizerSource& x : s.port.list) vtest::print(s.port.store, x.source, 1, x.name, 40.0, 48.0);
    s.at = 9.9;
    s.frames(30);
    CHECK(highest(10.05) > 0.2f);
    s.ctx.togglePlay();
  }
}

// ---- the hand --------------------------------------------------------------------------------------------------------------------

TEST_CASE("visualizer ahead: painted on what comes it is seen at once, and heard when the song gets there") {
  Rounds s(1500, 700);
  s.open(16.0, "Pad");
  s.loop(8.0, 12.0);
  s.press("ahead");
  s.w->tools().setMode(PlotMode::EqBrush);
  s.brushOf(18.0, 24.0, 0.3);
  s.play(11.5, 1.5 + 4.0);  // at 9
  const double now = s.turn().window().now;
  // The first place in bar 11 that nothing stands before.
  double box = 0.0, hz = 0.0;
  for (double b = 1.4; b < 2.0 && hz == 0.0; b += 0.05)
    for (double f = 300.0; f < 3000.0 && hz == 0.0; f *= 1.03)
      if (s.seen(now + b * kB, f)) box = now + b * kB, hz = f;
  REQUIRE(hz > 0.0);
  const double bar = s.songAt(box) / kB;
  CHECK(bar == doctest::Approx(s.at + (box - now) / kB));
  const Vec2 p = *s.seen(box, hz);
  const auto high = [&](double b) {  // the highest around there, of what comes
    float most = 0.0f;
    const float F = s.turn().across().at(static_cast<double>(dsp::sourceRowOf(static_cast<float>(hz))));
    for (double x = b - 0.05; x < b + 0.05; x += 0.01)
      for (int k = -2; k <= 2; ++k) most = std::max(most, s.turn().ground().cloth(F + 0.01f * static_cast<float>(k), s.depth(x * kB)) + turn::kHeight);
    return most;
  };
  const float was = high(bar + 0.1);
  CHECK(was > 0.05f);
  const size_t steps = s.steps();
  s.d.move(p), s.d.down(p);
  s.frames(24);
  const float under = high(bar + 0.1);  // (held)
  const auto dent = [&] {  // of the plane there
    const EqPlane& plane = s.turn().eqPlane();
    const auto n = static_cast<int64_t>(std::floor((bar + 0.1) * kB / plane.frame().each));
    for (const EqPlane::Part& p : plane.frame().parts)
      if (p.from >= s.turn().window().now && n >= p.first && n <= p.last) return plane.at(n, p.moved)[static_cast<size_t>(dsp::sourceRowOf(static_cast<float>(hz)) * EqPlane::kCells / dsp::SourceColumn::kRows)];
    return 0.0f;
  };
  CHECK(dent() < -6.0f);
  s.d.up(p);
  s.landed();
  s.frames(1);
  CHECK(s.steps() == steps + 1);
  CHECK(heardAt(s, bar + 0.1, hz) < -6.0);
  CHECK(std::fabs(heardAt(s, s.at, hz)) < 0.3);  // not yet
  CHECK(under < 0.8f * was);
  CHECK(high(bar + 0.1) < 0.8f * was);
  // It comes, and there it is: the EQ in the front edge is what was painted.
  while (s.at < bar + 0.1) s.frames(1);
  CHECK(s.turn().window().now == doctest::Approx(s.at * kB).epsilon(1e-4));
  CHECK(heardAt(s, s.at, hz) < -6.0);
  REQUIRE(s.ctx.store().undo());
  CHECK(s.strokesOf("Pad").empty());
}

TEST_CASE("visualizer ahead: over the seam a stroke goes on at the loop's beginning, a line stays on its side") {
  for (const PlotMode tool : {PlotMode::EqBrush, PlotMode::EqLine}) {
    CAPTURE(static_cast<int>(tool));
    Rounds s(1500, 700);
    s.open(16.0, "Pad");
    s.loop(8.0, 12.0);
    s.press("ahead");
    s.w->tools().setMode(tool);
    s.brushOf(18.0, 24.0, 0.3);
    s.play(11.5, 1.8 + 4.0);  // at 9.3
    const double now = s.turn().window().now, seam = now + (12.0 - s.at) * kB;
    CHECK(s.turn().landTime().at(now).to == doctest::Approx(seam));
    double hz = 0.0;
    const double before = 0.3, after = 0.3;
    for (double f = 300.0; f < 3000.0 && hz == 0.0; f *= 1.02)
      if (s.seen(seam - before * kB, f)) hz = f;
    REQUIRE(hz > 0.0);
    const Vec2 p = *s.seen(seam - before * kB, hz);
    const size_t steps = s.steps();
    s.d.move(p), s.d.down(p);
    if (tool == PlotMode::EqBrush) {
      s.frames(72);  // (still: 0.6 of a bar runs by under it)
    } else {
      // … to a place on the other side, over the level plane the press started on.
      const auto from = s.turn().ground().under(p);
      REQUIRE(from.has_value());
      const Vec2 q = s.turn().projector()(from->F + 0.1f, from->H, s.depth(seam + after * kB));
      for (int i = 1; i <= 10; ++i) s.d.move({p.x + (q.x - p.x) * 0.1f * static_cast<float>(i), p.y + (q.y - p.y) * 0.1f * static_cast<float>(i)}), s.d.advance(1.0 / 60.0);
      s.d.up(q);
    }
    if (tool == PlotMode::EqBrush) {
      s.d.up(p), s.landed();
      CHECK(s.steps() == steps + 1);
      CHECK(heardAt(s, 11.9, hz) < -6.0);
      CHECK(heardAt(s, 8.15, hz) < -6.0);
      for (double b = 8.7; b < 11.4; b += 0.1) CHECK(std::fabs(heardAt(s, b, hz)) < 0.3);  // nothing on the way
      CHECK(std::fabs(heardAt(s, 12.4, hz)) < 0.3);                                        // … nor behind the loop
      REQUIRE(s.ctx.store().undo());
      CHECK(s.strokesOf("Pad").empty());
    } else {
      CHECK(s.steps() <= steps + 1);
      CHECK(std::isfinite(heardAt(s, 9.0, hz)));
    }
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
  s.press("ahead");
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

// ---- the switch ------------------------------------------------------------------------------------------------------------------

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

TEST_CASE("visualizer ahead: a highlight goes over the seam and lies at the loop's end and at its beginning") {
  Rounds s(1500, 700);
  s.open(16.0);
  s.loop(8.0, 12.0);
  s.press("ahead");
  s.play(11.5, 3.1 + 4.0);  // at 10.6: both seams are in the box
  const HighlightTool& tool = s.w->readout().tool(HighlightReadout::On::Song);
  // A place `off` bars from a seam that nothing stands before.
  const auto find = [&](double seam, double off) {
    for (double f = 300.0; f < 3000.0; f *= 1.02)
      if (const auto p = s.seen(seam + off * kB, f)) return *p;
    FAIL("nothing is in sight there");
    return Vec2{};
  };
  // Dragged from there so many bars on; a loop: there over one side and back over the other. Returns where the pointer is.
  const auto drag = [&](Vec2 p, double bars, ui::Mods m) {
    std::vector<Vec2> way;
    const auto to = [&](int i, double side) { way.push_back(beside(s, p, bars * i / 8.0, 0.015f * static_cast<float>(i) + static_cast<float>(side * std::sin(0.3926991 * i)))); };
    const double side = (m & mod::kShift) != 0 ? 0.0 : 0.08;
    for (int i = 1; i <= 8; ++i) to(i, side);
    for (int i = 7; i > 0 && side != 0.0; --i) to(i, -side);
    s.d.move(p, m), s.d.down(p, PointerButton::Left, m);
    for (const Vec2 q : way) s.d.move(q, m);
    return way.back();
  };
  const auto over = [&](double from, double to) {  // it is there, from bar `from` over the seam to `to`
    REQUIRE(tool.has());
    const HighlightShape& h = tool.shape();
    REQUIRE(h.goesRound());
    REQUIRE(h.times().size() == 2);
    CHECK(h.times()[0].x0 / kB == doctest::Approx(from).epsilon(0.004));
    CHECK(h.times()[0].x1 / kB == doctest::Approx(12.0));
    CHECK(h.times()[1].x0 / kB == doctest::Approx(8.0));
    CHECK(h.times()[1].x1 / kB == doctest::Approx(to).epsilon(0.004));
  };
  for (const bool behind : {false, true})  // the seam that comes, and the one that was gone over
    for (const bool back : {false, true})  // from the loop's end to its beginning, and the other way
      for (const ui::Mods m : {ui::Mods{mod::kShift}, ui::Mods{mod::kNone}}) {
        CAPTURE(behind); CAPTURE(back); CAPTURE(m);
        const double seam = s.turn().window().now + (behind ? 8.0 - s.at : 12.0 - s.at) * kB;
        const Vec2 p = find(seam, back ? 0.35 : -0.35);
        const double way = back ? -0.7 : 0.7;
        const Ticks marker = s.ctx.startMarker();
        Vec2 q = drag(p, way, m);
        CHECK(tool.drawing());
        CHECK(tool.shape().goesRound());
        s.d.press({key::kEscape, mod::kNone});
        CHECK_FALSE(tool.has());
        s.d.up(q, PointerButton::Left, m);
        CHECK(s.ctx.startMarker() == marker);
        q = drag(p, way, m);
        s.d.up(q, PointerButton::Left, m);
        over(11.65, 8.35);
        CHECK(static_cast<double>(s.ctx.startMarker()) / kB == doctest::Approx(11.65).epsilon(0.004));
        CHECK(s.w->readout().clear());
      }
  // What the card says is of both, and only of them.
  const auto sum = [&](std::initializer_list<HighlightShape::Time> times, uint32_t source) {
    const HighlightShape::Bounds& b = tool.shape().bounds();
    std::vector<PrintStore::Region> r;
    for (const HighlightShape::Time& t : times) {
      r.push_back({});
      r.back().from = std::llround(t.x0), r.back().to = std::llround(t.x1);
      r.back().fLo = dsp::sourceRowHz(static_cast<float>(b.row0)), r.back().fHi = dsp::sourceRowHz(static_cast<float>(b.row1));
    }
    return s.port.store.view(false).energy(source, r);
  };
  {
    const double seam = s.turn().window().now + (12.0 - s.at) * kB;
    s.d.up(drag(find(seam, -0.35), 0.6, mod::kShift), PointerButton::Left, mod::kShift);
    s.frames(20);
    const auto t = tool.shape().times();
    REQUIRE(t.size() == 2);
    const double long_ = t[0].x1 - t[0].x0 + t[1].x1 - t[1].x0;
    REQUIRE(s.w->readout().shares().rows.size() == s.port.list.size());
    for (size_t i = 0; i < s.port.list.size(); ++i) {
      const double both = sum({t[0], t[1]}, s.port.list[i].source), one = sum({t[0]}, s.port.list[i].source);
      CHECK(s.w->readout().shares().rows[i].power == doctest::Approx(both / long_).epsilon(0.01));
      CHECK(both > 1.05 * one);
    }
    CHECK(s.w->readout().when().starts_with("Bars 12."));  // (the ruler's first bar is 1)
    CHECK(s.w->readout().when().find("9.") != std::string::npos);
  }
  // Moved by its part at the beginning, all of it: before the seam it is in one piece, over the seam again in two.
  {
    const HighlightShape was = tool.shape();
    const double seam = s.turn().window().now + (12.0 - s.at) * kB;
    std::optional<Vec2> p;
    for (double r = was.bounds().row0 + 1.0; r < was.bounds().row1 && !p; r += 1.0) p = s.seen(seam + 0.12 * kB, dsp::sourceRowHz(static_cast<float>(r)));
    REQUIRE(p.has_value());
    s.d.drag(*p, beside(s, *p, -0.5, 0.0f), 8);
    REQUIRE(tool.has());
    CHECK_FALSE(tool.shape().goesRound());
    CHECK(tool.shape().begins() / kB == doctest::Approx(was.begins() / kB - 0.5).epsilon(0.004));
    CHECK(tool.shape().ends() / kB == doctest::Approx(was.ends() / kB + 4.0 - 0.5).epsilon(0.004));
    CHECK(tool.shape().area() == doctest::Approx(was.area()).epsilon(0.01));
    p.reset();
    for (double r = was.bounds().row0 + 1.0; r < was.bounds().row1 && !p; r += 1.0) p = s.seen(seam - 0.4 * kB, dsp::sourceRowHz(static_cast<float>(r)));
    REQUIRE(p.has_value());
    s.d.drag(*p, beside(s, *p, 0.5, 0.0f), 8);
    over(was.begins() / kB, was.ends() / kB);
    CHECK(s.w->readout().clear());
  }
}

// VS.39: with the brush. A stroke over the seam is in both; one that is added to it as well, and what it was added to stays.
TEST_CASE("visualizer ahead: a highlight is painted over the seam, and added to there") {
  Rounds s(1500, 700);
  s.open(16.0);
  s.loop(8.0, 12.0);
  s.press("find-brush");
  s.press("ahead");
  s.play(11.5, 3.1 + 4.0);  // at 10.6: both seams are in the box
  const HighlightTool& tool = s.w->readout().tool(HighlightReadout::On::Song);
  s.w->readout().setVisible(false);  // (its card may lie where one paints)
  const auto paint = [&](double seam, double off, double bars, float up, ui::Mods m) {
    std::optional<Vec2> p;
    for (double f = 300.0; f < 3000.0 && !p; f *= 1.02) p = s.seen(seam + off * kB, f);
    REQUIRE(p.has_value());
    s.d.move(*p, m), s.d.down(*p, PointerButton::Left, m);
    Vec2 q = *p;
    for (int i = 1; i <= 24; ++i) {
      q = beside(s, *p, bars * i / 24.0, up * static_cast<float>(i) / 24.0f);
      s.d.move(q, m);
    }
    CHECK(tool.drawing());
    CHECK(tool.shows());
    s.d.up(q, PointerButton::Left, m);
  };
  for (const bool behind : {false, true})
    for (const bool back : {false, true}) {
      CAPTURE(behind); CAPTURE(back);
      const double seam = s.turn().window().now + (behind ? 8.0 - s.at : 12.0 - s.at) * kB;
      paint(seam, back ? 0.3 : -0.3, back ? -0.6 : 0.6, 0.0f, mod::kNone);
      REQUIRE(tool.has());
      const HighlightShape one = tool.shape();
      REQUIRE(one.goesRound());
      REQUIRE(one.times().size() == 2);
      const double wide = 24.0 * s.turn().landMap().ticksPerPx / kB;  // (the brush, in bars)
      CHECK(one.times()[0].x0 / kB == doctest::Approx(11.7 - wide).epsilon(0.004));
      CHECK(one.times()[0].x1 / kB == doctest::Approx(12.0));
      CHECK(one.times()[1].x0 / kB == doctest::Approx(8.0));
      CHECK(one.times()[1].x1 / kB == doctest::Approx(8.3 + wide).epsilon(0.004));
      // Added to: at the loop's beginning, and over the seam a second time.
      paint(seam, 0.4, 0.3, 0.0f, mod::kShift);
      REQUIRE(tool.has());
      CHECK(tool.shape().ends() / kB > 8.65);
      CHECK(tool.shape().area() > one.area());
      int lost = 0;
      const HighlightShape::Bounds& b = one.bounds();
      for (int i = 0; i < 40; ++i)
        for (int k = 0; k < 20; ++k)
          for (const HighlightShape::Time& t : one.times()) {
            const HighlightPoint at{t.x0 + (t.x1 - t.x0) * (i + 0.5) / 40.0, b.row0 + (b.row1 - b.row0) * (k + 0.5) / 20.0};
            // (well inside: an edge may move by a part of a px)
            bool in = true;
            for (const double e : {-1.0, 1.0}) in = in && one.contains({at.x + e * 2.0 * s.turn().landMap().ticksPerPx, at.row}) && one.contains({at.x, at.row + e});
            lost += in && !tool.shape().contains(at) ? 1 : 0;
          }
      CHECK(lost == 0);
      const double area = tool.shape().area();
      paint(seam, -0.2, 0.3, 0.0f, mod::kShift);
      CHECK(tool.shape().area() < area + one.area());
      CHECK(s.w->readout().clear());
    }
}

// VS.39: the line around it only moves along while the song plays. At the seam all of the box goes back by the loop's length.
TEST_CASE("visualizer ahead: the light line around a highlight is there in every frame over the seam") {
  // A loop of half the box, and one so short that it goes back by no more than the line is laid beyond it.
  for (const auto& [ahead, bars] : {std::pair{false, 4.0}, std::pair{true, 4.0}, std::pair{false, 0.5}, std::pair{true, 0.5}}) {
    CAPTURE(ahead);
    CAPTURE(bars);
    Rounds s(1100, 560);
    s.open(16.0);
    s.loop(12.0 - bars, 12.0);
    if (ahead) s.press("ahead");
    s.play(11.6, 0.3 + 6.0 * bars);  // at 11.9
    s.w->readout().setVisible(false);
    HighlightShape box;
    box.box({(12.0 - 0.45 * bars) * kB, 90.0}, {(12.0 - 0.2 * bars) * kB, 190.0});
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
      const double before = s.at;
      s.at += Rounds::kStep;
      if (s.at >= s.b) s.at -= s.b - s.a;
      rounds += s.at < before ? 1 : 0;
      s.transport.setPlayheadTick(static_cast<Ticks>(s.at * kB));
      s.d.advance(1.0 / 60.0);
      const vtest::LightLine kept = frame();
      REQUIRE(put({}, HighlightReadout::On::None).points.empty());
      const vtest::LightLine anew = put(box, HighlightReadout::On::Song);  // (laid from the beginning)
      REQUIRE(anew.points.size() > 40);
      REQUIRE(kept.points.size() > 40);
      most = std::max(most, vtest::LightLine::apart(kept, anew));
    }
    MESSAGE(std::string(ahead ? "with what comes" : "without") << ", " << bars << " bars: " << most << " px at most from the line laid anew");
    CHECK(most < 3.0);
    REQUIRE(rounds == 1);
  }
}

TEST_CASE("visualizer ahead: a highlight that is held while the seam comes and goes by under it") {
  Rounds s(1500, 700);
  s.open(16.0);
  s.loop(8.0, 12.0);
  s.press("ahead");
  s.play(8.5, 2.8);  // at 11.3
  const HighlightTool& tool = s.w->readout().tool(HighlightReadout::On::Song);
  const double now = s.turn().window().now;
  std::optional<Vec2> p;
  double hz = 300.0;
  for (; hz < 3000.0 && !p; hz *= 1.02) p = s.seen(now + 0.3 * kB, hz);
  REQUIRE(p.has_value());
  const Vec2 q = beside(s, *p, 0.0, 0.15f);
  s.d.move(*p, mod::kShift), s.d.down(*p, PointerButton::Left, mod::kShift), s.d.move(q, mod::kShift);
  REQUIRE(tool.drawing());
  double last = -1.0;
  int wrong = 0;
  for (int i = 0; i < 108; ++i) {  // 0.9 of a bar: now goes round as well
    s.frames(1);
    const double off = std::fabs(tool.shape().ends() / kB - (11.6 + Rounds::kStep * (i + 1)));
    const HighlightShape& h = tool.shape();
    wrong += std::fabs(h.begins() / kB - 11.6) < 0.05 ? 0 : 1;
    wrong += std::min(off, std::fabs(off - 4.0)) < 0.05 ? 0 : 1;
    const double wide = (h.times().size() > 1 ? h.times()[1].x1 - h.times()[1].x0 : 0.0) + h.times()[0].x1 - h.times()[0].x0;
    wrong += wide > last ? 0 : 1;
    last = wide;
  }
  CHECK(wrong == 0);
  CHECK(s.at < 9.0);
  s.d.up(q, PointerButton::Left, mod::kShift);
  REQUIRE(tool.shape().times().size() == 2);
  const double row = 0.5 * (tool.shape().bounds().row0 + tool.shape().bounds().row1);
  // It is lit on every round, and in Flat it is at both places.
  s.to("flat");
  s.ctx.togglePlay();
  s.settle(0.3);
  s.bars(*s.w, 7, 13);
  s.settle(0.3);
  s.w->readout().setVisible(false);
  const Image img = *s.d.render();
  (void)s.w->readout().clear();
  s.settle(0.1);
  const Image free = *s.d.render();
  const IRect r = s.w->print().plotRect();
  const auto dark = [&](double bar) {  // how much darker than without it, over the height of the box
    double with = 0.0, without = 0.0;
    const auto x = static_cast<int32_t>(s.w->print().xOfTick(bar * kB)), y = static_cast<int32_t>(s.w->print().yOfRow(row));
    for (int32_t i = -3; i <= 3; ++i)
      for (int32_t k = -3; k <= 3; ++k)
        for (int c = 0; c < 3; ++c) {
          const auto px = static_cast<uint32_t>(std::clamp(x + i, r.x, r.right() - 1)), py = static_cast<uint32_t>(std::clamp(y + k, r.y, r.bottom() - 1));
          with += img.pixel(px, py)[c], without += free.pixel(px, py)[c];
        }
    return with / without;
  };
  CHECK(dark(11.8) > 0.95);
  CHECK(dark(8.25) > 0.95);
  for (const double bar : {7.6, 9.2, 10.5, 11.3, 12.4}) CHECK(dark(bar) < 0.8);
}

// VS.19: the solo in the card is over when the card is about others; that the land goes on at the loop's beginning is no such thing.
TEST_CASE("visualizer ahead: a solo in the card of a highlight over the seam lasts from round to round") {
  for (const bool shows : {false, true}) {  // (the pictures, too, show only who is soloed)
    CAPTURE(shows);
    Rounds s(1500, 700);
    s.open(16.0);
    s.loop(8.0, 12.0);
    s.press("ahead");
    ViewPrefs prefs = s.ctx.viewPrefs();
    prefs.visualizerSoloShows = shows;
    s.ctx.setViewPrefs(prefs);
    s.play(11.0, 4.3);  // at 11.3
    const HighlightReadout& card = s.w->readout();
    const HighlightTool& tool = card.tool(HighlightReadout::On::Song);
    const doc::TrackId bass = s.port.byName("Bass")->track, pad = s.port.byName("Pad")->track;
    const auto heard = [&](doc::TrackId t) { return s.ctx.soloHeard(*doc::findTrackPtr(*s.ctx.doc(), t)); };
    const auto pressS = [&](const char* name) {
      for (size_t i = 0; i < card.rows().size(); ++i)
        if (card.rows()[i].name == name) return s.d.click(vtest::centre(card.soloRect(i)));
      FAIL("no row " << name);
    };
    const auto around = [&](double off, double bars, int held = 0) {  // a box from `off` bars before the seam that comes, held for so many frames
      const double seam = s.turn().window().now + (12.0 - s.at) * kB;
      std::optional<Vec2> p;
      for (double f = 300.0; f < 3000.0 && !p; f *= 1.02) p = s.seen(seam - off * kB, f);
      REQUIRE(p.has_value());
      const Vec2 q = beside(s, *p, bars, 0.15f);
      int over = 0;
      s.d.move(*p, mod::kShift), s.d.down(*p, PointerButton::Left, mod::kShift), s.d.move(q, mod::kShift);
      for (int i = 0; i < held; ++i) s.frames(1), over += heard(bass) ? 0 : 1;
      s.d.up(q, PointerButton::Left, mod::kShift);
      s.frames(10);
      CHECK(over == 0);
    };
    around(0.3, 0.6);
    REQUIRE(tool.shape().goesRound());
    pressS("Bass"), s.frames(2);
    REQUIRE(heard(bass));
    REQUIRE_FALSE(heard(pad));
    // Two rounds and a half: now goes over the seam, through both parts, and the seam that comes is another one each time.
    const HighlightShape was = tool.shape();
    int lost = 0;
    for (int i = 0; i < 1200; ++i) s.frames(1), lost += heard(bass) && !heard(pad) && card.on() == HighlightReadout::On::Song ? 0 : 1;
    CHECK(lost == 0);
    CHECK(tool.shape() == was);
    // Another one that is held while the seam goes by under it, and let go: he is in there, he goes on.
    s.frames(static_cast<int>((11.3 - s.at + (s.at > 11.3 ? 4.0 : 0.0)) / Rounds::kStep));
    around(0.2, 0.4, 100);
    CHECK(s.at < 9.0);
    CHECK(tool.shape().goesRound());
    CHECK_FALSE(tool.shape() == was);
    CHECK(heard(bass));
    // Gone: what the project has soloed, nobody.
    s.d.press({key::kEscape, mod::kNone});
    s.frames(2);
    CHECK_FALSE(tool.has());
    CHECK_FALSE(heard(bass));
    s.ctx.togglePlay();
  }
}

// VS.50: "Cut in this section" of such a highlight is a stroke at the loop's end and one at its beginning, always or when it gets loud; the rest of the
// song, in the loop and beside it, sounds as before.
TEST_CASE("visualizer ahead: a highlight over the seam is cut on both sides of it and nowhere else, in one step") {
  for (const bool loud : {false, true}) {
    CAPTURE(loud);
    Rounds s(1500, 700);
    s.open(16.0);
    s.loop(8.0, 12.0);
    s.press("ahead");
    s.play(11.0, 4.3);  // at 11.3
    const HighlightReadout& card = s.w->readout();
    const HighlightTool& tool = card.tool(HighlightReadout::On::Song);
    const doc::TrackId pad = s.port.byName("Pad")->track;
    const double seam = s.turn().window().now + (12.0 - s.at) * kB;
    std::optional<Vec2> p;
    for (double f = 300.0; f < 3000.0 && !p; f *= 1.02) p = s.seen(seam - 0.3 * kB, f);
    REQUIRE(p.has_value());
    s.d.drag(*p, beside(s, *p, 0.6, 0.15f), 8, mod::kShift);
    s.frames(10);
    const std::vector<HighlightShape::Time> times(tool.shape().times().begin(), tool.shape().times().end());
    REQUIRE(times.size() == 2);
    CHECK(card.when().starts_with("Bars 12."));  // (the ruler's first bar is 1)
    CHECK(card.when().find(" \xE2\x80\x93 13 and 9 \xE2\x80\x93 9.") != std::string::npos);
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
    for (size_t i = 0; i < 2; ++i) {  // (the strokes in the order of the song: the loop's beginning first)
      const doc::PaintedStroke& k = made[i];
      CHECK(std::fabs(static_cast<double>(k.from + kPpq / 8) - times[1 - i].x0) <= 1.0);
      CHECK(std::fabs(static_cast<double>(k.to - kPpq / 8) - times[1 - i].x1) <= 1.0);
      CHECK(k.threshold().has_value() == loud);
      CHECK(k.db() == doctest::Approx(-3.0).epsilon(0.01));
    }
    const doc::PaintEq eq = *doc::paintEq(*s.ctx.doc(), pad);
    for (const doc::PaintBand& b : eq.bands) CHECK(b.gain.lane != nullptr);  // no line: nothing that lasts all the song
    CHECK(s.ctx.status().find(card.when().substr(5)) != std::string::npos);
    // The other choice, named.
    choose(loud ? "Cut in the whole song when it gets loud" : "Cut in the whole song");
    CHECK(s.steps() == steps + 2);
    CHECK(strokes().size() == 2);
    CHECK(s.ctx.status().find("in the whole song") != std::string::npos);
    REQUIRE(s.ctx.store().undo());
    REQUIRE(s.ctx.store().undo());
    CHECK(strokes().empty());
    CHECK(tool.has());
  }
}

// A place of the song that is not in the loop's turn (another bar was clicked, the song began again) is a jump: what is under the hand then
// is another place, and when that is before the song's start nothing is done.
TEST_CASE("visualizer ahead: the song jumps under a brush that is held on what comes, or behind now") {
  for (const double off : {1.2, -1.2}) {  // bars from now
    CAPTURE(off);
    Rounds s(1500, 700);
    s.open(16.0, "Pad");
    s.press("ahead");
    s.play(9.0, 2.0);
    s.hold(PlotMode::EqBrush);
    s.brushOf(18.0, 24.0, 0.3);
    s.frames(10);
    std::optional<Vec2> p;
    double hz = 300.0;
    for (; hz < 3000.0 && !p; hz *= 1.02) p = s.seen(s.turn().window().now + off * kB, hz);
    REQUIRE(p.has_value());
    const double pressed = s.at + off;
    s.d.move(*p), s.d.down(*p);
    s.frames(6);
    s.at = 0.3;
    s.frames(54);  // it glides for 42 of them
    const double now = s.at;
    s.d.up(*p);
    s.landed();
    s.frames(10);
    const auto painted = [&](double bar) { return std::fabs(heardAt(s, bar, hz / 1.02)); };
    CHECK(painted(pressed + 0.03) > 6.0);
    if (off > 0.0) CHECK(painted(now + off - 0.04) > 6.0);  // … and on what comes there
    for (double b = 0.0; b < pressed - 0.5; b += 0.05)
      if (off < 0.0 || std::fabs(b - now - off) > 0.45) CHECK(painted(b) < 0.3);
  }
}
TEST_CASE("visualizer ahead: the song jumps under a highlight that is being drawn on what comes, or behind now") {
  for (const double off : {1.2, -1.2}) {  // bars from now
    CAPTURE(off);
    Rounds s(1500, 700);
    s.open(16.0, "Pad");
    s.press("ahead");
    s.play(9.0, 2.0);
    s.hold(PlotMode::Find);
    s.frames(10);
    std::optional<Vec2> p;
    for (double hz = 300.0; hz < 3000.0 && !p; hz *= 1.02) p = s.seen(s.turn().window().now + off * kB, hz);
    REQUIRE(p.has_value());
    s.d.move(*p, mod::kShift), s.d.down(*p, PointerButton::Left, mod::kShift);
    const Vec2 q = beside(s, *p, 0.1, 0.15f);
    s.d.move(q, mod::kShift);
    s.frames(4);
    const HighlightTool& highlight = s.w->readout().tool(HighlightReadout::On::Song);
    REQUIRE(highlight.drawing());
    const HighlightShape::Bounds was = highlight.shape().bounds();
    s.at = 0.3;
    int moved = 0;
    for (int i = 0; i < 54; ++i) s.frames(1), moved += highlight.shape().bounds() == was ? 0 : 1;
    s.d.up(q, PointerButton::Left, mod::kShift);
    REQUIRE(highlight.has());
    if (off < 0.0) {
      CHECK(moved == 0);
      CHECK(highlight.shape().bounds() == was);
    } else {
      CHECK(std::fabs(highlight.shape().bounds().x0 / kB - s.at - off - 0.1) < 0.1);  // its end is where the hand is on what comes there
    }
  }
}

TEST_CASE("visualizer ahead: the switch is there in 3D and is remembered; without it nothing lies before now") {
  Rounds s;
  s.open();
  const Widget* b = s.turn().find("ahead");
  REQUIRE(b != nullptr);
  CHECK(b->visible());
  CHECK_FALSE(s.ctx.viewPrefs().visualizerAhead);
  s.loop(8.0, 11.0);
  s.play(9.0, 1.0);
  CHECK(s.turn().window().t1 == s.turn().window().now);
  CHECK(s.turn().rows().back().T == doctest::Approx(1.0));
  s.press("ahead");
  CHECK(s.ctx.viewPrefs().visualizerAhead);
  // It opens evenly, and now goes on meanwhile.
  double room = 0.0, now = s.turn().window().now;
  for (int i = 0; i < 40; ++i) {
    s.frames(1);
    const double is = s.turn().window().t1 - s.turn().window().now;
    CHECK(is >= room);
    CHECK(is - room < 0.08 * (s.turn().window().t1 - s.turn().window().t0));
    CHECK(s.turn().window().now > now);
    room = is, now = s.turn().window().now;
  }
  CHECK(room / (s.turn().window().t1 - s.turn().window().t0) == doctest::Approx(1.0 / 3.0));
  s.to("front");
  CHECK_FALSE(b->visible());
  s.frames(2);
  CHECK(s.turn().window().t1 == doctest::Approx(s.turn().window().now));  // (from the front there is no time to be seen)
  s.to("flat");
  CHECK_FALSE(s.turn().visible());
  s.to("turned");
  CHECK(b->visible());
  s.frames(60);
  CHECK(s.turn().window().t1 - s.turn().window().now > 1.0);
  // Stopped it stands where the song will begin, as without it.
  s.ctx.togglePlay();
  s.settle(1.0);
  CHECK(s.turn().window().now == static_cast<double>(s.ctx.startMarker()));
  s.press("ahead");
  CHECK_FALSE(s.ctx.viewPrefs().visualizerAhead);
}

// The box goes away under the hand without a jump of the song, too: what comes opens, the loop is moved.
TEST_CASE("visualizer ahead: a held brush paints where it was put down and where it is then, not what goes by while Ahead opens") {
  for (const bool pressed : {false, true}) {  // the song starts under the brush, its first frame still at the marker; it is put down just after "Ahead"
    CAPTURE(pressed);
    Rounds s(1500, 700);
    s.open(16.0, "Pad");
    s.ctx.placeStart(static_cast<Ticks>(10.0 * kB));
    s.w->tools().setMode(PlotMode::EqBrush);
    s.brushOf(18.0, 24.0, 0.3);
    if (!pressed) s.press("ahead");
    s.d.advance(1.0);
    if (pressed) s.play(10.0, 0.75), s.press("ahead"), s.frames(3);
    std::optional<Vec2> p;
    const double at = s.turn().window().now - 2.5 * kB;
    double hz = 300.0;
    for (; hz < 3000.0 && !p; hz *= 1.02) p = s.seen(at, hz);
    REQUIRE(p.has_value());
    s.d.move(*p), s.d.down(*p);
    if (!pressed) {
      s.d.advance(1.0 / 60.0);
      s.at = 10.0, s.transport.setPlayheadTick(static_cast<Ticks>(10.0 * kB)), s.ctx.play();
      s.d.advance(1.0 / 60.0);
    }
    s.frames(60);
    s.d.up(*p), s.landed(), s.frames(1);
    const auto painted = [&](double bar) { return std::fabs(heardAt(s, bar, hz / 1.02)); };
    const double there = s.at - 2.5 + 8.0 / 3.0;  // (a third of the box further on)
    CHECK(painted(at / kB) > 6.0);
    CHECK(painted(there - 0.1) > 6.0);
    for (double b = at / kB + 0.35; b < there - 0.75; b += 0.05) CHECK(painted(b) < 0.3);
    s.ctx.togglePlay();
  }
}

TEST_CASE("visualizer ahead: the loop's start is moved under a brush that is held on what comes: nothing is painted on the way") {
  Rounds s(1500, 700);
  s.open(16.0, "Pad");
  s.loop(8.0, 12.0);
  s.press("ahead");
  s.w->tools().setMode(PlotMode::EqBrush);
  s.brushOf(18.0, 24.0, 0.3);
  s.play(11.5, 0.1 + 4.0);  // at 11.6
  std::optional<Vec2> p;
  double hz = 300.0;
  for (; hz < 3000.0 && !p; hz *= 1.02) p = s.seen(s.turn().window().now + 0.8 * kB, hz);
  REQUIRE(p.has_value());
  s.d.move(*p), s.d.down(*p), s.frames(3);
  s.loop(9.5, 12.0);
  s.frames(6);
  s.d.up(*p), s.landed(), s.frames(1);
  const auto painted = [&](double bar) { return std::fabs(heardAt(s, bar, hz / 1.02)); };
  CHECK(painted(8.4) > 6.0);
  CHECK(painted(9.95) > 6.0);  // (0.4 of a bar behind the seam, a little later)
  for (double b = 8.7; b < 9.7; b += 0.05) CHECK(painted(b) < 0.3);
  s.ctx.togglePlay();
}

TEST_CASE("visualizer ahead: the song jumps within its loop under a stroke that is moved, or a highlight, on the next round") {
  for (const double to : {8.6, 11.05, 10.0}) {  // the hand is then over: the round that is played; the next one; that, with the next one in the picture
    CAPTURE(to);
    for (const bool stroke : {true, false}) {
      CAPTURE(stroke);
      Rounds s(1500, 700);
      s.open(16.0, "Pad");
      s.loop(8.0, 12.0);
      s.press("ahead");
      if (stroke) s.w->tools().setMode(PlotMode::EqBrush), s.brushOf(4.0, 24.0, 0.3);
      s.play(11.0, 4.6);  // at 11.6
      const auto find = [&](double box, double lo, double hi) {
        for (double f = lo; f < hi; f *= 1.005)
          if (const auto at = s.seen(box, f)) return std::pair{*at, f};
        FAIL("nothing is in sight there");
        return std::pair{Vec2{}, 0.0};
      };
      std::pair<Vec2, double> on = find(s.turn().window().now + 0.7 * kB, 300.0, 3000.0);
      const ui::Mods m = stroke ? mod::kCtrl : mod::kShift;
      if (stroke) {
        s.d.move(on.first), s.d.down(on.first), s.d.up(on.first), s.landed(), s.frames(1);
        const auto k = s.strokesOf("Pad");
        REQUIRE(k.size() == 1);
        const double off = 0.5 * static_cast<double>(k[0].from + k[0].to) - 8.0 * kB;
        on = find(s.turn().window().now + (12.0 - s.at) * kB + off, 0.85 * on.second, 1.15 * on.second);
      }
      const Vec2 p = on.first;
      s.d.move(p, m), s.d.down(p, PointerButton::Left, m);
      const Vec2 q = beside(s, p, 0.2, stroke ? 0.0f : 0.02f);
      s.d.move(q, m);
      s.frames(2);
      // Where that is in the box, from now, on the plane the press began on.
      const auto from = s.turn().ground().under(p);
      REQUIRE(from.has_value());
      const auto& w = s.turn().window();
      const double hand = (w.t0 + 0.5 * (static_cast<double>(s.turn().ground().led(q, *from).T) + 1.0) * (w.t1 - w.t0) - w.now) / kB;
      s.at = to;
      s.frames(60);
      double song = s.at + hand;
      if (song >= 12.0) song -= 4.0;
      s.d.up(q, PointerButton::Left, m), s.landed(), s.frames(1);
      if (stroke) {
        const auto k = s.strokesOf("Pad");
        REQUIRE(k.size() == 1);
        CHECK(std::fabs(0.5 * static_cast<double>(k[0].from + k[0].to) / kB - song) < 0.1);  // it is under the hand
      } else {
        // From where it was begun to the hand, the shorter way: never most of the loop.
        const HighlightTool& tool = s.w->readout().tool(HighlightReadout::On::Song);
        REQUIRE(tool.has());
        double ticks = 0.0, near_ = 1e9;
        for (const HighlightShape::Time& t : tool.shape().times()) ticks += t.x1 - t.x0, near_ = std::min({near_, std::fabs(t.x0 / kB - song), std::fabs(t.x1 / kB - song)});
        CHECK(near_ < 0.1);
        CHECK(ticks < 2.0 * kB);
      }
      s.ctx.togglePlay();
    }
  }
}

// The ring is drawn over the seam: so is the paint, at the loop's end and at its beginning, with the hand still or quick.
TEST_CASE("visualizer ahead: a brush whose ring lies over the seam paints both sides, and a quick one leaves no hole there") {
  for (const double way : {0.0, 0.6, -0.6}) {  // a click; in one move over it, in either direction
    CAPTURE(way);
    Rounds s(1500, 700);
    s.open(16.0, "Pad");
    s.loop(8.0, 12.0);
    s.press("ahead");
    s.w->tools().setMode(PlotMode::EqBrush);
    s.brushOf(18.0, 24.0, 0.3);
    s.play(11.5, 3.0);  // at 10.5
    const double seam = s.turn().window().now + (12.0 - s.at) * kB, off = way == 0.0 ? -0.03 : -0.5 * way;
    std::optional<Vec2> p;
    double hz = 300.0;
    for (; hz < 3000.0 && !p; hz *= 1.01) p = s.seen(seam + off * kB, hz);
    REQUIRE(p.has_value());
    hz /= 1.01;
    const auto from = s.turn().ground().under(*p);
    REQUIRE(from.has_value());
    // The same place of the plane it began on, further along the song (beside(), not to the last pixel: a brush is wide).
    const Vec2 want = s.turn().projector()(from->F, from->H, from->T + s.depth(way * kB) - s.depth(0.0));
    Vec2 q = *p;
    for (int i = 0; i < 100 && way != 0.0; ++i) {
      const auto got = s.turn().ground().led(q, *from);
      const Vec2 there = s.turn().projector()(got.F, from->H, got.T);
      q = {q.x + want.x - there.x, q.y + want.y - there.y};
    }
    const size_t steps = s.steps();
    s.d.move(*p), s.d.down(*p);
    if (way != 0.0) s.d.move(q);
    s.d.up(q), s.landed(), s.frames(1);
    CHECK(s.steps() == steps + 1);
    const auto painted = [&](double bar) { return std::fabs(heardAt(s, bar, hz)); };
    const double before = way == 0.0 ? 0.08 : 0.3, after = way == 0.0 ? 0.04 : 0.3;  // (bars that are under it on either side)
    for (double b = 12.0 - before; b < 12.0; b += 0.02) CHECK(painted(b) > 3.0);
    for (double b = 8.0; b < 8.0 + after; b += 0.02) CHECK(painted(b) > 3.0);
    for (double b = 8.6; b < 11.4; b += 0.05) CHECK(painted(b) < 0.3);
    REQUIRE(s.ctx.store().undo());
    CHECK(s.strokesOf("Pad").empty());
    s.ctx.togglePlay();
  }
}

TEST_CASE("visualizer ahead: what is printed late at the end of a loop from the song's first bar is there at once") {
  Rounds s;
  s.open(3.6);  // (the slope after it is over long before the seam)
  s.loop(0.0, 4.0);
  s.press("ahead");
  s.play(3.0, 1.05);  // just over the seam
  const auto high = [&] {
    const auto h = s.heights(s.turn().landTime().at(s.turn().window().now).from - 0.05 * kB);
    return *std::max_element(h.begin(), h.end());
  };
  CHECK(high() < 0.01f);
  for (const VisualizerSource& x : s.port.list) vtest::print(s.port.store, x.source, 1, x.name, 14.4, 16.0);
  s.frames(3);
  CHECK(high() > 0.2f);
  s.ctx.togglePlay();
}

TEST_CASE("visualizer ahead: what the window writes of itself is what its button shows") {
  Rounds s;
  s.open();
  s.press("ahead");
  ViewPrefs p = s.ctx.viewPrefs();
  p.visualizerAhead = false;  // (another project's window, whose settings come over with the tab)
  s.ctx.setViewPrefs(p);
  s.press("summed");
  CHECK(static_cast<const Toggle*>(s.turn().find("ahead"))->on() == s.ctx.viewPrefs().visualizerAhead);
}

// The ring lies over the seam for a while, on both sides of it: each has the pass once, also when the hand goes on over it.
TEST_CASE("VS.16 visualizer ahead: one slow pass over a loop's seam gives every place under it its dB once, on both sides") {
  enum { Over, ToAndFro, Held };  // the hand goes over it; there and back in one press; it is held still, and the seam goes by under it
  for (const int how : {Over, ToAndFro, Held}) {
    CAPTURE(how);
    Rounds s(1500, 700);
    s.open(16.0, "Pad");
    s.loop(8.0, 10.0);
    s.press("ahead");
    s.w->tools().setMode(PlotMode::EqBrush);
    s.brushOf(1.0, 24.0, 0.5);
    s.play(9.0, 2.4);  // at 9.4, in the second round
    const double seam = s.turn().window().now + (10.0 - s.at) * kB, off = -0.45;
    std::optional<Vec2> p;
    double hz = 300.0;
    for (; hz < 3000.0 && !p; hz *= 1.01) p = s.seen(seam + off * kB, hz);
    REQUIRE(p.has_value());
    hz /= 1.01;
    const auto at = [&](double bars) { return beside(s, *p, bars, 0.0f); };
    const size_t steps = s.steps();
    s.d.move(*p), s.d.down(*p);
    if (how == Held) {
      s.frames(static_cast<int>(std::lround(-2.0 * off / Rounds::kStep)));
      s.d.up(*p);
    } else {
      constexpr int kWay = 60;
      for (int i = 1; i <= kWay; ++i) s.d.move(at(-2.0 * off * i / kWay));
      for (int i = kWay - 1; how == ToAndFro && i >= 0; --i) s.d.move(at(-2.0 * off * i / kWay));
      s.d.up(how == ToAndFro ? *p : at(-2.0 * off));
    }
    s.landed(), s.frames(1);
    CHECK(s.steps() == steps + 1);
    const double db = how == ToAndFro ? -2.0 : -1.0;
    for (double b = 9.6; b < 9.999; b += 0.02) CHECK(heardAt(s, b, hz) == doctest::Approx(db).epsilon(0.12));
    const double turned = how == ToAndFro ? 8.28 : 8.4;  // (where it turned, at 8.45, it never went away: as far as the brush reaches it was there once)
    for (double b = 8.0; b < turned; b += 0.02) CHECK(heardAt(s, b, hz) == doctest::Approx(db).epsilon(0.12));
    CHECK(heardAt(s, 8.4, hz) == doctest::Approx(-1.0).epsilon(0.12));
    for (double b = 7.0; b < 11.0; b += 0.02) CHECK(heardAt(s, b, hz) > 1.15 * db);  // nowhere more
    for (double b = 8.95; b < 9.05; b += 0.02) CHECK(std::fabs(heardAt(s, b, hz)) < 0.1);
    REQUIRE(s.ctx.store().undo());
    CHECK(s.strokesOf("Pad").empty());
    s.ctx.togglePlay();
  }
}

// VS.31: what was heard again nearer to now is empty floor. A brush that comes over it to the land behind it painted nothing in between.
TEST_CASE("VS.16 visualizer ahead: a brush that goes over a stretch without land paints on both sides of it, and nothing there") {
  Rounds s(1500, 700);
  s.open(16.0, "Pad");
  s.loop(8.0, 10.0);
  s.w->tools().setMode(PlotMode::EqBrush);
  s.brushOf(1.0, 24.0, 0.5);
  s.play(9.0, 2.0);  // at 9 in the second round: of the first there is what comes after 9, and what lies before the loop
  const double seam = s.turn().window().now - 1.0 * kB;
  std::optional<Vec2> p;
  double hz = 300.0;
  for (; hz < 3000.0 && !p; hz *= 1.01) p = s.seen(seam - 2.6 * kB, hz);
  REQUIRE(p.has_value());
  hz /= 1.01;
  const size_t steps = s.steps();
  s.d.move(*p), s.d.down(*p);
  constexpr int kWay = 80;
  for (int i = 1; i <= kWay; ++i) s.d.move(beside(s, *p, 2.2 * i / kWay, 0.0f));  // from 7.4 to 9.6
  s.d.up(beside(s, *p, 2.2, 0.0f));
  s.landed(), s.frames(1);
  CHECK(s.steps() == steps + 1);
  for (double b = 7.45; b < 7.8; b += 0.02) CHECK(heardAt(s, b, hz) == doctest::Approx(-1.0).epsilon(0.12));
  for (double b = 9.2; b < 9.55; b += 0.02) CHECK(heardAt(s, b, hz) == doctest::Approx(-1.0).epsilon(0.12));
  for (double b = 8.25; b < 8.75; b += 0.02) CHECK(std::fabs(heardAt(s, b, hz)) < 0.05);
}

TEST_CASE("visualizer ahead pictures" * doctest::test_suite("slow")) {
  Rounds s(1300, 760);
  s.song();
  s.show(8, 16);
  s.loop(8.0, 16.0);
  (void)s.bellOf(s.w->target().track, 900.0, -9.0);
  s.to("turned");
  s.play(12.0, 5.0);
  s.save("ahead_off");
  s.press("ahead");
  s.frames(120);
  s.save("ahead_early");
  s.frames(420);
  s.save("ahead_late");
  s.loop(12.0, 14.0);
  s.at = 12.0;
  s.frames(600);
  s.save("ahead_short");
}
