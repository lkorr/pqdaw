// KB.2 (user 2026-12-05: "when you click on a vst within the circuit … we still have control over the keyboard; right
// now clicking on it loses control of the keyboard"): a click into a plugin's node editor leaves the keys with the app
// (the computer MIDI keyboard, bindings); the editor gets only the keys nothing in the app used. The title strip's keys
// button gives the editor every key and typed text (a preset name) until it is pressed again, Esc, or a press
// elsewhere. Real dispatch (TestDriver events into the shell) with a stand-in editor host that records what reaches it.
#include <doctest/doctest.h>

#include <map>
#include <string>
#include <vector>

#include "lanes_face_fixture.h"
#include "pq/document/commands.h"
#include "pq/document/plugin_devices.h"
#include "pq/views/browser/demo_index.h"
#include "pq/views/computer_keyboard.h"
#include "pq/views/plugin_editors.h"
#include "pq/document/edit_devices.h"

using namespace lanes_face_fixture;
namespace m = pq::views::project_patch::metrics;

namespace {

class KeyEditors final : public PluginEditors {
public:
  explicit KeyEditors(ViewContext& ctx) : ctx_(ctx) {}
  std::vector<Key> downs;     // keys delivered (presses)
  std::string typed;          // text delivered
  std::vector<bool> focuses;  // focus(on) calls: the editor has every key / not
  std::vector<Pointer> pointers;  // presses, drags and releases delivered (not the hover)
  bool held = false;
  bool hasEditor(doc::DeviceId) override { return true; }
  void setMode(doc::DeviceId d, doc::PluginEditorMode md) override { ctx_.store().view().pluginEditors[d.value].mode = md; }
  bool windowOnly(doc::DeviceId) override { return false; }
  void setWindowOnly(doc::DeviceId, bool) override {}
  std::optional<Vec2> nodeSize(doc::DeviceId d) override {
    if (ctx_.store().view().editorMode(d.value) != doc::PluginEditorMode::Node) return std::nullopt;
    return Vec2{240.0f, 150.0f};
  }
  void setLayoutListener(const void* key, std::function<void()> fn) override {
    if (fn) listeners[key] = std::move(fn);
    else listeners.erase(key);
  }
  void relayout() {
    for (auto& [k, fn] : listeners) fn();
  }
  std::map<const void*, std::function<void()>> listeners;
  std::optional<Picture> picture(doc::DeviceId, TexturePool&) override { return std::nullopt; }
  void setShown(doc::DeviceId, bool) override {}
  void setPlacement(doc::DeviceId, Rect) override {}
  void setFrameListener(doc::DeviceId, const void*, std::function<void()>) override {}
  bool framePending(doc::DeviceId) override { return false; }
  bool pointer(doc::DeviceId, const Pointer& p) override {
    if (p.kind == Pointer::Kind::Down) held = true;
    if (held) pointers.push_back(p);
    if (p.kind == Pointer::Kind::Up) held = false;
    return held;
  }
  Cursor cursor(doc::DeviceId) override { return Cursor::Arrow; }
  bool key(doc::DeviceId, const KeyEvent& e) override {
    if (e.down) downs.push_back(e.key);
    return true;
  }
  bool text(doc::DeviceId, std::string_view utf8) override {
    typed += utf8;
    return true;
  }
  void focus(doc::DeviceId, bool on) override { focuses.push_back(on); }
  void zoomSettled(doc::DeviceId, float) override {}
  Vec2 resize(doc::DeviceId, Vec2 world, bool) override { return world; }
  bool canResize(doc::DeviceId) override { return false; }
  bool got(Key k) const { return std::find(downs.begin(), downs.end(), k) != downs.end(); }

private:
  ViewContext& ctx_;
};

struct Rig {
  Ui u;
  KeyEditors eds{u.ctx};
  doc::DeviceId fx;
  Rig() {
    u.ctx.setPluginEditors(&eds);
    doc::PluginRef ref;
    for (const doc::PluginRef& r : demoPluginCatalog())
      if (r.name == "Tape Echo") ref = r;
    REQUIRE(!ref.uid.empty());
    doc::DocumentStore& st = u.ctx.store();
    auto e = doc::ops::addPluginDevice(*st.current(), st.ids(), u.track, ref, false, doc::kAppend);
    REQUIRE_MESSAGE(e.ok(), (e.ok() ? std::string() : e.error().message));
    REQUIRE(st.dispatch(e->command).ok());
    fx = e->devices.at(0);
    st.view().pluginEditors[fx.value].mode = doc::PluginEditorMode::Node;
    eds.relayout();
    u.d.step();
    u.frame();
    u.d.step();
    REQUIRE(u.node(fx).editor);
  }
  ~Rig() { u.ctx.setPluginEditors(nullptr); }
  float blockW() const { return u.node(fx).w / u.node(fx).scale; }
  Vec2 editorAt(float x, float y) const { return u.at(fx, {x, m::kEditorTitleH + y}); }
  Vec2 keysButton() const { return u.at(fx, {blockW() - 46.0f, 10.0f}); }  // third from the right: keys, pop-out, close
  void press(Key k) {
    u.d.keyDown(k);
    u.d.keyUp(k);
    u.d.step();
  }
};

}  // namespace

TEST_CASE("KB.2 node editor: clicked into, the app keeps the keys (computer keyboard) and the editor gets what the app left") {
  Rig r;
  ComputerKeyboard& kb = r.u.ctx.computerKeyboard();
  kb.setActive(true);
  r.u.d.click(r.editorAt(100.0f, 70.0f));
  r.u.d.step();
  CHECK(r.eds.focuses.empty());  // (a click alone does not give the editor every key)
  // A computer-keyboard note key: the app's (a note held while it is down), not the editor's.
  r.u.d.keyDown(static_cast<Key>('a'));
  CHECK(kb.heldKeys() == 1);
  r.u.d.keyUp(static_cast<Key>('a'));
  CHECK(kb.heldKeys() == 0);
  CHECK_FALSE(r.eds.got(static_cast<Key>('a')));
  // A key nothing in the app uses: the editor's.
  r.press(key::kInsert);
  CHECK(r.eds.got(key::kInsert));
  CHECK_FALSE(r.u.view().canvas().acceptsTextInput());  // no text field: the app's keys stay keys
}

TEST_CASE("KB.2 node editor: the keys button gives the editor every key and text until pressed again, Esc or a press elsewhere") {
  Rig r;
  ComputerKeyboard& kb = r.u.ctx.computerKeyboard();
  kb.setActive(true);
  r.u.d.click(r.keysButton());
  r.u.d.step();
  REQUIRE(r.eds.focuses.size() == 1);
  CHECK(r.eds.focuses.back());
  CHECK(r.u.view().canvas().acceptsTextInput());
  r.u.d.keyDown(static_cast<Key>('a'));
  CHECK(kb.heldKeys() == 0);  // typing into the editor plays no note
  r.u.d.keyUp(static_cast<Key>('a'));
  CHECK(r.eds.got(static_cast<Key>('a')));
  CHECK(r.u.d.type("x"));
  CHECK(r.eds.typed == "x");

  // Esc gives the keys back: a note key is the app's again.
  r.press(key::kEscape);
  REQUIRE(r.eds.focuses.size() == 2);
  CHECK_FALSE(r.eds.focuses.back());
  CHECK_FALSE(r.u.view().canvas().acceptsTextInput());
  r.eds.downs.clear();
  r.u.d.keyDown(static_cast<Key>('a'));
  CHECK(kb.heldKeys() == 1);
  r.u.d.keyUp(static_cast<Key>('a'));
  CHECK_FALSE(r.eds.got(static_cast<Key>('a')));

  // The button toggles; a press elsewhere (empty canvas) also gives the keys back.
  r.u.d.click(r.keysButton());
  r.u.d.step();
  CHECK(r.eds.focuses.back());
  r.u.d.click(r.keysButton());
  r.u.d.step();
  CHECK_FALSE(r.eds.focuses.back());
  r.u.d.click(r.keysButton());
  r.u.d.step();
  REQUIRE(r.eds.focuses.back());
  const Node& n = r.u.node(r.fx);
  r.u.d.click(r.u.view().canvas().toDevice({n.x + n.w + 80.0f, n.y + n.h}));  // (the track's empty canvas)
  r.u.d.step();
  CHECK_FALSE(r.eds.focuses.back());
  CHECK_FALSE(r.u.view().canvas().acceptsTextInput());
}

// BR23.A (ticket 2026-12-22_19-53-01): Alt+click and Alt+drag are hotkeys of many plugins.
TEST_CASE("node editor (BR23.A): Alt+click and Alt+drag in the editor are the plugin's; the header still moves the block") {
  Rig r;
  using PK = PluginEditors::Pointer::Kind;
  auto& canvas = r.u.view().canvas();
  const auto view0 = canvas.toWorld({0.0f, 0.0f});
  const size_t h0 = r.u.ctx.store().history().cursor();
  const float x0 = r.u.node(r.fx).x, y0 = r.u.node(r.fx).y;
  const auto still = [&] {
    const auto v = canvas.toWorld({0.0f, 0.0f});
    return v.x == view0.x && v.y == view0.y && r.u.node(r.fx).x == x0 && r.u.node(r.fx).y == y0 && r.u.ctx.store().history().cursor() == h0;
  };
  for (const PointerButton b : {PointerButton::Left, PointerButton::Right}) {
    CAPTURE(static_cast<int>(b));
    r.eds.pointers.clear();
    r.u.d.click(r.editorAt(100.0f, 70.0f), mod::kAlt, b);
    r.u.d.step();
    REQUIRE(r.eds.pointers.size() >= 2);
    CHECK(r.eds.pointers.front().kind == PK::Down);
    CHECK(r.eds.pointers.front().button == b);
    CHECK((r.eds.pointers.front().mods & mod::kAlt) != 0);
    CHECK(r.eds.pointers.front().at.x == doctest::Approx(100.0f).epsilon(0.02));
    CHECK(r.eds.pointers.back().kind == PK::Up);
    CHECK(still());
  }
  // A drag, also past the editor's edge: every move is the plugin's until the release.
  r.eds.pointers.clear();
  r.u.d.drag(r.editorAt(100.0f, 70.0f), r.editorAt(400.0f, 20.0f), 6, mod::kAlt);
  r.u.d.step();
  REQUIRE(r.eds.pointers.size() >= 4);
  CHECK(r.eds.pointers.front().kind == PK::Down);
  CHECK(r.eds.pointers[1].kind == PK::Move);
  CHECK((r.eds.pointers[1].mods & mod::kAlt) != 0);
  CHECK(r.eds.pointers.back().kind == PK::Up);
  CHECK(still());
  // Alt on the header: the circuit's pan, as on any block; nothing for the plugin.
  r.eds.pointers.clear();
  const Vec2 title = r.u.at(r.fx, {30.0f, 10.0f});
  r.u.d.drag(title, {title.x + 40.0f, title.y + 10.0f}, 6, mod::kAlt);
  r.u.d.step();
  CHECK(r.eds.pointers.empty());
  CHECK(canvas.toWorld({0.0f, 0.0f}).x != doctest::Approx(view0.x));
  // Without it: the header moves the block.
  const Vec2 grab = r.u.at(r.fx, {30.0f, 10.0f});
  r.u.d.drag(grab, {grab.x + 60.0f, grab.y + 40.0f}, 6);
  r.u.d.step();
  CHECK(r.eds.pointers.empty());
  CHECK((r.u.node(r.fx).x != x0 || r.u.node(r.fx).y != y0));
}
