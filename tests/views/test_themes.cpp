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
  ctx.setThemeApplier([&](std::string_view id, const ThemeParts&) {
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

// BR20.E: the parts combined: the palette's colours (and its legibility: every token but the style) under the preset's
// style, a chosen flag over it.
TEST_CASE("theme parts (BR20.E): combineTheme takes the palette's colours, the preset's style, the chosen flags") {
  auto rs = loadTheme(themePresetPath("ribbon-silicon"));
  auto cream = loadTheme(themePresetPath("cream-board"));
  REQUIRE(rs.ok());
  REQUIRE(cream.ok());
  ThemeParts parts;
  parts.palette = "cream-board";
  parts.style[static_cast<size_t>(ThemeStylePart::Knob)] = static_cast<int8_t>(Theme::KnobStyle::Orb);
  const Theme t = combineTheme(*rs, &*cream, parts);
  CHECK(t.surface == cream->surface);
  CHECK(t.text == cream->text);
  CHECK(t.clipPalette == cream->clipPalette);
  CHECK(t.style.cable == rs->style.cable);
  CHECK(t.style.device == rs->style.device);
  CHECK(t.style.knob == Theme::KnobStyle::Orb);
  auto loaded = loadThemeChoice("ribbon-silicon", parts);
  REQUIRE(loaded.ok());
  CHECK(*loaded == t);
  CHECK(*loadThemeChoice("ribbon-silicon", {}) == *rs);  // no parts: the preset as it is
  CHECK_FALSE(ThemeParts{}.custom());
  CHECK(parts.custom());
}

// Preferences → Display → Look through real dispatch: a preset sets every part; one part changed keeps the others and
// Theme reads "… (modified)"; the palette from another preset; the part set back to the preset's value is no change;
// a preset picked again clears the parts. Applied at once (the window's theme) and heard by the settings listener.
TEST_CASE("prefs (BR20.E): Theme sets every part; Palette / Knobs / Extras change one part, the others kept, live") {
  FakeTransport transport;
  ViewContext ctx{transport};
  FakeAudioPrefsPort port = FakeAudioPrefsPort::studio();
  ctx.setAudioPrefs(&port);
  TestDriver d{1280, 900};
  REQUIRE(d.enableGpu().ok());
  int applies = 0;
  ctx.setThemeApplier([&](std::string_view id, const ThemeParts& parts) {
    ++applies;
    auto t = loadThemeChoice(id, parts);
    REQUIRE(t.ok());
    REQUIRE(d.setTheme(std::make_shared<const Theme>(std::move(*t))).ok());
  });
  ViewPrefs heard;
  ctx.setViewPrefsListener([&](const ViewPrefs& v) { heard = v; });
  auto shell = Shell::create(d.tree(), ctx);
  REQUIRE(shell.ok());
  d.tree().layoutNow();
  d.press("Ctrl+,");
  d.step();
  PreferencesWindow* w = openPreferencesWindow((*shell)->overlay());
  REQUIRE(w != nullptr);
  w->showTab(PreferencesWindow::Tab::Display);
  d.step();
  // Opens dropdown `dd` with a click and picks item `i` (the user's way).
  const auto pick = [&](Dropdown* dd, int32_t i) {
    REQUIRE(dd != nullptr);
    REQUIRE(i >= 0);
    const IRect r = dd->rect();
    d.click({static_cast<float>(r.x + r.w / 2), static_cast<float>(r.y + r.h / 2)});
    d.step();
    auto* menu = dynamic_cast<Menu*>((*shell)->overlay().top());
    REQUIRE(menu != nullptr);
    menu->choose(i);
    d.step();
  };
  const auto indexOf = [](const Dropdown* dd, std::string_view name) {
    for (size_t i = 0; i < dd->items().size(); ++i)
      if (dd->items()[i] == name) return static_cast<int32_t>(i);
    return -1;
  };
  const auto th = [&]() -> const Theme& { return *d.resources().theme; };
  auto rs = loadTheme(themePresetPath("ribbon-silicon"));
  auto cream = loadTheme(themePresetPath("cream-board"));
  REQUIRE(rs.ok());
  REQUIRE(cream.ok());

  // A preset: every part its.
  pick(w->themeChooser(), indexOf(w->themeChooser(), "Ribbon & Silicon"));
  CHECK(ctx.viewPrefs().theme == "ribbon-silicon");
  CHECK_FALSE(ctx.viewPrefs().themeParts.custom());
  CHECK(th().style == rs->style);
  Dropdown* knobs = w->styleChooser(ThemeStylePart::Knob);
  REQUIRE(knobs != nullptr);
  CHECK(knobs->index() == static_cast<int32_t>(rs->style.knob));  // the preset's value shown
  CHECK(w->extraCell(ThemeStylePart::Device)->on() == (rs->style.device == Theme::DeviceStyle::Chip));
  CHECK(w->paletteChooser()->items()[static_cast<size_t>(w->paletteChooser()->index())] == "Ribbon & Silicon");

  // Knobs → Orb: that part alone; the theme reads modified; applied at once; saved.
  pick(knobs, static_cast<int32_t>(Theme::KnobStyle::Orb));
  CHECK(ctx.viewPrefs().theme == "ribbon-silicon");
  CHECK(ctx.viewPrefs().themeParts.style[static_cast<size_t>(ThemeStylePart::Knob)] == static_cast<int8_t>(Theme::KnobStyle::Orb));
  CHECK(th().style.knob == Theme::KnobStyle::Orb);
  CHECK(th().style.cable == rs->style.cable);
  CHECK(th().style.device == rs->style.device);
  CHECK(heard == ctx.viewPrefs());
  CHECK(w->themeChooser()->items().back() == "Ribbon & Silicon (modified)");
  CHECK(w->themeChooser()->index() == static_cast<int32_t>(w->themeChooser()->items().size()) - 1);

  // Palette → Cream Board: its colours, the style (with the Orb knobs) kept.
  pick(w->paletteChooser(), indexOf(w->paletteChooser(), "Cream Board"));
  CHECK(ctx.viewPrefs().themeParts.palette == "cream-board");
  CHECK(th().surface == cream->surface);
  CHECK(th().style.knob == Theme::KnobStyle::Orb);
  CHECK(th().style.cable == rs->style.cable);

  // An Extras cell clicked: Hazard off (Ribbon & Silicon has it on).
  REQUIRE(rs->style.trim == Theme::TrimStyle::Hazard);
  Toggle* hazard = w->extraCell(ThemeStylePart::Trim);
  REQUIRE(hazard != nullptr);
  CHECK(hazard->on());
  d.click({static_cast<float>(hazard->rect().x + hazard->rect().w / 2), static_cast<float>(hazard->rect().y + hazard->rect().h / 2)});
  d.step();
  CHECK_FALSE(hazard->on());
  CHECK(th().style.trim == Theme::TrimStyle::None);
  CHECK(th().style.knob == Theme::KnobStyle::Orb);
  CHECK(th().surface == cream->surface);

  // Knobs back to the preset's: no longer a change of that part (the others stay).
  pick(knobs, static_cast<int32_t>(rs->style.knob));
  CHECK(ctx.viewPrefs().themeParts.style[static_cast<size_t>(ThemeStylePart::Knob)] == -1);
  CHECK(ctx.viewPrefs().themeParts.custom());

  // A preset again: every part its own.
  const int before = applies;
  pick(w->themeChooser(), indexOf(w->themeChooser(), "Slate"));
  CHECK(applies == before + 1);
  CHECK(ctx.viewPrefs().theme == "slate");
  CHECK_FALSE(ctx.viewPrefs().themeParts.custom());
  CHECK(w->themeChooser()->items().size() == themePresets().size());
  auto slate = loadTheme(themePresetPath("slate"));
  REQUIRE(slate.ok());
  CHECK(th() == *slate);
  d.tree().setRoot(std::make_unique<Widget>());
}

// Mixed parts render: Cream Board's palette under Ribbon & Silicon's style (chips, LED digits, ribbon cables, hazard) —
// the light colours with the dark chips — over the project view and a project with groups.
TEST_CASE("render (BR20.E): theme-mixed-cream-ribbon, theme-mixed-cream-ribbon-group (Cream Board palette, Ribbon & "
          "Silicon parts)") {
  SceneTheme t{"ribbon-silicon", false};
  t.parts.palette = "cream-board";
  golden("theme-mixed-cream-ribbon", render("project-patch-panels", t));
  golden("theme-mixed-cream-ribbon-group", render("project-patch-group", t));
}
