// NV.1, NV.2: going about by clicks in the islands (project_patch/step_in.cpp): a click on an island goes one layer in, a double click
// all the way, Q one layer out; and a floating window as large as the app (Shift+F, a double click on its title). Real dispatch.

#include "islands_ui.h"

using namespace islands_ui;

namespace {

struct Steps : Ui {
  explicit Steps(bool islands = true) : Ui(islands) {
    open();
    whole();
  }
  void whole() {
    d.move(water());
    REQUIRE(d.press("F") != KeyResult::Unhandled);
    rest();
    REQUIRE(where() == "Master");
  }
  void clickAt(Vec2 p, Mods m = mod::kNone) {
    d.click(p, m);
    d.step();
    rest();
  }
  void look(doc::DeviceId id, double zoom) {  // that block in the middle
    const Node& n = node(id);
    const IRect cv = canvas().rect();
    const double k = canvas().view().zoom / (zoom * canvas().deviceScale());
    canvas().setView({n.x + 0.5 * n.w - 0.5 * cv.w * k, n.y + 0.5 * n.h - 0.5 * cv.h * k, zoom});
    d.step();
  }
  Vec2 name(doc::TrackId t) const {
    const Island& is = pp().islands[pp().bandOf(t)];
    return dev({is.nameX + 0.8f * is.nameSize, is.nameY});
  }
};

}  // namespace

TEST_CASE("islands (NV.1): a click on an island goes one layer in, Q one layer out, nothing is edited") {
  Steps u;
  const size_t h = u.history();
  u.clickAt(u.ground(u.keys));
  CHECK(u.where() == "Master > Synths");
  CHECK(u.frames(ProjectPatchView::levelOf(u.synths)));
  CHECK(u.ctx.selectedTrack() == u.synths);
  u.clickAt(u.ground(u.keys));
  CHECK(u.where() == "Master > Synths > Keys");
  CHECK(u.frames(ProjectPatchView::levelOf(u.keys)));
  CHECK(u.ctx.selectedTrack() == u.keys);
  const circuit::CircuitCanvas::View in = u.canvas().view();
  u.clickAt(u.ground(u.keys));  // in it already
  CHECK(u.canvas().view() == in);
  CHECK(u.d.press("Q") != KeyResult::Unhandled);
  u.rest();
  CHECK(u.where() == "Master > Synths");
  CHECK(u.d.press("Q") != KeyResult::Unhandled);
  u.rest();
  CHECK(u.where() == "Master");
  CHECK(u.history() == h);
}

TEST_CASE("islands (NV.1): a double click goes all the way, on a name it names the track") {
  Steps u;
  SUBCASE("on its ground") {
    const Vec2 p = u.ground(u.keys);
    u.d.doubleClick(p);
    u.d.step();
    u.rest();
    CHECK(u.where() == "Master > Synths > Keys");
  }
  SUBCASE("on its name") {
    u.clickAt(u.ground(u.keys));
    const Vec2 q = u.name(u.keys);
    REQUIRE(u.canvas().rect().contains(q));
    u.d.doubleClick(q);
    u.d.step();
    CHECK(u.canvas().renaming());
  }
}

TEST_CASE("islands (NV.1): far out a click on a module goes to its track and touches nothing; close up and in its own track it is the module's") {
  Steps u;
  const size_t h = u.history();
  for (const doc::DeviceId id : {u.synth, u.a, u.b, u.c}) {
    CAPTURE(id.value);
    (void)u.view().goToLevel({}, false);
    u.look(id, 0.3);
    u.clickAt(u.at(id));
    CHECK(u.where().find("Synths") != std::string::npos);
    CHECK(u.view().selectedDevices().empty());
    CHECK(u.history() == h);
  }
  (void)u.view().goToLevel(ProjectPatchView::levelOf(u.keys), false);
  u.d.step();
  const auto v = u.canvas().view();
  u.clickAt(u.at(u.b, 0.5f, 0.06f));
  CHECK(u.canvas().view() == v);
  CHECK(u.view().selectedDevices() == std::vector<doc::DeviceId>{u.b});
  CHECK(u.d.press("Q") != KeyResult::Unhandled);  // whatever is selected
  u.rest();
  CHECK(u.where() == "Master > Synths");
}

TEST_CASE("islands (NV.1): a press that moves is a drag, one with Shift or Ctrl selects; in Classic a click goes nowhere") {
  Steps u;
  const Vec2 p = u.ground(u.keys);
  const auto v = u.canvas().view();
  for (const Mods m : {mod::kShift, mod::kCtrl}) {
    u.clickAt(p, m);
    CHECK(u.canvas().view() == v);
  }
  u.d.drag(p, {p.x + 12.0f, p.y + 9.0f}, 4);
  u.d.step();
  u.rest();
  CHECK(u.where() == "Master");

  Ui classic(false);
  classic.header(classic.keys);
  classic.open();
  const auto w = classic.canvas().view();
  classic.d.click(classic.at(classic.b, 0.5f, 0.06f));
  classic.d.step();
  classic.rest();
  CHECK(classic.canvas().view() == w);
}

TEST_CASE("floating windows (NV.2): Shift+F makes the one used last as large as the app and puts it back; so does a double click on its title") {
  Steps u;
  const IRect was = u.window().rect(), all = u.shell->overlay().rect();
  REQUIRE(was != all);
  const auto geometry = u.window().geometry();
  u.d.tree().setFocus(nullptr);  // (just opened: nothing in it clicked yet)
  CHECK(u.d.press("Shift+F") == KeyResult::Action);
  u.d.step();
  u.rest();
  CHECK(u.window().rect() == all);
  CHECK(u.frames({}));  // the song is framed anew in the larger window
  CHECK(u.window().geometry() == geometry);
  CHECK(u.d.press("Shift+F") == KeyResult::Action);
  u.d.step();
  u.rest();
  CHECK(u.window().rect() == was);
  CHECK(u.frames({}));
  const Vec2 title{static_cast<float>(was.x) + 60.0f, static_cast<float>(was.y) + 10.0f};
  u.d.doubleClick(title);
  u.d.step();
  CHECK(u.window().rect() == all);
  // It does not move then, and the corner is the content's.
  u.d.drag({200.0f, 10.0f}, {260.0f, 60.0f}, 4);
  u.d.step();
  CHECK(u.window().rect() == all);
  CHECK(u.d.press("Shift+F") == KeyResult::Action);
  u.d.step();
  CHECK(u.window().rect() == was);
}
