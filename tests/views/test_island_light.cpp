// PL.1: what sounds glows in the islands (project_patch/island_light.cpp): by the levels the meters show, over the finished picture.

#include "islands_ui.h"
#include "pq/views/mixer/mixer.h"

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

}  // namespace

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
  CHECK(u.lighter(*dark, *lit, u.keys) > 25.0);
  CHECK(u.lighter(*dark, *lit, u.synths) > 15.0);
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
  u.d.advance(3.0);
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
  u.d.advance(3.0);
  auto dark = u.d.render();
  REQUIRE(dark.ok());
  CHECK(u.lighter(*dark, *lit, u.keys) > 15.0);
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
