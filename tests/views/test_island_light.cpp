// PL.1: what sounds glows in the islands (project_patch/island_light.cpp): by the levels the meters show, over the finished picture.

#include "islands_ui.h"
#include "pq/views/mixer/mixer.h"
#include "pq/views/project_patch/island_ripple.h"

using namespace islands_ui;

namespace {

ui::MeterLevels peak(float db) {
  ui::MeterLevels l;
  for (int c = 0; c < 2; ++c) l.peakDb[c] = db, l.rmsDb[c] = db - 6.0f;
  return l;
}

// Who asks for all tracks at once: the glow and the cables' own pulse (a mixer's meter reads its track alone).
struct Meters final : MeterSource {
  FixedMeterSource of;
  size_t tracks = 0;
  int all = 0;
  bool live() const noexcept override { return of.live(); }
  void read(std::span<const doc::TrackId> ids, std::span<ui::MeterLevels> out) noexcept override {
    if (ids.size() == tracks) ++all;
    of.read(ids, out);
  }
  void resetClip(doc::TrackId id) noexcept override { of.resetClip(id); }
};

struct Sound : Ui {
  Meters meters;
  Sound() {
    open();
    d.move(water());
    d.press("F");
    rest();
    meters.tracks = pp().bands.size();
    REQUIRE(meters.tracks > 3);
    view().setMeterSource(&meters);
  }
  ~Sound() { view().setMeterSource(nullptr); }
  float light(doc::TrackId t) const { return canvas().lightOf(pp().bandOf(t)); }
  void play(std::initializer_list<std::pair<doc::TrackId, float>> levels) {
    for (const auto& [t, db] : levels) meters.of.set(t, peak(db));
    meters.of.setLive(true);
    view().wakeFaces();
    d.advance(0.1);
  }
  // How much lighter the screen is than `was` within 6 px of the outline of `t`, on average (0 .. 255).
  double lighter(const Image& was, const Image& now, doc::TrackId t) const {
    const Island& is = pp().islands[pp().bandOf(t)];
    double sum = 0.0;
    size_t n = 0;
    for (const graph::Point2 p : is.outline.line(0)) {
      const Vec2 q = dev(p);
      const auto x = static_cast<uint32_t>(q.x), y = static_cast<uint32_t>(q.y);
      const size_t i = 4 * (static_cast<size_t>(y) * was.width + x);
      for (size_t k = 0; k < 3; ++k) sum += now.rgba[i + k] - was.rgba[i + k];
      n += 3;
    }
    return sum / static_cast<double>(n);
  }
};

float distanceTo(std::span<const graph::Point2> l, graph::Point2 p) {
  float best = 1e9f;
  for (size_t i = 0; i + 1 < l.size(); ++i) {
    const float dx = l[i + 1].x - l[i].x, dy = l[i + 1].y - l[i].y, len = dx * dx + dy * dy;
    const float t = len > 0.0f ? std::clamp(((p.x - l[i].x) * dx + (p.y - l[i].y) * dy) / len, 0.0f, 1.0f) : 0.0f;
    best = std::min(best, std::hypot(p.x - l[i].x - t * dx, p.y - l[i].y - t * dy));
  }
  return best;
}

}  // namespace

TEST_CASE("island ripples (PL.3): the field round a line knows each corner's distance, covers all of the reach outside and nothing else") {
  // An L: one corner that turns in.
  const std::vector<graph::Point2> l{{0, 0}, {300, 0}, {300, 100}, {120, 100}, {120, 260}, {0, 260}, {0, 0}};
  const auto within = [](graph::Point2 p) { return p.x > 0 && p.y > 0 && ((p.x < 300 && p.y < 100) || (p.x < 120 && p.y < 260)); };
  RippleBuilder b;
  RippleField f;
  b.build(l, 50.0f, 13.0f, f);
  REQUIRE(f.reach == 50.0f);
  REQUIRE(f.at.size() == f.away.size());
  for (size_t i = 0; i < f.at.size(); ++i) {
    CHECK(std::fabs(std::fabs(f.away[i]) - distanceTo(l, f.at[i])) < 0.01f);
    if (std::fabs(f.away[i]) > 0.01f) CHECK((f.away[i] < 0.0f) == within(f.at[i]));
  }
  // The area of the triangles' outside part up to the reach, from the lines in them: every point sampled is in exactly one.
  const auto hits = [&](graph::Point2 p) {
    int n = 0;
    for (size_t i = 0; i < f.indices.size(); i += 3) {
      const graph::Point2 a = f.at[f.indices[i]], q = f.at[f.indices[i + 1]], c = f.at[f.indices[i + 2]];
      const auto side = [&](graph::Point2 u, graph::Point2 v) { return (v.x - u.x) * (p.y - u.y) - (v.y - u.y) * (p.x - u.x); };
      const float s0 = side(a, q), s1 = side(q, c), s2 = side(c, a);
      n += (s0 > 0 && s1 > 0 && s2 > 0) || (s0 < 0 && s1 < 0 && s2 < 0) ? 1 : 0;
    }
    return n;
  };
  for (float y = -79.3f; y < 340.0f; y += 11.17f)
    for (float x = -78.1f; x < 380.0f; x += 11.31f) {
      const float d = distanceTo(l, {x, y});
      if (!within({x, y}) && d < 50.0f) CHECK(hits({x, y}) == 1);
      if (d > 50.0f + 1.5f * 13.0f) CHECK(hits({x, y}) == 0);
    }
  const size_t points = f.at.size();
  b.build(std::span(l).first(2), 50.0f, 13.0f, f);  // no island: nothing
  CHECK(f.indices.empty());
  b.build(l, 50.0f, 13.0f, f);
  CHECK(f.at.size() == points);
}

TEST_CASE("island ripples (PL.3): the light across the reach: lines a space apart that move outwards and fade, each as bright as the island was; dark at both ends") {
  std::vector<uint8_t> px(size_t{4} * kRippleTexels);
  std::vector<float> light(kRippleTexels, 1.0f);
  const auto peaks = [&] {
    std::vector<std::pair<uint32_t, int>> out;
    const auto a = [&](uint32_t i) { return int{px[4 * i + 3]}; };
    for (uint32_t i = 1; i + 1 < kRippleTexels; ++i)
      if (a(i) > 0 && a(i) >= a(i - 1) && a(i) > a(i + 1)) out.emplace_back(i, a(i));
    return out;
  };
  rippleRow(px, light, 3.2f, 0.5f, 0.2f);
  const auto first = peaks();
  REQUIRE(first.size() == 3);  // at 0.5, 1.5 and 2.5 spaces of 3.2
  CHECK(std::abs(static_cast<int>(first[0].first) - 40) <= 1);
  CHECK(std::abs(static_cast<int>(first[1].first - first[0].first) - 80) <= 1);
  CHECK(first[0].second > first[1].second);
  CHECK(first[1].second > first[2].second);
  CHECK(px[3] == 0);
  CHECK(px[4 * (kRippleTexels - 1) + 3] == 0);
  rippleRow(px, light, 3.2f, 0.75f, 0.2f);
  const auto later = peaks();
  REQUIRE(later.size() >= 3);
  CHECK(std::abs(static_cast<int>(later[0].first) - 60) <= 1);
  for (uint32_t i = 0; i < kRippleTexels; ++i) light[i] = i < 100 ? 0.0f : 1.0f;  // it stopped a while ago
  rippleRow(px, light, 3.2f, 0.5f, 0.2f);
  const auto gone = peaks();
  REQUIRE(gone.size() == 2);
  CHECK(gone[0] == first[1]);
  rippleRow(px, light, 0.7f, 0.0f, 9.0f);  // (a line wider than its space, less than one space: nothing breaks)
  CHECK(px[3] == 0);
}

TEST_CASE("island ripples (PL.3): lines run out of what sounds, each as bright as it was when they left; after the sound they run on and are gone") {
  Sound u;
  auto dark = u.d.render();
  REQUIRE(dark.ok());
  const uint32_t keys = u.pp().bandOf(u.keys);
  // How much light there is `out` px above the straight top of Keys, over a stretch of time.
  const Island& is = u.pp().islands[keys];
  float top = 1e9f, at = 0.0f;
  for (const IslandOutline::Flat& fl : is.outline.flats)
    if (fl.top && fl.x1 - fl.x0 > at) at = fl.x1 - fl.x0, top = fl.y;
  REQUIRE(at > 0.0f);
  const auto lit = [&](float out) {
    double most = 0.0;
    for (int i = 0; i < 10; ++i) {
      u.d.advance(0.05);
      auto now = u.d.render();
      REQUIRE(now.ok());
      double sum = 0.0;
      size_t n = 0;
      for (const IslandOutline::Flat& fl : is.outline.flats)
        if (fl.top && fl.x1 - fl.x0 == at)
          for (float x = fl.x0 + 0.6f * at; x < fl.x1 - 0.1f * at; x += 4.0f) {
            const Vec2 q = u.dev({x, top});
            const size_t k = 4 * (static_cast<size_t>(q.y - out) * now->width + static_cast<size_t>(q.x));
            for (size_t c3 = 0; c3 < 3; ++c3) sum += std::max(0, now->rgba[k + c3] - dark->rgba[k + c3]);
            n += 3;
          }
      most = std::max(most, sum / static_cast<double>(n));
    }
    return most;
  };
  u.play({{u.keys, -6.0f}});
  u.d.advance(1.5);
  const double near = lit(5.0f), far = lit(11.0f);
  CHECK(near > 8.0);
  CHECK(far > 1.0);
  CHECK(near > far);
  CHECK(lit(60.0f) < 0.5);
  // What it was a while ago: a pause is seen by the lines that left in it.
  u.meters.of.set(u.keys, ui::MeterLevels{});
  const double stop = u.d.now();
  u.d.advance(0.8);
  CHECK(u.canvas().lightBefore(keys, u.d.now(), static_cast<float>(u.d.now() - stop) + 0.2f) > ProjectCanvas::kLightLeast);
  u.meters.of.setLive(false);
  CHECK(u.canvas().lightGoing(keys));
  CHECK(u.canvas().lightsPolling());
  u.d.advance(4.0);
  CHECK_FALSE(u.canvas().lightGoing(keys));
  CHECK_FALSE(u.canvas().lightsPolling());
  auto after = u.d.render();
  REQUIRE(after.ok());
  CHECK(compareImages(*dark, *after, 0).pixelsOverTolerance == 0);
}

TEST_CASE("island light (PL.1): the tracks and groups that sound glow, with the whole song in view; silent ones do not; nothing under it is painted again") {
  Sound u;
  auto dark = u.d.render();
  REQUIRE(dark.ok());
  CHECK_FALSE(u.canvas().lightsPolling());  // nothing sounds: nothing runs
  u.play({{u.keys, -6.0f}, {u.synths, -9.0f}, {u.pp().bands[u.pp().master].track, -9.0f}});
  CHECK(u.canvas().lightsPolling());
  CHECK(u.light(u.keys) > ProjectCanvas::kLightLeast);
  CHECK(u.light(u.synths) > ProjectCanvas::kLightLeast);
  CHECK(u.light(u.pads) == 0.0f);
  CHECK(u.light(u.bass) == 0.0f);
  auto lit = u.d.render();
  REQUIRE(lit.ok());
  CHECK(u.lighter(*dark, *lit, u.keys) > 15.0);
  CHECK(u.lighter(*dark, *lit, u.synths) > 10.0);
  CHECK(std::fabs(u.lighter(*dark, *lit, u.drums)) < 1.0);
  CHECK(std::fabs(u.lighter(*dark, *lit, u.bass)) < 1.0);

  // A beat: brighter, and nothing is painted for it (the cables' own glow and the mixer's meter are, small parts of the island).
  u.d.advance(2.0);
  const float steady = u.light(u.keys);
  u.meters.of.set(u.keys, peak(-40.0f));
  u.d.advance(1.5);
  CHECK(u.light(u.keys) < steady);
  u.meters.of.set(u.keys, peak(-6.0f));
  const int reads = u.meters.all;
  bool asked = false;
  for (int i = 0; i < 6; ++i) {
    u.d.tree().update(u.d.now() + 0.02 * (i + 1));
    asked = asked || u.d.tree().needsPaint();
    CHECK_FALSE(u.d.tree().damage().full());
  }
  size_t hurt = 0, points = 0;
  for (const graph::Point2 p : u.pp().islands[u.pp().bandOf(u.keys)].outline.line(0)) {
    ++points;
    const Vec2 at = u.dev(p);
    for (const ui::ClipRect& r : u.d.tree().damage().rects())
      if (at.x >= static_cast<float>(r.x0) && at.x < static_cast<float>(r.x1) && at.y >= static_cast<float>(r.y0) && at.y < static_cast<float>(r.y1)) {
        ++hurt;
        break;
      }
  }
  CHECK(points > 40);
  CHECK(hurt < points / 8);
  CHECK(asked);
  CHECK(u.meters.all > reads);
  CHECK(u.meters.all <= reads + 12);  // once a tick, and once the cables
  CHECK(u.light(u.keys) > steady + 0.1f);

  // It stops: it fades, then nothing runs and the picture is what it was.
  for (const doc::TrackId t : {u.keys, u.synths, u.pp().bands[u.pp().master].track}) u.meters.of.set(t, ui::MeterLevels{});
  u.meters.of.setLive(false);
  u.d.advance(4.0);
  CHECK(u.light(u.keys) == 0.0f);
  CHECK_FALSE(u.canvas().lightsPolling());
  auto after = u.d.render();
  REQUIRE(after.ok());
  CHECK(compareImages(*dark, *after, 0).pixelsOverTolerance == 0);
}

TEST_CASE("island light (PL.1): it goes with the zoom, not over the window's edge; a closed window reads no levels") {
  Sound u;
  u.play({{u.keys, -6.0f}});
  u.d.click(u.ground(u.keys));
  u.d.step();
  u.rest();
  u.d.click(u.ground(u.keys));
  u.d.step();
  u.rest();
  REQUIRE(u.where() == "Master > Synths > Keys");
  u.d.advance(3.0);  // (what the pointer brings up elsewhere is there now, and stays)
  auto lit = u.d.render();
  REQUIRE(lit.ok());
  u.meters.of.set(u.keys, ui::MeterLevels{});
  u.d.advance(4.0);
  auto dark = u.d.render();
  REQUIRE(dark.ok());
  CHECK(u.lighter(*dark, *lit, u.keys) > 8.0);
  const IRect cv = u.canvas().rect();
  size_t outside = 0;
  uint32_t x0 = 9999, x1 = 0, y0 = 9999, y1 = 0;
  for (uint32_t y = 0; y < dark->height; ++y)
    for (uint32_t x = 0; x < dark->width; ++x)
      if (!cv.contains({static_cast<float>(x), static_cast<float>(y)}))
        for (size_t k = 0; k < 3; ++k)
          if (dark->rgba[4 * (size_t{y} * dark->width + x) + k] != lit->rgba[4 * (size_t{y} * dark->width + x) + k])
            ++outside, x0 = std::min(x0, x), x1 = std::max(x1, x), y0 = std::min(y0, y), y1 = std::max(y1, y);
  INFO("outside ", x0, " .. ", x1, ", ", y0, " .. ", y1, "; canvas ", cv.x, " + ", cv.w, ", ", cv.y, " + ", cv.h);
  CHECK(outside == 0);
  u.d.press("Ctrl+W");
  u.d.advance(0.5);
  const int reads = u.meters.all;
  u.d.advance(0.5);
  CHECK(u.meters.all == reads);
}

TEST_CASE("island light (AU1225): under a window as large as the app the levels are not read; they are again once it is closed") {
  Sound u;
  REQUIRE(u.d.enableGpu().ok());  // (a window hides what is under it by its theme)
  u.play({{u.keys, -6.0f}});
  REQUIRE(u.canvas().lightsPolling());
  ui::OverlayLayer* layer = ui::OverlayLayer::of(u.canvas());
  REQUIRE(layer != nullptr);
  ui::Widget& over = layer->open(std::make_unique<ui::FloatingWindow>("over", "Over", 100.0f, 100.0f), ui::FloatingWindow::floatingOptions({0.0f, 0.0f, 200.0f, 200.0f}, 1.0f));
  static_cast<ui::FloatingWindow&>(over).setFilled(true);
  u.d.advance(0.5);
  CHECK_FALSE(u.canvas().lightsPolling());
  CHECK_FALSE(u.canvas().cableGlowPolling());
  CHECK(u.light(u.keys) == 0.0f);
  const int reads = u.meters.all;
  u.d.advance(0.5);
  CHECK(u.meters.all == reads);
  layer->close(over);
  u.d.advance(0.2);
  CHECK(u.canvas().lightsPolling());
  CHECK(u.canvas().cableGlowPolling());
  CHECK(u.meters.all > reads);
  CHECK(u.light(u.keys) > ProjectCanvas::kLightLeast);
}
