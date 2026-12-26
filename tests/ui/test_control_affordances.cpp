// T4.16a: interaction affordances of the base controls — the mouse cursor each part asks for (hovered through the
// TestDriver, resolved by UiTree::cursor), the mouse wheel on value controls (one gesture per run of notches),
// double-click to the default on knobs and faders, and typing a number into a focused drag box.

#include <doctest/doctest.h>

#include <SDL3/SDL.h>

#include <string>
#include <vector>

#include "pq/ui/code_editor.h"
#include "pq/ui/controls.h"
#include "pq/ui/overlay.h"
#include "pq/ui/test_driver.h"
#include "pq/ui/widget.h"
#include "pq/ui/window.h"

using namespace pq::ui;

namespace {

struct Fixture {
  TestDriver d;
  Widget* root = nullptr;
  Widget* content = nullptr;
  explicit Fixture(uint32_t w = 400, uint32_t h = 400) : d(w, h) {
    root = &d.setRoot<Widget>();
    content = &root->add<Widget>("content");
    content->setLayout(LayoutKind::Column).setPadding(Insets::all(10)).setGap(10);
    root->add<OverlayLayer>("overlay");
    d.tree().layoutNow();
  }
  template <class W, class... A>
  W& add(float w, float h, A&&... args) {
    W& x = content->add<W>(std::forward<A>(args)...);
    x.setSize(Length::fixed(w), Length::fixed(h));
    d.tree().layoutNow();
    return x;
  }
  Cursor at(Vec2 p) {
    d.move(p);
    return d.tree().cursor();
  }
};

Vec2 centre(const IRect& r) { return {static_cast<float>(r.x) + 0.5f * static_cast<float>(r.w), static_cast<float>(r.y) + 0.5f * static_cast<float>(r.h)}; }

struct GestureLog {
  int begins = 0, ends = 0, cancels = 0, changes = 0;
  void attach(ValueControl& c) {
    c.onGestureBegin = [this] { ++begins; };
    c.onGestureEnd = [this] { ++ends; };
    c.onGestureCancel = [this] { ++cancels; };
    c.onChange = [this](double) { ++changes; };
  }
};

ValueSpec spec0to100(double def = 50) {
  ValueSpec s;
  s.min = 0;
  s.max = 100;
  s.def = def;
  s.keyStep = 1;
  s.fineFactor = 0.1;
  s.decimals = 1;
  return s;
}

class Tall : public Widget {
public:
  Tall() : Widget("content") { setSize(Length::fixed(50), Length::fixed(400)); }
};

}  // namespace

TEST_CASE("affordances: each control shows the cursor for what a press does") {
  Fixture f(400, 520);
  auto& button = f.add<Button>(80, 20, "button", "OK");
  auto& toggle = f.add<Toggle>(20, 20, "toggle", "S", ToggleStyle::Solo);
  auto& dropdown = f.add<Dropdown>(100, 18, "dropdown", std::vector<std::string>{"A", "B"}, 0);
  auto& box = f.add<DragBox>(60, 18, "box", spec0to100());
  auto& knob = f.add<Knob>(40, 40, "knob", spec0to100());
  auto& vfader = f.add<Fader>(20, 60, "vfader", spec0to100(), Fader::Orientation::Vertical);
  auto& hfader = f.add<Fader>(100, 14, "hfader", spec0to100(), Fader::Orientation::Horizontal);
  auto& text = f.add<TextEdit>(100, 18, "text", "name");
  auto& label = f.add<Label>(100, 16, "label", "plain");
  auto& meter = f.add<Meter>(10, 60, "meter");

  CHECK(f.at(centre(button.rect())) == Cursor::Pointer);
  CHECK(f.at(centre(toggle.rect())) == Cursor::Pointer);
  CHECK(f.at(centre(dropdown.rect())) == Cursor::Pointer);
  CHECK(f.at(centre(box.rect())) == Cursor::ResizeNS);  // a vertical value drag
  CHECK(f.at(centre(knob.rect())) == Cursor::ResizeNS);
  CHECK(f.at(centre(vfader.rect())) == Cursor::ResizeNS);
  CHECK(f.at(centre(hfader.rect())) == Cursor::ResizeEW);
  CHECK(f.at(centre(text.rect())) == Cursor::Text);
  CHECK(f.at(centre(label.rect())) == Cursor::Arrow);  // not interactive
  // A meter's clip lamps are clickable only when something resets them.
  const Vec2 lamp{centre(meter.rect()).x, static_cast<float>(meter.rect().y + 1)};
  CHECK(f.at(lamp) == Cursor::Arrow);
  meter.onResetClip = [] {};
  CHECK(f.at(lamp) == Cursor::Pointer);
  CHECK(f.at(centre(meter.rect())) == Cursor::Arrow);
  // Disabled: no affordance (the parent's cursor).
  button.setEnabled(false);
  CHECK(f.at(centre(button.rect())) == Cursor::Arrow);
  // The number box's type-in is a text field.
  f.d.click(centre(box.rect()), mod::kCtrl);  // SW.7: Ctrl+click types (a double-click resets)
  REQUIRE(box.editing());
  CHECK(f.at(centre(box.rect())) == Cursor::Text);
  f.d.press("Escape");
  CHECK(f.at(centre(box.rect())) == Cursor::ResizeNS);
  // A knob drag keeps its cursor over other controls (the captured widget decides).
  f.d.down(centre(knob.rect()));
  CHECK(f.at(centre(text.rect())) == Cursor::ResizeNS);
  f.d.up(centre(text.rect()));
  CHECK(f.d.tree().cursor() == Cursor::Text);
}

TEST_CASE("affordances: a scrollbar's thumb shows its axis' resize cursor; the code editor's text the I-beam") {
  Fixture f;
  auto& row = f.add<Widget>(70, 100, "row");
  row.setLayout(LayoutKind::Row);
  auto& view = row.add<ScrollView>("view", false, true);
  view.add<Tall>();
  auto& sb = row.add<Scrollbar>("bar", view);
  sb.setWidth(Length::fixed(10));
  f.d.tree().layoutNow();
  const IRect t = sb.thumbRect();
  REQUIRE_FALSE(t.empty());
  CHECK(f.at(centre(t)) == Cursor::ResizeNS);
  CHECK(f.at({centre(t).x, static_cast<float>(sb.rect().bottom() - 2)}) == Cursor::Arrow);  // the track pages
  // While the thumb is dragged the cursor stays, wherever the pointer goes.
  f.d.down(centre(t));
  CHECK(f.at({300, 300}) == Cursor::ResizeNS);
  f.d.up({300, 300});

  auto& code = f.add<CodeEditor>(200, 80, "code");
  code.setText("line one\nline two");
  const IRect r = code.rect();
  CHECK(f.at({static_cast<float>(r.right() - 20), centre(r).y}) == Cursor::Text);
  CHECK(f.at({static_cast<float>(r.x + 2), centre(r).y}) == Cursor::Arrow);  // the line-number gutter
}

TEST_CASE("affordances: the wheel steps a value control; a run of notches is one gesture") {
  Fixture f;
  auto& knob = f.add<Knob>(40, 40, "knob", spec0to100());
  GestureLog g;
  g.attach(knob);
  const Vec2 c = centre(knob.rect());
  f.d.move(c);
  CHECK(f.d.wheel(c, 1.0f));
  CHECK(f.d.wheel(c, 2.0f));
  CHECK(knob.value() == doctest::Approx(53.0));  // one key step per notch
  CHECK(g.begins == 1);
  CHECK(g.ends == 0);  // the run is still open
  f.d.advance(ValueControl::kWheelGestureSeconds * 0.5);
  CHECK(f.d.wheel(c, -1.0f, 0.0f, mod::kShift));  // Shift: fine (0.1 step), same run
  CHECK(knob.value() == doctest::Approx(52.9));
  f.d.advance(ValueControl::kWheelGestureSeconds + 0.1);
  CHECK(g.begins == 1);
  CHECK(g.ends == 1);  // one undo step for the whole run
  // Ctrl / Alt pass the wheel on (zoom in the views); a control told so leaves it to its parent.
  CHECK_FALSE(f.d.wheel(c, 1.0f, 0.0f, mod::kCtrl));
  knob.setWheelAdjusts(false);
  CHECK_FALSE(f.d.wheel(c, 1.0f));
  CHECK(knob.value() == doctest::Approx(52.9));
  knob.setWheelAdjusts(true);
  // At a limit the wheel is still the control's (the view behind does not scroll), but nothing changes.
  knob.setValue(100.0);
  CHECK(f.d.wheel(c, 1.0f));
  CHECK(g.begins == 1);
  // Leaving the control ends the run at once.
  CHECK(f.d.wheel(c, -1.0f));
  CHECK(g.begins == 2);
  f.d.move({390, 390});
  CHECK(g.ends == 2);
  // Esc during a run cancels it: the value returns.
  f.d.move(c);
  f.d.tree().setFocus(&knob);
  const double before = knob.value();
  CHECK(f.d.wheel(c, -3.0f));
  CHECK(knob.value() == doctest::Approx(before - 3.0));
  f.d.press("Escape");
  CHECK(knob.value() == doctest::Approx(before));
  CHECK(g.cancels == 1);
  f.d.advance(1.0);
  CHECK(g.ends == 2);  // the cancelled run never ends as a commit
  // A drag after a run starts its own gesture (the run ends first).
  CHECK(f.d.wheel(c, -1.0f));
  f.d.drag(c, {c.x, c.y + 20}, 2);
  CHECK(g.begins == 5);
  CHECK(g.ends == 4);
}

TEST_CASE("affordances: the wheel on faders and drag boxes; a stepped box moves by its step") {
  Fixture f;
  auto& fader = f.add<Fader>(20, 100, "fader", spec0to100(), Fader::Orientation::Vertical);
  CHECK(f.d.wheel(centre(fader.rect()), 2.0f));
  CHECK(fader.value() == doctest::Approx(52.0));
  ValueSpec s;
  s.min = 1;
  s.max = 99;
  s.def = 4;
  s.step = 1;
  s.decimals = 0;
  auto& box = f.add<DragBox>(40, 18, "box", s);
  CHECK(f.d.wheel(centre(box.rect()), -1.0f));
  CHECK(box.value() == 3.0);
  // A trackpad's fractions accumulate within the run: 0.4 of a notch moves nothing, 0.8 reaches the next step.
  CHECK(f.d.wheel(centre(box.rect()), 0.4f));
  CHECK(box.value() == 3.0);
  CHECK(f.d.wheel(centre(box.rect()), 0.4f));
  CHECK(box.value() == 4.0);
}

TEST_CASE("affordances: double-click returns a knob or fader to its default (one gesture)") {
  Fixture f;
  auto& knob = f.add<Knob>(40, 40, "knob", spec0to100(25));
  GestureLog g;
  g.attach(knob);
  knob.setValue(80);
  f.d.doubleClick(centre(knob.rect()));
  CHECK(knob.value() == 25.0);
  CHECK(g.begins == 1);
  CHECK(g.ends == 1);
  auto& fader = f.add<Fader>(20, 100, "fader", spec0to100(70), Fader::Orientation::Vertical);
  fader.setValue(10);
  const Vec2 t = centre(fader.thumbRect());
  f.d.doubleClick(t);
  CHECK(fader.value() == 70.0);
}

TEST_CASE("affordances: typing a number into a focused drag box starts the type-in with it") {
  Fixture f;
  ValueSpec s;
  s.min = 20;
  s.max = 999;
  s.def = 120;
  s.decimals = 2;
  auto& tempo = f.add<DragBox>(60, 18, "tempo", s);
  GestureLog g;
  g.attach(tempo);
  f.d.click(centre(tempo.rect()));
  REQUIRE(f.d.tree().focus() == &tempo);
  CHECK(f.d.press("1") == KeyResult::Widget);
  REQUIRE(tempo.editing());
  CHECK(tempo.editBuffer().text() == "1");
  CHECK(f.d.type("28"));  // the rest arrives as text (text input is on while typing in)
  f.d.press("Enter");
  CHECK_FALSE(tempo.editing());
  CHECK(tempo.value() == 128.0);
  CHECK(g.begins == 1);
  CHECK(g.ends == 1);
  // '-' and '.' start it too; chords and Shift do not (they stay keymap chords).
  CHECK(f.d.press("-") == KeyResult::Widget);
  CHECK(tempo.editBuffer().text() == "-");
  f.d.press("Escape");
  CHECK(tempo.value() == 128.0);
  CHECK(f.d.press("Ctrl+1") != KeyResult::Widget);
  CHECK_FALSE(tempo.editing());
}

namespace {

// A key of the keypad as SDL sends it, through the window's translation into the tree (with the text Windows makes of it).
KeyResult keypad(TestDriver& d, SDL_Keycode k, bool numLock, const char* text = nullptr) {
  SDL_Event e{};
  e.key.key = k;
  e.key.scancode = static_cast<SDL_Scancode>(k & ~SDLK_SCANCODE_MASK);
  e.key.mod = static_cast<SDL_Keymod>(numLock ? SDL_KMOD_NUM : SDL_KMOD_NONE);
  InputEvent in;
  e.type = SDL_EVENT_KEY_DOWN;
  REQUIRE(translateEvent(e, 1.0f, in));
  const KeyResult r = d.tree().dispatchKey(in.key);
  if (text != nullptr) (void)d.type(text);
  e.type = SDL_EVENT_KEY_UP;
  REQUIRE(translateEvent(e, 1.0f, in));
  (void)d.tree().dispatchKey(in.key);
  d.tree().layoutNow();
  return r;
}

}  // namespace

TEST_CASE("affordances (audit ux-2): the keypad types values and its Enter commits; Num Lock off, its arrows step") {
  Fixture f;
  auto& box = f.add<DragBox>(64, 18, "box", spec0to100());
  auto& knob = f.add<Knob>(40, 40, "knob", spec0to100());
  f.d.click(centre(box.rect()));
  CHECK(keypad(f.d, SDLK_KP_1, true) == KeyResult::Widget);  // (opens the type-in with it)
  REQUIRE(box.editing());
  (void)keypad(f.d, SDLK_KP_2, true, "2");
  (void)keypad(f.d, SDLK_KP_PERIOD, true, ",");  // (a keypad with a decimal comma)
  (void)keypad(f.d, SDLK_KP_5, true, "5");
  CHECK(box.editBuffer().text() == "12,5");  // each once
  (void)keypad(f.d, SDLK_KP_ENTER, true);
  CHECK_FALSE(box.editing());
  CHECK(box.value() == doctest::Approx(12.5));
  (void)keypad(f.d, SDLK_KP_8, false);  // Up
  CHECK_FALSE(box.editing());
  CHECK(box.value() == doctest::Approx(13.5));
  (void)keypad(f.d, SDLK_KP_2, false);  // Down
  CHECK(box.value() == doctest::Approx(12.5));
  (void)keypad(f.d, SDLK_KP_PERIOD, false);  // Delete
  CHECK(box.value() == 50.0);
  f.d.click(centre(knob.rect()));
  (void)keypad(f.d, SDLK_KP_7, true);
  REQUIRE(knob.typingIn());
  (void)keypad(f.d, SDLK_KP_ENTER, true);
  CHECK(knob.value() == doctest::Approx(7.0));
}

TEST_CASE("affordances (audit ux-2): the keypad's characters run no shortcut, its other keys do") {
  InputEvent in;
  SDL_Event e{};
  e.type = SDL_EVENT_KEY_DOWN;
  const auto chord = [&](SDL_Keycode k, SDL_Keymod m) {
    e.key.key = k;
    e.key.scancode = static_cast<SDL_Scancode>(k & ~SDLK_SCANCODE_MASK);
    e.key.mod = m;
    REQUIRE(translateEvent(e, 1.0f, in));
    return chordOf(in.key);
  };
  CHECK(chord(SDLK_KP_0, SDL_KMOD_NUM) != Chord{'0', mod::kNone});
  CHECK(chord(SDLK_KP_MINUS, SDL_KMOD_NONE) != Chord{'-', mod::kNone});
  CHECK(chord(SDLK_KP_1, SDL_KMOD_NUM | SDL_KMOD_CTRL).key == key::kUnknown);
  CHECK(chord(SDLK_KP_4, SDL_KMOD_NONE) == Chord{key::kLeft, mod::kNone});
  CHECK(chord(SDLK_KP_PERIOD, SDL_KMOD_NONE) == Chord{key::kDelete, mod::kNone});
  CHECK(chord(SDLK_KP_ENTER, SDL_KMOD_CTRL) == Chord{key::kReturn, mod::kCtrl});
  e.key.key = SDLK_0;  // the top row's
  e.key.scancode = SDL_SCANCODE_0;
  e.key.mod = SDL_KMOD_NONE;
  REQUIRE(translateEvent(e, 1.0f, in));
  CHECK(chordOf(in.key) == Chord{'0', mod::kNone});
  CHECK(in.key.scancode == Scancode::Num0);
}

TEST_CASE("window (SS.7): a wheel turned with Ctrl held stays one, however late it is handled") {
  SDL_SetHint(SDL_HINT_VIDEO_DRIVER, "dummy");
  struct Driver {
    ~Driver() { SDL_ResetHint(SDL_HINT_VIDEO_DRIVER); }  // (after the window: the next test's is a real one)
  } driver;
  auto window = Window::create({.title = "mods", .width = 64, .height = 64, .hidden = true});
  REQUIRE(window.ok());
  SDL_FlushEvents(SDL_EVENT_FIRST, SDL_EVENT_LAST);
  uint64_t at = SDL_GetTicksNS();
  const auto push = [&](SDL_EventType type, SDL_Keycode k = 0, SDL_Keymod held = SDL_KMOD_NONE) {
    SDL_Event e{};
    e.type = type;
    e.common.timestamp = at += 1'000'000;
    if (type == SDL_EVENT_KEY_DOWN || type == SDL_EVENT_KEY_UP) e.key.key = k, e.key.mod = held;
    else if (type == SDL_EVENT_MOUSE_WHEEL) e.wheel.y = 1.0f;
    REQUIRE(SDL_PushEvent(&e));
  };
  // As they lie in the queue after a frame that took long; none is held any more by then.
  push(SDL_EVENT_MOUSE_WHEEL);
  push(SDL_EVENT_KEY_DOWN, SDLK_LCTRL, SDL_KMOD_LCTRL);
  push(SDL_EVENT_MOUSE_WHEEL);
  push(SDL_EVENT_KEY_DOWN, SDLK_RSHIFT, static_cast<SDL_Keymod>(SDL_KMOD_LCTRL | SDL_KMOD_RSHIFT));
  push(SDL_EVENT_MOUSE_BUTTON_DOWN);
  push(SDL_EVENT_KEY_UP, SDLK_LCTRL, SDL_KMOD_RSHIFT);
  push(SDL_EVENT_MOUSE_MOTION);
  push(SDL_EVENT_KEY_UP, SDLK_RSHIFT, SDL_KMOD_NONE);
  push(SDL_EVENT_MOUSE_WHEEL);
  std::vector<Mods> held;
  SDL_Event e;
  InputEvent in;
  while (SDL_PollEvent(&e))
    if (translateEvent(e, 1.0f, in) && in.kind == InputKind::Pointer && in.pointer.type != PointerType::Leave) held.push_back(in.pointer.mods);
  CHECK(held == std::vector<Mods>{mod::kNone, mod::kCtrl, mod::kCtrl | mod::kShift, mod::kShift, mod::kNone});
}

TEST_CASE("affordances (audit ux-13): Ctrl+click on a knob or fader types a value; its double-click with Ctrl does not reset") {
  Fixture f;
  auto& knob = f.add<Knob>(40, 40, "knob", spec0to100());
  auto& fader = f.add<Fader>(100, 14, "fader", spec0to100(), Fader::Orientation::Horizontal);
  for (ValueControl* c : {static_cast<ValueControl*>(&knob), static_cast<ValueControl*>(&fader)}) {
    GestureLog g;
    g.attach(*c);
    const Vec2 at{static_cast<float>(c->rect().x) + 3.0f, centre(c->rect()).y};  // (off the fader's thumb: no jump)
    f.d.click(at, mod::kCtrl);
    REQUIRE(c->typingIn());
    CHECK(f.d.tree().focus() == c);
    CHECK(c->value() == 50.0);
    CHECK(f.d.type("80"));
    f.d.press("Enter");
    CHECK_FALSE(c->typingIn());
    CHECK(c->value() == 80.0);
    CHECK(g.begins == 1);
    f.d.doubleClick(at, mod::kCtrl);
    CHECK(c->typingIn());
    CHECK(c->value() == 80.0);
    f.d.press("Escape");
    CHECK(c->value() == 80.0);
    c->setFocusable(false);  // it gets no keys: nothing to type into
    f.d.click(at, mod::kCtrl);
    CHECK_FALSE(c->typingIn());
  }
}
