// TH.1: theme presets. One golden per preset (the project view of the mocks: two tracks, a synth group, panels, cables;
// switched after the scene was built and painted, as the user switches), a switched scene equal to one built in the
// theme (nothing keeps a colour from the theme it was built under), and Preferences → Display → Theme through real
// dispatch (the window repaints in the new theme, the settings listener hears it).

#include <doctest/doctest.h>

#include <memory>
#include <string>

#include "../ui/golden_check.h"
#include "views_test_util.h"
#include "pq/document/devices.h"
#include "pq/ui/gpu.h"
#include "pq/ui/image.h"
#include "pq/ui/overlay.h"
#include "pq/ui/test_driver.h"
#include "pq/ui/theme.h"
#include "pq/views/fake_transport.h"
#include "pq/views/prefs/audio_prefs.h"
#include "pq/views/shell/shell.h"
#include "pq/views/view_context.h"
#include "pq/views/view_scenes.h"

using namespace pq;
using namespace pq::ui;
using namespace pq::views;

namespace {

const doc::DeviceLibrary& library() {
  static std::unique_ptr<doc::DeviceLibrary> lib = [] {
    auto r = doc::loadDeviceLibrary(std::string(PQ_TEST_DATA_DIR) + "/../stdlib");
    REQUIRE_MESSAGE(r.ok(), (r.ok() ? std::string() : r.error().message));
    return std::move(*r);
  }();
  return *lib;
}

Image render(const char* scene, SceneTheme theme, const std::string& project = {}) {
  uint32_t w = 0, h = 0;
  viewSceneDefaultSize(scene, w, h);
  GpuOptions o;
  o.validation = true;
  auto img = renderViewScene(scene, project, w, h, {}, o, &library(), theme);
  REQUIRE_MESSAGE(img.ok(), (img.ok() ? "" : img.error().message));
  return std::move(*img);
}

void golden(const std::string& name, const Image& img) {
  const std::string path = std::string(PQ_TEST_DATA_DIR) + "/views/golden/" + name + ".png";
  auto ref = readPng(path);
  if (!ref) {  // every missing golden written in one run
    (void)writePng(name + ".actual.png", img);
    FAIL_CHECK(ref.error().message);
    return;
  }
  ImageDiff d;
  CHECK(pq::ui::test::matchesGolden(name, img, *ref, true, &d));
  MESSAGE(name << ": " << pq::ui::test::describe(d));
}

}  // namespace

// The mocks' scene (tests/views/fixtures/themes/ref/F*.png) in every preset but the default (project-patch-panels is
// Slate's golden).
TEST_CASE("render (TH.1): theme-<preset> goldens, the project view switched to each preset") {
  for (const ThemePreset& p : themePresets()) {
    if (&p == &themePresets()[0]) continue;
    CAPTURE(p.id);
    golden("theme-" + std::string(p.id), render("project-patch-panels", {p.id, false}));
  }
}

// The light preset over the other main surfaces (contrast of text, grid and selection on a light ground).
TEST_CASE("render (TH.1): Cream Board over the arrangement, the piano roll and Preferences") {
  const std::pair<const char*, const char*> scenes[] = {
      {"arrangement-basic", "arrangement"}, {"pianoroll-velocity", "pianoroll-velocity"}, {"display-prefs", nullptr}};
  for (const auto& [scene, fixture] : scenes) {
    CAPTURE(scene);
    golden(std::string("theme-cream-board-") + scene,
           render(scene, {"cream-board", false}, fixture != nullptr ? views::test::fixtureDir(fixture) : std::string()));
  }
}

// TH.3: the mocks' extras over a project with closed groups (their miniatures) and an open instrument group: Ribbon &
// Silicon's chip plates, LED readouts and the capsule's hazard block; Mandala Tiles' medallion tiles for the closed
// groups.
TEST_CASE("render (TH.3): theme-ribbon-silicon-group, theme-mandala-tiles-group (project-patch-group)") {
  golden("theme-ribbon-silicon-group", render("project-patch-group", {"ribbon-silicon", false}));
  golden("theme-mandala-tiles-group", render("project-patch-group", {"mandala-tiles", false}));
}

// Every painter reads the live theme: a scene switched after it was built equals the scene built in that theme. Two
// scenes (the project view; the arrangement) in the light preset, the one that differs most from the default.
TEST_CASE("render (TH.1): a theme switch reaches everything already built") {
  for (const auto& [scene, fixture] : {std::pair{"project-patch-panels", ""}, std::pair{"arrangement-basic", "arrangement"}}) {
    CAPTURE(scene);
    const std::string project = *fixture != 0 ? views::test::fixtureDir(fixture) : std::string();
    const Image switched = render(scene, {"cream-board", false}, project);
    const Image built = render(scene, {"cream-board", true}, project);
    CHECK(pq::ui::test::matchesGolden(std::string("theme-switch-") + scene, switched, built));
    const Image slate = render(scene, {}, project);
    ImageDiff d = compareImages(switched, slate, 2);
    CHECK(d.pixelsOverTolerance > static_cast<uint64_t>(switched.width) * switched.height / 2);  // it did change
  }
  // TH.2: the style flags too (cached face layers, tiles): the styled presets switched == built, over the project view.
  for (const char* id : {"night-etch", "ribbon-silicon", "mandala-tiles"}) {
    CAPTURE(id);
    const Image switched = render("project-patch-panels", {id, false});
    const Image built = render("project-patch-panels", {id, true});
    CHECK(pq::ui::test::matchesGolden(std::string("theme-switch-") + id, switched, built));
  }
}

// Preferences → Display → Look → Theme through real dispatch: the chooser lists the presets, picking one switches the
// window's theme at once (a painted pixel changes) and the settings listener hears the new id; the chooser shows the
// current preset when the window opens again.
TEST_CASE("prefs (TH.1): the Display tab's Theme chooser switches the theme at once and saves it") {
  FakeTransport transport;
  ViewContext ctx{transport};
  FakeAudioPrefsPort port = FakeAudioPrefsPort::studio();
  ctx.setAudioPrefs(&port);
  TestDriver d{1280, 800};
  REQUIRE(d.enableGpu().ok());
  std::string applied, heard;
  ctx.setThemeApplier([&](std::string_view id) {
    applied = std::string(id);
    auto t = loadTheme(themePresetPath(id));
    REQUIRE(t.ok());
    REQUIRE(d.setTheme(std::make_shared<const Theme>(std::move(*t))).ok());
  });
  ctx.setViewPrefsListener([&](const ViewPrefs& v) { heard = v.theme; });
  auto shell = Shell::create(d.tree(), ctx);
  REQUIRE(shell.ok());
  d.tree().layoutNow();
  auto before = d.render();
  REQUIRE(before.ok());
  const Rgba slateBg = d.resources().theme->surface.background;

  d.press("Ctrl+,");
  d.step();
  PreferencesWindow* w = openPreferencesWindow((*shell)->overlay());
  REQUIRE(w != nullptr);
  w->showTab(PreferencesWindow::Tab::Display);
  d.step();
  Dropdown* dd = w->themeChooser();
  REQUIRE(dd != nullptr);
  REQUIRE(dd->items().size() == themePresets().size());
  CHECK(dd->index() == 0);
  int32_t cream = -1;
  for (size_t i = 0; i < dd->items().size(); ++i)
    if (dd->items()[i] == "Cream Board") cream = static_cast<int32_t>(i);
  REQUIRE(cream >= 0);
  // Open the chooser with a click and pick the item, as the user does.
  const IRect r = dd->rect();
  d.click({static_cast<float>(r.x + r.w / 2), static_cast<float>(r.y + r.h / 2)});
  d.step();
  auto* menu = dynamic_cast<Menu*>((*shell)->overlay().top());
  REQUIRE(menu != nullptr);
  menu->choose(cream);
  d.step();
  CHECK(applied == "cream-board");
  CHECK(heard == "cream-board");
  CHECK(ctx.viewPrefs().theme == "cream-board");
  REQUIRE(d.resources().theme != nullptr);
  CHECK(d.resources().theme->name == "Cream Board");
  CHECK(d.resources().theme->surface.background != slateBg);

  // The window repainted in the new theme: a pixel of the arrangement's empty lane area (below the prefs window's
  // reach: the bottom-left corner of the lanes) changed and is now light.
  auto after = d.render();
  REQUIRE(after.ok());
  const uint32_t px = 40, py = 690;
  auto at = [&](const Image& im) {
    const uint8_t* q = im.pixel(px, py);
    return rgba(q[0], q[1], q[2]);
  };
  CHECK(at(*after) != at(*before));
  CHECK(relativeLuminance(at(*after)) > 0.5);
  CHECK(relativeLuminance(at(*before)) < 0.2);

  // Reopened, the chooser shows the current preset.
  d.press("Escape");
  d.step();
  d.press("Ctrl+,");
  d.step();
  w = openPreferencesWindow((*shell)->overlay());
  REQUIRE(w != nullptr);
  w->showTab(PreferencesWindow::Tab::Display);
  d.step();
  REQUIRE(w->themeChooser() != nullptr);
  CHECK(w->themeChooser()->index() == cream);
  d.tree().setRoot(std::make_unique<Widget>());
}
