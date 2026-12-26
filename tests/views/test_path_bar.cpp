// IS.5: the bar along the top of a circuit that shows the whole song (project_patch/path_bar.h): Zoom out, the path, the menu of
// what is in a step, the layout switch, by pointer and key events. What it is told by the view: test_islands_camera.cpp.

#include <doctest/doctest.h>

#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "../../src/views/src/project_patch/path_bar.h"
#include "pq/ui/controls.h"
#include "pq/ui/overlay.h"
#include "pq/ui/test_driver.h"
#include "pq/views/fake_transport.h"
#include "pq/views/view_context.h"
#include "views_test_util.h"

using namespace pq;
using namespace pq::ui;
using pq::views::project_patch::PathBar;

namespace {

constexpr Rgba kRed = rgba(200, 60, 60), kBlue = rgba(60, 90, 200);

struct Bar {
  views::FakeTransport port;
  views::ViewContext ctx{port};
  TestDriver d;
  PathBar* bar = nullptr;
  OverlayLayer* overlay = nullptr;
  Button* other = nullptr;  // something that has the keys
  int outs = 0, shuffles = 0;
  std::vector<size_t> went;
  std::vector<std::string> picked;

  explicit Bar(uint32_t w = 900, float scale = 1.0f) : d(w, 400, scale) {
    ctx.setShelved(views::kNothingShelved);  // OPT K: the bar with its switch, which only the Classic layout needs
    Widget& root = d.setRoot<Widget>("root");
    root.setLayout(LayoutKind::Stack);
    Widget& column = root.add<Widget>("column");
    column.setLayout(LayoutKind::Column);
    bar = &column.add<PathBar>(ctx);
    bar->setSize(Length::flex(), Length::fixed(PathBar::kHeight));
    bar->showSwitch(true);
    other = &column.add<Button>("other", "Other");
    other->setSize(Length::fixed(80), Length::fixed(24));
    overlay = &root.add<OverlayLayer>("overlay");
    bar->onZoomOut = [this] { ++outs; };
    bar->onShuffle = [this] { ++shuffles; };
    bar->onGo = [this](size_t i) { went.push_back(i); };
    bar->inside = [this](size_t i) {
      std::vector<MenuItem> items;
      for (const char* name : {"Keys", "Pads"}) items.push_back(MenuItem::item(name, [this, i, name] { picked.push_back(std::to_string(i) + name); }));
      return items;
    };
    d.tree().layoutNow();
  }
  ~Bar() { d.tree().setRoot(std::make_unique<Widget>()); }
  static PathBar::State keys() {
    PathBar::State s;
    s.path = {{"Master", "The whole song", 0, true}, {"Synths", "Group track", kRed, true}, {"Keys", "MIDI track", kBlue, false}};
    s.canZoomOut = true;
    return s;
  }
  void set(PathBar::State s) {
    bar->set(std::move(s));
    d.tree().layoutNow();
  }
  Widget& part(const std::string& name) {
    Widget* w = bar->find(name);
    REQUIRE_MESSAGE(w != nullptr, name);
    return *w;
  }
  bool seen(const std::string& name) { return part(name).visible() && !part(name).rect().empty(); }
  void click(const std::string& name) {
    const IRect r = part(name).rect();
    REQUIRE(!r.empty());
    d.click({static_cast<float>(r.x) + 0.5f * static_cast<float>(r.w), static_cast<float>(r.y) + 0.5f * static_cast<float>(r.h)});
    d.step();
  }
  bool lit(const std::string& id) { return dynamic_cast<Toggle&>(part("layout-switch/" + id)).on(); }
};

}  // namespace

TEST_CASE("path bar (IS.5): Zoom out and the steps, as presses") {
  Bar b;
  CHECK(!b.part("zoom-out").enabled());  // nothing to go out of yet
  b.set(Bar::keys());
  CHECK(b.bar->hidden() == 0);
  CHECK(!b.seen("more"));
  b.click("zoom-out");
  CHECK(b.outs == 1);
  b.click("step1");
  b.click("step0");
  b.click("step2");  // where the view is: all of it again
  CHECK(b.went == std::vector<size_t>{1, 0, 2});

  PathBar::State top;
  top.path = {{"Master", "The whole song", 0, true}};
  b.set(top);
  const IRect r = b.part("zoom-out").rect();
  b.d.click({static_cast<float>(r.x + 5), static_cast<float>(r.y + 5)});
  CHECK(b.outs == 1);
  CHECK(!b.seen("step1"));
}

TEST_CASE("path bar (IS.5): the arrow behind a step lists what is in it; a step with nothing in it has none") {
  Bar b;
  b.set(Bar::keys());
  CHECK(b.seen("inside0"));
  CHECK(b.seen("inside1"));
  CHECK(!b.seen("inside2"));
  b.click("inside1");
  views::test::clickMenuItem(b.d, *b.overlay, "Pads");
  CHECK(b.picked == std::vector<std::string>{"1Pads"});
  CHECK(b.went.empty());
  PathBar::State s = Bar::keys();
  s.path.back().holds = true;  // (a group in the track was opened)
  b.set(s);
  CHECK(b.seen("inside2"));
  CHECK(b.part("inside2").rect().x == b.part("step2").rect().right());
}

TEST_CASE("path bar (IS.5): a press may change the path it is made on") {
  Bar b;
  b.bar->onGo = [&](size_t i) {
    PathBar::State s = b.bar->state();
    s.path.resize(i + 1);
    s.canZoomOut = i > 0;
    b.bar->set(std::move(s));
  };
  b.set(Bar::keys());
  b.click("step0");
  b.d.tree().layoutNow();
  CHECK(b.bar->state().path.size() == 1);
  CHECK(!b.seen("step1"));
  CHECK(!b.seen("step2"));
  b.set(Bar::keys());
  CHECK(b.seen("step2"));
}

TEST_CASE("path bar (IS.5): too long, the first steps go behind a menu and the last name is cut; the texts have it all") {
  Bar b(560);
  PathBar::State s;
  s.canZoomOut = true;
  s.path = {{"Master", "The whole song", 0, true}, {"Everything Melodic", "Group track", kRed, true}, {"Synths and Pads", "Group track", kBlue, true}, {"Keys", "MIDI track", kRed, true},
            {"Basic Synth", "Instrument", 0, false}};
  b.set(s);
  REQUIRE(b.bar->hidden() > 0);
  REQUIRE(b.bar->hidden() < s.path.size());
  CHECK(b.seen("more"));
  for (size_t i = 0; i < s.path.size(); ++i) CHECK(b.seen("step" + std::to_string(i)) == (i >= b.bar->hidden()));
  // In order, none over another or over the switch.
  int32_t x = b.part("more").rect().right();
  for (size_t i = b.bar->hidden(); i < s.path.size(); ++i) {
    const IRect r = b.part("step" + std::to_string(i)).rect();
    CHECK(r.x >= x);
    x = r.right();
  }
  CHECK(x <= b.part("layout-switch").rect().x);
  const InfoText t = b.part("step4").info();
  CHECK(t.title == "Basic Synth \xC2\xB7 Instrument");
  CHECK(t.body.starts_with("Master \xE2\x80\xBA Everything Melodic \xE2\x80\xBA Synths and Pads \xE2\x80\xBA Keys \xE2\x80\xBA Basic Synth"));

  b.click("more");
  views::test::clickMenuItem(b.d, *b.overlay, "Everything Melodic");
  CHECK(b.went == std::vector<size_t>{1});

  s.path.back().name = std::string(200, 'x');
  b.set(s);
  CHECK(b.part("step4").rect().right() <= b.part("layout-switch").rect().x);
  CHECK(b.seen("step4"));

  b.d.resize(1600, 400);  // room again
  s.path.back().name = "Basic Synth";
  b.set(s);
  CHECK(b.bar->hidden() == 0);
  CHECK(!b.seen("more"));
}

TEST_CASE("path bar (IS.5): the layout switch sets the setting and shows it, whoever changes it") {
  Bar b;
  b.set(Bar::keys());
  CHECK(b.lit("classic"));  // as before, unless one asks
  CHECK(!b.lit("islands"));
  b.click("layout-switch/classic");  // the lit one does not go out
  CHECK(b.lit("classic"));
  CHECK(!b.ctx.viewPrefs().circuitLayout.has_value());
  b.click("layout-switch/islands");
  CHECK(b.ctx.viewPrefs().circuitLayout == doc::CircuitLayout::Islands);
  CHECK(b.lit("islands"));
  CHECK(!b.lit("classic"));
  views::ViewPrefs p = b.ctx.viewPrefs();
  p.circuitLayout.reset();
  b.ctx.setViewPrefs(p);
  CHECK(b.lit("classic"));
  CHECK(!b.lit("islands"));
  b.bar->showSwitch(false);  // (the window has it in its title bar)
  b.d.tree().layoutNow();
  CHECK(!b.part("layout-switch").visible());
}

TEST_CASE("OPT K path bar: no layout switch while Classic is shelved, whoever asks for it") {
  Bar b;
  b.bar->showSwitch(false);
  b.ctx.setShelved({});
  b.bar->showSwitch(true);
  b.d.tree().layoutNow();
  CHECK_FALSE(b.part("layout-switch").visible());
}

TEST_CASE("path bar (IS.16): Order says in which order the tracks lie and sets it, whoever changes it; Shuffle asks for another arrangement") {
  Bar b;
  b.set(Bar::keys());
  const auto text = [&] { return dynamic_cast<Button&>(b.part("order")).text(); };
  CHECK(text() == "Order");
  b.click("order");
  auto* m = dynamic_cast<Menu*>(b.overlay->top());
  REQUIRE(m != nullptr);
  REQUIRE(m->items().size() >= views::kIslandOrders.size());
  for (size_t i = 0; i < views::kIslandOrders.size(); ++i) {
    CHECK(m->items()[i].label == views::kIslandOrders[i].name);
    CHECK(m->items()[i].checked == (i == 0));
    CHECK_FALSE(m->items()[i].info.empty());
  }
  views::test::clickMenuItem(b.d, *b.overlay, "Date Added");
  CHECK(b.ctx.viewPrefs().islandOrder == views::IslandOrder::Added);
  CHECK(text() == "Order: Date Added");
  CHECK(b.part("order").info().title == "Order: Date Added");
  b.d.tree().layoutNow();
  CHECK(b.part("order").rect().right() < b.part("shuffle").rect().x);
  CHECK(b.part("shuffle").rect().right() < b.part("layout-switch").rect().x);
  views::ViewPrefs p = b.ctx.viewPrefs();
  p.islandOrder = views::IslandOrder::Track;
  b.ctx.setViewPrefs(p);
  CHECK(text() == "Order");
  b.d.tree().layoutNow();
  b.click("shuffle");
  CHECK(b.shuffles == 1);
}

TEST_CASE("path bar (IS.16): in a bar with no room for them Order and Shuffle go before the path does") {
  Bar b(340);
  b.set(Bar::keys());
  CHECK_FALSE(b.seen("order"));
  CHECK_FALSE(b.seen("shuffle"));
  CHECK(b.seen("step2"));
  b.d.resize(1000, 400);
  b.d.tree().layoutNow();
  CHECK(b.seen("order"));
  CHECK(b.seen("shuffle"));
  CHECK(b.bar->hidden() == 0);
}

TEST_CASE("path bar (IS.5): the keys stay where they are") {
  Bar b;
  b.set(Bar::keys());
  b.d.tree().setFocus(b.other);
  for (const char* name : {"zoom-out", "step1", "shuffle", "layout-switch/islands"}) {
    b.click(name);
    CHECK(b.d.tree().focus() == b.other);
  }
  b.d.press("Tab");
  Widget* f = b.d.tree().focus();
  CHECK((f == nullptr || !b.bar->isAncestorOf(*f)));
}

TEST_CASE("path bar (IS.5): the same state again draws nothing, and nothing runs") {
  Bar b;
  b.set(Bar::keys());
  b.d.advance(0.5);
  const uint64_t frames = b.d.framesDrawn();
  b.bar->set(Bar::keys());
  b.d.advance(1.0);
  CHECK(b.d.framesDrawn() == frames);
  CHECK(b.d.runLoop(1.0).frames == 0);
}

TEST_CASE("path bar (IS.5): every part has an info text and stands on whole pixels inside the bar at any scale") {
  for (const float scale : {1.0f, 1.25f, 1.5f, 2.0f}) {
    Bar b(static_cast<uint32_t>(900.0f * scale), scale);
    b.set(Bar::keys());
    INFO(scale);
    const IRect bar = b.bar->rect();
    for (const char* name : {"zoom-out", "step0", "inside0", "step1", "inside1", "step2", "order", "shuffle", "layout-switch/classic", "layout-switch/islands"}) {
      INFO(name);
      const IRect r = b.part(name).rect();
      CHECK(!r.empty());
      CHECK(r.y >= bar.y);
      CHECK(r.bottom() <= bar.bottom());
      CHECK(r.right() <= bar.right());
      CHECK(!b.part(name).info().title.empty());
      CHECK(!b.part(name).info().body.empty());
    }
    CHECK(b.part("layout-switch/islands").rect().x == b.part("layout-switch/classic").rect().right());  // one frame
  }
}
