// PL.1: what sounds glows in the islands (project_patch/island_light.cpp): by the levels the meters show, over the finished picture.

#include "islands_ui.h"
#include "pq/document/commands.h"
#include "pq/ui/draw_list.h"
#include "pq/views/mixer/mixer.h"
#include "pq/views/panel/group_panel_face.h"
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

// ---- what a pass of the paint works out, and what a changed value repaints ---------------------------------------------------

namespace {

using Stats = circuit::CircuitCanvas::Stats;

// One frame of `rects`, a pass each, as the window paints its damage; what it counted.
template <class F>
uint64_t counted(Ui& u, std::span<const IRect> rects, F&& of) {
  const uint64_t before = of(u.canvas().stats());
  if (u.d.resources().text != nullptr) u.d.resources().text->beginFrame();
  DrawList dl;
  dl.reset(u.d.tree().width(), u.d.tree().height());
  u.d.tree().paint(dl, u.d.resources(), u.d.now(), rects);
  return of(u.canvas().stats()) - before;
}

// Eight small rects in the lower right corner of the canvas.
std::vector<IRect> corner(const Ui& u) {
  const IRect cv = u.canvas().rect();
  std::vector<IRect> r;
  for (int i = 0; i < 8; ++i) r.push_back({cv.right() - 60 + 6 * i, cv.bottom() - 8, 4, 4});
  return r;
}

IRect spot(Vec2 p) { return {static_cast<int32_t>(p.x) - 2, static_cast<int32_t>(p.y) - 2, 4, 4}; }

struct FaceKnob {
  Face* face = nullptr;
  uint32_t node = kNone;
  doc::Binding binding;
};
// A value block's control on a panel in view.
FaceKnob knobIn(const ProjectCanvas& c) {
  FaceKnob k;
  for (size_t i = 0; i < c.panelCount() && k.face == nullptr; ++i) {
    auto* g = dynamic_cast<panel::GroupPanelFace*>(c.madePanelAt(i));
    if (g == nullptr || !c.faceVisible(c.panelNode(i))) continue;
    g->visitControls([&](const doc::Binding& b, const Rect&) {
      if (k.face == nullptr && b.kind == doc::BindingKind::Control && b.meta.empty() && b.device.valid() && b.name == doc::kValueParam)
        k = {g, c.panelNode(i), b};
    });
  }
  return k;
}

// What `edit` damages: its area on the canvas (-1: everything). Every pixel that differs afterwards has to lie in it, so that the partial
// paint is the full one.
int64_t repainted(Ui& u, const std::string& what, const std::function<void()>& edit) {
  CAPTURE(what);
  u.d.advance(1.0);
  auto was = u.d.render();
  REQUIRE(was.ok());
  edit();
  std::vector<ClipRect> rects;
  bool full = false;
  Image now;
  for (int i = 0; i < 3; ++i) {  // (a paint may damage more, for the next frame)
    u.d.tree().update(u.d.now());
    const Damage& dm = u.d.tree().damage();
    full = full || dm.full();
    rects.insert(rects.end(), dm.rects().begin(), dm.rects().end());
    auto image = u.d.render();
    REQUIRE(image.ok());
    now = std::move(*image);
  }
  const IRect cv = u.canvas().rect();
  const auto in = [](const ClipRect& r, int32_t x, int32_t y) { return x >= r.x0 && x < r.x1 && y >= r.y0 && y < r.y1; };
  uint64_t outside = 0;
  int64_t area = 0;
  for (int32_t y = 0; y < static_cast<int32_t>(now.height); ++y)
    for (int32_t x = 0; x < static_cast<int32_t>(now.width); ++x) {
      const bool hurt = std::any_of(rects.begin(), rects.end(), [&](const ClipRect& r) { return in(r, x, y); });
      if (!cv.contains({static_cast<float>(x), static_cast<float>(y)})) continue;
      area += hurt ? 1 : 0;
      const uint8_t *a = was->pixel(static_cast<uint32_t>(x), static_cast<uint32_t>(y)), *b = now.pixel(static_cast<uint32_t>(x), static_cast<uint32_t>(y));
      if (!hurt && (a[0] != b[0] || a[1] != b[1] || a[2] != b[2])) ++outside;
    }
  if (!full) CHECK(outside == 0);
  return full ? -1 : area;
}

}  // namespace

TEST_CASE("OPT A2 A4: a pass that shows no block places no port, looks through the blocks it could draw for only, and asks a face once a frame") {
  Ui u;
  u.open();
  u.d.move(u.water());
  u.d.press("F");
  u.rest();
  const std::vector<IRect> few = corner(u);
  CHECK(counted(u, few, [](const Stats& s) { return s.portPlaces; }) == 0);
  // (Before: six times all blocks and twice all edges, in each pass.)
  CHECK(counted(u, {&few[0], 1}, [](const Stats& s) { return s.modelWalks; }) <= u.pp().nodes.size() + u.pp().edges.size());
  const uint64_t looks = counted(u, few, [](const Stats& s) { return s.faceLooks; });
  CHECK(looks > 0);
  CHECK(looks <= u.canvas().panelCount() + u.canvas().faceCount());
  u.d.click(u.ground(u.keys));  // near enough for the ports
  u.d.step();
  u.rest();
  const IRect all = u.canvas().rect(), one = spot(u.at(u.c));
  const uint64_t ports = counted(u, {&all, 1}, [](const Stats& s) { return s.portPlaces; });
  CHECK((ports == 0 || counted(u, {&one, 1}, [](const Stats& s) { return s.portPlaces; }) < ports));
}

TEST_CASE("OPT A3: the lines of the islands are put on the screen only where one crosses what is painted") {
  Ui u;
  u.open();
  u.d.click(u.ground(u.keys));
  u.d.step();
  u.rest();
  const auto points = [](const Stats& s) { return s.outlinePoints; };
  const std::vector<IRect> within(4, spot(u.at(u.a)));  // on a block: inside its track, its group and the song
  CHECK(counted(u, within, points) == 0);
  const IRect all = u.canvas().rect();
  CHECK(counted(u, {&all, 1}, points) > 0);
}

TEST_CASE("OPT A5: a knob, a fader, a pan and a send repaint what shows them; whatever else the document changes is still all repainted") {
  Ui u;
  doc::DocumentStore& st = u.ctx.store();
  const doc::TrackId echo = u.run(doc::ops::createTrack(u.now(), st.ids(), doc::TrackKind::Return, {}, "Echo")).tracks.at(0);
  REQUIRE(st.dispatch(doc::SetSendLevel{u.keys, echo, -20.0f}).ok());
  u.open();
  u.d.click(u.ground(u.keys));
  u.d.step();
  u.rest();
  u.d.move(u.ground(u.keys));
  const IRect cv = u.canvas().rect();
  const int64_t canvas = int64_t{cv.w} * cv.h;
  const FaceKnob k = knobIn(u.canvas());
  REQUIRE(k.face != nullptr);

  // Values that only faces show.
  const auto slight = [&](const char* what, const doc::Command& c) {
    const auto before = u.view().stats();
    const int64_t px = repainted(u, what, [&] { REQUIRE(st.dispatch(c).ok()); });
    CAPTURE(what);
    CAPTURE(px);
    CHECK(u.view().stats().valueRepaints == before.valueRepaints + 1);
    CHECK(u.view().stats().rebuilds == before.rebuilds);
    CHECK(px >= 0);
    CHECK(px < canvas / 2);
    return px;
  };
  CHECK(slight("a knob", doc::SetDeviceParam{k.binding.device, k.binding.name, 0.23}) > 0);
  CHECK(slight("the knob again", doc::SetDeviceParam{k.binding.device, k.binding.name, 0.7}) > 0);
  (void)slight("a fader", doc::SetTrackVolume{u.keys, -11.0f});
  (void)slight("a pan", doc::SetTrackPan{u.keys, -0.6f});
  (void)slight("a send", doc::SetSendLevel{u.keys, echo, -6.0f});
  // One out of view, and what it says when it is seen again.
  (void)slight("another track's fader", doc::SetTrackVolume{u.drums, -30.0f});

  // What the ground, the veils, the names and the cables show too.
  const auto whole = [&](const char* what, const doc::Command& c) {
    const uint64_t before = u.view().stats().valueRepaints;
    (void)repainted(u, what, [&] { REQUIRE(st.dispatch(c).ok()); });
    CAPTURE(what);
    CHECK(u.view().stats().valueRepaints == before);
  };
  whole("a mute", doc::SetTrackMute{u.keys, true});
  whole("a solo", doc::SetTrackSolo{u.keys, true});
  whole("a block off", doc::SetDeviceActive{u.a, false});
  whole("a colour", doc::SetTrackColour{u.keys, doc::Colour{0x33CC88}});
  whole("a name", doc::RenameTrack{u.keys, "Organ"});
  whole("a track off", doc::SetTrackActive{u.keys, false});
}

TEST_CASE("OPT A6: a mixer's level moves its two bars, not the face") {
  Sound u;
  u.play({{u.keys, -20.0f}});
  Face* mixer = nullptr;
  for (size_t i = 0; i < u.canvas().panelCount(); ++i)
    if (const uint32_t n = u.view().scene().modelNode[u.canvas().panelNode(i)];
        n != kNone && u.pp().nodes[n].kind == NodeKind::Mixer && u.pp().bands[u.pp().nodes[n].band].track == u.keys)
      mixer = u.canvas().madePanelAt(i);
  REQUIRE(mixer != nullptr);
  std::vector<Rect> moved;
  (void)mixer->movedRects(moved);
  moved.clear();
  CHECK_FALSE(mixer->movedRects(moved));  // nothing moved
  u.meters.of.set(u.keys, peak(-3.0f));
  REQUIRE(mixer->pollVoices());
  REQUIRE(mixer->movedRects(moved));
  REQUIRE(moved.size() == 1);
  CHECK(moved[0].y1 - moved[0].y0 < 10.0f);
  CHECK(moved[0].x1 <= mixer->worldSize().x);
  CHECK(mixer->worldSize().y > 60.0f);
  CHECK_FALSE(mixer->movedRects(moved));
}

TEST_CASE("OPT A7: of the field round an island the lines take only what they reach, nearest first") {
  const std::vector<graph::Point2> l{{0, 0}, {300, 0}, {300, 100}, {120, 100}, {120, 260}, {0, 260}, {0, 0}};
  RippleBuilder b;
  RippleField f;
  b.build(l, 60.0f, 6.0f, f);
  const size_t n = f.indices.size() / 3;
  REQUIRE(n > 100);
  REQUIRE(f.from.size() == n);
  REQUIRE(f.upTo.size() == n);
  CHECK(std::is_sorted(f.from.begin(), f.from.end()));
  CHECK(f.within(1e6f).indices == f.indices.size());
  CHECK(f.within(1e6f).points == f.at.size());
  CHECK(f.within(-1e6f).indices == 0);
  for (const float far_ : {5.0f, 20.0f, 41.0f}) {
    const RippleField::Part p = f.within(far_);
    CHECK(p.indices > 0);
    CHECK(p.indices < f.indices.size());
    CHECK(p.points < f.at.size());
    CHECK(std::all_of(f.indices.begin(), f.indices.begin() + p.indices, [&](uint32_t i) { return i < p.points; }));
    // What is left out lies past it with every corner.
    CHECK(std::all_of(f.indices.begin() + p.indices, f.indices.end(), [&](uint32_t i) { return f.away[i] >= far_; }));
  }
}

TEST_CASE("OPT A10: a track put in before many others costs the faces behind it one look each, not a search") {
  Ui u;
  u.open();
  for (int i = 0; i < 50; ++i) (void)u.run(doc::ops::createTrack(u.now(), u.ctx.store().ids(), doc::TrackKind::Midi, u.drums, "More"));
  u.d.step();
  const uint64_t faces = u.canvas().panelCount() + u.canvas().faceCount();
  REQUIRE(faces >= 100);
  const auto before = u.view().stats().rebuilds;
  const uint64_t steps = u.canvas().stats().faceSteps;
  (void)u.run(doc::ops::createTrack(u.now(), u.ctx.store().ids(), doc::TrackKind::Midi, u.keys, "New"));
  u.d.step();
  REQUIRE(u.view().stats().rebuilds > before);
  const uint64_t took = (u.canvas().stats().faceSteps - steps) / (u.view().stats().rebuilds - before);
  MESSAGE(took << " looks at " << faces << " faces");
  CHECK(took < faces * faces / 8);  // (a search for each: half of the square)
}
