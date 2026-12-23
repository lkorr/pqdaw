// CW.1: the floating circuit window (pq/views/project_patch/circuit_window.h), through the real pointer and key
// dispatch over the sketch project:
//   In place (the default): Ctrl+W shows the circuit over the track area, no window (unchanged).
//   Floating: Ctrl+W opens the SAME ProjectPatchView in a window beside the arrangement (which stays shown); it moves
//   and resizes (its place is the setting); a track header clicked frames its band in the window, a block clicked in the
//   window selects its track in the arrangement; the window is tethered to the selected track's lane; Ctrl+W again,
//   × and Esc on its title close it (the view home again); switching the setting moves an open circuit across.

#include <doctest/doctest.h>

#include <memory>
#include <algorithm>
#include <optional>
#include <string>

#include "pq/document/devices.h"
#include "pq/ui/gpu.h"
#include "pq/ui/image.h"
#include "pq/ui/overlay.h"
#include "pq/ui/test_driver.h"
#include "pq/views/arrangement/arrangement.h"
#include "pq/views/fake_transport.h"
#include "pq/views/project_patch/circuit_window.h"
#include "pq/views/project_patch/project_patch_view.h"
#include "pq/views/shell/shell.h"
#include "pq/views/shell/tethers.h"
#include "pq/views/view_scenes.h"
#include "../ui/golden_check.h"
#include "views_test_util.h"

using namespace pq;
using namespace pq::ui;
using namespace pq::views;
using namespace pq::views::project_patch;

namespace {

const doc::DeviceLibrary& library() {
  static std::unique_ptr<doc::DeviceLibrary> lib = [] {
    auto r = doc::loadDeviceLibrary(std::string(PQ_TEST_DATA_DIR) + "/../stdlib");
    REQUIRE_MESSAGE(r.ok(), (r.ok() ? std::string() : r.error().message));
    return std::move(*r);
  }();
  return *lib;
}

Vec2 centreOf(const IRect& r) { return {static_cast<float>(r.x) + 0.5f * static_cast<float>(r.w), static_cast<float>(r.y) + 0.5f * static_cast<float>(r.h)}; }

struct Fx {
  FakeTransport port;
  ViewContext ctx{port};
  TestDriver d{1280, 800};
  std::unique_ptr<Shell> shell;
  ProjectPatchView* view = nullptr;
  ArrangementView* arr = nullptr;

  Fx() {
    ctx.setDeviceLibrary(&library());
    const pq::Status built = buildSketchProject(ctx.store());
    REQUIRE_MESSAGE(built.ok(), (built.ok() ? std::string() : built.error().message));
    auto s = Shell::create(d.tree(), ctx);
    REQUIRE_MESSAGE(s.ok(), (s.ok() ? "" : s.error().message));
    shell = std::move(*s);
    d.tree().layoutNow();
    view = findProjectPatch(*shell);
    REQUIRE(view != nullptr);
    arr = dynamic_cast<ArrangementView*>(shell->slot(ShellSlot::TrackArea).find("arrangement"));
    REQUIRE(arr != nullptr);
  }
  ~Fx() { d.tree().setRoot(std::make_unique<Widget>()); }

  void setFloating(bool on) {
    ViewPrefs p = ctx.viewPrefs();
    p.circuitMode = on ? CircuitMode::Floating : CircuitMode::InPlace;
    ctx.setViewPrefs(p);
    d.step();
  }
  CircuitWindow* window() {
    CircuitWindows* w = circuitWindows(*shell);
    REQUIRE(w != nullptr);
    return w->window();
  }
  static Vec2 titlePoint(const CircuitWindow& w) { return {static_cast<float>(w.rect().x) + 60.0f, static_cast<float>(w.rect().y) + 0.5f * FloatingWindow::kTitleH}; }
  // A point on block `node`'s title strip that hits it (nullopt: none visible in the window).
  std::optional<Vec2> blockPoint(uint32_t& node) {
    const ProjectPatch& pp = view->patch();
    const IRect cv = view->canvas().rect();
    for (uint32_t i = 0; i < pp.nodes.size(); ++i) {
      const Node& n = pp.nodes[i];
      if (n.band >= pp.bands.size() || pp.bands[n.band].track == ctx.selectedTrack()) continue;
      const Vec2 p = view->canvas().toDevice({n.x + n.w * 0.5f, n.y + 3.0f});
      if (p.x < static_cast<float>(cv.x) + 4.0f || p.x > static_cast<float>(cv.right()) - 4.0f || p.y < static_cast<float>(cv.y) + 30.0f ||
          p.y > static_cast<float>(cv.bottom()) - 4.0f)
        continue;
      if (view->canvas().nodeAt(p) != i || view->canvas().hitTest(p).kind != circuit::CanvasHit::Kind::Node) continue;
      node = i;
      return p;
    }
    return std::nullopt;
  }
};

// `name`: the golden's name when it is not the scene's (a themed render).
void checkGolden(const char* scene, SceneTheme theme = {}, const char* name = nullptr) {
  if (name == nullptr) name = scene;
  uint32_t w = 0, h = 0;
  viewSceneDefaultSize(scene, w, h);
  GpuOptions o;
  o.validation = true;
  auto img = renderViewScene(scene, {}, w, h, {}, o, &library(), theme);
  REQUIRE_MESSAGE(img.ok(), (img.ok() ? "" : img.error().message));
  const std::string path = std::string(PQ_TEST_DATA_DIR) + "/views/golden/" + name + ".png";
  auto ref = readPng(path);
  if (!ref) (void)writePng(std::string(name) + ".actual.png", *img);
  REQUIRE_MESSAGE(ref.ok(), (ref.ok() ? "" : ref.error().message));
  ImageDiff diff;
  CHECK(pq::ui::test::matchesGolden(name, *img, *ref, true, &diff));
  MESSAGE(std::string(name) << ": " << pq::ui::test::describe(diff));
}

}  // namespace

TEST_CASE("circuit window: In place (the default) shows the circuit over the track area, no window") {
  Fx f;
  CHECK(f.ctx.viewPrefs().circuitMode == CircuitMode::InPlace);
  CHECK(f.d.press("Ctrl+W") == KeyResult::Action);
  f.d.advance(1.0);  // the morph
  CHECK(f.window() == nullptr);
  CHECK(f.view->shown());
  CHECK_FALSE(f.view->floating());
  CHECK(f.view->parent() == &f.shell->slot(ShellSlot::Patch));
  CHECK_FALSE(f.arr->visible());
  CHECK(f.d.press("Ctrl+W") == KeyResult::Action);
  f.d.advance(1.0);
  CHECK_FALSE(f.view->shown());
  CHECK(f.arr->visible());
}

TEST_CASE("AF.2 circuit: the tracks whose opened groups are on screen are told, in place and floating; none once it is hidden") {
  for (const bool floating : {false, true}) {
    CAPTURE(floating);
    Fx f;
    auto told = [&] {
      std::vector<doc::TrackId> v;
      f.ctx.circuitsShown(v);
      return v;
    };
    CHECK(told().empty());  // the circuit is hidden
    f.setFloating(floating);
    REQUIRE(f.d.press("Ctrl+W") == KeyResult::Action);
    f.d.advance(1.0);
    REQUIRE(f.view->shown());
    // Every group closed: its blocks alone do not count.
    std::vector<doc::DeviceId> groups;
    doc::TrackId track;
    for (const Node& n : f.view->patch().nodes)
      if (n.kind == NodeKind::Device && n.group && !n.folded) {
        if (groups.empty()) track = f.view->patch().bands[n.band].track;
        groups.push_back(n.device);
      }
    REQUIRE_FALSE(groups.empty());
    for (const doc::DeviceId d : groups) f.view->setDeviceExpanded(d, false);
    f.d.advance(1.0);
    CHECK(told().empty());
    f.view->setDeviceExpanded(groups.front(), true);
    f.view->showTrack(track);
    f.d.advance(1.0);
    CHECK(told() == std::vector<doc::TrackId>{track});
    f.view->canvas().panBy({1.0e6f, 0.0f});  // off the screen
    f.d.step();
    CHECK(told().empty());
    f.view->canvas().panBy({-1.0e6f, 0.0f});
    f.d.step();
    CHECK(told() == std::vector<doc::TrackId>{track});
    REQUIRE(f.d.press("Ctrl+W") == KeyResult::Action);
    f.d.advance(1.0);
    CHECK(told().empty());
  }
}

TEST_CASE("BR22.L circuit (real dispatch): opening it, in place or floating, and walking the tracks marks nothing as modified") {
  for (const bool floating : {false, true}) {
    CAPTURE(floating);
    Fx f;
    const std::string dir = views::test::tempDir(floating ? "circuit_clean_f" : "circuit_clean");
    REQUIRE(f.ctx.saveProjectAs(dir).ok());
    REQUIRE(f.ctx.openProject(dir).ok());
    f.d.step();
    REQUIRE_FALSE(f.ctx.dirty());
    if (floating) f.setFloating(true);
    const doc::Snapshot before = f.ctx.doc();
    for (int k = 0; k < 2; ++k) {
      CHECK(f.d.press("Ctrl+W") == KeyResult::Action);
      f.d.advance(1.0);
      CHECK(f.view->shown());
      CHECK_FALSE(f.ctx.dirty());
      std::vector<doc::TrackId> tracks;
      doc::forEachTrack(*f.ctx.doc(), [&](const doc::Track& t, const doc::Track*) { tracks.push_back(t.id); });
      for (const doc::TrackId t : tracks) {
        f.ctx.setSelectedTrack(t);
        f.d.advance(0.5);
      }
      CHECK_FALSE(f.ctx.dirty());
      CHECK(f.d.press("Ctrl+W") == KeyResult::Action);
      f.d.advance(1.0);
      CHECK_FALSE(f.ctx.dirty());
    }
    CHECK(f.ctx.doc() == before);
    // A band folded by hand is saved, so it is a change.
    f.view->setBandFolded(f.view->patch().bands.front().track, !f.view->bandFolded(f.view->patch().bands.front().track));
    CHECK(f.ctx.dirty());
  }
}

// CI.2 (ticket 2026-12-21_20-23-15).
TEST_CASE("circuit window: the mixer sits in the header column, kept at the right edge only when asked; a header click unfolds") {
  Fx f;
  f.setFloating(true);
  const doc::TrackId first = f.arr->rows()[0].id;
  f.ctx.setSelectedTrack(first);
  CHECK(f.d.press("Ctrl+W") == KeyResult::Action);
  f.d.step();
  REQUIRE(f.window() != nullptr);
  ProjectCanvas& c = f.view->canvas();
  const float right = static_cast<float>(c.rect().right());
  auto band = [&](doc::TrackId t) -> const Band& { return f.view->patch().bands[f.view->patch().bandOf(t)]; };
  auto mixerAt = [&] {  // the middle of its header, where it is drawn
    const Node& n = f.view->patch().nodes[band(first).mixer];
    return c.toDevice({n.x + c.columnShift() + n.w * 0.5f, n.y + 6.0f});
  };
  REQUIRE(f.view->patch().mixerColumn);
  CHECK_FALSE(band(first).folded);
  // Its place: in the column, right of the lanes, the cable running into it.
  const Node& mx = f.view->patch().nodes[band(first).mixer];
  CHECK(mx.x >= band(first).headX0);
  CHECK(mx.x + mx.w <= band(first).headX1);
  CHECK(mx.x > f.view->patch().laneX1);
  // CI.3: small, and it stays in its place however the view moves (nothing over the lanes zoomed in) ...
  CHECK(mx.scale == project_patch::metrics::kColumnMixerScale);
  CHECK(band(first).headX1 - band(first).headX0 == doctest::Approx(project_patch::metrics::kColumnHeadW));
  auto pin = [&](bool on) {
    ViewPrefs p = f.ctx.viewPrefs();
    p.circuitPinMixers = on;
    f.ctx.setViewPrefs(p);
    f.d.step();
  };
  {
    circuit::CircuitCanvas::View v = c.view();
    v.x = band(first).x0 - 200.0f;
    v.zoom *= 1.3;
    c.setView(v);
    f.d.step();
    CHECK(c.columnShift() == 0.0f);
    pin(true);
    CHECK(c.columnShift() < 0.0f);  // (at once)
    pin(false);
    CHECK(c.columnShift() == 0.0f);
    pin(true);
  }
  // ... unless View > Keep Circuit Mixers in View. Zoomed in on the band's start, panned: at the canvas's right edge, hit there.
  for (const double k : {1.0, 1.3}) {
    circuit::CircuitCanvas::View v = c.view();
    v.zoom *= k;
    v.x = band(first).x0 - 200.0f;
    v.y = band(first).y - 60.0f;
    c.setView(v);
    f.d.step();
    CAPTURE(k);
    CHECK(c.columnShift() < 0.0f);
    CHECK(c.toDevice({band(first).headX1 + c.columnShift(), 0.0f}).x == doctest::Approx(right).epsilon(0.01));
    CHECK(c.nodeAt(mixerAt()) == band(first).mixer);
    const uint32_t sn = f.view->scene().sceneNode[band(first).mixer];
    CHECK(c.nodeOffset(sn).x == doctest::Approx(c.columnShift()));
    // AQ.21: a drag given up (Esc): the mixers stay in the column (they were drawn at their place beyond the edge).
    // The first block of the band, 220 px left of the edge (the mixers' column covers the last of them), below the ruler.
    const auto& nodes = f.view->patch().nodes;
    const auto block = std::find_if(nodes.begin(), nodes.end(), [&](const Node& n) {
      return n.kind == NodeKind::Device && n.band == f.view->patch().bandOf(first);
    });
    REQUIRE(block != nodes.end());
    const float px = c.toDevice({1.0f, 0.0f}).x - c.toDevice({0.0f, 0.0f}).x;
    v.x = block->x - (static_cast<float>(c.rect().w) - 220.0f) / px;
    v.y = block->y - 100.0f / px;
    c.setView(v);
    f.d.step();
    const Vec2 at = c.toDevice({block->x + block->w * 0.5f, block->y + 3.0f});
    REQUIRE(f.d.tree().hitTest(at) == &c);
    REQUIRE(c.nodeAt(at) == static_cast<uint32_t>(block - nodes.begin()));
    REQUIRE(c.hitTest(at).kind == circuit::CanvasHit::Kind::Node);
    f.d.move(at);
    REQUIRE(f.d.down(at));
    f.d.move({at.x + 30.0f, at.y + 20.0f});
    f.d.move({at.x + 60.0f, at.y + 40.0f});
    f.d.step();
    f.d.press("Escape");
    f.d.up({at.x + 60.0f, at.y + 40.0f});
    f.d.step();
    CHECK(c.columnShift() < 0.0f);
    CHECK(c.nodeOffset(f.view->scene().sceneNode[band(first).mixer]).x == doctest::Approx(c.columnShift()));
    CHECK(c.nodeAt(mixerAt()) == band(first).mixer);
    f.d.advance(1.0);  // (no double click with the next press)
  }
  // A folded track's header: a click unfolds it, a click on it again folds it; the first stays as it was.
  const doc::TrackId second = f.arr->rows()[1].id;
  REQUIRE(band(second).folded);
  circuit::CircuitCanvas::View v = c.view();
  v.y = band(second).y - 100.0f;
  c.setView(v);
  f.d.step();
  auto header = [&] { return c.toDevice({band(second).headX0 + c.columnShift() + 60.0f, band(second).y + 9.0f}); };
  f.d.click(header());
  f.d.step();
  CHECK_FALSE(band(second).folded);
  CHECK_FALSE(band(first).folded);
  f.d.advance(1.0);  // (no double click)
  f.d.click(header());
  f.d.step();
  CHECK(band(second).folded);
  // The other modes keep their own layout.
  f.setFloating(false);
  CHECK(f.d.press("Ctrl+W") == KeyResult::Action);
  f.d.advance(1.0);
  CHECK_FALSE(f.view->patch().mixerColumn);
  CHECK(c.columnShift() == 0.0f);
}

TEST_CASE("circuit window: Floating opens the same view beside the arrangement; move, resize, shared selection, tether, close") {
  Fx f;
  f.setFloating(true);
  CHECK(f.d.press("Ctrl+W") == KeyResult::Action);
  f.d.step();
  CircuitWindow* w = f.window();
  REQUIRE(w != nullptr);
  // The same widget, in the window; the arrangement stays shown, the slot over it hidden.
  CHECK(&w->view() == f.view);
  CHECK(f.view->parent() == w);
  CHECK(findProjectPatch(*f.shell) == f.view);
  CHECK(f.view->shown());
  CHECK(f.view->floating());
  CHECK(f.arr->visible());
  CHECK_FALSE(f.shell->slot(ShellSlot::Patch).visible());
  CHECK(f.view->canvas().rect().x >= w->rect().x);
  CHECK(f.view->canvas().rect().right() <= w->rect().right());

  // Moved by its title, resized by its corner: the place is the setting.
  const IRect before = w->rect();
  f.d.drag(Fx::titlePoint(*w), {Fx::titlePoint(*w).x - 100.0f, Fx::titlePoint(*w).y - 30.0f}, 5);
  f.d.step();
  CHECK(w->rect().x == before.x - 100);
  CHECK(w->rect().y == before.y - 30);
  CHECK(f.ctx.viewPrefs().circuitWindowX == doctest::Approx(w->geometry().x));
  // (BR22.H: on the grip's inner dots, drawn over the canvas's corner: they were the canvas's)
  const Vec2 corner{static_cast<float>(w->rect().right()) - 7.0f, static_cast<float>(w->rect().bottom()) - 7.0f};
  f.d.drag(corner, {corner.x - 80.0f, corner.y - 40.0f}, 5);
  f.d.step();
  CHECK(w->rect().w == before.w - 80);
  CHECK(f.ctx.viewPrefs().circuitWindowW == doctest::Approx(w->geometry().w));
  CHECK(f.view->canvas().rect().right() <= w->rect().right());

  // Lanes → circuit: a track header clicked (left of the window) frames its band in the window.
  const doc::TrackId first = f.arr->rows()[0].id;
  TrackHeader* h = f.arr->header(first);
  REQUIRE(h != nullptr);
  const auto viewBefore = f.view->canvas().view();
  f.d.click({static_cast<float>(h->rect().x) + 30.0f, static_cast<float>(h->rect().y) + 6.0f});
  f.d.step();
  CHECK(f.ctx.selectedTrack() == first);
  const auto viewAfter = f.view->canvas().view();
  CHECK((viewAfter.x != viewBefore.x || viewAfter.y != viewBefore.y || viewAfter.zoom != viewBefore.zoom));
  // The tether: from the window to the selected track's lane.
  TetherLayer& layer = tetherLayer(*f.shell);
  f.d.step();
  REQUIRE(layer.paths().size() == 1);
  const IRect lane = f.arr->rowLaneRect(0);
  CHECK(layer.paths()[0].b.y >= static_cast<float>(lane.y) - 1.0f);
  CHECK(layer.paths()[0].b.y <= static_cast<float>(lane.bottom()) + 1.0f);

  // Circuit → lanes: a block of another track clicked in the window selects that track in the arrangement.
  uint32_t node = kNone;
  const std::optional<Vec2> p = f.blockPoint(node);
  REQUIRE(p.has_value());
  const doc::TrackId other = f.view->patch().bands[f.view->patch().nodes[node].band].track;
  REQUIRE(other != first);
  f.d.click(*p);
  f.d.step();
  CHECK(f.view->canvas().nodeSelected(node));
  CHECK(f.ctx.selectedTrack() == other);
  CHECK(f.window() == w);

  // Ctrl+W closes it: the view home, hidden; the arrangement as it was.
  CHECK(f.d.press("Ctrl+W") == KeyResult::Action);
  f.d.step();
  CHECK(f.window() == nullptr);
  CHECK(f.view->parent() == &f.shell->slot(ShellSlot::Patch));
  CHECK_FALSE(f.view->shown());
  CHECK(f.arr->visible());
  CHECK(layer.paths().empty());
  // Again: where it was left.
  CHECK(f.d.press("Ctrl+W") == KeyResult::Action);
  f.d.step();
  REQUIRE(f.window() != nullptr);
  CHECK(f.window()->rect().x == before.x - 100);
  // × closes it.
  f.d.click(centreOf(f.window()->closeButton().rect()));
  f.d.step();
  CHECK(f.window() == nullptr);
  CHECK_FALSE(f.view->shown());
  // Esc on its title closes it.
  CHECK(f.d.press("Ctrl+W") == KeyResult::Action);
  f.d.step();
  REQUIRE(f.window() != nullptr);
  f.d.click(Fx::titlePoint(*f.window()));
  f.d.step();
  CHECK(f.d.press("Escape") == KeyResult::Widget);
  f.d.step();
  CHECK(f.window() == nullptr);
  CHECK(f.view->parent() == &f.shell->slot(ShellSlot::Patch));
}

TEST_CASE("circuit window: switching the setting moves an open circuit across; the mixer toggle leaves the window") {
  Fx f;
  f.view->setShown(true, false);
  f.d.step();
  REQUIRE(f.view->shown());
  REQUIRE_FALSE(f.view->floating());
  f.setFloating(true);
  REQUIRE(f.window() != nullptr);
  CHECK(f.view->floating());
  CHECK(f.arr->visible());
  CHECK_FALSE(f.shell->slot(ShellSlot::Patch).visible());
  // The mixer view takes the track area; the floating circuit stays.
  (void)f.d.press("Ctrl+Alt+M");
  f.d.step();
  CHECK(f.window() != nullptr);
  (void)f.d.press("Ctrl+Alt+M");
  f.d.step();
  // In place again: the window closes, the circuit hidden (its toggle shows it in place).
  f.setFloating(false);
  CHECK(f.window() == nullptr);
  CHECK(f.view->parent() == &f.shell->slot(ShellSlot::Patch));
  CHECK_FALSE(f.view->shown());
  CHECK(f.arr->visible());
  CHECK(f.d.press("Ctrl+W") == KeyResult::Action);
  f.d.advance(1.0);
  CHECK(f.view->shown());
  CHECK(f.window() == nullptr);
}

TEST_CASE("render: circuit-window (the circuit floating beside the arrangement, tethered to the selected track) matches the golden image") {
  checkGolden("circuit-window");
}
// TT.1: the tether is a cable in the theme's cable style (Ribbon & Silicon: the striped ribbon).
TEST_CASE("render: circuit-window-ribbon-silicon (the circuit window's tether in a styled theme) matches the golden image") {
  checkGolden("circuit-window", {"ribbon-silicon", true}, "circuit-window-ribbon-silicon");
}

TEST_CASE("BR20.C (bug 2026-12-20_13-20-41, real dispatch): one context menu at a time on the circuit canvas, floating "
          "and in place — a right-click elsewhere replaces it, a left press outside closes it and reaches nothing under it") {
  for (const bool floating : {true, false}) {
    CAPTURE(floating);
    Fx f;
    if (floating) f.setFloating(true);
    CHECK(f.d.press("Ctrl+W") == KeyResult::Action);
    f.d.advance(1.0);
    CHECK((f.window() != nullptr) == floating);
    OverlayLayer* o = OverlayLayer::of(f.view->canvas());
    REQUIRE(o != nullptr);
    const auto menus = [&] {
      std::vector<Menu*> m;
      for (size_t i = 0; i < o->childCount(); ++i)
        if (auto* mm = dynamic_cast<Menu*>(&o->child(i))) m.push_back(mm);
      return m;
    };
    uint32_t node = 0;
    const std::optional<Vec2> p = f.blockPoint(node);
    REQUIRE(p.has_value());
    REQUIRE(f.d.tree().hitTest(*p) == &f.view->canvas());  // (the window is not in the way: it holds the canvas)
    f.d.click(*p, mod::kNone, PointerButton::Right);
    f.d.step();
    REQUIRE(menus().size() == 1);
    const IRect firstRect = menus()[0]->rect();
    // Another point of the same block's title strip, outside the first menu (the selection may have framed the block's
    // band: the block is found again where it is now).
    std::optional<Vec2> p2;
    {
      const Node& n = f.view->patch().nodes[node];
      for (float t = 0.05f; t < 1.0f && !p2; t += 0.05f) {
        const Vec2 q = f.view->canvas().toDevice({n.x + n.w * t, n.y + 3.0f});
        if (!firstRect.contains(q) && f.view->canvas().rect().contains(q) && f.view->canvas().nodeAt(q) == node) p2 = q;
      }
    }
    REQUIRE(p2.has_value());
    CHECK(f.d.tree().hitTest(*p2) == o);  // under the open menu, the window's canvas is outside it: the layer's
    f.d.click(*p2, mod::kNone, PointerButton::Right);
    f.d.step();
    REQUIRE(menus().size() == 1);  // replaced, not stacked
    const IRect secondRect = menus()[0]->rect();
    CHECK(secondRect != firstRect);  // the new menu, at the new point
    // A left press outside it (on the canvas): the menu closes, the press goes no further (no capture, no selection).
    const std::vector<uint32_t> selBefore = f.view->canvas().selection().nodes;
    const IRect cv = f.view->canvas().rect();
    Vec2 out{static_cast<float>(cv.x) + 40.0f, static_cast<float>(cv.bottom()) - 40.0f};
    if (secondRect.contains(out)) out.x = static_cast<float>(cv.right()) - 40.0f;
    REQUIRE_FALSE(secondRect.contains(out));
    CHECK(f.d.down(out));
    CHECK(menus().empty());
    CHECK(f.d.tree().captured() != &f.view->canvas());
    f.d.up(out);
    f.d.step();
    CHECK(menus().empty());
    CHECK(f.view->canvas().selection().nodes == selBefore);
    // The next right-click opens one again.
    f.d.click(*p2, mod::kNone, PointerButton::Right);
    f.d.step();
    CHECK(menus().size() == 1);
  }
}
