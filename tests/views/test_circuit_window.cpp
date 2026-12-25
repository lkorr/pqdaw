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

  explicit Fx(const ShelvedViews& shelved = {}) {
    ctx.setShelved(shelved);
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
  f.view->setAllTracks(true);  // CV.2: two bands of the whole project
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
  // BR25.B: it selects the track too, by the arrangement's rule; with Ctrl (or Shift) that is all it does.
  CHECK(f.arr->selection().tracks == std::vector<doc::TrackId>{second});
  CHECK(f.view->trackPicked(second));
  f.arr->selectTrack(first, mod::kNone, false);
  v = c.view();
  v.y = band(second).y - 100.0f;
  c.setView(v);
  f.d.step();
  f.d.advance(1.0);
  f.d.click(header(), mod::kCtrl);
  f.d.step();
  CHECK(f.arr->selection().tracks == std::vector<doc::TrackId>{first, second});
  CHECK(f.view->trackPicked(first));
  CHECK(f.view->trackPicked(second));
  CHECK(band(second).folded);
  f.d.down(header(), PointerButton::Left, mod::kCtrl, 2);  // (the second press of a double click: nothing more)
  f.d.up(header(), PointerButton::Left, mod::kCtrl, 2);
  f.d.step();
  CHECK(f.view->trackPicked(second));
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
  f.view->setAllTracks(true);  // CV.2: every track's blocks are there to click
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

// CV.2 (the user, 2026-12-23: "if I click on audio track 3, it shouldn't show the entire DAW, it should only show audio
// track 3. If you control click on multiple tracks … they'll all appear in circuit view").
TEST_CASE("CV.2 circuit window (real dispatch): only the tracks selected in the arrangement, live; the circuit's own clicks keep them") {
  Fx f;
  {  // (the window left of the track headers, which are clicked here)
    ViewPrefs p = f.ctx.viewPrefs();
    p.circuitWindowX = 20.0f, p.circuitWindowY = 170.0f, p.circuitWindowW = 900.0f, p.circuitWindowH = 480.0f;
    f.ctx.setViewPrefs(p);
  }
  f.setFloating(true);
  auto bands = [&] {
    std::vector<uint32_t> out;
    for (const Band& b : f.view->patch().bands) out.push_back(b.track.value);
    return out;
  };
  auto header = [&](size_t row, Mods mods = mod::kNone) {
    TrackHeader* h = f.arr->header(f.arr->rows()[row].id);
    REQUIRE(h != nullptr);
    f.d.click({static_cast<float>(h->rect().x) + 30.0f, static_cast<float>(h->rect().y) + 6.0f}, mods);
    f.d.advance(1.0);  // (no double click)
  };
  // Two single tracks (no groups) among the rows.
  std::vector<size_t> plain;
  for (size_t i = 0; i < f.arr->rows().size(); ++i)
    if (doc::findTrackPtr(*f.ctx.doc(), f.arr->rows()[i].id)->kind != doc::TrackKind::Group) plain.push_back(i);
  REQUIRE(plain.size() >= 2);
  const doc::TrackId one = f.arr->rows()[plain[0]].id, two = f.arr->rows()[plain[1]].id;

  // Nothing selected: the whole project.
  CHECK(f.d.press("Ctrl+W") == KeyResult::Action);
  f.d.step();
  REQUIRE(f.window() != nullptr);
  size_t all = 0;
  doc::forEachTrack(*f.ctx.doc(), [&](const doc::Track&, const doc::Track*) { ++all; });
  CHECK(f.view->patch().bands.size() == all);
  CHECK_FALSE(f.view->patch().partial);

  header(plain[0]);
  CHECK(bands() == std::vector<uint32_t>{one.value});
  CHECK(f.view->patch().partial);
  CHECK_FALSE(f.view->bandFolded(one));
  header(plain[1]);
  CHECK(bands() == std::vector<uint32_t>{two.value});
  CHECK_FALSE(f.view->bandFolded(two));
  header(plain[0], mod::kCtrl);
  CHECK(bands() == std::vector<uint32_t>{one.value, two.value});
  CHECK_FALSE(f.view->bandFolded(one));
  CHECK_FALSE(f.view->bandFolded(two));
  CHECK(project_patch::checkAgainstGraph(f.view->patch(), *f.ctx.doc(), *f.view->lowered()).empty());

  // A block of the other one clicked in the circuit, then one of the first: the selected track follows, both stay.
  REQUIRE(f.ctx.selectedTrack() == one);
  for (const doc::TrackId t : {two, one}) {
    uint32_t node = kNone;
    const std::optional<Vec2> at = f.blockPoint(node);
    CAPTURE(t.value);
    REQUIRE(at.has_value());
    f.d.click(*at);
    f.d.advance(1.0);
    CHECK(f.ctx.selectedTrack() == t);
    CHECK(bands() == std::vector<uint32_t>{one.value, two.value});
    CHECK(f.arr->selection().tracks.size() == 2);
    CHECK(f.ctx.selectedTracks() == f.arr->selection().tracks);  // (for whoever shows all of them: the Visualizer)
  }

  // A press in the lane of one of them (the arrangement's editing, in the circuit) selects that track there: both stay.
  {
    const ProjectPatch& pp = f.view->patch();
    const Band& b = pp.bands[pp.bandOf(one)];
    const Vec2 at = f.view->canvas().toDevice({pp.laneX0 + 0.95f * (pp.laneX1 - pp.laneX0), b.laneY + b.laneH * 0.7f});
    REQUIRE(f.d.tree().hitTest(at) == &f.view->canvas());
    f.d.click(at);
    f.d.advance(1.0);
    CHECK(f.arr->selection().tracks == std::vector<doc::TrackId>{one});
    CHECK(bands() == std::vector<uint32_t>{one.value, two.value});
    header(plain[1], mod::kCtrl);
    CHECK(f.arr->selection().tracks.size() == 2);
  }

  // Ctrl+click takes one away again; Show All Tracks brings the rest, and back.
  header(plain[1], mod::kCtrl);
  CHECK(bands() == std::vector<uint32_t>{one.value});
  f.view->setAllTracks(true);
  CHECK(f.view->patch().bands.size() == all);
  header(plain[1]);
  CHECK(f.view->patch().bands.size() == all);
  f.view->setAllTracks(false);
  CHECK(bands() == std::vector<uint32_t>{two.value});

  // The selection cleared: the whole project. A track gone (a delete): not an empty circuit.
  f.arr->clearSelection();
  f.d.step();
  CHECK(f.view->patch().bands.size() == all);
  header(plain[1]);
  REQUIRE(f.arr->deleteTracks());
  f.d.step();
  CHECK_FALSE(f.view->patch().bands.empty());
  CHECK(f.view->patch().bandOf(two) == kNone);
  CHECK(f.ctx.undo());
  f.d.step();

  // In place: what is selected when it opens.
  CHECK(f.d.press("Ctrl+W") == KeyResult::Action);
  f.d.step();
  f.setFloating(false);
  header(plain[0]);
  CHECK(f.d.press("Ctrl+W") == KeyResult::Action);
  f.d.advance(1.0);
  REQUIRE(f.view->shown());
  CHECK(bands() == std::vector<uint32_t>{one.value});
  f.view->focusBand(two, false);  // what is asked for is shown
  CHECK(bands() == std::vector<uint32_t>{two.value});
}

TEST_CASE("CV.2 circuit: a selected group shows its members; a member alone is its own; its sum starts the strip (ticket 2026-12-23_18-52-39)") {
  Fx f;
  f.setFloating(true);
  const doc::Track* group = nullptr;
  doc::forEachTrack(*f.ctx.doc(), [&](const doc::Track& t, const doc::Track*) {
    if (group == nullptr && t.kind == doc::TrackKind::Group && !t.children.empty()) group = &t;
  });
  REQUIRE(group != nullptr);
  const doc::TrackId g = group->id, child = group->children.front()->id;
  const size_t members = group->children.size();
  f.arr->selectTrack(g);
  CHECK(f.d.press("Ctrl+W") == KeyResult::Action);
  f.d.step();
  REQUIRE(f.window() != nullptr);
  {
    const ProjectPatch& pp = f.view->patch();
    REQUIRE(pp.bands.size() >= 1 + members);
    CHECK(pp.bands[0].track == g);
    CHECK_FALSE(pp.bands[0].folded);
    CHECK(pp.bands[pp.bandOf(child)].folded);
    CHECK(pp.bands[pp.bandOf(child)].parent == 0);
    // Σ: right after the input socket, left of every block of the group.
    const Node& sum = pp.nodes[pp.bands[0].source];
    REQUIRE(sum.kind == NodeKind::Sum);
    CHECK(sum.x - pp.nodes[pp.bands[0].input].x < 60.0f);
    CHECK(sum.x > pp.nodes[pp.bands[0].input].x);
    for (const uint32_t d : pp.bands[0].devices) CHECK(pp.nodes[d].x > sum.x);
  }
  // A click on a member in the arrangement: it alone, a band of its own.
  f.arr->selectTrack(child);
  f.d.step();
  REQUIRE(f.view->patch().bands.size() == 1);
  CHECK(f.view->patch().bands[0].track == child);
  CHECK(f.view->patch().bands[0].parent == -1);
  CHECK(f.view->patch().bands[0].depth == 0);
}

TEST_CASE("circuit window: switching the setting moves an open circuit across; the mixer toggle leaves the window") {
  Fx f(kNothingShelved);  // SV.1: the mixer view's toggle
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
