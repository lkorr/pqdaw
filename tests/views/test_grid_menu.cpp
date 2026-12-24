// GZ.1: the grid menu outside the arrangement (there: test_arrangement_editing.cpp), through the real pointer and key
// dispatch: the piano roll's right-click menu and the control bar's readout, which names an adaptive grid's density and
// follows the zoom.

#include <string>
#include <string_view>

#include "piano_roll_fix.h"

using namespace roll_fix;

namespace {

constexpr const char* kReadout = "main/control-bar/grid";

struct GridRoll : Roll {
  std::string readout() {
    auto* l = dynamic_cast<Label*>(d.find(kReadout));
    REQUIRE(l != nullptr);
    return l->text();
  }
  // The open menu's submenu `label` (nullptr `from`: the top one).
  Menu* open(Menu* from, std::string_view label) {
    REQUIRE(from != nullptr);
    from->setHighlighted(index(*from, label));
    Menu* s = from->openSubmenu();
    REQUIRE(s != nullptr);
    return s;
  }
  void choose(Menu* m, std::string_view label) {
    m->choose(index(*m, label));
    d.step();
    d.tree().layoutNow();
    CHECK(shell->overlay().openCount() == 0);
  }
  Menu* press(Vec2 p, PointerButton b) {
    d.click(p, mod::kNone, b);
    d.step();
    return dynamic_cast<Menu*>(shell->overlay().top());
  }
  static int32_t index(const Menu& m, std::string_view label) {
    for (size_t i = 0; i < m.items().size(); ++i)
      if (m.items()[i].label == label) return static_cast<int32_t>(i);
    FAIL("no menu item " << label);
    return -1;
  }
};

}  // namespace

TEST_CASE("GZ.1: the piano roll's Grid menu makes the grid adaptive: its step follows the zoom, the control bar says so") {
  GridRoll r;  // a fixed grid of 1/4, 60 px a beat
  const size_t h0 = r.history();
  r.d.click(r.at(0.5 * static_cast<double>(kQ), 6));  // the focus: the note area
  r.d.step();
  CHECK(r.readout() == "1/4");
  r.view->setZoom(4.0 * static_cast<double>(kBeat) / static_cast<double>(kQ), 0.0);
  r.d.tree().layoutNow();
  CHECK(r.readout() == "1/4");  // fixed: the same at every zoom
  CHECK(r.view->grid().lineAfter(0) == kQ);

  Menu* m = r.press(r.at(0.25 * static_cast<double>(kQ), 6), PointerButton::Right);
  r.choose(r.open(r.open(m, "Grid"), "Adaptive Grid"), "Narrow");
  CHECK(r.ctx.grid().mode == GridMode::Adaptive);
  CHECK(r.ctx.grid().level == -1);
  // Narrow: the finest step of 12 px or more. 240 px a beat: 1/64 is 15 px.
  CHECK(r.view->grid().lineAfter(0) == kQ / 16);
  CHECK(r.readout() == "1/64 Narrow");
  // 60 px a beat: 1/16 is 15 px.
  r.view->setZoom(static_cast<double>(kBeat) / static_cast<double>(kQ), 0.0);
  r.d.tree().layoutNow();
  CHECK(r.view->grid().lineAfter(0) == kQ / 4);
  CHECK(r.readout() == "1/16 Narrow");
  CHECK(r.history() == h0);  // view state
}

TEST_CASE("GZ.1: a press on the control bar's grid opens the grid menu, the editor keeps the focus") {
  GridRoll r;
  r.d.click(r.at(0.5 * static_cast<double>(kQ), 6));
  r.d.step();
  Widget* focus = r.d.tree().focus();
  REQUIRE(focus != nullptr);
  for (const PointerButton b : {PointerButton::Left, PointerButton::Right}) {
    Menu* m = r.press(r.d.center(kReadout), b);
    REQUIRE(m != nullptr);
    const bool adaptive = r.ctx.grid().mode == GridMode::Adaptive;
    CHECK(m->items()[static_cast<size_t>(r.index(*m, "Adaptive Grid"))].checked == adaptive);
    CHECK(m->items()[static_cast<size_t>(r.index(*m, "Fixed Grid"))].checked == !adaptive);
    r.choose(r.open(m, "Adaptive Grid"), b == PointerButton::Left ? "Wide" : "Medium");
    CHECK(r.d.tree().focus() == focus);
  }
  CHECK(r.readout() == "1/8 Medium");  // 24 px or more at 60 px a beat: 1/8 is 30 px
  REQUIRE(r.d.press("Ctrl+1") == KeyResult::Action);
  CHECK(r.readout() == "1/16 Narrow");
  REQUIRE(r.d.press("Ctrl+5") == KeyResult::Action);
  CHECK(r.readout() == "1/4");  // the fixed value it had
}

TEST_CASE("GZ.1: Ctrl+1 and the menu change the readout at once in the arrangement too, without a zoom") {
  GridRoll r;
  Widget* arr = r.d.find("main/body/top/track-area/arrangement");
  REQUIRE(arr != nullptr);
  r.d.tree().setFocus(arr);
  r.d.step();
  CHECK(r.readout() == "1/4");
  REQUIRE(r.d.press("Ctrl+5") == KeyResult::Action);
  const std::string medium = r.readout();
  REQUIRE(medium.ends_with(" Medium"));
  REQUIRE(r.d.press("Ctrl+1") == KeyResult::Action);
  const std::string narrow = r.readout();
  REQUIRE(narrow.ends_with(" Narrow"));
  CHECK(narrow.substr(0, narrow.rfind(' ')) != medium.substr(0, medium.rfind(' ')));  // half the step
  r.choose(r.open(r.press(r.d.center(kReadout), PointerButton::Left), "Fixed Grid"), "1/32");
  CHECK(r.readout() == "1/32");
  CHECK(r.d.tree().focus() == arr);
}
