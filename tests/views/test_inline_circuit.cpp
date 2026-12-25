// CI.1 (ticket 2026-12-21_17-45-35): the circuit built into the normal views (pq/views/project_patch/inline_circuit.h),
// through the real key and pointer dispatch over the sketch project: Ctrl+W opens the clicked device's circuit in its
// frame (In device) or under its track's row (In track), again closes it; several stay open; deleting the device or
// changing the mode closes them. And the floating window opens on the selected track with the others minimised.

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
#include "pq/views/device_chain/device_chain.h"
#include "pq/views/project_patch/circuit_window.h"
#include "pq/views/project_patch/inline_circuit.h"
#include "pq/views/project_patch/project_patch_view.h"
#include "pq/views/shell/shell.h"
#include "pq/views/shell/tethers.h"
#include "pq/views/view_scenes.h"
#include "../ui/golden_check.h"
#include "views_test_util.h"
#include "pq/document/edit_devices.h"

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
  TestDriver d{1600, 900};
  std::unique_ptr<Shell> shell;
  ProjectPatchView* view = nullptr;
  ArrangementView* arr = nullptr;

  // In device needs the Device view: kNothingShelved (SV.1).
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

  void setMode(CircuitMode m) {
    ViewPrefs p = ctx.viewPrefs();
    p.circuitMode = m;
    ctx.setViewPrefs(p);
    d.step();
  }
  InlineCircuits& in() {
    InlineCircuits* i = inlineCircuits(*shell);
    REQUIRE(i != nullptr);
    return *i;
  }
  doc::TrackId track(std::string_view name) {
    doc::TrackId id;
    doc::forEachTrack(*ctx.doc(), [&](const doc::Track& t, const doc::Track*) {
      if (t.name == name) id = t.id;
    });
    REQUIRE(id.valid());
    return id;
  }
  void selectTrack(std::string_view name) {
    arr->selectTrack(track(name));
    d.step();
  }
  void key() {
    CHECK(d.press("Ctrl+W") == KeyResult::Action);
    d.step();
    d.step();
  }
  int32_t rowIndex(doc::TrackId t) {
    const auto rows = arr->rows();
    for (size_t i = 0; i < rows.size(); ++i)
      if (rows[i].id == t) return static_cast<int32_t>(i);
    return -1;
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

TEST_CASE("inline circuit: In device: Ctrl+W widens the device's frame with its circuit, again closes it; the project view stays shut" * doctest::test_suite("shelved")) {
  Fx f(kNothingShelved);
  f.setMode(CircuitMode::DeviceStrip);
  f.selectTrack("Keys");
  DeviceChainView* chain = findDeviceChain(*f.shell);
  REQUIRE(chain != nullptr);
  const doc::DeviceId dev = f.in().target();
  REQUIRE(dev.valid());
  f.ctx.setDetailVisible(true);
  f.ctx.setDetailMode(DetailMode::Device);
  f.d.step();
  const IRect frame0 = chain->frameOf(dev)->rect();
  const int32_t view0 = chain->rect().h;
  f.key();
  REQUIRE(f.in().isOpen(dev));
  ProjectPatchView* v = chain->circuitOf(dev);
  REQUIRE(v != nullptr);
  CHECK(v->scope() == dev);
  // Operator's circuit is wide: under its panel, across the view, all of it in sight.
  CHECK(v->rect().w > 1000);
  CHECK(v->rect().h >= 160);
  CHECK(v->rect().right() <= chain->rect().right());
  CHECK(v->rect().bottom() <= chain->rect().bottom());
  CHECK_FALSE(v->patch().nodes.empty());
  CHECK(chain->frameOf(dev)->rect().w > frame0.w);
  CHECK(chain->rect().h > view0);
  CHECK_FALSE(f.view->shown());
  CHECK(f.arr->visible());
  CHECK(f.d.tree().focus() == &v->canvas());
  // With the keyboard in the circuit the key closes that one (its view goes from inside its own key dispatch).
  f.key();
  CHECK_FALSE(f.in().isOpen(dev));
  CHECK(chain->circuitOf(dev) == nullptr);
  CHECK(chain->frameOf(dev)->rect().w == frame0.w);
  CHECK(chain->rect().h == view0);
  // The clip view over the Device view: the key shows the Device view with the circuit.
  f.ctx.setDetailMode(DetailMode::Clip);
  f.d.step();
  f.key();
  CHECK(f.ctx.detailMode() == DetailMode::Device);
  CHECK(chain->circuitOf(dev) != nullptr);
}

TEST_CASE("inline circuit: In device: a height the user set comes back when the circuit closes" * doctest::test_suite("shelved")) {
  Fx f(kNothingShelved);
  ViewPrefs p = f.ctx.viewPrefs();
  p.deviceViewHeight = 230.0f;
  f.ctx.setViewPrefs(p);
  auto* body = dynamic_cast<Splitter*>(f.d.tree().find("main/body"));
  REQUIRE(body != nullptr);
  body->setPosition(230.0f);
  f.setMode(CircuitMode::DeviceStrip);
  f.selectTrack("Keys");
  f.ctx.setDetailMode(DetailMode::Device);
  f.d.step();
  CHECK(body->position() == doctest::Approx(230.0f));
  f.key();
  CHECK(body->position() > 260.0f);
  CHECK(f.ctx.viewPrefs().deviceViewHeight == doctest::Approx(230.0f));
  f.key();
  CHECK(body->position() == doctest::Approx(230.0f));
}

TEST_CASE("inline circuit: In track: the circuit opens under the track's row, pushes the rows under it down, several at once, x and undo close") {
  Fx f;
  f.setMode(CircuitMode::TrackRow);
  f.selectTrack("Keys");
  const doc::TrackId keys = f.track("Keys");
  const doc::DeviceId dev = f.in().target();
  REQUIRE(dev.valid());
  const int32_t row = f.rowIndex(keys);
  REQUIRE(row >= 0);
  REQUIRE(static_cast<size_t>(row) + 1 < f.arr->rows().size());
  const int32_t next0 = f.arr->rows()[static_cast<size_t>(row) + 1].y, height0 = f.arr->rows()[static_cast<size_t>(row)].h;
  f.key();
  const ArrangementView::RowPanel* rp = f.arr->rowPanel(keys);
  REQUIRE(rp != nullptr);
  CHECK(rp->h == 320);
  CHECK(f.arr->rows()[static_cast<size_t>(row)].h == height0);
  CHECK(f.arr->rows()[static_cast<size_t>(row) + 1].y == next0 + rp->h);
  ProjectPatchView* v = f.in().viewOf(dev);
  REQUIRE(v != nullptr);
  CHECK(v->rect().h > 200);
  CHECK_FALSE(v->patch().nodes.empty());
  CHECK(f.d.tree().focus() == &v->canvas());
  // The bottom edge drags its height.
  const IRect r = rp->widget->rect();
  const Vec2 h{static_cast<float>(r.x + 200), static_cast<float>(r.bottom()) - 2.0f};
  f.d.drag(h, {h.x, h.y - 60.0f});
  f.d.step();
  CHECK(f.arr->rowPanel(keys)->h == 260);
  // Another track's: both open.
  f.selectTrack("Pad");
  f.d.tree().setFocus(f.arr);
  const doc::DeviceId pad = f.in().target();
  REQUIRE(pad.valid());
  REQUIRE(pad != dev);
  f.key();
  CHECK(f.in().isOpen(dev));
  CHECK(f.in().isOpen(pad));
  // x closes its own.
  auto* x = dynamic_cast<Button*>(f.arr->rowPanel(f.track("Pad"))->widget->find("circuit[" + std::to_string(pad.value) + "]/close"));
  REQUIRE(x != nullptr);
  f.d.click(centreOf(x->rect()));
  f.d.step();
  CHECK_FALSE(f.in().isOpen(pad));
  CHECK(f.arr->rowPanel(f.track("Pad")) == nullptr);
  CHECK(f.in().isOpen(dev));
  // The device deleted: its circuit goes with it.
  const auto e = doc::ops::deleteDevices(*f.ctx.doc(), std::vector<doc::DeviceId>{dev});
  REQUIRE(e.ok());
  REQUIRE(f.ctx.store().dispatch(e->command).ok());
  f.d.step();
  CHECK_FALSE(f.in().isOpen(dev));
  CHECK(f.arr->rowPanel(keys) == nullptr);
  CHECK(f.arr->rows()[static_cast<size_t>(row) + 1].y == next0);
}

TEST_CASE("inline circuit: another mode closes the open circuits; Open in Circuit View follows the mode") {
  Fx f(kNothingShelved);
  f.setMode(CircuitMode::TrackRow);
  f.selectTrack("Keys");
  const doc::DeviceId dev = f.in().target();
  CHECK(f.ctx.openProjectCircuit({}, dev));
  f.d.step();
  CHECK(f.in().isOpen(dev));
  CHECK_FALSE(f.view->shown());
  f.setMode(CircuitMode::DeviceStrip);
  CHECK_FALSE(f.in().isOpen(dev));
  f.key();
  CHECK(f.in().isOpen(dev));
  f.setMode(CircuitMode::Floating);
  CHECK_FALSE(f.in().isOpen(dev));
  f.key();
  CHECK(f.view->floating());
  f.setMode(CircuitMode::TrackRow);
  CHECK_FALSE(f.view->shown());
}

TEST_CASE("inline circuit: a circuit opened in one of several selected tracks leaves them selected; in another track, that one is") {
  Fx f(kNothingShelved);
  f.setMode(CircuitMode::DeviceStrip);
  std::vector<std::pair<const char*, doc::DeviceId>> devices;
  for (const char* name : {"Keys", "Pad", "Space"}) {
    f.selectTrack(name);
    devices.emplace_back(name, f.in().target());
    REQUIRE(devices.back().second.valid());
  }
  f.selectTrack("Keys");
  f.arr->selectTrack(f.track("Pad"), mod::kCtrl);
  f.d.step();
  const std::vector<doc::TrackId> both = f.ctx.selectedTracks();
  REQUIRE(both.size() == 2);
  // By its device and by its track alone, there and back.
  for (const bool byDevice : {true, false})
    for (const size_t i : {size_t{1}, size_t{0}}) {
      CAPTURE(byDevice);
      const doc::TrackId t = f.track(devices[i].first);
      REQUIRE(f.ctx.selectedTrack() != t);
      CHECK(f.ctx.openProjectCircuit(t, byDevice ? devices[i].second : doc::DeviceId{}));
      f.d.step();
      CHECK(f.ctx.selectedTrack() == t);
      CHECK(f.ctx.selectedTracks() == both);
      CHECK(f.in().isOpen(devices[i].second));
    }
  CHECK(f.ctx.openProjectCircuit({}, devices[2].second));
  f.d.step();
  CHECK(f.ctx.selectedTrack() == f.track("Space"));
  CHECK(f.ctx.selectedTracks() == std::vector{f.track("Space")});
  // A selected group stands for what is in it.
  f.selectTrack("Group");
  CHECK(f.ctx.openProjectCircuit({}, devices[0].second));
  f.d.step();
  CHECK(f.ctx.selectedTrack() == f.track("Keys"));
  CHECK(f.ctx.selectedTracks() == std::vector{f.track("Group")});
}

TEST_CASE("inline circuit: the floating window opens on the selected track, the others minimised to lane + header") {
  Fx f;
  f.setMode(CircuitMode::Floating);
  for (const char* name : {"Keys", "Pad"}) {
    f.selectTrack(name);
    f.key();
    REQUIRE(f.view->shown());
    const ProjectPatch& pp = f.view->patch();
    for (const Band& b : pp.bands) {
      CHECK(b.folded == (b.track != f.track(name)));
      if (!b.folded) continue;
      CHECK(b.headX0 >= pp.laneX1);
      if (b.laneH > 0.0f) CHECK(b.h == doctest::Approx(b.laneH + b.subH));  // no title strip between the lanes
    }
    f.key();
    CHECK_FALSE(f.view->shown());
  }
}

TEST_CASE("render: circuit-in-device matches the golden image" * doctest::test_suite("shelved")) { checkGolden("circuit-in-device"); }
TEST_CASE("render: circuit-in-track matches the golden image") { checkGolden("circuit-in-track"); }
