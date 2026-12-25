// PB.7 (docs/plans/PB.md PB.7; user 2026-12-05: "a list of every enabled/configured control should appear below the vst
// as a slider, that way the cables that modulate will connect to there"; "the last clicked vst control will be the
// active automation lane shown, then actually drawing automation populates the config sliders"): a plugin's node editor
// shows its PARAMETER STRIP under the picture (configured ∪ automated ∪ wired ∪ mapped params); the title's Configure
// toggle makes a param touched in the plugin join it (one undo step), off it adds nothing; a cable dropped on a strip
// slider drives that param (a Depth cable) and ends on the slider; right-click → Remove from Strip un-configures (a
// wired one stays); the last touched param is what the track's automation chooser and follow lane show (no lane made),
// and drawing on that lane puts the param in the strip. Real dispatch (TestDriver events) at zoom 1 and 2, with a
// stand-in editor host; plugin gestures arrive as ViewContext::pluginParamTouched (ProjectLink's pump calls it: the
// app test in tests/app/test_plugin_link.cpp drives it from a real plugin instance).
#include <doctest/doctest.h>

#include <cstdio>
#include <map>
#include <string>
#include <vector>

#include "lanes_face_fixture.h"
#include "pq/document/commands.h"
#include "pq/document/plugin_devices.h"
#include "pq/ui/overlay.h"
#include "pq/views/arrangement/arrangement.h"
#include "pq/views/arrangement/automation.h"
#include "pq/views/device_chain/plugin_param_picker.h"
#include "pq/views/plugin_editors.h"
#include "pq/views/browser/demo_index.h"
#include "pq/document/edit_devices.h"
#include "pq/document/edit_tracks.h"

using namespace lanes_face_fixture;
namespace m = pq::views::project_patch::metrics;

namespace {

class StripEditors final : public PluginEditors {
public:
  explicit StripEditors(ViewContext& ctx) : ctx_(ctx) {}
  bool hasEditor(doc::DeviceId) override { return true; }
  void setMode(doc::DeviceId d, doc::PluginEditorMode md) override { ctx_.store().view().pluginEditors[d.value].mode = md; }
  bool windowOnly(doc::DeviceId) override { return false; }
  void setWindowOnly(doc::DeviceId, bool) override {}
  std::optional<Vec2> nodeSize(doc::DeviceId d) override {
    if (ctx_.store().view().editorMode(d.value) != doc::PluginEditorMode::Node) return std::nullopt;
    return size;
  }
  Vec2 size{240.0f, 150.0f};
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
  // BR.S: with `takes`, the editor takes pointer events (a press is a drag until its release), each one logged.
  bool pointer(doc::DeviceId, const Pointer& p) override {
    if (takes) events.push_back(p.kind);
    return takes;
  }
  // BR.S: the plugin's own value text and names (empty: none, the generic ones show).
  std::string paramText(doc::DeviceId, uint32_t param, double v) override {
    if (!ownText) return {};
    char buf[48];
    std::snprintf(buf, sizeof buf, "p%u at %.0f %%", param, v * 100.0);
    return buf;
  }
  std::string paramName(doc::DeviceId, uint32_t param) override { return renamed.count(param) != 0 ? renamed[param] : std::string(); }
  uint32_t paramInfoSerial(doc::DeviceId) override { return serial; }
  bool takes = false, ownText = false;
  std::vector<Pointer::Kind> events;
  std::map<uint32_t, std::string> renamed;
  uint32_t serial = 0;
  Cursor cursor(doc::DeviceId) override { return Cursor::Arrow; }
  bool key(doc::DeviceId, const KeyEvent&) override { return false; }
  bool text(doc::DeviceId, std::string_view) override { return false; }
  void focus(doc::DeviceId, bool) override {}
  void zoomSettled(doc::DeviceId, float) override {}
  Vec2 resize(doc::DeviceId, Vec2 world, bool) override { return world; }
  bool canResize(doc::DeviceId) override { return false; }

private:
  ViewContext& ctx_;
};

doc::PluginRef tapeEcho() {  // params 1 Mix, 2 Time, 3 Feedback
  for (const doc::PluginRef& r : demoPluginCatalog())
    if (r.name == "Tape Echo") return r;
  FAIL("no Tape Echo in the demo catalog");
  return {};
}

void settle(Ui& u) {
  u.d.step();
  u.view().sync();
  u.d.tree().layoutNow();
  u.d.step();
}

struct Rig {
  Ui u;
  StripEditors eds{u.ctx};
  doc::DeviceId fx;
  Rig() {
    u.ctx.setPluginEditors(&eds);
    doc::DocumentStore& st = u.ctx.store();
    auto e = doc::ops::addPluginDevice(*st.current(), st.ids(), u.track, tapeEcho(), false, doc::kAppend);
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
  const doc::Device& device() const {
    const doc::Device* d = doc::findDevice(*u.ctx.doc(), fx).device;
    REQUIRE(d != nullptr);
    return *d;
  }
  std::vector<uint32_t> strip() const {
    const doc::DeviceLoc l = doc::findDevice(*u.ctx.doc(), fx);
    return doc::pluginStripParams(*u.ctx.doc(), *l.track, *l.device);
  }
  float blockW() const { return u.node(fx).w / u.node(fx).scale; }
  void zoom(double z) {
    const Node& n = u.node(fx);
    circuit::CircuitCanvas::View v;
    v.zoom = z;
    v.x = n.x - 300.0 / z;
    v.y = n.y - 120.0 / z;
    u.view().canvas().setView(v);
    settle(u);
  }
  // The Configure toggle: fourth from the right in the title strip (configure, keys, pop-out, close).
  Vec2 configureButton() const { return u.at(fx, {blockW() - 64.0f, 10.0f}); }
  // Strip row i: its slider's left end and its middle (device px).
  Vec2 row(size_t i, float along = 0.5f) const {
    const Rect g = project_patch::pluginStripGroove(i, m::kEditorTitleH + 150.0f, blockW());
    return u.at(fx, {g.x0 + (g.x1 - g.x0) * along, (g.y0 + g.y1) * 0.5f});
  }
  std::string paramAt(Vec2 p) const { return u.view().controlAt(p).name; }
  double value(uint32_t id) const {
    const doc::DeviceValue* v = device().param(doc::pluginParamName(id));
    return v != nullptr ? v->value : -1.0;
  }
  ui::Menu* menu() const {
    for (size_t i = u.shell->overlay().childCount(); i-- > 0;)
      if (auto* mm = dynamic_cast<ui::Menu*>(&u.shell->overlay().child(i))) return mm;
    return nullptr;
  }
  // Right-click at `p`, then the item labelled `label` (REQUIREd).
  void menuItem(Vec2 p, std::string_view label) {
    u.d.click(p, mod::kNone, PointerButton::Right);
    u.d.step();
    ui::Menu* mm = menu();
    REQUIRE(mm != nullptr);
    int32_t at = -1;
    for (int32_t i = 0; i < static_cast<int32_t>(mm->items().size()); ++i)
      if (mm->items()[static_cast<size_t>(i)].label == label) at = i;
    REQUIRE_MESSAGE(at >= 0, std::string(label));
    mm->choose(at);
    settle(u);
  }
};

}  // namespace

TEST_CASE("PB.7 strip: Configure on, a param touched in the plugin joins the strip (one step); off, none does") {
  for (const double z : {1.0, 2.0}) {
    CAPTURE(z);
    Rig r;
    r.zoom(z);
    const float h0 = r.u.node(r.fx).h / r.u.node(r.fx).scale;
    CHECK(r.strip().empty());
    CHECK(h0 == doctest::Approx(m::kEditorTitleH + 150.0f + m::kEditorFootH));  // no strip: the editor's size (BR.S: + the grip's foot)
    // A touch while Configure is off adds nothing (and is no undo step).
    size_t hist = r.u.history();
    r.u.ctx.pluginParamTouched(r.fx, 3);
    CHECK(r.u.history() == hist);
    CHECK(r.device().configured.empty());
    // The Configure toggle, by a real click.
    r.u.d.click(r.configureButton());
    settle(r.u);
    REQUIRE(r.u.ctx.pluginConfiguring(r.fx));
    hist = r.u.history();
    r.u.ctx.pluginParamTouched(r.fx, 2);
    CHECK(r.u.history() == hist + 1);
    CHECK(r.device().configured == std::vector<uint32_t>{2});
    r.u.ctx.pluginParamTouched(r.fx, 2);  // (already in: nothing)
    CHECK(r.u.history() == hist + 1);
    settle(r.u);
    r.zoom(z);
    // The strip row under the picture: the node grows by it; a wire dropped there drives p2.
    CHECK(r.u.node(r.fx).h / r.u.node(r.fx).scale ==
          doctest::Approx(m::kEditorTitleH + 150.0f + project_patch::pluginStripHeight(1) + m::kEditorFootH));
    CHECK(r.paramAt(r.row(0)) == "p2");
    // A drag sideways on the slider sets the param (one step).
    hist = r.u.history();
    const Vec2 a = r.row(0, 0.2f);
    r.u.d.drag(a, {a.x + 120.0f, a.y}, 8);
    settle(r.u);
    CHECK(r.u.history() == hist + 1);
    CHECK(r.value(2) > 0.3);
    // Undo of the configure step takes the row away again.
    REQUIRE(r.u.ctx.undo());
    REQUIRE(r.u.ctx.undo());
    CHECK(r.device().configured.empty());
    // Configure off: a touch adds nothing.
    r.u.d.click(r.configureButton());
    settle(r.u);
    CHECK_FALSE(r.u.ctx.pluginConfiguring(r.fx));
    hist = r.u.history();
    r.u.ctx.pluginParamTouched(r.fx, 1);
    CHECK(r.u.history() == hist);
    CHECK(r.device().configured.empty());
  }
}

TEST_CASE("PB.7 strip: a cable dropped on a strip slider wires the param (Depth) and ends on the slider") {
  for (const double z : {1.0, 2.0}) {
    CAPTURE(z);
    Rig r;
    REQUIRE(r.u.ctx.store().dispatch(doc::SetPluginParamConfigured{r.fx, 2, true}).ok());
    const doc::DeviceId lfo = r.u.place(r.u.spot(0, 1), "lfo", "LFO");
    settle(r.u);
    r.zoom(z);
    // The LFO's output and the strip row both on screen.
    const uint32_t n = r.u.pp().nodeOf(lfo);
    REQUIRE(n != kNone);
    circuit::CircuitCanvas::View v = r.u.view().canvas().view();
    const Node& ln = r.u.node(lfo);
    const Node& fn = r.u.node(r.fx);
    v.x = (ln.x + ln.w + fn.x) * 0.5 - 700.0 / z;  // (the middle of the two blocks: the LFO's output to fx's strip)
    v.y = (ln.y + ln.h * 0.5 + fn.y + fn.h) * 0.5 - 400.0 / z;
    r.u.view().canvas().setView(v);
    settle(r.u);
    // The LFO's output: the jack on its panel (MX.4), else its pin.
    Vec2 out = r.u.view().canvas().toDevice(r.u.view().canvas().portWorld(n, 0, false));
    if (const Port& q = r.u.node(lfo).outputs.at(0); q.jack) out = r.u.view().canvas().toDevice({r.u.node(lfo).x + q.jx, r.u.node(lfo).y + q.jy});
    const Vec2 to = r.row(0, 0.7f);
    REQUIRE(r.paramAt(to) == "p2");
    const size_t hist = r.u.history();
    r.u.d.drag(out, to, 12);
    settle(r.u);
    CHECK(r.u.history() == hist + 1);
    const doc::Wire* w = r.u.wireFromTo(lfo, r.fx);
    REQUIRE(w != nullptr);
    CHECK(w->param == "p2");
    CHECK(w->law == doc::WireLaw::Depth);
    // Its port on the block takes no pin: the cable ends on the slider.
    bool anchored = false;
    for (const Port& q : r.u.node(r.fx).inputs)
      if (q.name == "p2") anchored = q.anchored;
    CHECK(anchored);
    // Removed from the configured params, the wired one stays in the strip.
    r.menuItem(r.row(0), "Remove from Strip");
    CHECK(r.device().configured.empty());
    CHECK(r.strip() == std::vector<uint32_t>{2});
  }
}

TEST_CASE("PB.7 strip: right-click → Remove from Strip un-configures a row (one step); Add to Strip on a plugin face knob") {
  Rig r;
  for (const uint32_t id : {1u, 3u}) REQUIRE(r.u.ctx.store().dispatch(doc::SetPluginParamConfigured{r.fx, id, true}).ok());
  settle(r.u);
  r.zoom(2.0);
  CHECK(r.strip() == std::vector<uint32_t>{1, 3});
  REQUIRE(r.paramAt(r.row(1)) == "p3");
  const size_t hist = r.u.history();
  r.menuItem(r.row(1), "Remove from Strip");
  CHECK(r.u.history() == hist + 1);
  CHECK(r.device().configured == std::vector<uint32_t>{1});
  r.zoom(2.0);
  CHECK(r.u.node(r.fx).h / r.u.node(r.fx).scale ==
        doctest::Approx(m::kEditorTitleH + 150.0f + project_patch::pluginStripHeight(1) + m::kEditorFootH));
  // The editor closed: the plugin face shows the strip's param first; its knob's menu adds another.
  r.u.ctx.store().view().pluginEditors[r.fx.value].mode = doc::PluginEditorMode::Off;
  r.eds.relayout();
  settle(r.u);
  r.zoom(1.0);
  REQUIRE(r.u.node(r.fx).pluginFace);
  const std::vector<uint32_t> shown = project_patch::pluginFaceParams(r.device(), r.strip());
  REQUIRE(shown.size() == 3);
  CHECK(shown[0] == 1);
  const Vec2 k = r.u.at(r.fx, project_patch::pluginFaceKnobAt(1, shown.size(), r.blockW()));
  REQUIRE(r.paramAt(k) == doc::pluginParamName(shown[1]));
  r.menuItem(k, "Add to Strip");
  CHECK(r.device().configured == std::vector<uint32_t>{1, shown[1]});
}

TEST_CASE("SV.1b strip: the block menu's Parameters lists every param by name; a click puts it in the strip, another takes it out") {
  Rig r;
  r.zoom(1.0);
  const Vec2 title = r.u.at(r.fx, {40.0f, 10.0f});
  r.menuItem(title, "Parameters\xE2\x80\xA6");
  const auto picker = [&] { return dynamic_cast<PluginParamPicker*>(r.u.shell->overlay().top()); };
  REQUIRE(picker() != nullptr);
  CHECK(picker()->list() == PluginParamList::Strip);
  CHECK(picker()->shown() == std::vector<uint32_t>{1, 2, 3});
  // Typed: the field has the focus.
  r.u.d.type("feed");
  settle(r.u);
  REQUIRE(picker()->shown() == std::vector<uint32_t>{3});
  const auto click = [&](size_t i) {
    const IRect q = picker()->rowRect(i);
    r.u.d.click({static_cast<float>(q.x) + 0.5f * static_cast<float>(q.w), static_cast<float>(q.y) + 0.5f * static_cast<float>(q.h)});
    settle(r.u);
  };
  const size_t h = r.u.history();
  click(0);
  CHECK(r.u.history() == h + 1);
  CHECK(r.device().configured == std::vector<uint32_t>{3});
  CHECK(r.strip() == std::vector<uint32_t>{3});
  CHECK(r.device().param(doc::pluginParamName(3)) == nullptr);  // shown, its value untouched
  CHECK(picker()->exposed(3));
  CHECK(picker()->footerText() == "1 of 3 shown");
  click(0);
  CHECK(r.u.history() == h + 2);
  CHECK(r.device().configured.empty());
  CHECK_FALSE(picker()->exposed(3));
  // One that a mapping keeps there stays, and says so.
  REQUIRE(r.u.ctx.store().dispatch(doc::SetControlMapping{doc::controlMappingFor(doc::ParamRef::device(r.fx, doc::pluginParamName(3)), doc::pluginParamName(3), "Ctl", 1,
                                                                                 doc::ControlSourceKind::Cc, 21)}).ok());
  settle(r.u);
  CHECK(picker()->exposed(3));
  click(0);
  CHECK(picker()->exposed(3));
  CHECK(r.u.ctx.status().find("stays: it is automated, wired or mapped") != std::string::npos);
}

TEST_CASE("SV.1b plugin face: every param the user chose has its knob, past the face's usual eight") {
  Rig r;
  doc::Device d = r.device();
  auto ref = std::make_shared<doc::PluginRef>(*d.plugin);
  const doc::PluginParamRef like = ref->params.front();
  ref->params.clear();
  for (uint32_t id = 1; id <= 12; ++id) {
    doc::PluginParamRef p = like;
    p.id = id;
    ref->params.push_back(p);
  }
  d.plugin = ref;
  size_t more = 0;
  CHECK(project_patch::pluginFaceParams(d, {}, &more).size() == m::kPluginFaceKnobs);
  CHECK(more == 4);
  // Strip params nobody chose (automated ones): the usual eight.
  std::vector<uint32_t> strip{12, 11, 10, 9, 8, 7, 6, 5, 4, 3};
  CHECK(project_patch::pluginFaceParams(d, strip, &more) == std::vector<uint32_t>(strip.begin(), strip.begin() + 8));
  CHECK(more == 4);
  d.configured = strip;
  CHECK(project_patch::pluginFaceParams(d, strip, &more) == strip);
  CHECK(more == 2);
  CHECK(project_patch::pluginFaceSize(d, strip).y > project_patch::pluginFaceSize(r.device(), {}).y);
}

// BR.S (audit finding 2, "missing: Configure-while-pressed"): the node editor is ONE face whatever its sizes. With
// Configure on, the knob the user grabs in the editor's picture reports a touch, its param joins the strip, the node
// grows a row — all while the button is still down. The face (and with it the canvas's press) must survive that: the
// release reaches the editor. It used to be a new face per size: the press was lost, the editor never saw the release
// and kept the knob on the pointer.
TEST_CASE("BR.S strip: a strip row added under a held press keeps the face; the release reaches the editor") {
  for (const double z : {1.0, 2.0}) {
    CAPTURE(z);
    Rig r;
    r.eds.takes = true;
    r.zoom(z);
    r.u.d.click(r.configureButton());
    settle(r.u);
    REQUIRE(r.u.ctx.pluginConfiguring(r.fx));
    const auto faceNow = [&] {
      const uint32_t n = r.u.pp().nodeOf(r.fx);
      REQUIRE(n != kNone);
      return r.u.view().canvas().panelOn(r.u.view().scene().sceneNode[n]);
    };
    const Face* before = faceNow();
    REQUIRE(before != nullptr);
    const float h0 = r.u.node(r.fx).h;
    r.eds.events.clear();
    const Vec2 knob = r.u.at(r.fx, {120.0f, m::kEditorTitleH + 70.0f});  // inside the picture
    r.u.d.down(knob);
    r.u.d.step();
    REQUIRE(r.eds.events == std::vector<PluginEditors::Pointer::Kind>{PluginEditors::Pointer::Kind::Down});
    r.u.ctx.pluginParamTouched(r.fx, 2);  // the plugin's beginEdit for the knob under the pointer
    settle(r.u);
    CHECK(r.device().configured == std::vector<uint32_t>{2});
    CHECK(r.u.node(r.fx).h > h0);        // the row is there, the block grew
    CHECK(faceNow() == before);          // ... and it is the same face
    r.u.d.move({knob.x + 12.0f, knob.y - 20.0f});
    r.u.d.up({knob.x + 12.0f, knob.y - 20.0f});
    r.u.d.step();
    REQUIRE(r.eds.events.size() >= 3);
    CHECK(r.eds.events.back() == PluginEditors::Pointer::Kind::Up);  // the editor saw the release
    // The same for a size of the editor's own changing under a press (a plugin that resizes itself while dragged).
    r.eds.events.clear();
    r.u.d.down(knob);
    r.u.d.step();
    r.eds.size = {300.0f, 180.0f};
    r.eds.relayout();
    settle(r.u);
    CHECK(r.u.node(r.fx).editorW == doctest::Approx(300.0f));
    CHECK(faceNow() == before);
    r.u.d.up(knob);
    r.u.d.step();
    REQUIRE(!r.eds.events.empty());
    CHECK(r.eds.events.back() == PluginEditors::Pointer::Kind::Up);
  }
}

// BR.S (audit findings 12, 15, 19, 22): a row is dragged only on its slider; its name is the block's; a configured row
// has a × that takes it off the strip; the value text and the names are the plugin's own.
TEST_CASE("BR.S strip: the slider drags, the name does not; the x removes a configured row; the plugin's own text and names") {
  Rig r;
  REQUIRE(r.u.ctx.store().dispatch(doc::SetPluginParamConfigured{r.fx, 2, true}).ok());
  settle(r.u);
  r.zoom(2.0);
  const float top = m::kEditorTitleH + 150.0f;
  const Rect rowRect = project_patch::pluginStripRow(0, top, r.blockW());
  const Vec2 name = r.u.at(r.fx, {20.0f, (rowRect.y0 + rowRect.y1) * 0.5f});
  // A drag that starts on the row's name edits nothing (it used to turn the param): the block is what was grabbed.
  const double v0 = r.value(2);
  const size_t histName = r.u.history();
  r.u.d.drag(name, {name.x + 90.0f, name.y}, 6);
  settle(r.u);
  CHECK(r.value(2) == v0);
  while (r.u.history() > histName) REQUIRE(r.u.ctx.undo());  // (the block move the drag made, if any)
  settle(r.u);
  r.zoom(2.0);
  // ... while the row is still a place to drop a wire, name and all.
  CHECK(r.paramAt(r.u.at(r.fx, {20.0f, (rowRect.y0 + rowRect.y1) * 0.5f})) == "p2");
  // The hover text of the slider: the plugin's own value text, when it gives one.
  r.eds.ownText = true;
  r.u.d.move(r.row(0, 0.5f));
  r.u.d.step();
  {
    const ui::InfoText t = r.u.view().canvas().info();
    CAPTURE(std::string(t.body));
    CHECK(std::string(t.body).find("p2 at ") != std::string::npos);
  }
  // The plugin renames the param: the row follows (no document change).
  r.eds.renamed[2] = "Delay Time (renamed)";
  ++r.eds.serial;
  r.u.d.move({r.row(0, 0.5f).x + 2.0f, r.row(0, 0.5f).y});
  r.u.d.step();
  {
    const ui::InfoText t = r.u.view().canvas().info();
    CAPTURE(std::string(t.title));
    CHECK(std::string(t.title).find("Delay Time (renamed)") != std::string::npos);
  }
  // The × at the row's right end, by a real click: off the strip in one step.
  const Vec2 x = r.u.at(r.fx, {r.blockW() - 10.0f, (rowRect.y0 + rowRect.y1) * 0.5f});
  const size_t hist = r.u.history();
  r.u.d.move(x);
  r.u.d.step();
  r.u.d.click(x);
  settle(r.u);
  CHECK(r.u.history() == hist + 1);
  CHECK(r.device().configured.empty());
  CHECK(r.strip().empty());
}

namespace {

// The arrangement (the project patch view hidden) over an audio track with Tape Echo on it.
struct Arr {
  FakeTransport port;
  ViewContext ctx{port};
  TestDriver d{1280, 800};
  std::unique_ptr<Shell> shell;
  ArrangementView* arr = nullptr;
  doc::TrackId track;
  doc::DeviceId fx;
  Arr() {
    ctx.setDeviceLibrary(&devLib());
    doc::DocumentStore& st = ctx.store();
    auto t = doc::ops::createTrack(*st.current(), st.ids(), doc::TrackKind::Audio, {}, "Echo");
    REQUIRE(t.ok());
    REQUIRE(st.dispatch(t->command).ok());
    track = t->tracks.at(0);
    auto e = doc::ops::addPluginDevice(*st.current(), st.ids(), track, tapeEcho(), false, doc::kAppend);
    REQUIRE(e.ok());
    REQUIRE(st.dispatch(e->command).ok());
    fx = e->devices.at(0);
    auto s = Shell::create(d.tree(), ctx);
    REQUIRE_MESSAGE(s.ok(), (s.ok() ? "" : s.error().message));
    shell = std::move(*s);
    arr = dynamic_cast<ArrangementView*>(d.find("main/body/top/track-area/arrangement"));
    REQUIRE(arr != nullptr);
    ctx.setDetailVisible(false);
    d.tree().layoutNow();
    arr->setTimeView(0.0, 120.0 / static_cast<double>(kTicksPerWhole));
    d.tree().layoutNow();
    d.step();
  }
  ~Arr() { d.tree().setRoot(std::make_unique<Widget>()); }
  ArrangementAutomation& au() const { return arr->automation(); }
  size_t history() const { return ctx.store().history().cursor(); }
  doc::ParamRef param(uint32_t id) const { return doc::ParamRef::device(fx, doc::pluginParamName(id)); }
  std::vector<uint32_t> strip() const {
    const doc::DeviceLoc l = doc::findDevice(*ctx.doc(), fx);
    return doc::pluginStripParams(*ctx.doc(), *l.track, *l.device);
  }
};

}  // namespace

TEST_CASE("PB.7 automation: the last touched plugin param is the track's chosen and follow lane (no lane made); drawing on it adds it to the strip") {
  Arr a;
  // Lanes hidden: the chooser follows the touch, the lanes stay hidden.
  a.ctx.pluginParamTouched(a.fx, 2);
  a.d.step();
  CHECK(a.au().chosen(a.track) == a.param(2));
  CHECK_FALSE(a.au().lanesShown(a.track));
  REQUIRE(a.ctx.lastTouchedParam().has_value());
  CHECK(a.ctx.lastTouchedParam()->device == a.fx);
  CHECK(a.ctx.lastTouchedParam()->param == "p2");
  // Lanes shown: the follow lane re-points to the param touched; nothing in the document changes.
  a.au().showLanes(a.track, true);
  const size_t hist = a.history();
  a.ctx.pluginParamTouched(a.fx, 3);
  a.d.step();
  CHECK(a.au().followParam(a.track) == a.param(3));
  CHECK(a.au().chosen(a.track) == a.param(3));
  CHECK(a.history() == hist);
  CHECK(findAutomationLane(*a.ctx.doc(), a.param(3)).lane == nullptr);
  CHECK(a.strip().empty());
  // A click on its line: the lane is made (one step) and the param is in the strip.
  a.d.tree().layoutNow();
  const std::optional<AutomationBand> b = a.au().band(a.track, a.param(3), false);
  REQUIRE(b.has_value());
  const double v0 = currentParamValue(*a.ctx.doc(), a.param(3), a.ctx.deviceLibrary());
  a.d.click({a.arr->xOfTick(2.0 * static_cast<double>(kTicksPerWhole)), a.au().yOfValue(*b, v0)});
  a.d.step();
  CHECK(a.history() == hist + 1);
  REQUIRE(findAutomationLane(*a.ctx.doc(), a.param(3)).lane != nullptr);
  CHECK(a.strip() == std::vector<uint32_t>{3});
}
