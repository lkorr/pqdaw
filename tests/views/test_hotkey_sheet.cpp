// HK.1: the window keys (Shift + a letter of the left hand) and the hotkey sheet, through the real shell and key dispatch:
//   each key opens its window and closes it, and the older chord does the same; the menus show the new one;
//   F1 and Help > Hotkeys open the sheet in the main window, again closes it, and where it was left lasts for the session;
//   its table: every action it names is registered and has a key, and no key of the default keymap is missing from it.

#include <doctest/doctest.h>

#include <memory>
#include <set>
#include <string>
#include <string_view>

#include "pq/ui/keymap_file.h"
#include "pq/ui/overlay.h"
#include "pq/ui/test_driver.h"
#include "pq/views/fake_transport.h"
#include "pq/views/mos_wheel/mos_wheel.h"
#include "pq/views/shell/shell.h"
#include "../../src/views/src/shell/hotkey_sheet.h"
#include "../../src/views/src/shell/shell_widgets.h"
#include "views_test_util.h"

using namespace pq;
using namespace pq::ui;
using namespace pq::views;

namespace {

struct Keys {
  FakeTransport port;
  ViewContext ctx{port};
  TestDriver d{1280, 800};
  std::unique_ptr<Shell> shell;

  Keys() {
    REQUIRE(ctx.openProject(views::test::fixtureDir("empty")).ok());
    auto s = Shell::create(d.tree(), ctx);
    REQUIRE_MESSAGE(s.ok(), (s.ok() ? "" : s.error().message));
    shell = std::move(*s);
    d.tree().layoutNow();
  }
  ~Keys() { d.tree().setRoot(std::make_unique<Widget>()); }

  void press(const char* chord) {
    INFO(chord);
    CHECK(d.press(chord) == KeyResult::Action);
    d.step();
    d.tree().layoutNow();
  }
  roll::RollHelpWindow* sheet() { return roll::openRollHelpWindow(shell->overlay(), shell::hotkeySheetDoc()); }
};

// The {action} names of a gesture.
std::set<std::string> actionsIn(std::string_view gesture) {
  std::set<std::string> out;
  for (size_t i = gesture.find('{'); i != std::string_view::npos; i = gesture.find('{', i + 1)) {
    const size_t end = gesture.find('}', i);
    REQUIRE(end != std::string_view::npos);
    out.insert(std::string(gesture.substr(i + 1, end - i - 1)));
  }
  return out;
}

}  // namespace

TEST_CASE("window keys (HK.1, real dispatch): Shift + a letter opens and closes each window, the older chord too") {
  Keys k;
  for (const char* chord : {"Shift+D", "Ctrl+Alt+L"}) {
    const bool was = k.ctx.detailVisible();
    k.press(chord);
    CHECK(k.ctx.detailVisible() != was);
    k.press(chord);
    CHECK(k.ctx.detailVisible() == was);
  }
  const bool tunings = k.ctx.tuningsVisible();
  k.press("Shift+T");
  CHECK(k.ctx.tuningsVisible() != tunings);
  k.press("Shift+T");
  CHECK(k.ctx.tuningsVisible() == tunings);
  const bool browser = k.ctx.browserVisible();
  k.press("Shift+B");
  CHECK(k.ctx.browserVisible() != browser);
  k.press("Shift+B");
  CHECK(k.ctx.browserVisible() == browser);
  const Widget& mixer = k.shell->slot(ShellSlot::Mixer);
  const bool mixing = mixer.visible();
  k.press("Shift+X");
  CHECK(mixer.visible() != mixing);
  k.press("Shift+X");
  CHECK(mixer.visible() == mixing);
  for (const char* chord : {"Shift+W", "Ctrl+Shift+W"}) {
    k.press(chord);
    CHECK(openMosWheelPopover(k.shell->overlay()) != nullptr);
    k.press(chord);  // the wheel has the focus
    CHECK(openMosWheelPopover(k.shell->overlay()) == nullptr);
  }
}

TEST_CASE("hotkey sheet (HK.1, real dispatch): F1 and Help > Hotkeys open and close it; its place lasts; the menus show the new keys") {
  Keys k;
  auto* bar = dynamic_cast<shell::MenuBar*>(k.d.find("main/menu-bar"));
  REQUIRE(bar != nullptr);
  auto shown = [&](int32_t menu, std::string_view action) {
    for (const MenuItem& m : bar->items(menu))
      if (m.action == action) return m.shortcut;
    return std::string("no item");
  };
  CHECK(shown(5, "view.hotkeys") == "F1");
  CHECK(shown(3, "view.toggleVisualizer") == "Shift+V");
  CHECK(shown(3, "view.toggleClipWindow") == "Shift+E");
  CHECK(shown(3, "view.trackCircuit") == "Shift+C");
  CHECK(shown(3, "tuning.openMosWheel") == "Shift+W");

  k.press("F1");
  REQUIRE(k.sheet() != nullptr);
  CHECK(roll::openRollHelpWindow(k.shell->overlay()) == nullptr);  // (not the piano roll's help)
  const IRect all = k.shell->overlay().rect(), r = k.sheet()->rect();
  CHECK(intersect(r, all) == r);
  CHECK(k.sheet()->maxScrollY() > 0);
  FloatingWindow::Geometry g = k.sheet()->geometry();
  g.x += 30.0f, g.w -= 40.0f;
  k.sheet()->setGeometry(g);
  if (k.sheet()->onGeometry) k.sheet()->onGeometry(*k.sheet());
  k.press("F1");
  CHECK(k.sheet() == nullptr);

  bar->open(5);
  k.d.tree().layoutNow();
  views::test::clickMenuItem(k.d, k.shell->overlay(), "Hotkeys");
  k.d.tree().layoutNow();
  REQUIRE(k.sheet() != nullptr);
  CHECK(k.sheet()->geometry().x == doctest::Approx(g.x));
  CHECK(k.sheet()->geometry().w == doctest::Approx(g.w));
}

TEST_CASE("hotkey sheet: every key of the default keymap is on it, and every action it names has a key") {
  Keys k;
  std::set<std::string> named;
  for (const roll::HelpSection& s : shell::hotkeySheetDoc().sections) {
    INFO(std::string(s.title));
    CHECK_FALSE(s.entries.empty());
    for (const roll::HelpEntry& e : s.entries) {
      CHECK_FALSE(e.title.empty());
      for (const std::string& a : actionsIn(e.gesture)) {
        INFO(a);
        CHECK(k.ctx.actions().find(a) != kNoAction);
        CHECK_FALSE(roll::helpActionKeys(a, k.ctx.keymap()).empty());
        named.insert(a);
      }
    }
  }
  auto file = loadKeymapFile(defaultKeymapPath());
  REQUIRE(file.ok());
  for (const KeymapEntry& e : file->entries) {
    // The piano roll's own help lists its keys; macro mode is on its way out (user, 2026-12-24).
    if (e.deferred() || e.scope == "pianoroll" || e.action == "macro.toggle") continue;
    CHECK_MESSAGE(named.count(e.action) == 1, e.action << " (" << e.keys << ") is missing from the hotkey sheet");
  }
}
