// VS.30 (docs/plans/VS.md): the land's heights without what the analysis cannot tell (src/views/src/visualizer/land_ease.h).
//   a tone     stands as high as its peak, in its row, above noise and next to another tone; one that comes and goes too
//   noise      is as high as it is on average, and nearly the same from row to row
//   the lows   a hit begins where it begins, keeps its height, falls away over the slices after it, and is over then
//   a moment   a short kick keeps its height and its time, a gap of 30 ms in a bass note is one, from near and far (sound, through the analyser)
//   a slope    has the colour of the track it is one of, on the land too, next to another track's note, without a mark
//   the ground stays as dark as it is where nothing sounds, whatever side the light comes from
//   an EQ over all tracks that goes leaves the colours as they are
//   a seam     what lies over it has no say; what is printed anew before a slice does, on the land too

#include <doctest/doctest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <random>
#include <vector>

#include "../../src/views/src/visualizer/land_ease.h"
#include "../../src/views/src/visualizer/print_pane.h"
#include "../../src/views/src/visualizer/turn_view.h"
#include "../../src/views/src/visualizer/visualizer_window.h"
#include "pq/ui/renderer.h"
#include "visualizer_turned.h"

using namespace pq;
using namespace pq::ui;
using namespace pq::views;
using namespace pq::views::visualizer;
using pq::views::vtest::kBar;
using pq::views::vtest::Turned;

namespace {

constexpr double kColumn = static_cast<double>(dsp::PrintStore::kColumnTicks);
constexpr uint32_t kTone = 236, kNext = 242, kLate = 330, kHit = 60;  // rows: 1.4 kHz, two of them 6 rows apart, 7.6 kHz, 59 Hz

bool sounds(int64_t c) { return c / 24 % 2 == 0; }  // kLate: a quarter of a second, and as long not
float dB(float power) { return 10.0f * std::log10(std::max(power, 1e-12f)); }

// Noise as the analysis prints it: a level that is different in every cell, and a hole in two of five.
struct Printed {
  std::mt19937 rng{3};
  std::uniform_real_distribution<float> u{0.0f, 1.0f};
  static constexpr float kNoise = 1e-4f;  // on average
  dsp::SourceColumn column(int64_t c, int64_t hit) {
    dsp::SourceColumn x{};
    x.silent = false;
    for (uint32_t r = 200; r < kRows; ++r) x.power[r] = u(rng) < 0.4f ? 0.0f : -kNoise / 0.6f * std::log(std::max(u(rng), 1e-6f));
    x.power[kTone] = 0.01f * (0.7f + 0.3f * u(rng));
    x.power[kNext] = 0.003f;
    if (sounds(c)) x.power[kLate] = 0.002f;
    if (c == hit)
      for (uint32_t r = kHit - 6; r <= kHit + 6; ++r) x.power[r] = 0.01f;
    return vtest::steady(x);
  }
};

struct Hilly : Turned {
  int64_t hit = 0;
  Printed printed;
  explicit Hilly(int64_t hitAt) : hit(hitAt) {
    (void)track("Noise", 0xB18CFF);
    write(0, static_cast<int64_t>(16.0 * static_cast<double>(kBar) / kColumn));
    ctx.setStartMarker(12 * kBar);
    show(4, 12);
    to("turned");
    settle();
    REQUIRE(picture().columnTicks() == doctest::Approx(kColumn));
    REQUIRE(turn().sliceColumns() > 1);
  }
  void write(int64_t a, int64_t b) {
    for (int64_t c = a; c < b; ++c) port.store.write(0, static_cast<double>(c) * kColumn, static_cast<double>(c + 1) * kColumn, port.list.front().revision, printed.column(c, hit));
    port.store.flush(0);
  }
  const PrintPicture& picture() { return w->print().picture(); }
  int64_t per() { return turn().sliceColumns(); }
  std::vector<float> eased(int64_t n) {
    std::vector<float> h(kRows);
    TurnView::Coat coat;
    (void)turn().slice(n, h.data(), coat);
    return h;
  }
  std::vector<float> peaks(int64_t n) {
    std::vector<float> h(kRows, 0.0f);
    for (int64_t c = n * per(); c < (n + 1) * per(); ++c) {
      const uint16_t* of = picture().heights(c);
      REQUIRE(of != nullptr);
      for (uint32_t r = 0; r < kRows; ++r) h[r] = std::max(h[r], static_cast<float>(of[r]) / 65535.0f);
    }
    return h;
  }
};
int64_t columnAt(double bar) { return static_cast<int64_t>(bar * static_cast<double>(kBar) / kColumn); }
// Two tracks: a hit at bar 8, a note held all the time 22 rows over it.
constexpr uint32_t kHeld = kHit + 22;
struct TwoTracks : Turned {
  static constexpr const char* kNames[] = {"Hit", "Held"};
  int64_t hit;
  explicit TwoTracks(int64_t at) : hit(at) {
    (void)track(kNames[0], 0xF08A3C), (void)track(kNames[1], 0x4A7DF5);
    for (uint32_t i = 0; i < 2; ++i) {
      for (int64_t c = columnAt(2.0); c < columnAt(14.0); ++c) {
        dsp::SourceColumn x{};
        x.silent = false;
        const uint32_t row = i == 0 ? kHit : kHeld;
        if (i == 1 || (c >= hit && c < hit + 3))
          for (uint32_t r = row - 3; r <= row + 3; ++r) x.power[r] = 0.01f;
        port.store.write(port.list[i].source, static_cast<double>(c) * kColumn, static_cast<double>(c + 1) * kColumn, port.list[i].revision, vtest::steady(x));
      }
      port.store.flush(port.list[i].source);
    }
    ctx.setStartMarker(10 * kBar);  // (the land ends there: what lies outside of it nobody composes again)
    show(6, 10);
    w->setMarks(MarkLook::Off);
    to("turned");
    settle();
  }
  struct Slice {
    std::vector<float> h = std::vector<float>(kRows);
    std::array<uint32_t, kRows> tints{};
  };
  Slice slice(int64_t n) {
    Slice s;
    TurnView::Coat coat;
    (void)w->turn().slice(n, s.h.data(), coat);
    s.tints = w->turn().tints();
    return s;
  }
};
// The track `s` has last, sounding like `of` (seconds) through the analyser, at the fixture's tempo.
template <class F>
void printSound(Turned& s, double seconds, F&& of) {
  dsp::SourceKernel kernel(vtest::kRate);
  dsp::SourceAnalyzer x(kernel, 0.0);
  const double step = kernel.hopFrames() * vtest::kTicksPerFrame;
  const VisualizerSource& to = s.port.list.back();
  std::vector<float> l(4096);
  for (int64_t i = 0; i < static_cast<int64_t>(seconds * vtest::kRate); i += 4096) {
    for (int64_t k = 0; k < 4096; ++k) l[static_cast<size_t>(k)] = static_cast<float>(of(static_cast<double>(i + k) / vtest::kRate));
    x.push(l.data(), l.data(), 4096, [&](const dsp::SourceColumn& c) {
      const double n = c.centre / kernel.hopFrames();
      s.port.store.write(to.source, std::max(0.0, (n - 0.5) * step), (n + 0.5) * step, to.revision, vtest::steady(c));
    });
  }
  s.port.store.flush(to.source);
}
float hueOf(uint32_t rgb8) { return oklchOf((rgb8 & 255u) << 16 | (rgb8 & 0xFF00u) | (rgb8 >> 16 & 255u)).h; }
float hueApart(float a, float b) { return std::fabs(std::remainder(a - b, 360.0f)); }

}  // namespace

TEST_CASE("visualizer ease: a tone stands as high as its peak and in its row, noise as high as it is on average") {
  Hilly s(columnAt(8.0));
  const int64_t a = columnAt(6.0) / s.per(), b = columnAt(10.0) / s.per();
  const RowHeights& law = s.w->print().picture().high();
  double before = 0.0, after = 0.0, mean = 0.0;
  int cells = 0;
  for (int64_t n = a; n < b; ++n) {
    const std::vector<float> was = s.peaks(n), is = s.eased(n);
    for (const uint32_t r : {kTone, kNext, kLate}) {
      if (r == kLate && !(sounds(n * s.per()) && sounds((n + 1) * s.per() - 1))) continue;
      CHECK(is[r] >= was[r] - 1e-4f);
      CHECK(std::max_element(is.begin() + r - 3, is.begin() + r + 4) - is.begin() == r);
    }
    for (uint32_t r = 262; r < 312; ++r) {
      before += static_cast<double>(std::fabs(law.levelDb(r + 1, was[r + 1]) - law.levelDb(r, was[r])));
      after += static_cast<double>(std::fabs(law.levelDb(r + 1, is[r + 1]) - law.levelDb(r, is[r])));
      mean += static_cast<double>(law.levelDb(r, is[r])), ++cells;
    }
  }
  before /= cells, after /= cells, mean /= cells;
  MESSAGE("noise from row to row: " << before << " dB as it was printed, " << after << " dB; its height " << mean << " dB, on average it is " << dB(Printed::kNoise));
  CHECK(before > 2.0);
  CHECK(after < 0.35 * before);
  CHECK(std::fabs(mean - static_cast<double>(dB(Printed::kNoise))) < 2.0);
}

TEST_CASE("visualizer ease: the noise of a 24-bit file is silence to the prints, a 16-bit one's hardly more (VS.51)") {
  dsp::SourceKernel kernel(vtest::kRate);
  std::mt19937 rng{5};
  std::uniform_real_distribution<float> u{-0.5f, 0.5f};
  for (const int bits : {24, 16}) {
    CAPTURE(bits);
    dsp::PrintStore store;
    dsp::SourceAnalyzer x(kernel, 0.0);
    const float step = std::exp2(static_cast<float>(1 - bits));
    std::vector<float> l(4096), r(4096);
    int64_t columns = 0, traces = 0;
    float most = 0.0f;
    for (int i = 0; i < 24; ++i) {
      for (size_t k = 0; k < l.size(); ++k) l[k] = step * (u(rng) + u(rng) + u(rng)), r[k] = step * (u(rng) + u(rng) + u(rng));  // (dithered and rounded)
      x.push(l.data(), r.data(), 4096, [&](const dsp::SourceColumn& c) {
        ++columns;
        for (uint32_t k = 0; k < kRows && !c.silent; ++k) most = std::max(most, c.power[k]), traces += dB(c.power[k]) > kSilenceDb ? 1 : 0;
      });
    }
    MESSAGE(bits << " bits' noise: " << dB(most) << " dB at most in a cell, " << 100.0 * static_cast<double>(traces) / static_cast<double>(columns * kRows) << " % of the cells over silence");
    REQUIRE(columns > 50);
    if (bits == 24) CHECK(traces == 0);
    for (uint32_t k = 0; k < kRows; k += 16) CHECK(RowHeights(3.0f).heightOf(k, dB(most)) < 0.015f);
  }
}

TEST_CASE("visualizer ease: from the front everything is as high as it was printed, and on the way there in between") {
  Hilly s(columnAt(8.0));
  const int64_t a = columnAt(6.0) / s.per(), b = columnAt(10.0) / s.per();
  std::vector<std::vector<float>> land;
  for (int64_t n = a; n < b; ++n) land.push_back(s.eased(n));
  s.d.leave();
  s.settle(2.0);
  const Image turned = s.Turned::picture();
  s.press("front");
  s.d.advance(0.25);  // (half of it)
  REQUIRE(s.d.render().ok());
  int between = 0;
  for (int64_t n = a; n < b; ++n) {
    const std::vector<float> was = s.peaks(n), is = s.eased(n), &eased = land[static_cast<size_t>(n - a)];
    for (uint32_t r = 0; r < kRows; ++r) {
      CHECK_UNARY(is[r] >= std::min(was[r], eased[r]) - 1e-5f);
      CHECK_UNARY(is[r] <= std::max(was[r], eased[r]) + 1e-5f);
      between += std::fabs(is[r] - was[r]) > 1e-3f && std::fabs(is[r] - eased[r]) > 1e-3f ? 1 : 0;
    }
  }
  CHECK(between > 1000);
  // … and so are the terrain, which mixes the two by itself, and the pointer's land.
  const float way = turn::frontOf(s.turn().pose(), turn::endsOf(s.home(), turn::kFront));
  REQUIRE(way > 0.05f);
  REQUIRE(way < 0.95f);
  CHECK(s.turn().terrain().picture().second == doctest::Approx(way));
  const TurnView::Window& w = s.turn().window();
  for (int64_t n = a; n < b; n += 7) {
    const std::vector<float> was = s.peaks(n), is = s.eased(n), &eased = land[static_cast<size_t>(n - a)];
    const auto T = static_cast<float>(2.0 * ((static_cast<double>(n) + 0.5) * static_cast<double>(s.per()) * kColumn - w.t0) / (w.t1 - w.t0) - 1.0);
    for (uint32_t r = 1; r + 1 < kRows; ++r) {
      CHECK(is[r] == doctest::Approx(eased[r] + (was[r] - eased[r]) * way).epsilon(1e-4).scale(1.0));
      const float ground = s.turn().ground().cloth(s.turn().across().at(static_cast<double>(r) + 0.5), T), drawn = (2.0f * is[r] - 1.0f) * turn::kHeight;
      CHECK(ground >= drawn - 2e-3f);
      if (r == kTone) CHECK(ground == doctest::Approx(drawn).epsilon(2e-3).scale(1.0));
    }
  }
  s.settle();
  const RowHeights& law = s.picture().high();
  double less = 0.0, off = 0.0;
  for (int64_t n = a; n < b; ++n) {
    const std::vector<float> was = s.peaks(n), is = s.eased(n), &eased = land[static_cast<size_t>(n - a)];
    for (uint32_t r = 0; r < kRows; ++r) off = std::max(off, std::fabs(static_cast<double>(is[r] - was[r])));
    for (uint32_t r = 262; r < 312; ++r) less += static_cast<double>(law.levelDb(r, is[r]) - law.levelDb(r, eased[r]));
  }
  less /= 50.0 * static_cast<double>(b - a);
  MESSAGE("a slice of the noise is " << less << " dB higher from the front");
  CHECK(off < 1e-6);
  CHECK(less > 2.0);
  // The slices that are drawn are the ones one would make now, there and back.
  s.d.leave();
  s.settle(2.0);
  const Image front = s.Turned::picture();
  const float tilt = s.turn().slope();
  s.turn().setSlope(tilt + 0.5f);
  s.settle(0.1);
  s.turn().setSlope(tilt);
  s.settle(2.0);
  CHECK(vtest::apart(front, s.Turned::picture(), s.w->print().rect()).first == 0.0f);
  s.to("turned");
  s.d.leave();
  s.settle(2.0);
  CHECK(vtest::apart(turned, s.Turned::picture(), s.w->print().rect()).first == 0.0f);
}

TEST_CASE("visualizer ease: a hit in the lows begins where it begins, keeps its height and falls away") {
  const int64_t hit = columnAt(8.0) + 2;
  Hilly s(hit);
  const int64_t n = hit / s.per();
  const float top = s.peaks(n)[kHit];
  REQUIRE(top > 0.4f);
  CHECK(s.eased(n)[kHit] == doctest::Approx(top).epsilon(1e-4));
  CHECK(s.eased(n - 1)[kHit] == 0.0f);
  CHECK(s.peaks(n + 1)[kHit] == 0.0f);
  float before = top;
  for (int64_t k = 1; k <= 3; ++k) {
    const float is = s.eased(n + k)[kHit];
    CHECK(is < before);
    CHECK((k > 2 || is > 0.1f * top));
    before = is;
  }
  CHECK(s.eased(n + 2 + (LandEase::kReach + s.per() - 1) / s.per())[kHit] == 0.0f);
  // Across, too: beside its edge it falls away and doesn't break off.
  const std::vector<float> h = s.eased(n);
  CHECK(h[kHit + 8] < h[kHit + 6]);
  CHECK(h[kHit + 8] > 0.5f * h[kHit + 6]);
}

TEST_CASE("visualizer ease: a short kick keeps its height and its time, a gap of 30 ms in a bass note stays one, from near and far") {
  constexpr double kTwoPi = 6.283185307179586, kABar = 240.0 / vtest::kBpm, kAt = 9.0 * kABar + 0.013;
  // 0.7 at most, falling by half every 21 ms; from 110 Hz down to 50.
  const auto kick = [&](double t) {
    const double u = t - kAt;
    return u < 0.0 || u > 0.2 ? 0.0 : 0.7 * std::exp(-u / 0.03) * std::min(1.0, u / 0.001) * std::sin(kTwoPi * (50.0 * u + 60.0 * 0.012 * (1.0 - std::exp(-u / 0.012))));
  };
  const auto tone = [&](double t) {
    const double u = t - kAt, open = std::clamp((u < 0.0 ? -u : u - 0.03) / 0.002, 0.0, 1.0);
    return 0.35 * std::min(1.0, t / 0.01) * open * std::sin(kTwoPi * 55.0 * t);
  };
  const auto row = static_cast<uint32_t>(dsp::sourceRowOf(55.0f));
  for (const bool gap : {false, true})
    for (const double bars : {8.0, 4.0, 2.0, 1.0}) {
      CAPTURE(gap);
      CAPTURE(bars);
      Turned s;
      (void)s.track(gap ? "Bass" : "Kick", 0x4BB416, doc::TrackKind::Audio);
      if (gap) printSound(s, 12.0 * kABar, tone);
      else printSound(s, 12.0 * kABar, kick);
      s.ctx.setStartMarker(static_cast<Ticks>(9.6 * static_cast<double>(kBar)));
      s.show(9.6 - bars, 9.6);
      s.to("turned");
      const PrintPicture& p = s.w->print().picture();
      const int64_t per = s.turn().sliceColumns(), at = static_cast<int64_t>(kAt / kABar * static_cast<double>(kBar) / p.columnTicks());
      // The highest near 55 Hz, slice by slice, dB over the ground: as printed, and on the land. From 0.1 s before it to 0.4 s after it
      // (VS.51: the slope after a hit goes down to silence now, not to where the picture was black: up to 0.1 s more).
      std::vector<float> printed, land;
      const int64_t first = (at - 10) / per, last = (at + 40) / per;
      for (int64_t n = first; n <= last; ++n) {
        std::array<float, kRows> h;
        TurnView::Coat coat;
        (void)s.turn().slice(n, h.data(), coat);
        float most = 0.0f, is = 0.0f;
        for (uint32_t r = row - (gap ? 6 : 20); r <= row + (gap ? 6 : 20); ++r) {
          is = std::max(is, h[r]);
          for (int64_t c = n * per; c < (n + 1) * per; ++c) most = std::max(most, static_cast<float>(p.heights(c)[r]) / 65535.0f);
        }
        printed.push_back(most / kHeightPerDb), land.push_back(is / kHeightPerDb);
      }
      const auto place = [](const std::vector<float>& v, auto it) { return it - v.begin(); };
      if (!gap) {
        const auto most = std::max_element(land.begin(), land.end());
        CHECK(place(land, most) == place(printed, std::max_element(printed.begin(), printed.end())));
        CHECK(std::fabs(*most - *std::max_element(printed.begin(), printed.end())) < 0.1f);
        for (size_t i = 0; i < land.size() && printed[i] == 0.0f; ++i) CHECK(land[i] == 0.0f);  // (nothing before it)
        CHECK(land.back() == 0.0f);
        continue;
      }
      const float note = printed.front(), deep = note - *std::min_element(printed.begin(), printed.end());
      const auto least = std::min_element(land.begin(), land.end());
      MESSAGE(bars << " bars in view, " << per << " columns a slice: the gap is " << deep << " dB deep as printed, " << note - *least << " dB on the land");
      CHECK(land.front() == doctest::Approx(note).epsilon(0.001));
      CHECK(land.back() == doctest::Approx(note).epsilon(0.001));
      CHECK(deep > 5.5f);  // (all that the analysis tells of it: its window is four times as long)
      CHECK(note - *least >= (per > 1 ? 0.98f : 0.5f) * deep);  // (from column to column it finds single holes, deeper than the gap)
      const int64_t slice = first + place(land, least);
      CHECK((slice + 1) * per > at);
      CHECK(slice * per <= at + 9);  // 30 ms, and half its window
    }
}

TEST_CASE("visualizer ease: every slope has the colour of the track it is one of") {
  TwoTracks s(columnAt(8.0));
  const int64_t per = s.turn().sliceColumns(), first = s.hit / per, last = first + LandEase::kSlices + (LandEase::kReach + per) / per;
  // Each track alone says how high it is there.
  std::array<std::vector<TwoTracks::Slice>, 2> alone;
  std::array<float, 2> hue{};
  for (size_t i = 0; i < 2; ++i) {
    s.alone(TwoTracks::kNames[i]);
    s.settle();
    for (int64_t n = first; n <= last; ++n) alone[i].push_back(s.slice(n));
    hue[i] = hueOf(alone[i].front().tints[i == 0 ? kHit : kHeld]);
    s.alone(TwoTracks::kNames[i]);
    s.settle();
  }
  REQUIRE(hueApart(hue[0], hue[1]) > 90.0f);
  const Image seen = s.picture();
  std::array<int, 2> slopes{}, shown{}, right{};
  for (int64_t n = first; n <= last; ++n) {
    const TwoTracks::Slice both = s.slice(n);
    const auto k = static_cast<size_t>(n - first);
    for (uint32_t r = kHit - 20; r < kHeld + 20; ++r) {
      const float a = alone[0][k].h[r], b = alone[1][k].h[r];
      if (std::fabs(a - b) < 0.03f || std::max(a, b) < 0.1f) continue;  // (as much the one's as the other's; hardly there)
      const size_t whose = a > b ? 0 : 1;
      CAPTURE(n - first);
      CAPTURE(r);
      CHECK(hueApart(hueOf(both.tints[r]), hue[whose]) < 5.0f);
      ++slopes[whose];
      // On the land: a pixel of that hue in the place, whatever the light makes of it.
      if (std::max(a, b) < 0.25f || std::fabs(a - b) < 0.1f) continue;
      // (as high as it is drawn: a pointer is over a cloth that spans the gap between the two)
      const TurnView::Window& w = s.turn().window();
      const double tick = (static_cast<double>(n) + 0.5) * static_cast<double>(per) * kColumn;
      const Land::Place at{s.turn().across().at(static_cast<double>(r) + 0.5), (2.0f * std::max(a, b) - 1.0f) * turn::kHeight, static_cast<float>(2.0 * (tick - w.t0) / (w.t1 - w.t0) - 1.0)};
      if (!s.turn().ground().seen(at)) continue;
      const Vec2 p = s.turn().projector()(at.F, at.H, at.T);
      // (The outline of a hill runs through pixels: one beside it will do.)
      bool there = false, is = false;
      for (int q = 0; q < 9; ++q) {
        const uint8_t* const px = seen.pixel(static_cast<uint32_t>(p.x) + static_cast<uint32_t>(q % 3) - 1, static_cast<uint32_t>(p.y) + static_cast<uint32_t>(q / 3) - 1);
        const Oklch c = oklchOf(uint32_t{px[0]} << 16 | uint32_t{px[1]} << 8 | px[2]);
        if (c.C < 0.03f) continue;
        there = true, is = is || hueApart(c.h, hue[whose]) < hueApart(c.h, hue[1 - whose]);
      }
      if (there) ++shown[whose], right[whose] += is ? 1 : 0;
    }
  }
  for (size_t i = 0; i < 2; ++i) {
    CAPTURE(TwoTracks::kNames[i]);
    MESSAGE(TwoTracks::kNames[i] << ": " << slopes[i] << " cells, " << right[i] << " of " << shown[i] << " places on the land in its colour");
    CHECK(slopes[i] > 40);
    CHECK(shown[i] > 20);
    CHECK(right[i] >= 0.95 * shown[i]);
  }
}

namespace {
// An EQ over all tracks that does something in one stretch only, as a stroke on the master's does.
struct Stroke final : RowGain {
  double from = 0.0, to = 0.0;
  Stroke(double a, double b) : from(a), to(b) {}
  TickSpan acts() const noexcept override { return {from, to}; }
  uint32_t over(double a, double b, float* out) const noexcept override {
    std::fill_n(out, kRows, a < to && b > from ? 0.25f : 1.0f);
    return 0;
  }
};
}  // namespace

TEST_CASE("visualizer ease: when the EQ over all tracks goes, every column still says whose colour its heights have") {
  constexpr int64_t kColumns = 640, kFrom = 200, kTo = 264;
  dsp::PrintStore store;
  std::vector<PrintPicture::Source> shown(2);
  for (uint32_t i = 0; i < 2; ++i) {
    dsp::SourceColumn x{};
    x.silent = false;
    for (uint32_t r = i == 0 ? kHit : kTone; r < (i == 0 ? kHit : kTone) + 24; ++r) x.power[r] = 0.01f;
    store.write(i, 0.0, static_cast<double>(kColumns) * kColumn, 1, x);
    store.flush(i);
    shown[i].number = i, shown[i].colour = Oklch{0.72f, 0.13f, 40.0f + 200.0f * static_cast<float>(i)};
  }
  const PrintPicture::Span span{0.0, 1.0 / kColumn, 0.0f, static_cast<float>(kColumns)};
  PrintPicture p, plain;  // (one that never had it)
  const auto look = [&](PrintPicture& of) {
    for (int i = 0; i < 100 && of.sync(nullptr, store, span, PrintPicture::Look::All).more; ++i) {}
  };
  p.setAll(std::make_shared<const Stroke>(static_cast<double>(kFrom) * kColumn, static_cast<double>(kTo) * kColumn));
  for (PrintPicture* of : {&p, &plain}) of->keepHeights(true), of->setSources(shown), look(*of);
  p.setAll(nullptr);
  look(p);
  int cells = 0, other = 0;
  for (int64_t c = 0; c < kColumns; ++c) {
    const uint16_t* const h = plain.heights(c);
    const uint32_t *is = p.colours(c), *was = plain.colours(c);
    REQUIRE((h != nullptr && is != nullptr && was != nullptr));
    for (uint32_t r = 0; r < kRows; ++r) {
      if (h[r] == 0) continue;
      ++cells, other += is[r] == was[r] ? 0 : 1;
    }
  }
  CHECK(cells > 40 * kColumns);
  CHECK(other == 0);
}

namespace {
// OPT: a tone for 640 columns, all of them in view at a pixel each.
struct Plain {
  static constexpr int64_t kColumns = 640;
  dsp::PrintStore store;
  std::vector<PrintPicture::Source> shown{1};
  PrintPicture::Span span{0.0, 1.0 / kColumn, 0.0f, static_cast<float>(kColumns)};
  Plain() {
    dsp::SourceColumn x{};
    x.silent = false;
    for (uint32_t r = kTone; r < kTone + 24; ++r) x.power[r] = 0.01f;
    store.write(0, 0.0, static_cast<double>(kColumns) * kColumn, 1, x);
    store.flush(0);
    shown[0].colour = Oklch{0.72f, 0.13f, 40.0f};
  }
  void look(PrintPicture& of, TexturePool* pool = nullptr) {
    for (int i = 0; i < 100 && of.sync(pool, store, span, PrintPicture::Look::All).more; ++i) {}
  }
};
}  // namespace

TEST_CASE("OPT C4: without room for its texture the picture is composed once, not at every look, and drawn once there is room") {
  TestDriver d(64, 64);
  d.setRoot<Widget>("root");
  REQUIRE(d.enableGpu().ok());
  REQUIRE(d.tree().resources() != nullptr);
  TexturePool& pool = *d.tree().resources()->images;
  std::vector<TextureId> others;
  for (auto t = pool.create(1, 1, TextureFilter::Nearest); t.ok(); t = pool.create(1, 1, TextureFilter::Nearest)) others.push_back(*t);
  REQUIRE_FALSE(others.empty());
  Plain s;
  PrintPicture p;
  p.setSources(s.shown);
  s.look(p, &pool);
  CHECK_FALSE(p.hasTexture());
  const uint64_t columns = p.stats().columns, asked = pool.creates();
  CHECK(columns >= static_cast<uint64_t>(Plain::kColumns));
  for (int i = 0; i < 200; ++i) s.look(p, &pool);  // about three seconds
  CHECK(p.stats().columns == columns);
  CHECK(pool.creates() - asked <= 200 / PrintPicture::kAskAgain);
  CHECK(p.stats().uploads == 0);
  pool.destroy(others.back());
  for (int i = 0; i < 4; ++i) REQUIRE(d.render().ok());  // (its place is free once no frame in flight has it)
  for (uint32_t i = 0; i <= PrintPicture::kAskAgain; ++i) s.look(p, &pool);
  CHECK(p.hasTexture());
  CHECK(p.stats().columns == 2 * columns);  // … and all of it is in the texture
  CHECK(p.stats().uploads > 0);
}

TEST_CASE("OPT C7: long after the land was left its heights are given back, and turned again they are the same") {
  Plain s;
  PrintPicture p;
  p.setSources(s.shown);
  p.keepHeights(true);
  p.inFrame(10.0);
  s.look(p);
  const size_t bytes = p.heightBytes();
  REQUIRE(bytes > 0);
  std::vector<uint16_t> was;
  std::vector<uint32_t> colours;
  for (int64_t c = 0; c < Plain::kColumns; ++c) {
    REQUIRE(p.heights(c) != nullptr);
    was.insert(was.end(), p.heights(c), p.heights(c) + kRows);
    colours.insert(colours.end(), p.colours(c), p.colours(c) + kRows);
  }
  p.keepHeights(false);
  p.inFrame(10.0 + PrintPicture::kHeightsKept - 1.0);
  s.look(p);
  CHECK(p.heightBytes() == bytes);
  const uint64_t columns = p.stats().columns;
  p.keepHeights(true);  // back soon: nothing is made again
  p.inFrame(40.0);
  s.look(p);
  CHECK(p.stats().columns == columns);
  p.keepHeights(false);
  p.inFrame(41.0 + PrintPicture::kHeightsKept);
  s.look(p);
  CHECK(p.heightBytes() == 0);
  CHECK(p.heights(5) == nullptr);
  CHECK(p.stats().columns == columns);  // (the flat picture has nothing to do with it)
  p.keepHeights(true);
  p.inFrame(80.0);
  s.look(p);
  CHECK(p.heightBytes() == bytes);
  int other = 0;
  for (int64_t c = 0; c < Plain::kColumns; ++c) {
    REQUIRE(p.heights(c) != nullptr);
    for (uint32_t r = 0; r < kRows; ++r) {
      const size_t k = static_cast<size_t>(c) * kRows + r;
      other += p.heights(c)[r] != was[k] || (was[k] != 0 && p.colours(c)[r] != colours[k]) ? 1 : 0;
    }
  }
  CHECK(other == 0);
}

TEST_CASE("visualizer ease: where nothing sounds the ground is as dark as it is, from every height") {
  TwoTracks s(columnAt(8.0));
  const float scale = s.d.tree().scale();
  for (const double up : {0.0, 12.0, 24.0, 36.0}) {
    if (up > 0.0) s.turnBy(0.0, 12.0), s.settle();
    s.d.leave();
    const Image img = s.picture();
    CAPTURE(s.turn().pose().pitch);
    int seen = 0;
    for (const float hz : {700.0f, 1600.0f, 3500.0f, 7000.0f})
      for (const float t : {0.35f, 0.6f, 0.85f}) {
        const Vec2 p = s.turn().projector()(s.turn().across().at(static_cast<double>(dsp::sourceRowOf(hz))), -turn::kHeight, t);
        std::vector<int> of;  // (the middle one of a patch: a line may run through it)
        for (int dy = -4; dy <= 4; ++dy)
          for (int dx = -4; dx <= 4; ++dx) {
            const uint8_t* v = img.pixel(static_cast<uint32_t>(p.x + static_cast<float>(dx) * scale), static_cast<uint32_t>(p.y + static_cast<float>(dy) * scale));
            of.push_back(std::max({int{v[0]}, int{v[1]}, int{v[2]}}));
          }
        std::nth_element(of.begin(), of.begin() + 40, of.end());
        CAPTURE(hz);
        CAPTURE(t);
        CHECK(of[40] <= 22);  // (the window's is 14)
        ++seen;
      }
    CHECK(seen == 12);
  }
}

TEST_CASE("visualizer ease: what is printed anew before a slice has a say in it") {
  const int64_t hit = columnAt(8.0);
  Hilly s(hit);
  const int64_t n = hit / s.per() + 1;
  CHECK(s.eased(n)[kHit] > 0.0f);
  // What lies over an edge has none, near it.
  CHECK(LandEase::near({hit + 1}, n, s.per()).first == hit + 1);
  CHECK(LandEase::near({hit + 1}, n + 40, s.per()) == LandEase::Part{});  // (far behind it a slice is the same with and without)
  // The hit is gone: so is the slope after it, and the land gets those slices again, not all of them.
  const uint64_t sent = s.turn().terrain().slicesUploaded();
  s.hit = -1;
  s.write(hit - 1, hit + 2);
  s.w->print().printsChanged();
  s.settle();
  CHECK(s.eased(n)[kHit] == 0.0f);
  const uint64_t again = s.turn().terrain().slicesUploaded() - sent;
  CHECK(again > 0);
  CHECK(again < 40);  // (of 300)
}
