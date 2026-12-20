// CW.1: the floating circuit window (pq/views/project_patch/circuit_window.h), through the real pointer and key
// dispatch over the sketch project:
//   In place (the default): Ctrl+Alt+P shows the circuit over the track area, no window (unchanged).
//   Floating: Ctrl+Alt+P opens the SAME ProjectPatchView in a window beside the arrangement (which stays shown); it moves
//   and resizes (its place is the setting); a track header clicked frames its band in the window, a block clicked in the
//   window selects its track in the arrangement; the window is tethered to the selected track's lane; Ctrl+Alt+P again,
//   × and Esc on its title close it (the view home again); switching the setting moves an open circuit across.

#include <doctest/doctest.h>

#include <memory>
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
    p.floatingCircuit = on;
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
  CHECK_FALSE(f.ctx.viewPrefs().floatingCircuit);
  CHECK(f.d.press("Ctrl+Alt+P") == KeyResult::Action);
  f.d.advance(1.0);  // the morph
  CHECK(f.window() == nullptr);
  CHECK(f.view->shown());
  CHECK_FALSE(f.view->floating());
  CHECK(f.view->parent() == &f.shell->slot(ShellSlot::Patch));
  CHECK_FALSE(f.arr->visible());
  CHECK(f.d.press("Ctrl+Alt+P") == KeyResult::Action);
  f.d.advance(1.0);
  CHECK_FALSE(f.view->shown());
  CHECK(f.arr->visible());
}

TEST_CASE("circuit window: Floating opens the same view beside the arrangement; move, resize, shared selection, tether, close") {
  Fx f;
  f.setFloating(true);
  CHECK(f.d.press("Ctrl+Alt+P") == KeyResult::Action);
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
  const Vec2 corner{static_cast<float>(w->rect().right()) - 3.0f, static_cast<float>(w->rect().bottom()) - 3.0f};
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

  // Ctrl+Alt+P closes it: the view home, hidden; the arrangement as it was.
  CHECK(f.d.press("Ctrl+Alt+P") == KeyResult::Action);
  f.d.step();
  CHECK(f.window() == nullptr);
  CHECK(f.view->parent() == &f.shell->slot(ShellSlot::Patch));
  CHECK_FALSE(f.view->shown());
  CHECK(f.arr->visible());
  CHECK(layer.paths().empty());
  // Again: where it was left.
  CHECK(f.d.press("Ctrl+Alt+P") == KeyResult::Action);
  f.d.step();
  REQUIRE(f.window() != nullptr);
  CHECK(f.window()->rect().x == before.x - 100);
  // × closes it.
  f.d.click(centreOf(f.window()->closeButton().rect()));
  f.d.step();
  CHECK(f.window() == nullptr);
  CHECK_FALSE(f.view->shown());
  // Esc on its title closes it.
  CHECK(f.d.press("Ctrl+Alt+P") == KeyResult::Action);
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
  CHECK(f.d.press("Ctrl+Alt+P") == KeyResult::Action);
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
