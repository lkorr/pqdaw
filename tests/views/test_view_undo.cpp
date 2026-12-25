// VS.32: undo steps that a view has of its own (pq/views/view_steps.h), and the Visualizer's (visualizer_undo.cpp). By real dispatch: what is one
// step, the order among edits from anywhere, what the document keeps; every kind of step of the Visualizer, there and back in a glide;
// random steps against what was there n steps before.

#include <doctest/doctest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <memory>
#include <random>
#include <string>
#include <utility>
#include <vector>

#include "../support/late_edits.h"
#include "pq/document/commands.h"
#include "pq/document/edit_tracks.h"
#include "pq/ui/actions.h"
#include "pq/ui/test_driver.h"
#include "pq/views/fake_transport.h"
#include "pq/views/shell/shell.h"
#include "pq/views/view_context.h"
#include "pq/views/view_steps.h"
#include "../../src/views/src/shell/shell_widgets.h"
#include "../../src/views/src/visualizer/edge_filter.h"
#include "views_test_util.h"
#include "visualizer_turned.h"

using namespace pq;
using namespace pq::ui;
using namespace pq::views;

namespace {

void bindUndo(Keymap& keys) {
  REQUIRE(keys.bind("global", "Ctrl+Z", "edit.undo").ok());
  REQUIRE(keys.bind("global", "Ctrl+Y", "edit.redo").ok());
  REQUIRE(keys.bind("global", "Ctrl+Shift+Z", "edit.redo").ok());
  REQUIRE(keys.bind("global", "Space", "transport.playStop").ok());
}

// ---- a view that is two numbers ----

struct Knob final : Widget, SteppingView {
  struct Is final : ViewState {
    float turn = 0.0f, zoom = 1.0f;
  };
  ViewSteps steps;
  Is is;
  float from = 0.0f;
  int went = 0;
  Knob(ViewContext& ctx, const char* name) : Widget(name), steps(ctx, *this) { setFocusable(true), setHittable(true); }
  ViewStatePtr viewState() const override { return std::make_shared<Is>(is); }
  std::string stepName(const ViewState& was, const ViewState& to, const PointerEvent*) const override {
    const Is &a = static_cast<const Is&>(was), &b = static_cast<const Is&>(to);
    return a.turn != b.turn ? "Turn" : a.zoom != b.zoom ? "Zoom" : "";
  }
  void goTo(const ViewState& was, const ViewState& to) override {
    const Is &a = static_cast<const Is&>(was), &b = static_cast<const Is&>(to);
    if (a.turn != b.turn) is.turn = b.turn;
    if (a.zoom != b.zoom) is.zoom = b.zoom;
    ++went;
  }
  bool hasFocus() const override { return tree() != nullptr && tree()->focus() == this; }
  bool held() const override { return tree() != nullptr && tree()->captured() == this; }
  bool onPointer(const PointerEvent& e) override {
    if (e.type == PointerType::Down) {
      from = e.pos.x - is.turn;
      if (e.clickCount == 2) is.turn = 0.0f, from = e.pos.x;
      tree()->setFocus(this);
      return true;
    }
    if (e.type == PointerType::Move && held()) return is.turn = e.pos.x - from, true;
    if (e.type == PointerType::Up) return true;
    if (e.type == PointerType::Wheel) return is.zoom *= std::exp2(e.wheel.y), true;
    return false;
  }
  bool onKey(const KeyEvent& e) override { return e.down && e.key == key::kRight ? is.turn += 1.0f, true : false; }
};

struct Toy {
  FakeTransport transport;
  ViewContext ctx{transport};
  TestDriver d{400, 200};
  Keymap keys;
  Knob* knob = nullptr;
  Widget* other = nullptr;
  Toy() {
    ctx.newProject();
    bindUndo(keys);
    auto& root = d.setRoot<Widget>("root");
    root.setLayout(LayoutKind::Row);
    knob = &root.add<Knob>(ctx, "knob");
    other = &root.add<Widget>("other");
    for (Widget* w : {static_cast<Widget*>(knob), other}) w->setSize(Length::fixed(200), Length::fixed(200));
    other->setFocusable(true);
    d.tree().layoutNow();
    d.tree().setKeymap(&ctx.actions(), &keys);
    knob->steps.watch(d.tree());
  }
  ~Toy() { d.tree().setRoot(std::make_unique<Widget>()); }
  void turn(float by) { d.drag({50.0f, 50.0f}, {50.0f + by, 50.0f}); }
  void wheel(float notches, Mods m = mod::kNone) { (void)d.wheel({50.0f, 50.0f}, notches, 0.0f, m); }
  void volume(float db) { REQUIRE(ctx.store().dispatch(doc::SetTrackVolume{ctx.doc()->master->id, db}).ok()); }
  float volume() const { return ctx.doc()->master->mixer.volumeDb; }
  bool undo() { return d.press("Ctrl+Z") == KeyResult::Action; }
  bool redo() { return d.press("Ctrl+Y") == KeyResult::Action; }
  size_t edits() { return ctx.store().history().cursor(); }
};

}  // namespace

TEST_CASE("view undo: what one does to the view and to the document is taken back in the order it was done, by the focus") {
  Toy t;
  t.turn(20.0f);
  t.volume(-3.0f);
  t.wheel(1.0f);
  t.volume(-6.0f);
  t.turn(10.0f);
  REQUIRE(t.knob->is.turn == 30.0f);
  CHECK(t.knob->steps.size() == 3);
  CHECK(t.ctx.undoLabel() == "Turn");
  REQUIRE(t.undo());
  CHECK(t.knob->is.turn == 20.0f);
  CHECK(t.volume() == -6.0f);
  CHECK(t.ctx.status() == "Undo Turn");
  CHECK(t.ctx.undoLabel() == "Set Volume");
  REQUIRE(t.undo());
  CHECK(t.volume() == -3.0f);
  CHECK(t.ctx.status() == "Undo Set Volume");
  REQUIRE(t.undo());
  CHECK(t.knob->is.zoom == 1.0f);
  CHECK(t.volume() == -3.0f);
  CHECK(t.ctx.redoLabel() == "Zoom");
  REQUIRE(t.undo());
  CHECK(t.volume() == 0.0f);
  REQUIRE(t.undo());
  CHECK(t.knob->is.turn == 0.0f);
  CHECK_FALSE(t.undo());  // (there is nothing more)
  // … and again, in that order.
  REQUIRE(t.redo());
  CHECK(t.ctx.status() == "Redo Turn");
  CHECK(t.knob->is.turn == 20.0f);
  CHECK(t.volume() == 0.0f);
  REQUIRE(t.redo());
  CHECK(t.volume() == -3.0f);
  REQUIRE(t.redo());
  CHECK(t.knob->is.zoom == 2.0f);
  REQUIRE(t.d.press("Ctrl+Shift+Z") == KeyResult::Action);
  CHECK(t.volume() == -6.0f);
  REQUIRE(t.redo());
  CHECK(t.knob->is.turn == 30.0f);
  CHECK_FALSE(t.redo());
}

TEST_CASE("undo and redo: held, the key goes on step by step, over the view's steps and the document's, and stops at the end") {
  Toy t;
  t.volume(-3.0f);
  t.turn(20.0f);
  t.volume(-6.0f);
  const Chord undo{'z', mod::kCtrl}, redo{'y', mod::kCtrl};
  REQUIRE(t.d.press(undo) == KeyResult::Action);
  CHECK(t.volume() == -3.0f);
  CHECK(t.d.press(undo, true) == KeyResult::Action);  // (auto-repeat)
  CHECK(t.knob->is.turn == 0.0f);
  CHECK(t.d.press(undo, true) == KeyResult::Action);
  CHECK(t.volume() == 0.0f);
  CHECK_FALSE(t.d.press(undo, true) == KeyResult::Action);
  REQUIRE(t.d.press(redo) == KeyResult::Action);
  CHECK(t.d.press(redo, true) == KeyResult::Action);
  CHECK(t.d.press(redo, true) == KeyResult::Action);
  CHECK(t.volume() == -6.0f);
  CHECK(t.knob->is.turn == 20.0f);
  CHECK_FALSE(t.d.press(redo, true) == KeyResult::Action);
}

TEST_CASE("view undo: with the focus elsewhere it is the document's, and nobody skips or repeats a step after it") {
  Toy t;
  t.turn(20.0f);
  t.volume(-3.0f);
  t.turn(10.0f);
  t.d.tree().setFocus(t.other);
  CHECK(t.ctx.undoLabel() == "Set Volume");
  REQUIRE(t.undo());
  CHECK(t.volume() == 0.0f);
  CHECK(t.knob->is.turn == 30.0f);
  CHECK_FALSE(t.undo());  // (the document has none left)
  CHECK(t.knob->is.turn == 30.0f);
  t.d.tree().setFocus(t.knob);
  REQUIRE(t.undo());
  CHECK(t.knob->is.turn == 20.0f);
  REQUIRE(t.undo());
  CHECK(t.knob->is.turn == 0.0f);
  CHECK_FALSE(t.undo());
  // What was undone last comes back first.
  REQUIRE(t.redo());
  CHECK(t.knob->is.turn == 20.0f);
  REQUIRE(t.redo());
  CHECK(t.knob->is.turn == 30.0f);
  REQUIRE(t.redo());
  CHECK(t.volume() == -3.0f);
  // Redone from elsewhere: it is the last thing that was done.
  REQUIRE(t.undo());
  REQUIRE(t.undo());
  t.d.tree().setFocus(t.other);
  REQUIRE(t.redo());
  CHECK(t.volume() == -3.0f);
  t.d.tree().setFocus(t.knob);
  REQUIRE(t.undo());
  CHECK(t.volume() == 0.0f);
  CHECK(t.knob->is.turn == 20.0f);
}

TEST_CASE("view undo: a view step is no edit: nothing unsaved, nothing in the history, and what can be redone there still can") {
  Toy t;
  const std::string dir = test::tempDir("view_undo");
  t.volume(-3.0f);
  REQUIRE(t.ctx.saveProjectAs(dir).ok());
  const size_t edits = t.edits();
  const doc::Snapshot was = t.ctx.doc();
  t.turn(5.0f);
  CHECK_FALSE(t.ctx.dirty());
  CHECK(t.edits() == edits);
  CHECK(t.ctx.doc() == was);
  REQUIRE(t.undo());
  REQUIRE(t.redo());
  CHECK_FALSE(t.ctx.dirty());
  REQUIRE(t.undo());
  REQUIRE(t.undo());
  CHECK(t.volume() == 0.0f);
  t.turn(7.0f);  // ends the view's redo, not the document's
  CHECK(t.ctx.redoLabel() == "Set Volume");
  REQUIRE(t.redo());
  CHECK(t.volume() == -3.0f);
  CHECK_FALSE(t.redo());
  CHECK(t.knob->is.turn == 7.0f);
  REQUIRE(t.undo());
  CHECK(t.volume() == 0.0f);
  REQUIRE(t.undo());
  CHECK(t.knob->is.turn == 0.0f);
  // An edit ends both, wherever it is made.
  t.d.tree().setFocus(t.other);
  t.volume(-9.0f);
  t.d.tree().setFocus(t.knob);
  CHECK_FALSE(t.ctx.canRedo());
  CHECK_FALSE(t.redo());
}

TEST_CASE("view undo: a drag, a run of the wheel, a held key and a double click are one step each") {
  Toy t;
  t.d.down({50.0f, 50.0f});
  for (int i = 1; i <= 10; ++i) t.d.move({50.0f + static_cast<float>(i), 50.0f});
  t.wheel(1.0f);  // … of the drag
  CHECK_FALSE(t.ctx.canUndo());  // (not in the middle of it)
  CHECK_FALSE(t.undo());
  CHECK(t.knob->is.turn == 10.0f);
  t.d.up({60.0f, 50.0f});
  CHECK(t.knob->steps.size() == 1);
  REQUIRE(t.undo());
  CHECK(t.knob->is.turn == 0.0f);
  CHECK(t.knob->is.zoom == 1.0f);

  // The wheel's: until it rests, or other keys are held.
  t.d.keyDown(key::kLCtrl);
  for (int i = 0; i < 5; ++i) t.wheel(0.5f, mod::kCtrl), t.d.advance(0.1);
  CHECK(t.knob->steps.size() == 1);
  t.wheel(0.5f, mod::kCtrl | mod::kShift);
  CHECK(t.knob->steps.size() == 2);
  t.d.advance(0.5);
  t.wheel(0.5f, mod::kCtrl | mod::kShift);
  CHECK(t.knob->steps.size() == 3);
  CHECK(t.undo());  // (Ctrl is still down from the wheel)
  CHECK(t.undo());
  CHECK(t.knob->is.zoom == doctest::Approx(std::exp2(2.5)));
  CHECK(t.undo());
  t.d.keyUp(key::kLCtrl);
  CHECK(t.knob->is.zoom == 1.0f);
  // There and back is nothing.
  t.d.advance(1.0);
  t.wheel(1.0f);
  t.wheel(-1.0f);
  CHECK(t.knob->steps.size() == 0);
  // An edit in between ends a run.
  t.wheel(1.0f);
  t.volume(-3.0f);
  t.wheel(1.0f);
  CHECK(t.knob->steps.size() == 2);
  REQUIRE(t.undo());
  CHECK(t.knob->is.zoom == 2.0f);
  CHECK(t.volume() == -3.0f);

  t.d.advance(1.0);
  const size_t n = t.knob->steps.cursor();
  t.d.keyDown(key::kRight);
  for (int i = 0; i < 9; ++i) t.d.keyDown(key::kRight, mod::kNone, true);
  t.d.keyUp(key::kRight);
  CHECK(t.knob->steps.size() == n + 1);
  t.d.press("Right");
  CHECK(t.knob->steps.size() == n + 2);
  REQUIRE(t.knob->is.turn == 11.0f);
  t.d.doubleClick({50.0f, 50.0f});
  CHECK(t.knob->is.turn == 0.0f);
  CHECK(t.knob->steps.size() == n + 3);
  REQUIRE(t.undo());
  CHECK(t.knob->is.turn == 11.0f);
}

// The app hands the inputs on before it updates the tree, and updates it only when something is to be done: the clock is the input's own.
TEST_CASE("view undo: a run of the wheel is timed by its notches, not by the tree's last update") {
  Toy t;
  t.wheel(1.0f);
  REQUIRE(t.knob->steps.size() == 1);
  const auto notch = [&](double at) { t.d.tree().setNow(at), t.wheel(1.0f); };
  notch(10.0);  // (nothing moved for so long)
  CHECK(t.knob->steps.size() == 2);
  notch(10.1);
  notch(10.2);
  CHECK(t.knob->steps.size() == 2);
  notch(70.0);
  CHECK(t.knob->steps.size() == 3);
  t.d.tree().setNow(5.0);  // (never back)
  CHECK(t.d.tree().now() == 70.0);
}

TEST_CASE("view undo: about a hundred of them; another project has none") {
  Toy t;
  for (int i = 0; i < 130; ++i) t.turn(1.0f);
  CHECK(t.knob->steps.size() == ViewSteps::kMost);
  int n = 0;
  while (t.undo()) ++n;
  CHECK(n == static_cast<int>(ViewSteps::kMost));
  CHECK(t.knob->is.turn == 30.0f);
  t.ctx.newProject();
  CHECK(t.knob->steps.size() == 0);
  CHECK_FALSE(t.ctx.canRedo());
}

TEST_CASE("view undo: gestures and edits that are still being worked out have the place they were made at") {
  Toy t;
  test_support::FakeLateEdits late(t.ctx.store());
  t.d.tree().setFocus(t.knob);
  late.add(doc::SetTrackVolume{t.ctx.doc()->master->id, -3.0f});
  t.turn(10.0f);
  // It lands after that, and is older all the same.
  REQUIRE(late.land());
  CHECK(t.volume() == -3.0f);
  CHECK(t.ctx.undoLabel() == "Turn");
  REQUIRE(t.undo());
  CHECK(t.knob->is.turn == 0.0f);
  CHECK(t.volume() == -3.0f);
  REQUIRE(t.redo());
  // One that waits is taken back where it was made, and what was done later before it.
  late.add(doc::SetTrackVolume{t.ctx.doc()->master->id, -5.0f});
  t.turn(10.0f);
  REQUIRE(t.undo());
  CHECK(late.late() == 1);
  CHECK(t.knob->is.turn == 10.0f);
  REQUIRE(t.undo());
  CHECK(late.late() == 0);
  CHECK(t.volume() == -3.0f);
  REQUIRE(t.redo());
  CHECK(t.knob->is.turn == 20.0f);
  // The view was turned back while one was worked out: that lands, and the turn can still come again.
  late.add(doc::SetTrackVolume{t.ctx.doc()->master->id, -7.0f});
  t.turn(10.0f);
  REQUIRE(t.undo());
  REQUIRE(late.land());
  CHECK(t.ctx.redoLabel() == "Turn");
  REQUIRE(t.redo());
  CHECK(t.knob->is.turn == 30.0f);

  // While a gesture of the document is open nothing is taken back; it is one step, as old as its end.
  REQUIRE(t.ctx.store().beginGesture("Volume").ok());
  t.volume(-10.0f);
  CHECK_FALSE(t.ctx.canUndo());
  t.wheel(1.0f);
  t.volume(-12.0f);
  REQUIRE(t.ctx.store().commitGesture().ok());
  CHECK(t.ctx.undoLabel() == "Volume");
  REQUIRE(t.undo());
  CHECK(t.volume() == -7.0f);
  REQUIRE(t.undo());
  CHECK(t.knob->is.zoom == 1.0f);
}

TEST_CASE("view undo: edits that join do not join over a view step") {
  Toy t;
  const auto slide = [&](float db) { REQUIRE(t.ctx.store().dispatchCoalescing(doc::SetTrackVolume{t.ctx.doc()->master->id, db}, 7).ok()); };
  slide(-1.0f);
  slide(-2.0f);
  const size_t n = t.edits();
  t.turn(3.0f);
  slide(-3.0f);
  slide(-4.0f);
  CHECK(t.edits() == n + 1);
  REQUIRE(t.undo());
  CHECK(t.volume() == -2.0f);
  REQUIRE(t.undo());
  CHECK(t.knob->is.turn == 0.0f);
  REQUIRE(t.undo());
  CHECK(t.volume() == 0.0f);
}

// ---- the Visualizer ----

namespace {

using visualizer::PlotMode;
using visualizer::PrintPane;
using visualizer::findVisualizer;
using visualizer::TurnMode;
using visualizer::TurnView;
using visualizer::VisualizerWindow;
using On = visualizer::HighlightReadout::On;
using Sound = VisualizerWindow::Sound;

struct Undo : vtest::Turned {
  static constexpr uint32_t kChains = 1000;
  Keymap keys;
  ViewContext::Subscription sub;
  doc::TrackId drums, kick, snare, bass, pad;
  explicit Undo(uint32_t wide = 1100, uint32_t high = 560) : Turned(wide, high) {
    stereo = true;
    bindUndo(keys);
    drums = add("Drums", doc::TrackKind::Group), kick = add("Kick", doc::TrackKind::Audio, drums), snare = add("Snare", doc::TrackKind::Audio, drums);
    bass = add("Bass", doc::TrackKind::Audio), pad = add("Pad", doc::TrackKind::Audio);
    list();
    sub = ctx.subscribe([this](const doc::StoreEvent&) { list(); });
    for (const VisualizerSource& s : port.list) vtest::print(port.store, s.source, 1, s.name == "Drums" ? "Kick" : s.name, 0.0, 64.0);
    ctx.setStartMarker(8 * vtest::kBar);
    d.tree().setKeymap(&ctx.actions(), &keys);
    show(4.0, 12.0);
  }
  doc::TrackId add(const std::string& name, doc::TrackKind kind, doc::TrackId parent = {}) {
    doc::Track t = doc::makeTrack(ctx.store().ids().track(), kind, name);
    const doc::TrackId id = t.id;
    REQUIRE(ctx.store().dispatch(doc::AddTrack{std::make_shared<const doc::Track>(std::move(t)), parent}).ok());
    return id;
  }
  void list() {  // as VisualizerService lists them, at once
    port.list.clear();
    port.chains.clear();
    doc::forEachTrack(*ctx.doc(), [&](const doc::Track& t, const doc::Track* parent) {
      if (t.kind == doc::TrackKind::Master) return;
      VisualizerSource s;
      s.source = t.id.value, s.track = t.id, s.name = t.name, s.rgb = 0x8499F0u + 0x101010u * t.id.value;
      if (parent != nullptr) s.parent = parent->id;
      s.group = t.kind == doc::TrackKind::Group;
      s.paint = std::make_shared<const PaintLog>(PaintLog{{1, {}}});
      const doc::TrackId into = parent != nullptr ? parent->id : ctx.doc()->master->id;
      VisualizerChain& c = port.chains[into.value];
      c.track = into;
      c.before = kChains + 4 * into.value, c.after = c.before + 1, c.gain = c.before + 2, c.added = c.before + 3;
      c.paint = s.paint;
      c.members.push_back(s.source);
      port.list.push_back(std::move(s));
    });
  }
  Vec2 plot(float dx = 0.0f, float dy = 0.0f) const {  // its middle, and so far from it
    const Vec2 m = vtest::centre(w->print().plotRect());
    return {m.x + dx, m.y + dy};
  }
  bool undo() { return d.press("Ctrl+Z") == KeyResult::Action; }
  bool redo() { return d.press("Ctrl+Y") == KeyResult::Action; }
  void rest() { d.advance(0.6); }
  // How it is seen and what is in it: all that a step may change.
  struct Look {
    TurnView::Place turn;
    double origin, pxPerTick, row0, row1;
    visualizer::HighlightShape song, stereo;
    std::array<bool, 8> on;
    Ticks start;
    MarkLook marks;
    bool lines;  // (VS.37: as they are remembered: with the marks off they are not seen)
    std::vector<uint32_t> drawn;      // (none: only what the effects add)
    std::vector<doc::TrackId> names;
    float slope = 0.0f;  // (VS.43: Tilt)
    bool operator==(const Look&) const = default;
  };
  Look look() const {
    const PrintPane& p = w->print();
    Look l{turn().place(), p.originTick(), p.pxPerTick(), p.row0(), p.row1(), w->readout().tool(On::Song).shape(), w->readout().tool(On::Stereo).shape(), {}, ctx.startMarker(), w->print().picture().marks().look, ctx.viewPrefs().visualizerMarkLines, {}, {}};
    l.on = {w->shown(VisualizerWindow::View::Stereo), w->shown(VisualizerWindow::View::Spectrogram), w->soundToggle(Sound::Summed).on(), w->soundToggle(Sound::After).on(), w->soundToggle(Sound::Marks).on(),
            on("eq-plane"), p.ahead(), p.runs()};
    l.drawn = w->drawn();
    l.slope = turn().slope();
    for (const auto& i : w->legend().items()) l.names.push_back(i.track);
    return l;
  }
  bool on(const char* name) const { return dynamic_cast<const Toggle&>(*w->find(name)).on(); }
  void markMenu(const std::string& label) {
    press("marks-look");
    auto* menu = dynamic_cast<Menu*>(layer->top());
    REQUIRE(menu != nullptr);
    for (int32_t i = 0; i < static_cast<int32_t>(menu->items().size()); ++i)
      if (menu->items()[static_cast<size_t>(i)].label == label) return d.click(vtest::centre(menu->itemRect(i)));
    FAIL("no " << label);
  }
  // `act` is one step of that name; back, and there again. Leaves it done.
  template <class F>
  void step(const std::string& name, F&& act) {
    CAPTURE(name);
    rest();
    const size_t n = w->steps().cursor(), edits = ctx.store().history().cursor();
    const doc::Snapshot was = ctx.doc();
    const Look before = look();
    act();
    rest();
    const Look after = look();
    REQUIRE_FALSE(after == before);
    CHECK(w->steps().cursor() == n + 1);
    CHECK(ctx.undoLabel() == name);
    REQUIRE(undo());
    CHECK(ctx.status() == "Undo " + name);
    CHECK(ctx.redoLabel() == name);
    rest();
    CHECK(look() == before);
    REQUIRE(redo());
    rest();
    CHECK(look() == after);
    CHECK(ctx.doc() == was);
    CHECK(ctx.store().history().cursor() == edits);
  }
};

}  // namespace

TEST_CASE("view undo, Visualizer: how it is seen: each a step, there and back") {
  Undo s;
  s.step("3D View", [&] { s.press("turned"); });
  s.step("Turn View", [&] { s.turnBy(-14.0, 11.0); });
  s.step("Zoom View", [&] {
    for (int i = 0; i < 6; ++i) (void)s.d.wheel(s.plot(), 1.0f), s.d.advance(0.05);
  });
  s.step("Move View", [&] { s.d.drag(s.plot(), s.plot(60.0f, -25.0f), 6, mod::kNone, PointerButton::Middle); });
  s.step("Reset View", [&] {
    s.d.click(s.plot(), mod::kNone, PointerButton::Middle);
    s.d.down(s.plot(), PointerButton::Middle, mod::kNone, 2);
    s.d.up(s.plot(), PointerButton::Middle, mod::kNone, 2);
  });
  s.step("Front View", [&] { s.press("front"); });
  s.step("Turn View", [&] { s.turnBy(30.0, 25.0); });
  s.step("Reset View", [&] { s.press("turned"); });
  s.step("Flat View", [&] { s.press("flat"); });
  s.step("Turn View", [&] { s.turnBy(-30.0, -40.0); });  // (out of Flat, by the hand alone)
  s.step("Flat View", [&] { s.press("flat"); });
  // The flat picture's own.
  s.step("Zoom View", [&] {
    for (int i = 0; i < 4; ++i) (void)s.d.wheel(s.plot(), 1.0f, 0.0f, mod::kCtrl), s.d.advance(0.05);
  });
  s.step("Zoom View", [&] { (void)s.d.wheel(s.plot(), 3.0f, 0.0f, mod::kCtrl | mod::kAlt); });
  s.step("Move View", [&] { (void)s.d.wheel(s.plot(), 1.0f); });
  s.step("Move View", [&] { s.d.drag(s.plot(), s.plot(-80.0f, 10.0f), 6, mod::kNone, PointerButton::Middle); });
  s.step("Zoom View", [&] { s.d.press("Z"); });
  s.step("Zoom View", [&] { s.d.press("X"); });
}

TEST_CASE("view undo, Visualizer: the switches: each a step, there and back") {
  Undo s;
  s.step("Summed", [&] { s.press("summed"); });
  s.step("After", [&] { s.press("after"); });
  s.step("Cancelled", [&] { s.press("cancelled"); });
  s.step("Summed", [&] { s.press("summed"); });        // (it takes Cancelled with it,
  s.step("Cancelled", [&] { s.press("cancelled"); });  // … which brings it: one step each)
  s.step("EQ Marks", [&] { s.press("marks"); });
  s.step("EQ Marks", [&] { s.press("marks"); });
  s.step("EQ Marks", [&] { s.markMenu("Outline"); });
  s.step("Lines", [&] { s.markMenu("Lines"); });
  s.step("Lines", [&] { s.markMenu("Lines"); });
  s.step("EQ Marks", [&] { s.markMenu("Off"); });
  s.step("Lines", [&] { s.markMenu("Lines"); });  // (it brings the marks with it: one step, back they are off again)
  CHECK(s.look().marks == MarkLook::Outline);
  CHECK(s.w->edges().middles);
  s.to("turned");
  s.step("EQ Plane", [&] { s.press("eq-plane"); });
  s.step("Ahead", [&] { s.press("ahead"); });
  s.step("Follow Playhead", [&] { s.press("follow-playhead"); });
  s.step("Move View", [&] { (void)s.d.wheel(s.plot(), -1.0f, 0.0f, mod::kShift); });  // (VS.48: the picture's own time, turned as well)
  {  // VS.43: a drag of Tilt is one step, whatever it passes on the way; no edit, and kept for the next window
    const auto tilt = [&] { return s.turn().slope(); };
    const float was = tilt();
    const size_t edits = s.ctx.store().history().cursor();
    s.step("Tilt", [&] {
      const Vec2 at = pq::views::vtest::centre(s.turn().find("tilt")->rect());
      s.d.drag(at, {at.x, at.y - 60.0f}, 6);
      CHECK(tilt() > was + 0.9f);
      CHECK(s.ctx.viewPrefs().visualizerTilt == tilt());
    });
    CHECK(s.ctx.store().history().cursor() == edits);
  }
  s.step("Stereo Image", [&] { s.press("show-stereo"); });
  s.step("Stereo Image", [&] { s.press("show-stereo"); });
  s.step("Spectrogram", [&] { s.press("show-spectrogram"); });
}

TEST_CASE("view undo, Visualizer: a highlight drawn, moved, taken away, with the start marker it set") {
  Undo s;
  const auto at = [&](double bar, double hz) { return s.flatAt(bar * static_cast<double>(vtest::kBar), hz); };
  s.step("Highlight", [&] { s.d.drag(at(6.0, 300.0), at(7.0, 900.0), 6, mod::kShift); });
  CHECK(s.ctx.startMarker() == doctest::Approx(6.0 * static_cast<double>(vtest::kBar)).epsilon(0.02));
  s.step("Move Highlight", [&] { s.d.drag(at(6.5, 500.0), at(8.5, 500.0), 6); });
  s.step("Highlight", [&] { s.d.drag(at(9.0, 100.0), at(10.0, 2000.0), 6, mod::kShift); });
  s.step("Clear Highlight", [&] { s.d.press("Escape"); });
  REQUIRE(s.undo());
  REQUIRE(s.w->readout().tool(On::Song).has());
  // The marker that was put somewhere else since stays there.
  s.ctx.setStartMarker(3 * vtest::kBar);
  s.rest();
  REQUIRE(s.undo());
  CHECK(s.ctx.startMarker() == 3 * vtest::kBar);
}

TEST_CASE("view undo, Visualizer: back in a glide, and a second Ctrl+Z on the way goes on from there") {
  Undo s;
  s.to("turned");
  s.rest();
  const cam3d::Pose home = s.turn().pose();
  s.turnBy(-20.0, 0.0);
  s.rest();
  const cam3d::Pose one = s.turn().pose();
  s.turnBy(0.0, 20.0);
  s.rest();
  const cam3d::Pose two = s.turn().pose();
  REQUIRE(two.pitch > one.pitch + 10.0f);
  REQUIRE(s.undo());
  CHECK(s.turn().pose() == two);  // (not at once)
  s.d.advance(0.15);
  const float pitch = s.turn().pose().pitch;
  CHECK(pitch < two.pitch);
  CHECK(pitch > one.pitch);
  REQUIRE(s.undo());
  CHECK(std::fabs(s.turn().pose().pitch - pitch) < 1.0f);  // (from there)
  float yaw = s.turn().pose().yaw;
  for (int i = 0; i < 60; ++i) {
    s.d.advance(1.0 / 60.0);
    CHECK(std::fabs(s.turn().pose().yaw - yaw) < 4.0f);
    yaw = s.turn().pose().yaw;
  }
  CHECK(s.turn().pose() == home);
  REQUIRE(s.redo());
  REQUIRE(s.redo());
  s.rest();
  CHECK(s.turn().pose() == two);
  // The hand takes it on the way: it is the hand's from there on, and what it did is one step.
  REQUIRE(s.undo());
  s.d.advance(0.1);
  s.turnBy(10.0, 0.0);
  s.rest();
  REQUIRE(s.undo());
  s.rest();
  CHECK(s.turn().pose() == one);
  // The flat picture's time as well.
  s.to("flat");
  s.rest();
  const double was = s.w->print().originTick();
  s.d.drag(s.plot(), s.plot(-200.0f, 0.0f), 6, mod::kNone, PointerButton::Middle);
  s.rest();
  const double there = s.w->print().originTick();
  REQUIRE(there > was);
  REQUIRE(s.undo());
  s.d.advance(0.1);
  CHECK(s.w->print().originTick() < there);
  CHECK(s.w->print().originTick() > was);
  s.rest();
  CHECK(s.w->print().originTick() == was);
}

TEST_CASE("view undo, Visualizer: strokes and lines among the turns, in their order; nothing unsaved by a turn; the focus elsewhere") {
  Undo s;
  s.alone("Pad");
  s.w->tools().setMode(PlotMode::EqBrush);
  s.brushOf(18.0, 24.0, 0.3);
  s.brush().turnMs = 1e-4;  // (they take a while to be found)
  const auto stroke = [&](double bar, double hz) { s.d.drag(s.flatAt(bar * static_cast<double>(vtest::kBar), hz), s.flatAt((bar + 1.0) * static_cast<double>(vtest::kBar), hz), 6); };
  const auto wheel = [&](float by) { s.d.advance(0.5), (void)s.d.wheel(s.plot(), by, 0.0f, mod::kCtrl), s.d.advance(0.5); };
  const double zoom0 = s.w->print().place().pxPerTick;
  stroke(6.0, 500.0);
  REQUIRE(s.brush().waiting() == 1);
  (void)s.d.wheel(s.plot(), 1.0f, 0.0f, mod::kCtrl);
  REQUIRE(s.brush().waiting() == 1);
  const double zoom1 = s.w->print().place().pxPerTick;
  REQUIRE(zoom1 != zoom0);
  stroke(8.0, 2000.0);
  REQUIRE(s.brush().waiting() == 2);
  // The newest is the stroke that waits; then the zoom; then the first stroke, wherever it has got to.
  CHECK(s.ctx.undoLabel() == "EQ Brush");
  REQUIRE(s.undo());
  CHECK(s.brush().waiting() == 1);
  CHECK(s.w->print().place().pxPerTick == zoom1);
  s.landed();
  REQUIRE(s.strokesOf("Pad").size() == 1);
  CHECK(s.ctx.undoLabel() == "Zoom View");
  REQUIRE(s.undo());
  CHECK(s.w->print().place().pxPerTick == zoom0);
  CHECK(s.strokesOf("Pad").size() == 1);
  CHECK(s.ctx.undoLabel() == s.ctx.store().undoLabel());
  REQUIRE(s.undo());
  CHECK(s.strokesOf("Pad").empty());
  REQUIRE(s.redo());
  CHECK(s.strokesOf("Pad").size() == 1);
  CHECK(s.w->print().place().pxPerTick == zoom0);
  REQUIRE(s.redo());
  CHECK(s.w->print().place().pxPerTick == zoom1);

  // In the middle of a stroke nothing is taken back.
  const doc::Snapshot was = s.ctx.doc();
  s.d.down(s.flatAt(6.0 * static_cast<double>(vtest::kBar), 1000.0));
  s.d.move(s.flatAt(7.0 * static_cast<double>(vtest::kBar), 1000.0));
  CHECK_FALSE(s.undo());
  CHECK(s.ctx.doc() == was);
  CHECK(s.w->print().place().pxPerTick == zoom1);
  s.d.press("Escape");
  s.d.up(s.flatAt(7.0 * static_cast<double>(vtest::kBar), 1000.0));

  const std::string dir = test::tempDir("view_undo_strokes");
  REQUIRE(s.ctx.saveProjectAs(dir).ok());
  wheel(1.0f);
  CHECK_FALSE(s.ctx.dirty());
  REQUIRE(s.undo());
  CHECK_FALSE(s.ctx.dirty());
  wheel(1.0f);
  // With the arrangement in hand it is the document's: the turn stays.
  auto& other = s.d.tree().root()->add<Widget>("arrangement");
  other.setFocusable(true), other.setHittable(false);
  s.d.tree().setFocus(&other);
  const double zoom2 = s.w->print().place().pxPerTick;
  CHECK(s.ctx.undoLabel() == s.ctx.store().undoLabel());
  REQUIRE(s.undo());
  CHECK(s.strokesOf("Pad").empty());
  CHECK(s.w->print().place().pxPerTick == zoom2);
  // … and back in the window what is left of its own, not the stroke again.
  s.d.tree().setFocus(&s.w->print());
  REQUIRE(s.w->steps().undoes());
  REQUIRE(s.undo());
  CHECK(s.w->print().place().pxPerTick == zoom1);
}

TEST_CASE("view undo, Visualizer: while the song plays: the page is no step, Space neither, and the zoom goes back about the playhead") {
  Undo s;
  s.bars(*s.w, 4.0, 8.0);
  s.d.tree().setFocus(&s.w->print());
  const size_t n = s.w->steps().size();
  REQUIRE(s.d.press("Space") == KeyResult::Action);
  CHECK(s.w->steps().size() == n);
  s.d.press("Space");
  for (int i = 0; i < 3; ++i) (void)s.d.wheel(s.plot(), 1.0f, 0.0f, mod::kCtrl), s.d.advance(0.05);
  CHECK(s.w->steps().size() == n + 1);
}

TEST_CASE("view undo, Visualizer: with its window they are gone, and a new one begins without") {
  Undo s;
  s.to("turned");
  REQUIRE(s.w->steps().size() == 1);
  REQUIRE(s.ctx.canUndo());
  toggleVisualizer(*s.from, s.ctx);
  s.d.advance(0.1);
  const size_t edits = s.ctx.store().history().cursor();
  CHECK(s.ctx.undoLabel() == s.ctx.store().undoLabel());
  toggleVisualizer(*s.from, s.ctx);
  s.w = findVisualizer(*s.from);
  REQUIRE(s.w != nullptr);
  s.d.advance(0.1);
  CHECK(s.w->steps().size() == 0);
  s.d.tree().setFocus(&s.w->print());
  CHECK_FALSE(s.w->steps().undoes());
  CHECK(s.ctx.store().history().cursor() == edits);
  s.ctx.newProject();
  CHECK(s.w->steps().size() == 0);
}

TEST_CASE("view undo, Visualizer: the Edit menu says what it would take back, and does") {
  FakeTransport transport;
  ViewContext ctx{transport};
  vtest::TestVisualizerPort port;
  ctx.setVisualizerPort(&port);
  TestDriver d{1280, 800};
  auto shell = Shell::create(d.tree(), ctx);
  REQUIRE(shell.ok());
  REQUIRE(ctx.store().dispatch(doc::SetTrackVolume{ctx.doc()->master->id, -3.0f}).ok());
  toggleVisualizer((*shell)->overlay(), ctx);
  VisualizerWindow* w = findVisualizer((*shell)->overlay());
  REQUIRE(w != nullptr);
  d.advance(0.1);
  auto* bar = dynamic_cast<shell::MenuBar*>(d.find("main/menu-bar"));
  REQUIRE(bar != nullptr);
  const auto choose = [&](const std::string& label) {
    d.click(vtest::centre(bar->titleRect(1)));
    d.advance(0.05);
    auto* m = dynamic_cast<Menu*>((*shell)->overlay().top());
    REQUIRE(m != nullptr);
    std::string all;
    for (size_t i = 0; i < 2; ++i) all += m->items()[i].label + "|";
    CAPTURE(all);
    for (int32_t i = 0; i < 2; ++i)
      if (m->items()[static_cast<size_t>(i)].label == label) {
        CHECK(m->items()[static_cast<size_t>(i)].enabled);
        d.click(vtest::centre(m->itemRect(i)));
        CHECK_FALSE((*shell)->overlay().isOpen(*m));  // (one that cannot be chosen leaves it open)
        d.advance(0.6);
        return;
      }
    FAIL("no " << label);
  };
  // (it opens beside whoever has the focus: with that elsewhere it is the document's)
  const Vec2 at = vtest::centre(w->print().plotRect());
  const auto turnIt = [&] {
    d.drag(at, {at.x + 60.0f, at.y - 60.0f}, 6, mod::kNone, PointerButton::Right);
    d.advance(0.6);
    REQUIRE(w->turn().mode() == TurnMode::Turned);
  };
  turnIt();
  choose("Undo Turn View");
  CHECK(w->turn().mode() == TurnMode::Flat);
  CHECK(ctx.status() == "Undo Turn View");
  CHECK(ctx.doc()->master->mixer.volumeDb == -3.0f);
  choose("Redo Turn View");
  CHECK(w->turn().mode() == TurnMode::Turned);
  choose("Undo Turn View");
  choose("Undo Set Volume");
  CHECK(ctx.doc()->master->mixer.volumeDb == 0.0f);
  // Neither is greyed because the document has nothing to give: the first Redo above had none of its, and here is no Undo.
  REQUIRE_FALSE(ctx.store().canUndo());
  turnIt();
  choose("Undo Turn View");
  CHECK(w->turn().mode() == TurnMode::Flat);
  d.tree().setRoot(std::make_unique<Widget>());
}

// What is typed somewhere becomes an edit when the menu bar is pressed: the menu is about what there is then.
TEST_CASE("view undo: the Edit menu names what was being typed when it was opened") {
  FakeTransport transport;
  ViewContext ctx{transport};
  TestDriver d{1280, 800};
  auto shell = Shell::create(d.tree(), ctx);
  REQUIRE(shell.ok());
  auto* bar = dynamic_cast<shell::MenuBar*>(d.find("main/menu-bar"));
  REQUIRE(bar != nullptr);
  auto& view = bar->parent()->add<Widget>("chain-view");  // (what Edit takes for the Device view)
  view.setFocusable(true);
  view.setSize(Length::fixed(50), Length::fixed(20));
  auto* field = &view.add<TextEdit>("field", "0");
  bool goes = false;  // … as a field that is there for one edit
  std::unique_ptr<Widget> gone;
  field->onCommit = [&](const std::string& s) { REQUIRE(ctx.store().dispatch(doc::SetTrackVolume{ctx.doc()->master->id, std::strtof(s.c_str(), nullptr)}).ok()); };
  field->onBlur = [&] {
    if (goes) gone = view.removeChild(*field);
  };
  d.tree().layoutNow();
  float db = 0.0f;
  for (const bool byKey : {false, true}) {
    CAPTURE(byKey);
    goes = byKey;
    d.tree().setFocus(field);
    field->buffer().selectAll();
    REQUIRE(d.type(byKey ? "-6" : "-4"));
    REQUIRE(ctx.doc()->master->mixer.volumeDb == db);
    if (byKey) REQUIRE(bar->openFromKeyboard(1) != nullptr);
    else d.click(vtest::centre(bar->titleRect(1)));
    d.advance(0.05);
    auto* m = dynamic_cast<Menu*>((*shell)->overlay().top());
    REQUIRE(m != nullptr);
    CHECK(ctx.doc()->master->mixer.volumeDb == (byKey ? -6.0f : -4.0f));
    CHECK(m->items()[0].label == "Undo Set Volume");
    CHECK(m->items()[0].enabled);
    const auto cut = std::find_if(m->items().begin(), m->items().end(), [](const MenuItem& i) { return i.label == "Cut"; });
    REQUIRE(cut != m->items().end());
    CHECK(cut->action == "device.cut");
    d.click(vtest::centre(m->itemRect(0)));
    d.advance(0.05);
    CHECK(ctx.doc()->master->mixer.volumeDb == db);
    CHECK(d.tree().focus() == (byKey ? &view : static_cast<Widget*>(field)));
    if (!byKey) field->setText("0");
  }
  d.tree().setRoot(std::make_unique<Widget>());
}

// Hands on the camera, the time, the highlight, the switches, the names, the brush, and edits from elsewhere, in any order; now and then some are
// taken back and brought again. What was there n steps before is known: a list of looks and documents, by step.
TEST_CASE("view undo, Visualizer: random steps: after n undos the view and the document are exactly those of n steps before") {
  const auto env = [](const char* n, int d) { const char* v = std::getenv(n); return v != nullptr ? std::atoi(v) : d; };
  const int rounds = env("PQ_UNDO_ROUNDS", 2), from = env("PQ_UNDO_SEED", 1);
  for (int round = from; round < from + rounds; ++round) {
    CAPTURE(round);
    Undo s;
    std::mt19937 rng(static_cast<uint32_t>(round));
    const auto of = [&](size_t n) { return static_cast<size_t>(rng() % n); };
    const auto some = [&](double a, double b) { return a + (b - a) * static_cast<double>(rng() % 1000) / 999.0; };
    s.alone("Pad");
    s.brushOf(12.0, 30.0, 0.4);
    s.rest();
    s.d.click(s.plot());  // (the focus)
    s.rest();
    struct At {
      Undo::Look look;
      doc::Snapshot doc;
    };
    std::vector<At> was{{s.look(), s.ctx.doc()}};
    size_t cursor = 0;
    std::string log;
    // `is`: all of it as at step `cursor`. Edits do not come back pointer by pointer in the views; the document's do.
    const auto check = [&] {
      s.rest();
      const Undo::Look l = s.look();
      const Undo::Look& k = was[cursor].look;
      CHECK(l.turn.mode == k.turn.mode);
      CHECK(l.turn == k.turn);
      CHECK(l.origin == k.origin);
      CHECK(l.pxPerTick == k.pxPerTick);
      CHECK(l.row0 == k.row0);
      CHECK(l.row1 == k.row1);
      CHECK(l.song == k.song);
      CHECK(l.on == k.on);
      CHECK(l.start == k.start);
      CHECK(l.marks == k.marks);
      CHECK(l.lines == k.lines);
      CHECK(l.drawn == k.drawn);
      CHECK(l.names == k.names);
      CHECK(s.ctx.doc() == was[cursor].doc);
    };
    for (int i = 0; i < 60; ++i) {
      const size_t what = of(18);
      log += " " + std::to_string(what);
      CAPTURE(log);
      const auto count = [&] { return s.w->steps().cursor() + s.ctx.store().history().cursor(); };
      const size_t steps = count();
      const IRect r = s.w->print().plotRect();
      const Vec2 a{static_cast<float>(some(r.x + 0.15 * r.w, r.x + 0.85 * r.w)), static_cast<float>(some(r.y + 0.3 * r.h, r.y + 0.8 * r.h))};
      const Vec2 b{static_cast<float>(some(r.x + 0.15 * r.w, r.x + 0.85 * r.w)), static_cast<float>(some(r.y + 0.3 * r.h, r.y + 0.8 * r.h))};
      if (what < 5) {  // back, and maybe again
        const size_t back = of(6);
        for (size_t k = 0; k < back && cursor > 0; ++k) {
          REQUIRE(s.undo());
          --cursor;
          if (of(2) == 0) s.d.advance(some(0.0, 0.3));
        }
        check();
        const size_t again = of(back + 2);
        for (size_t k = 0; k < again && cursor + 1 < was.size(); ++k) {
          REQUIRE(s.redo());
          ++cursor;
        }
        check();
        continue;
      }
      switch (what) {
        case 5: s.press("flat"); break;
        case 6: s.press("turned"); break;
        case 7: s.press("front"); break;
        case 8: s.d.drag(a, b, 5, mod::kNone, PointerButton::Right); break;
        case 9: s.d.drag(a, b, 5, mod::kNone, PointerButton::Middle); break;
        case 10: {
          const float notch = of(2) == 0 ? 1.0f : -1.0f;
          const Mods with = of(2) == 0 ? mod::kCtrl : mod::kNone;
          for (size_t n = 1 + of(4); n > 0; --n) (void)s.d.wheel(a, notch, 0.0f, with);
          break;
        }
        case 11: s.d.drag(a, b, 5, mod::kShift); break;
        case 12: {
          const char* name = std::array{"eq-plane", "marks", "ahead", "summed", "after", "Lines"}[of(6)];
          if (name == std::string("Lines")) {
            s.markMenu(name);
            break;
          }
          if (name != std::string("ahead") || s.turn().mode() == TurnMode::Turned) s.press(name);  // (it is seen there alone)
          break;
        }
        case 13: REQUIRE(s.ctx.store().dispatch(doc::SetTrackVolume{s.bass, static_cast<float>(some(-20.0, 0.0))}).ok()); break;
        case 14:
          s.w->tools().setMode(PlotMode::EqBrush);
          s.d.drag(a, b, 5);
          s.landed();
          s.w->tools().setMode(PlotMode::Find);
          break;
        case 15: (void)s.bell("Bass", some(200.0, 2000.0), some(-9.0, 9.0)); break;
        case 16: {  // whose sound is seen
          const size_t n = of(s.w->legend().items().size());
          s.d.click(vtest::centre(s.w->legend().itemRect(n)));
          break;
        }
        case 17:
          if (!s.w->back().backRect().empty()) s.d.click(vtest::centre(s.w->back().backRect()));
          break;
        default: break;
      }
      s.rest();
      const Undo::Look l = s.look();
      const bool same = l == was[cursor].look && s.ctx.doc() == was[cursor].doc;
      CAPTURE(std::string(s.ctx.undoLabel()));
      REQUIRE(count() == steps + (same ? 0 : 1));
      if (same) continue;
      was.resize(cursor + 1);
      was.push_back({l, s.ctx.doc()});
      ++cursor;
    }
    while (cursor > 0) {
      REQUIRE(s.undo());
      --cursor;
      check();
    }
  }
}
