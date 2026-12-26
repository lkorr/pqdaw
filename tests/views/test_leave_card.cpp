// SS.4: the card that asks what is to become of a song with changes (pq/views/leave_card.h): every answer by key and by click, and that nothing else in
// the window can be done meanwhile. When it comes and what follows: test_song_space.cpp "SS.4", tests/app/test_song_flight.cpp.

#include "islands_ui.h"

#include <optional>

#include "pq/views/leave_card.h"

using namespace islands_ui;

namespace {

struct Card : Ui {
  std::vector<LeaveChoice> said;
  LeaveQuestion q{"Night drive", "Glass harbour", 0};
  Card() { open(); }
  LeaveCard& ask() {
    d.tree().setFocus(&canvas());
    LeaveCard& card = askLeave(shell->overlay(), canvas(), q, [this](LeaveChoice x) { said.push_back(x); });
    d.tree().layoutNow();
    d.step();
    return card;
  }
  bool isOpen() const { return dynamic_cast<LeaveCard*>(shell->overlay().top()) != nullptr; }
  std::string text(const char* label) {
    auto* l = dynamic_cast<Label*>(d.find(std::string("overlay/leave-card/") + label));
    REQUIRE(l != nullptr);
    return l->text();
  }
  Vec2 button(const char* name) { return d.center(std::string("overlay/leave-card/buttons/") + name); }
};

}  // namespace

TEST_CASE("leave card (SS.4): it names both songs, and lies in the middle of the circuit") {
  Card u;
  u.ask();
  CHECK(u.text("title") == "Night drive is not saved");
  CHECK(u.text("to") == "You are going to Glass harbour.");
  CHECK(u.text("foot") == "Enter saves.  Esc stays here.");
  CHECK(u.d.find("overlay/leave-card/takes") == nullptr);
  const IRect c = u.d.find("overlay/leave-card")->rect(), in = u.canvas().rect();
  CHECK(std::abs((2 * c.x + c.w) - (2 * in.x + in.w)) <= 2);
  CHECK(std::abs((2 * c.y + c.h) - (2 * in.y + in.h)) <= 2);
  const IRect foot = u.d.find("overlay/leave-card/foot")->rect();
  CHECK(foot.bottom() == c.bottom() - (foot.x - c.x));  // as much under it as beside it: all of it has room
}

TEST_CASE("leave card (SS.4): an untitled song's recordings: what Don't Save does with them") {
  Card u;
  u.q = {"Untitled", "Moth", 2};
  u.ask();
  CHECK(u.text("takes") + u.text("bin") == untitledTakesText(2));
  CHECK(u.text("bin").starts_with("Don't Save"));
  const IRect c = u.d.find("overlay/leave-card")->rect(), foot = u.d.find("overlay/leave-card/foot")->rect();
  CHECK(foot.bottom() == c.bottom() - (foot.x - c.x));
}

TEST_CASE("leave card (SS.4): each answer by key and by click; once, and the focus is back") {
  Card u;
  std::vector<const char*> keys;
  const char* button = nullptr;
  LeaveChoice want{};
  SUBCASE("Save and Go") { keys = {"Return"}, button = "save", want = LeaveChoice::Save; }
  SUBCASE("Keep It Open") { keys = {"Right", "Return"}, button = "keep", want = LeaveChoice::KeepOpen; }
  SUBCASE("Don't Save") { keys = {"Shift+Tab", "Return"}, button = "discard", want = LeaveChoice::Discard; }
  SUBCASE("stay") { keys = {"Escape"}, want = LeaveChoice::Stay; }
  u.ask();
  for (const char* k : keys) CHECK(u.d.press(k) == KeyResult::Widget);
  CHECK(u.said == std::vector<LeaveChoice>{want});
  CHECK_FALSE(u.isOpen());
  CHECK(u.d.tree().focus() == &u.canvas());
  u.d.step();
  if (button == nullptr) return;
  u.ask();
  u.d.click(u.button(button));
  CHECK(u.said == std::vector<LeaveChoice>{want, want});
  CHECK_FALSE(u.isOpen());
}

TEST_CASE("leave card (SS.4): the light goes from button to button, the foot says what Enter does") {
  Card u;
  LeaveCard& c = u.ask();
  const auto at = [&](const char* key, size_t lit, const char* foot) {
    (void)u.d.press(key);
    CHECK(c.lit() == lit);
    CHECK(u.text("foot").starts_with(foot));
  };
  at("Left", 0, "Enter saves.");
  at("Right", 1, "Enter keeps it open.");
  at("Right", 2, "Enter goes without saving.");
  at("Right", 2, "Enter goes without saving.");
  at("Tab", 0, "Enter saves.");
  at("Shift+Tab", 2, "Enter goes without saving.");
  at("Left", 1, "Enter keeps it open.");
  CHECK(u.said.empty());
}

TEST_CASE("leave card (SS.4): nothing else takes a press or a key meanwhile, but Space") {
  Card u;
  u.d.click(u.at(u.a));  // a block selected
  u.rest();
  const size_t h = u.history();
  const View v = u.canvas().view();
  const auto windows = u.shell->overlay().openCount();
  u.ask();
  for (const char* k : {"Delete", "Ctrl+Z", "Ctrl+D", "Ctrl+W", "Q", "F", "Ctrl+N", "Ctrl+S"}) CHECK(u.d.press(k) == KeyResult::Widget);
  const IRect cv = u.canvas().rect();
  const Vec2 beside{static_cast<float>(cv.x) + 20.0f, static_cast<float>(cv.y) + 20.0f};
  for (const PointerButton b : {PointerButton::Left, PointerButton::Right, PointerButton::Middle}) u.d.click(beside, mod::kNone, b);
  u.d.drag(beside, {beside.x + 100.0f, beside.y + 60.0f}, 4);
  (void)u.d.wheel(beside, 2.0f, 0.0f, mod::kCtrl);
  u.d.click({300.0f, 8.0f});  // the menu bar
  const Vec2 save = u.button("save");
  u.d.down(save, PointerButton::Left, mod::kNone, 2);  // the second press of the double click that brought it
  u.d.up(save, PointerButton::Left, mod::kNone, 2);
  u.d.click(u.d.center("overlay/leave-card/title"));
  u.d.step();
  CHECK(u.isOpen());
  CHECK(u.said.empty());
  CHECK(u.history() == h);
  CHECK(u.canvas().view() == v);
  CHECK(u.shell->overlay().openCount() == windows + 1);
  const bool played = u.port.playhead().playing;
  CHECK(u.d.press("Space") == KeyResult::Action);
  CHECK(u.port.playhead().playing != played);
  CHECK(u.isOpen());
}

TEST_CASE("leave card (SS.4): closed by anything else it says that one stays; gone with the window it says nothing twice") {
  Card u;
  LeaveCard& c = u.ask();
  SUBCASE("closed") { u.shell->overlay().close(c); }
  SUBCASE("all of them") { u.shell->overlay().closeAll(); }
  CHECK(u.said == std::vector<LeaveChoice>{LeaveChoice::Stay});
  u.d.step();
  CHECK(u.said.size() == 1);
}
