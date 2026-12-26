// PB.5 (user 2026-12-05: "the sizing of the wider module adjusts when i zoom in or out, it should stay consistent and i
// should be the one to resize it"): a plugin's NODE EDITOR is sized like every block — in world units, so it scales with
// the zoom and nothing else changes it. Its size is the editor's own unless the user dragged the corner grip (any
// editor: a resizable one is asked, the others keep their aspect and are scaled): Device::editorW / H, one undo step,
// saved. The picture fills the node; pointer points reach the editor in its own units. Real dispatch (TestDriver pointer
// events into the shell) with a stand-in editor host whose editor has a fixed size and records the pointer events.
#include <doctest/doctest.h>

#include <map>
#include <set>
#include <string>
#include <vector>

#include "lanes_face_fixture.h"
#include "pq/document/commands.h"
#include "pq/document/plugin_devices.h"
#include "pq/document/serialize.h"
#include "pq/views/browser/demo_index.h"
#include "pq/views/plugin_editors.h"
#include "pq/document/edit_devices.h"
#include "../project_text.h"

using namespace lanes_face_fixture;
namespace m = pq::views::project_patch::metrics;

namespace {

// A node editor of a fixed kOwn size (cannot resize: its picture is scaled), in Node mode; pointer events recorded.
class FixedEditors final : public PluginEditors {
public:
  static constexpr Vec2 kOwn{240.0f, 150.0f};
  explicit FixedEditors(ViewContext& ctx) : ctx_(ctx) {}
  std::vector<Pointer> got;
  std::vector<float> zooms;
  bool resizable = false;
  Vec2 own = kOwn;
  bool hasEditor(doc::DeviceId) override { return true; }
  void setMode(doc::DeviceId d, doc::PluginEditorMode md) override { ctx_.store().view().pluginEditors[d.value].mode = md; }
  bool windowOnly(doc::DeviceId) override { return false; }
  void setWindowOnly(doc::DeviceId, bool) override {}
  std::optional<Vec2> nodeSize(doc::DeviceId d) override {
    if (ctx_.store().view().editorMode(d.value) != doc::PluginEditorMode::Node) return std::nullopt;
    return own;
  }
  void setLayoutListener(const void* key, std::function<void()> fn) override {
    if (fn) listeners[key] = std::move(fn);
    else listeners.erase(key);
  }
  void relayout() {  // (as the app's host when a node opens)
    for (auto& [k, fn] : listeners) fn();
  }
  std::map<const void*, std::function<void()>> listeners;
  std::optional<Picture> picture(doc::DeviceId, TexturePool&) override { return std::nullopt; }
  void setShown(doc::DeviceId, bool on) override { shown = on; }
  bool shown = false;
  void setMoving(const void* key, bool on) override {
    if (on) CHECK(moving.insert(key).second);  // (told once)
    else moving.erase(key);
  }
  std::set<const void*> moving;
  void setPlacement(doc::DeviceId, Rect) override {}
  void setFrameListener(doc::DeviceId, const void*, std::function<void()>) override {}
  bool framePending(doc::DeviceId) override { return false; }
  bool pointer(doc::DeviceId, const Pointer& p) override {
    got.push_back(p);
    return true;
  }
  Cursor cursor(doc::DeviceId) override { return Cursor::Arrow; }
  bool key(doc::DeviceId, const KeyEvent&) override { return false; }
  bool text(doc::DeviceId, std::string_view) override { return false; }
  void focus(doc::DeviceId, bool) override {}
  void zoomSettled(doc::DeviceId, float z) override { zooms.push_back(z); }
  Vec2 resize(doc::DeviceId, Vec2 world, bool) override {
    if (!resizable) return world;
    own = {std::max(world.x, 100.0f), std::max(world.y, 80.0f)};  // (its constraints win)
    return own;
  }
  bool canResize(doc::DeviceId) override { return resizable; }

private:
  ViewContext& ctx_;
};

struct Rig {
  Ui u;
  FixedEditors eds{u.ctx};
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
  }
  ~Rig() { u.ctx.setPluginEditors(nullptr); }
  const Node& node() const { return u.node(fx); }
  const doc::Device& device() const { return *doc::findDevice(*u.ctx.doc(), fx).device; }
  // Zoom `z` with the block at the canvas's top-left + 40 px.
  void zoom(double z) {
    circuit::CircuitCanvas::View v;
    v.zoom = z;
    v.x = node().x - 40.0 / z;
    v.y = node().y - 40.0 / z;
    u.view().canvas().setView(v);
    u.d.tree().layoutNow();
    u.d.step();
    u.d.advance(0.5);  // (the zoom settles: the faces prepare at it)
    u.d.step();
  }
  // The block's size in device px.
  Vec2 devSize() const {
    const Node& n = node();
    const Vec2 a = u.view().canvas().toDevice({n.x, n.y}), b = u.view().canvas().toDevice({n.x + n.w, n.y + n.h});
    return {b.x - a.x, b.y - a.y};
  }
  // A point of the editor area (its node units from its top-left) in device px.
  Vec2 editorAt(float x, float y) const { return u.at(fx, {x, m::kEditorTitleH + y}); }
  Vec2 grip() const { return u.at(fx, {node().w / node().scale - 3.0f, node().h / node().scale - 3.0f}); }
};

}  // namespace

TEST_CASE("IS.9 node editor: the host is told while the canvas zooms, and that it stands; also when the view goes in between") {
  FixedEditors* eds = nullptr;
  Rig r;
  eds = &r.eds;
  r.zoom(1.0);
  CHECK(eds->moving.empty());
  circuit::CircuitCanvas& c = r.u.view().canvas();
  circuit::CircuitCanvas::View v = c.view();
  v.x += 500.0;  // (a pan is no zoom)
  c.setView(v);
  CHECK(eds->moving.empty());
  for (int i = 0; i < 20; ++i) {  // 0.33 s of zoom, longer than it takes to stand
    v.zoom *= 0.97;
    c.setView(v);
    r.u.d.advance(1.0 / 60.0);
    r.u.d.step();
    CHECK(eds->moving.size() == 1);
  }
  r.u.d.advance(0.5);
  r.u.d.step();
  CHECK(eds->moving.empty());
  v.zoom *= 0.9;
  c.setView(v);
  CHECK(eds->moving.size() == 1);
  r.u.d.tree().setRoot(std::make_unique<Widget>());
  CHECK(eds->moving.empty());
}

TEST_CASE("PB.5 node editor: its size is in world units — a zoom scales it like any block and never changes it") {
  Rig r;
  REQUIRE(r.node().editor);
  CHECK(r.node().editorW == doctest::Approx(FixedEditors::kOwn.x));
  CHECK(r.node().editorH == doctest::Approx(FixedEditors::kOwn.y));
  const float w = r.node().w, h = r.node().h;
  r.zoom(1.0);
  const Vec2 at1 = r.devSize();
  for (double z : {0.5, 2.0, 1.0, 0.25, 3.0}) {
    CAPTURE(z);
    r.zoom(z);
    CHECK(r.node().w == doctest::Approx(w));  // the same block in world units
    CHECK(r.node().h == doctest::Approx(h));
    const Vec2 s = r.devSize();
    CHECK(s.x == doctest::Approx(at1.x * z).epsilon(0.01));  // drawn at the zoom, as every block
    CHECK(s.y == doctest::Approx(at1.y * z).epsilon(0.01));
  }
  CHECK_FALSE(r.eds.zooms.empty());  // (the face still tells the host the zoom: a sharper picture)
}

TEST_CASE("PB.5 node editor: the corner grip resizes any editor (aspect kept when it cannot resize), one undo step, saved; the zoom keeps that size; points map through it") {
  Rig r;
  r.zoom(1.0);
  REQUIRE_FALSE(r.eds.canResize(r.fx));
  // The grip is there for an editor that cannot resize itself, with its hover text.
  r.u.d.move(r.grip());
  r.u.d.step();
  CHECK(std::string(r.u.view().canvas().info().body).find("resize") != std::string::npos);
  const size_t before = r.u.history();
  // Drag it 120 px right and 30 down at zoom 1: the editor keeps its aspect (the larger ratio: 360 / 240 = 1.5).
  const Vec2 g = r.grip();
  r.u.d.drag(g, {g.x + 120.0f, g.y + 30.0f}, 6);
  r.u.d.step();
  CHECK(r.u.history() == before + 1);  // one undo step for the whole drag
  CHECK(r.device().editorW == doctest::Approx(360.0f));
  CHECK(r.device().editorH == doctest::Approx(225.0f));
  r.u.view().sync();
  r.u.d.tree().layoutNow();
  CHECK(r.node().editorW == doctest::Approx(360.0f));
  CHECK(r.node().editorH == doctest::Approx(225.0f));
  // Zooms keep it.
  for (double z : {0.5, 2.0}) {
    r.zoom(z);
    CHECK(r.node().editorW == doctest::Approx(360.0f));
  }
  r.zoom(1.0);
  // A press at the node's centre reaches the editor at ITS centre (its own 240 x 150 units, the picture scaled 1.5x).
  r.eds.got.clear();
  r.u.d.click(r.editorAt(180.0f, 112.5f));
  r.u.d.step();
  bool down = false;
  for (const auto& p : r.eds.got)
    if (p.kind == PluginEditors::Pointer::Kind::Down) {
      down = true;
      CHECK(p.at.x == doctest::Approx(120.0f).epsilon(0.02));
      CHECK(p.at.y == doctest::Approx(75.0f).epsilon(0.02));
    }
  CHECK(down);
  // Saved with the project.
  {
    auto text = pq::test::spaced(doc::serializeProject(*r.u.ctx.doc()));
    REQUIRE(text.ok());
    CHECK(text->find("\"editorSize\": [360.0, 225.0]") != std::string::npos);
    auto back = doc::parseProject(*text);
    REQUIRE_MESSAGE(back.ok(), (back.ok() ? std::string() : back.error().message));
    const doc::Device* d = doc::findDevice(*back->project, r.fx).device;
    REQUIRE(d != nullptr);
    CHECK(d->editorW == doctest::Approx(360.0f));
    CHECK(d->editorH == doctest::Approx(225.0f));
  }
  // Undo: the editor's own size again; redo: the user's.
  REQUIRE(r.u.ctx.store().undo());
  r.u.view().sync();
  r.u.d.tree().layoutNow();
  CHECK(r.device().editorW == 0.0f);
  CHECK(r.node().editorW == doctest::Approx(240.0f));
  REQUIRE(r.u.ctx.store().redo());
  r.u.view().sync();
  r.u.d.tree().layoutNow();
  CHECK(r.node().editorW == doctest::Approx(360.0f));
  // A double-click on the grip gives the editor its own size back (one more undo step).
  r.u.d.doubleClick(r.grip());
  r.u.d.step();
  CHECK(r.device().editorW == 0.0f);
  r.u.view().sync();
  r.u.d.tree().layoutNow();
  CHECK(r.node().editorW == doctest::Approx(240.0f));
}

TEST_CASE("PB.5 node editor: a resizable editor is asked for the size the grip gives it; the node takes what it took") {
  Rig r;
  r.eds.resizable = true;
  r.zoom(2.0);
  const size_t before = r.u.history();
  // Drag the grip 100 device px right and 60 up at zoom 2: 240 + 50 = 290 wide, 150 - 30 = 120 high (≥ its minimum 80).
  const Vec2 g = r.grip();
  r.u.d.drag(g, {g.x + 100.0f, g.y - 60.0f}, 5);
  r.u.d.step();
  CHECK(r.u.history() == before + 1);
  CHECK(r.eds.own.x == doctest::Approx(290.0f).epsilon(0.01));
  CHECK(r.eds.own.y == doctest::Approx(120.0f).epsilon(0.01));
  CHECK(r.device().editorW == doctest::Approx(290.0f).epsilon(0.01));
  CHECK(r.device().editorH == doctest::Approx(120.0f).epsilon(0.01));
  // Its constraints win: dragged far up, it stays at its minimum height.
  const Vec2 g2 = r.grip();
  r.u.d.drag(g2, {g2.x, g2.y - 400.0f}, 5);
  r.u.d.step();
  CHECK(r.device().editorH == doctest::Approx(80.0f));
}

TEST_CASE("PB.5 document: an editor size is a plugin device's, within bounds; SetEditorSize is Meta") {
  Rig r;
  doc::DocumentStore& st = r.u.ctx.store();
  CHECK(st.dispatch(doc::SetEditorSize{r.fx, 500.0f, 300.0f}).ok());
  CHECK(r.device().editorW == 500.0f);
  CHECK_FALSE(st.dispatch(doc::SetEditorSize{r.fx, 8.0f, 300.0f}).ok());  // below kMinEditorSize
  CHECK_FALSE(st.dispatch(doc::SetEditorSize{r.fx, 500.0f, 9000.0f}).ok());  // above kMaxEditorSize
  CHECK(st.dispatch(doc::SetEditorSize{r.fx, 0.0f, 0.0f}).ok());  // the editor's own size
  CHECK(r.device().editorW == 0.0f);
  CHECK(doc::label(doc::Command{doc::SetEditorSize{r.fx, 1.0f, 1.0f}}) == "Resize Editor");
}

TEST_CASE("node editor: a block too small to read its editor in is not on screen for the editor's host") {
  Rig r;
  REQUIRE(r.u.d.enableGpu().ok());  // (the canvas makes a block's face when it paints it)
  r.zoom(1.0);
  CHECK(r.eds.shown);
  r.zoom(0.1);  // (150 units high: 15 px)
  CHECK_FALSE(r.eds.shown);
  r.zoom(0.5);
  CHECK(r.eds.shown);
}
