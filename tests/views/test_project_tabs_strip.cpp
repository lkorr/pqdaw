// TB.6: the project tabs in the menu bar's row (src/shell/tab_strip.h), through real pointer events, with a list of tabs
// standing in for the app's (tests/app/test_project_tabs.cpp has the app's own).

#include <doctest/doctest.h>

#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <vector>

#include "pq/ui/gpu.h"
#include "pq/ui/image.h"
#include "pq/ui/overlay.h"
#include "pq/ui/test_driver.h"
#include "pq/views/fake_transport.h"
#include "pq/views/project_tabs.h"
#include "pq/views/shell/shell.h"
#include "pq/views/view_context.h"
#include "pq/views/view_scenes.h"
#include "../../src/views/src/shell/shell_widgets.h"
#include "../../src/views/src/shell/tab_strip.h"
#include "../ui/golden_check.h"
#include "views_test_util.h"

using namespace pq;
using namespace pq::ui;
using namespace pq::views;
namespace fs = std::filesystem;

namespace {

struct Tabs final : ProjectTabs {
  std::vector<Tab> list;
  std::vector<std::string> asked;
  explicit Tabs(size_t n) {
    for (size_t i = 0; i < n; ++i) list.push_back({static_cast<uint32_t>(i + 1), "Song " + std::to_string(i + 1), "C:/songs/" + std::to_string(i + 1), false, i == 0});
  }
  std::vector<Tab> tabs() const override { return list; }
  size_t tabCount() const override { return list.size(); }
  void showTab(uint32_t id) override {
    asked.push_back("show " + std::to_string(id));
    for (Tab& t : list) t.shown = t.id == id;
    notifyTabs();
  }
  void stepTab(int) override {}
  void closeTab(uint32_t id) override { asked.push_back("close " + std::to_string(id)); }
  void newTab() override { asked.push_back("new"); }
  void openTab(std::string dir) override { asked.push_back("open " + fs::path(dir).filename().string()); }
  void importTab(std::string als) override { asked.push_back("import " + fs::path(als).filename().string()); }
  void recoverTabs(Sessions, Sessions) override {}
  std::string projectOpenIn(std::string_view, const ViewContext&) const override { return {}; }
  void changed() { notifyTabs(); }
  std::vector<std::string> take() { return std::exchange(asked, {}); }
};

using Asked = std::vector<std::string>;

struct Fixture {
  Tabs port;
  FakeTransport transport;
  ViewContext ctx{transport};
  TestDriver d{1280, 800};
  std::unique_ptr<Shell> shell;
  shell::TabStrip* strip = nullptr;
  explicit Fixture(size_t n) : port(n) {
    ctx.setProjectTabs(&port);
    auto s = Shell::create(d.tree(), ctx);
    REQUIRE(s.ok());
    shell = std::move(*s);
    d.tree().layoutNow();
    strip = dynamic_cast<shell::TabStrip*>(d.find("main/menu-bar/project-tabs"));
    REQUIRE(strip != nullptr);
  }
  static Vec2 mid(const IRect& r) { return {static_cast<float>(r.x) + 0.5f * static_cast<float>(r.w), static_cast<float>(r.y) + 0.5f * static_cast<float>(r.h)}; }
  Vec2 name(size_t i) const { return {static_cast<float>(strip->tabRect(i).x) + 12.0f, mid(strip->tabRect(i)).y}; }
};

}  // namespace

TEST_CASE("TB.6 tab strip: a click shows, the cross and a middle click close, + makes a new one; hover, tooltip, Help stays a menu") {
  Fixture f(3);
  auto* bar = dynamic_cast<shell::MenuBar*>(f.d.find("main/menu-bar"));
  REQUIRE(bar != nullptr);
  CHECK(f.strip->tabRect(0).x >= bar->titleRect(shell::MenuBar::kMenus - 1).right());
  CHECK(f.strip->tabRect(1).x == f.strip->tabRect(0).right());
  CHECK(f.strip->moreRect().empty());
  f.d.click(f.name(1));
  CHECK(f.port.take() == Asked{"show 2"});
  f.d.click(Fixture::mid(f.strip->closeRect(2)));
  CHECK(f.port.take() == Asked{"close 3"});  // (not shown first)
  f.d.click(f.name(0), mod::kNone, PointerButton::Middle);
  CHECK(f.port.take() == Asked{"close 1"});
  f.d.click(Fixture::mid(f.strip->plusRect()));
  CHECK(f.port.take() == Asked{"new"});
  // Let go beside the cross: nothing.
  f.d.down(Fixture::mid(f.strip->closeRect(1)));
  f.d.move(f.name(0));
  f.d.up(f.name(0));
  CHECK(f.port.take().empty());
  f.d.move(f.name(2));
  CHECK(f.strip->tooltip() == "C:/songs/3");
  CHECK(f.strip->cursorAt(f.name(2)) == Cursor::Pointer);
  f.port.list[2].dir.clear();
  f.port.changed();
  f.d.move(f.name(1));
  f.d.move(f.name(2));
  CHECK(f.strip->tooltip() == "Song 3, not saved yet");
  // The titles beside it work as before.
  f.d.click(Fixture::mid(bar->titleRect(5)));
  CHECK(bar->openIndex() == 5);
  bar->close();
}

TEST_CASE("TB.6 tab strip: many projects shrink, then the shown one stays in view, the wheel moves the rest, the arrow lists all") {
  Fixture f(9);
  const int32_t wide = f.strip->tabRect(0).w;
  for (size_t i = 9; i < 13; ++i) f.port.list.push_back({static_cast<uint32_t>(i + 1), "A project with a long name " + std::to_string(i), "", true, false});
  f.port.changed();
  CHECK(f.strip->moreRect().empty());
  int32_t end = f.strip->rect().x;
  for (size_t i = 0; i < 13; ++i) {
    CHECK(f.strip->tabRect(i).x == end);
    CHECK(f.strip->tabRect(i).w <= std::max(wide, 100));
    end = f.strip->tabRect(i).right();
  }
  CHECK(f.strip->plusRect().right() <= f.strip->rect().right());
  for (size_t i = 13; i < 30; ++i) f.port.list.push_back({static_cast<uint32_t>(i + 1), "Song " + std::to_string(i + 1), "", false, false});
  f.port.changed();
  REQUIRE_FALSE(f.strip->moreRect().empty());
  CHECK(f.strip->plusRect().right() <= f.strip->rect().right());
  CHECK_FALSE(f.strip->tabRect(0).empty());
  CHECK(f.strip->tabRect(29).empty());
  f.port.showTab(30);
  CHECK_FALSE(f.strip->tabRect(29).empty());
  CHECK(f.strip->tabRect(0).empty());
  for (int i = 0; i < 40; ++i) f.d.wheel(Fixture::mid(f.strip->moreRect()), 1.0f);
  CHECK_FALSE(f.strip->tabRect(0).empty());  // the wheel may leave the shown one
  CHECK(f.strip->tabRect(29).empty());
  f.port.take();
  f.d.click(Fixture::mid(f.strip->moreRect()));
  f.d.step();
  auto* layer = OverlayLayer::of(*f.strip);
  REQUIRE(layer != nullptr);
  auto* menu = dynamic_cast<Menu*>(layer->find("project-tabs-menu"));
  REQUIRE(menu != nullptr);
  REQUIRE(menu->items().size() == 30);
  CHECK(menu->items()[29].checked);
  CHECK(menu->items()[10].label.back() == '*');
  f.d.click(Fixture::mid(menu->itemRect(4)));
  CHECK(f.port.take() == Asked{"show 5"});
  CHECK_FALSE(f.strip->tabRect(4).empty());
}

TEST_CASE("TB.6 tab strip: a project or an Ableton set dropped on it opens; other files don't; without tabs there is no strip") {
  Fixture f(2);
  const fs::path home = fs::temp_directory_path() / "pq_test_tab_drop";
  fs::remove_all(home);
  for (const char* n : {"One", "Two", "Else"}) fs::create_directories(home / n);
  for (const char* n : {"One", "Two"}) std::ofstream(home / n / "project.pqd") << "{}";
  std::ofstream(home / "Set.als") << "x";
  const std::string one = (home / "One").string(), two = (home / "Two" / "project.pqd").string(), other = (home / "Else").string();
  CHECK(droppedProjects({one, two}).size() == 2);
  CHECK(droppedProjects({one, other}).empty());
  CHECK(droppedProjects({(home / "Set.als").string()}).empty());
  auto drop = [&](std::vector<std::string> paths) {
    DragPayload p;
    p.kind = DragKind::Files;
    p.paths = std::move(paths);
    const Vec2 at = Fixture::mid(f.strip->tabRect(0));
    f.d.tree().dragEnter(std::move(p), at, mod::kNone);
    return f.d.tree().dragDrop(at, mod::kNone);
  };
  CHECK(drop({one, two}) == DropEffect::Copy);
  CHECK(f.port.take() == Asked{"open One", "open Two"});
  CHECK(drop({(home / "Set.als").string()}) == DropEffect::Copy);
  CHECK(f.port.take() == Asked{"import Set.als"});
  CHECK(drop({other}) == DropEffect::None);
  CHECK(f.port.take().empty());
  std::error_code ec;
  fs::remove_all(home, ec);

  FakeTransport t;
  ViewContext ctx{t};
  TestDriver d(1280, 800);
  auto s = Shell::create(d.tree(), ctx);
  REQUIRE(s.ok());
  CHECK(d.find("main/menu-bar/project-tabs") == nullptr);
}

TEST_CASE("render: project-tabs (four open projects, one unsaved) matches the golden image") {
  const char* scene = "project-tabs";
  uint32_t w = 0, h = 0;
  viewSceneDefaultSize(scene, w, h);
  GpuOptions o;
  o.validation = true;
  auto img = renderViewScene(scene, views::test::fixtureDir("empty"), w, h, {}, o);
  REQUIRE_MESSAGE(img.ok(), (img.ok() ? "" : img.error().message));
  auto ref = readPng(std::string(PQ_TEST_DATA_DIR) + "/views/golden/project-tabs.png");
  if (!ref) (void)writePng("project-tabs.actual.png", *img);
  REQUIRE_MESSAGE(ref.ok(), (ref.ok() ? "" : ref.error().message));
  ImageDiff diff;
  CHECK(pq::ui::test::matchesGolden(scene, *img, *ref, true, &diff));
}
