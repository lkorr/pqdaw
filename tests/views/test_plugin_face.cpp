// PB.4 (bug report 2026-12-05_14-22-01): a plugin block in the project patch view whose editor is not projected into it
// is its PLUGIN FACE, never an empty box: its name, vendor and format, an "Open editor" button (In Node; its Window when
// the plugin refuses the node; raised when open), its params as knobs (a drag exposes and sets one, one undo step; a
// double-click resets it), and hover text that names the plugin (never "Subcircuit … Double-click to open it"). Real
// dispatch (TestDriver pointer events into the shell) with a stand-in editor host that never projects an editor.
#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "lanes_face_fixture.h"
#include "pq/document/plugin_devices.h"
#include "pq/ui/theme.h"
#include "pq/views/browser/demo_index.h"
#include "pq/views/plugin_editors.h"
#include "pq/document/edit_devices.h"

using namespace lanes_face_fixture;
namespace m = pq::views::project_patch::metrics;

namespace {

// An editor host that refuses projection: every plugin has an editor, none ever has a node size (as one whose node probe
// failed, or one still opening). Modes go to the view state as the app's host does; each call is recorded.
class RefusingEditors final : public PluginEditors {
public:
  explicit RefusingEditors(ViewContext& ctx) : ctx_(ctx) {}
  std::vector<std::pair<uint32_t, doc::PluginEditorMode>> calls;
  bool onlyWindow = true;
  bool editor = true;
  bool hasEditor(doc::DeviceId) override { return editor; }
  void setMode(doc::DeviceId d, doc::PluginEditorMode md) override {
    if (md == doc::PluginEditorMode::Node && onlyWindow) md = doc::PluginEditorMode::Window;
    calls.emplace_back(d.value, md);
    ctx_.store().view().pluginEditors[d.value].mode = md;
  }
  bool windowOnly(doc::DeviceId) override { return onlyWindow; }
  void setWindowOnly(doc::DeviceId, bool on) override { onlyWindow = on; }
  std::optional<Vec2> nodeSize(doc::DeviceId) override { return std::nullopt; }
  void setLayoutListener(const void*, std::function<void()>) override {}
  std::optional<Picture> picture(doc::DeviceId, TexturePool&) override { return std::nullopt; }
  void setShown(doc::DeviceId, bool) override {}
  void setPlacement(doc::DeviceId, Rect) override {}
  void setFrameListener(doc::DeviceId, const void*, std::function<void()>) override {}
  bool framePending(doc::DeviceId) override { return false; }
  bool pointer(doc::DeviceId, const Pointer&) override { return false; }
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

struct Rig {
  Ui u;
  RefusingEditors eds{u.ctx};
  doc::DeviceId echo;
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
    echo = e->devices.at(0);
    u.frame();
    u.d.step();
  }
  ~Rig() { u.ctx.setPluginEditors(nullptr); }
  const Node& node() const { return u.node(echo); }
  Vec2 button() const { return u.at(echo, {node().w * 0.5f / node().scale, m::kEditorTitleH + m::kPluginFaceInfoH + 2.0f + m::kPluginFaceButtonH * 0.5f}); }
  // The centre of knob `i` (a row of up to kPluginFaceCols cells centred under the button).
  Vec2 knob(size_t i, size_t count) const {
    const float w = node().w / node().scale;
    const size_t cols = std::min(m::kPluginFaceCols, count);
    const float x0 = (w - static_cast<float>(cols) * m::kPluginFaceCellW) * 0.5f;
    const float top = m::kEditorTitleH + m::kPluginFaceInfoH + 2.0f + m::kPluginFaceButtonH + 4.0f;
    return u.at(echo, {x0 + (static_cast<float>(i % cols) + 0.5f) * m::kPluginFaceCellW, top + static_cast<float>(i / cols) * m::kPluginFaceCellH + 17.0f});
  }
  std::string info(Vec2 p) {
    u.d.move(p);
    u.d.step();
    const InfoText t = u.view().canvas().info();
    return std::string(t.title) + " | " + std::string(t.body);
  }
  double value(uint32_t id) const {
    const doc::DeviceValue* v = doc::findDevice(*u.ctx.doc(), echo).device->param(doc::pluginParamName(id));
    return v != nullptr ? v->value : -1.0;
  }
};

}  // namespace

TEST_CASE("PB.4 plugin face: a plugin whose editor is not in its node is its face — name, vendor, format, Open editor, its params — not an empty box") {
  Rig r;
  const Node& n = r.node();
  CHECK(n.pluginFace);
  CHECK_FALSE(n.editor);
  const uint32_t sn = r.u.view().scene().sceneNode[r.u.pp().nodeOf(r.echo)];
  REQUIRE(sn != kNone);
  CHECK(r.u.view().canvas().panelOn(sn) != nullptr);
  // Tape Echo's three params: three knobs in one row (pluginFaceParams), the face sized for them.
  const doc::Device& d = *doc::findDevice(*r.u.ctx.doc(), r.echo).device;
  CHECK(pluginFaceParams(d, {}) == std::vector<uint32_t>{1, 2, 3});
  CHECK(n.w >= m::kPluginFaceMinW);
  CHECK(n.h >= m::kEditorTitleH + m::kPluginFaceInfoH + m::kPluginFaceButtonH + m::kPluginFaceCellH);
  // The face draws something in its body (not one flat colour under the title strip).
  auto img = r.u.d.render();
  REQUIRE(img.ok());
  const Vec2 k = r.knob(0, 3), b = r.button();
  const auto px = [&](Vec2 p) {
    const uint8_t* q = &img->rgba[(static_cast<size_t>(p.y) * img->width + static_cast<size_t>(p.x)) * 4];
    return (uint32_t(q[0]) << 16) | (uint32_t(q[1]) << 8) | q[2];
  };
  const Vec2 body = r.u.at(r.echo, {4.0f, m::kEditorTitleH + m::kPluginFaceInfoH + m::kPluginFaceButtonH + 8.0f});
  CHECK(px(b) != px(body));  // the button's plate
  CHECK(px({k.x, k.y - 12.0f}) != px(body));  // the knob's arc
}

TEST_CASE("plugin face: the name and the vendor line are readable in every theme (at least 4.5 : 1, from the picture)") {
  Rig r;
  circuit::CircuitCanvas::View v;
  v.zoom = 4.0;  // (strokes several px wide: their inside has the ink's own colour)
  v.x = r.node().x - 10.0;
  v.y = r.node().y - 40.0;  // (clear of the ruler over the canvas's top)
  r.u.view().canvas().setView(v);
  r.u.d.move({2.0f, 2.0f});
  // WCAG relative luminance of a pixel.
  auto lum = [](const uint8_t* q) {
    double l = 0.0;
    constexpr double kW[3] = {0.2126, 0.7152, 0.0722};
    for (int c = 0; c < 3; ++c) {
      const double s = q[c] / 255.0;
      l += kW[c] * (s <= 0.04045 ? s / 12.92 : std::pow((s + 0.055) / 1.055, 2.4));
    }
    return l;
  };
  for (const ThemePreset& t : themePresets()) {
    CAPTURE(t.id);
    auto th = loadTheme(themePresetPath(t.id));
    REQUIRE(th.ok());
    REQUIRE(r.u.d.setTheme(std::make_shared<const Theme>(std::move(*th))).ok());
    r.u.d.advance(0.5);  // (a zoom settled: the static layers at this scale)
    auto img = r.u.d.render();
    REQUIRE(img.ok());
    // The best contrast in the text's rect (face units) with the ground left of it.
    auto contrast = [&](float y0, float y1) {
      const Vec2 a = r.u.at(r.echo, {7.0f, y0}), b = r.u.at(r.echo, {50.0f, y1}), g = r.u.at(r.echo, {3.5f, (y0 + y1) * 0.5f});
      REQUIRE((a.x >= 0.0f && a.y >= 0.0f && b.x < static_cast<float>(img->width) && b.y < static_cast<float>(img->height)));
      auto at = [&](float x, float y) { return lum(&img->rgba[(static_cast<size_t>(y) * img->width + static_cast<size_t>(x)) * 4]); };
      const double ground = at(g.x, g.y);
      double best = 1.0;
      for (float y = a.y; y < b.y; y += 1.0f)
        for (float x = a.x; x < b.x; x += 1.0f) {
          const double l = at(x, y);
          best = std::max(best, (std::max(l, ground) + 0.05) / (std::min(l, ground) + 0.05));
        }
      return best;
    };
    const double title = contrast(5.0f, m::kEditorTitleH - 5.0f);
    const double vendor = contrast(m::kEditorTitleH + 4.0f, m::kEditorTitleH + m::kPluginFaceInfoH - 1.0f);
    MESSAGE(t.id << ": name " << title << " : 1, vendor " << vendor << " : 1");
    CHECK(title >= 4.5);
    CHECK(vendor >= 4.5);
  }
}

TEST_CASE("PB.4 plugin face: Open editor opens the editor (its window when the plugin refuses the node; raised when open); a double-click on the block too") {
  Rig r;
  // Refusing the node: the button asks for In Node; the host gives it its Window.
  r.u.d.click(r.button());
  r.u.d.step();
  REQUIRE(r.eds.calls.size() == 1);
  CHECK(r.eds.calls[0] == std::pair<uint32_t, doc::PluginEditorMode>{r.echo.value, doc::PluginEditorMode::Window});
  CHECK(r.u.ctx.store().view().editorMode(r.echo.value) == doc::PluginEditorMode::Window);
  // In its Window: the button raises it (Window again).
  r.u.view().sync();
  r.u.d.tree().layoutNow();
  r.u.d.step();
  CHECK(r.node().pluginFace);
  r.u.d.click(r.button());
  r.u.d.step();
  REQUIRE(r.eds.calls.size() == 2);
  CHECK(r.eds.calls[1].second == doc::PluginEditorMode::Window);
  // A plugin that may show in its node: In Node.
  r.eds.calls.clear();
  r.eds.onlyWindow = false;
  r.u.ctx.store().view().pluginEditors.erase(r.echo.value);
  r.u.view().sync();
  r.u.d.tree().layoutNow();
  r.u.d.step();
  r.u.d.click(r.button());
  r.u.d.step();
  REQUIRE(r.eds.calls.size() == 1);
  CHECK(r.eds.calls[0].second == doc::PluginEditorMode::Node);
  // A double-click on the block outside the button and the knobs opens it as well.
  r.eds.calls.clear();
  r.u.ctx.store().view().pluginEditors.erase(r.echo.value);
  r.u.view().sync();
  r.u.d.tree().layoutNow();
  r.u.d.step();
  r.u.d.doubleClick(r.u.at(r.echo, {4.0f, m::kEditorTitleH + 4.0f}));
  r.u.d.step();
  CHECK_FALSE(r.eds.calls.empty());
  // No editor: the button does nothing.
  r.eds.calls.clear();
  r.eds.editor = false;
  r.u.ctx.store().view().pluginEditors.erase(r.echo.value);
  r.u.d.click(r.button());
  r.u.d.step();
  CHECK(r.eds.calls.empty());
}

TEST_CASE("PB.4 plugin face: a knob drag sets (and exposes) its param in one undo step; a double-click resets it") {
  Rig r;
  CHECK(r.value(2) < 0.0);  // not exposed yet
  const size_t h0 = r.u.history();
  const Vec2 k = r.knob(1, 3);  // "Time"
  r.u.d.drag(k, {k.x, k.y - 80.0f});
  r.u.d.step();
  CHECK(r.u.history() == h0 + 1);
  CHECK(r.value(2) > 0.3);  // up from its default 0.3
  r.u.d.doubleClick(k);
  r.u.d.step();
  CHECK(r.value(2) == doctest::Approx(0.3));
}

TEST_CASE("PB.4 plugin face: the hover text names the plugin, its vendor and format, and what a click and a double-click do") {
  Rig r;
  r.eds.onlyWindow = false;
  const std::string frame = r.info(r.u.at(r.echo, {4.0f, m::kEditorTitleH + 4.0f}));
  CAPTURE(frame);
  CHECK(frame.starts_with("Tape Echo | Echo Works · VST3 effect plugin 1.0.0."));
  CHECK(frame.find("Click selects it") != std::string::npos);
  CHECK(frame.find("double-click opens its editor in the node") != std::string::npos);
  CHECK(frame.find("Subcircuit") == std::string::npos);
  const std::string button = r.info(r.button());
  CAPTURE(button);
  CHECK(button.find("Shows its editor inside this node.") != std::string::npos);
  r.eds.onlyWindow = true;
  CHECK(r.info(r.button()).find("Opens its editor in a window") != std::string::npos);
  const std::string knob = r.info(r.knob(0, 3));
  CAPTURE(knob);
  CHECK(knob.starts_with("Tape Echo: Mix | "));
  // Its pins too (not covered by the face's own text).
  const circuit::CircuitScene& sc = *r.u.view().scene().scene;
  const uint32_t sn = r.u.view().scene().sceneNode[r.u.pp().nodeOf(r.echo)];
  bool pinChecked = false;
  for (uint32_t i = 0; i < sc.pins.size() && !pinChecked; ++i) {
    if (sc.pins[i].node != sn) continue;
    const std::string pin = r.info(r.u.view().canvas().toDevice({sc.pins[i].x, sc.pins[i].y}));
    CAPTURE(pin);
    CHECK(pin.starts_with("Tape Echo | Echo Works · VST3 effect plugin"));
    CHECK(pin.find("Subcircuit") == std::string::npos);
    pinChecked = true;
  }
  CHECK(pinChecked);
}
