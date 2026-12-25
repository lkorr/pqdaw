// SI.2 (docs/plans/SI.md "SI.2"; pq/views/panel/pan_curve.h): the Stereo Imager's face in the views, through REAL
// DISPATCH in the shell's project patch view (window → overlay → widget):
//   - Tab, "stereo imager", Enter places it; a freehand drag on the Stereo Image writes nodes while it is held (the
//     document follows: so does the DSP) and is ONE undo step on release; undo restores; a second stroke replaces the
//     curve only over the frequencies it covered
//   - a stroke that turns back in frequency stays a function of frequency (the latest x per frequency)
//   - nodes: the right-click menu's presets and Reset curve; a node dragged (one step; Ctrl keeps its frequency; Shift a
//     tenth of the travel), double-click a node = delete, double-click the empty plot = a node on the curve
//   - Scale (BR.AA: the Scale value block, a runtime value): dragged, it is written while held (one step on release);
//     negative, the brighter p_eff line is the drawn curve mirrored about the centre line; double-click = 100 %
//   - the display's own chips still take their presses; the polylines are built only when something changed
//   - SI.7: Mono Low's and Mono High's tabs (the image's bottom and top edge): the value follows a drag, one undo step,
//     Shift fine, back at the edge or a double-click = off; they meet and do not cross, and come apart again also where
//     they lie on each other; the tinted part of the plot stays the pan curve's, FREEZE stays the display's; a
//     right-click on a tab is the control's menu; the bright line runs into the centre in the tinted parts, the drawn
//     curve goes on dimmed with its nodes, and both are rebuilt only when a frequency changes
//   - GOLDENS: stereo-imager-face (Bass Centre at Scale 150 %), stereo-imager-mono (the same with Mono Low at 120 Hz and
//     Mono High at 12 kHz), 2×.
// No playback: the filters are the link's (tests/app/test_stereo_imager.cpp).
#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <memory>
#include <string>
#include <vector>

#include "../../src/views/src/meta/faces.h"  // the Stereo Image face's state (its FREEZE chip)
#include "../../src/views/src/meta/option_sheet.h"  // SI.4: the settings sheet's parts
#include "../ui/golden_check.h"
#include "pq/document/devices.h"
#include "pq/document/edit_devices.h"
#include "pq/document/edit_tracks.h"
#include "pq/document/modules_imager.h"
#include "pq/dsp/imager.h"
#include "pq/meta/imager.h"
#include "pq/ui/image.h"
#include "pq/ui/overlay.h"
#include "pq/ui/test_driver.h"
#include "pq/views/circuit/node_catalog.h"
#include "pq/views/circuit/node_menu.h"
#include "pq/views/fake_transport.h"
#include "pq/views/panel/element.h"
#include "pq/views/panel/group_panel_face.h"
#include "pq/views/panel/mono_edge.h"
#include "pq/views/panel/pan_curve.h"
#include "pq/views/project_patch/project_patch_view.h"
#include "pq/views/shell/shell.h"
#include "views_test_util.h"

using namespace pq;
using namespace pq::ui;
using namespace pq::views;
using namespace pq::views::project_patch;

namespace {

const doc::DeviceLibrary& devLib() {
  static std::unique_ptr<doc::DeviceLibrary> lib = [] {
    auto r = doc::loadDeviceLibrary(std::string(PQ_TEST_DATA_DIR) + "/../stdlib");
    REQUIRE_MESSAGE(r.ok(), (r.ok() ? std::string() : r.error().message));
    return std::move(*r);
  }();
  return *lib;
}

void checkImage(const std::string& name, const Image& img) {
  auto ref = readPng(std::string(PQ_TEST_DATA_DIR) + "/views/golden/" + name + ".png");
  if (!ref) {
    (void)writePng(name + ".actual.png", img);
    FAIL_CHECK("no golden " << name << ": wrote " << name << ".actual.png");
    return;
  }
  ImageDiff d;
  CHECK(pq::ui::test::matchesGolden(name, img, *ref, true, &d));
  MESSAGE(name << ": " << pq::ui::test::describe(d));
}

// An audio track in the shell's project patch view.
struct Ui {
  FakeTransport port;
  ViewContext ctx{port};
  TestDriver d{1600, 900};
  std::unique_ptr<Shell> shell;
  doc::TrackId track;

  Ui() {
    circuit::clearRecentNodes();
    ctx.setDeviceLibrary(&devLib());
    doc::DocumentStore& st = ctx.store();
    auto e = doc::ops::createTrack(*st.current(), st.ids(), doc::TrackKind::Audio, {}, "Image");
    REQUIRE(e.ok());
    REQUIRE(st.dispatch(e->command).ok());
    track = e->tracks.at(0);
    auto s = Shell::create(d.tree(), ctx);
    REQUIRE_MESSAGE(s.ok(), (s.ok() ? "" : s.error().message));
    shell = std::move(*s);
    REQUIRE(d.enableGpu().ok());  // (frames are painted: the curve builds what it shows when it paints)
    d.tree().layoutNow();
    view().setPushAnimated(false);
    view().setShown(true, false);
    d.tree().layoutNow();
    view().focusBand(track, false);
    d.tree().layoutNow();
    view().sync();
    const Band& b = view().patch().bands[view().patch().bandOf(track)];
    circuit::CircuitCanvas::View v;
    v.zoom = 1.0;
    v.x = b.x0 - 40.0f;
    v.y = b.y - 40.0f;
    view().canvas().setView(v);
    d.tree().layoutNow();
    d.step();
    d.tree().setFocus(&view().canvas());
  }
  ~Ui() { d.tree().setRoot(std::make_unique<Widget>()); }
  ProjectPatchView& view() const {
    ProjectPatchView* v = findProjectPatch(*shell);
    REQUIRE(v != nullptr);
    return *v;
  }
  const ProjectPatch& pp() const { return view().patch(); }
  size_t history() const { return ctx.store().history().cursor(); }
  const Node& node(doc::DeviceId g) const {
    const uint32_t n = pp().nodeOf(g);
    REQUIRE(n != kNone);
    return pp().nodes[n];
  }
  Vec2 at(doc::DeviceId g, Vec2 local) const {
    const Node& n = node(g);
    return view().canvas().toDevice({n.x + local.x * n.scale, n.y + local.y * n.scale});
  }
  circuit::NodeMenu* nodeMenu() const {
    for (size_t i = shell->overlay().childCount(); i-- > 0;)
      if (auto* m = dynamic_cast<circuit::NodeMenu*>(&shell->overlay().child(i))) return m;
    return nullptr;
  }
  doc::DeviceId place() {
    const size_t h0 = history();
    const Band& b = pp().bands[pp().bandOf(track)];
    d.move(view().canvas().toDevice({b.x0 + 260.0f, b.y + 230.0f}));
    REQUIRE(d.press("Tab") == KeyResult::Widget);
    d.step();
    REQUIRE(nodeMenu() != nullptr);
    d.type("stereo imager");
    REQUIRE(nodeMenu()->highlightedEntry() != nullptr);
    CHECK(nodeMenu()->highlightedEntry()->name == "Stereo Imager");
    d.press("Return");
    settle();
    CHECK(history() == h0 + 1);
    doc::DeviceId best;
    for (const doc::DevicePtr& x : doc::findTrackPtr(*ctx.doc(), track)->devices)
      if (!x->group.valid() && doc::stereoImagerInfo(*ctx.doc(), x->id)) best = x->id;
    REQUIRE(best.valid());
    settle();
    return best;
  }
  doc::StereoImagerInfo info(doc::DeviceId g) const {
    const std::optional<doc::StereoImagerInfo> m = doc::stereoImagerInfo(*ctx.doc(), g);
    REQUIRE(m.has_value());
    return *m;
  }
  std::vector<dsp::ImagerNode> nodes(doc::DeviceId g) const { return info(g).curve.nodes; }
  // BR.AA: the Scale value block's value (its curve at its stored knob position).
  double scaleOf(doc::DeviceId g) const {
    const doc::Device* b = doc::findDevice(*ctx.doc(), info(g).roles.scale).device;
    REQUIRE(b != nullptr);
    return dsp::evalCurve(*b->curve(doc::kValueParam), b->param(doc::kValueParam)->value);
  }
  double pan(doc::DeviceId g, double hz) const {
    const std::vector<dsp::ImagerNode> n = nodes(g);
    return dsp::imagerPan(n, hz);
  }
  panel::GroupPanelFace& face(doc::DeviceId g) const {
    Face* f = view().canvas().panelOn(view().scene().sceneNode[pp().nodeOf(g)]);
    REQUIRE(f != nullptr);
    auto* p = dynamic_cast<panel::GroupPanelFace*>(f);
    REQUIRE(p != nullptr);
    return *p;
  }
  panel::Element& curveElement(doc::DeviceId g) const {
    panel::GroupPanelFace& f = face(g);
    const int32_t i = f.indexOf(doc::kImagerCurveElement);
    REQUIRE(i >= 0);
    return f.element(static_cast<size_t>(i));
  }
  panel::PanCurveShown shown(doc::DeviceId g) const {
    panel::PanCurveShown s;
    REQUIRE(panel::panCurveShown(curveElement(g), s));
    return s;
  }
  // The device point of (hz, pan) on the image.
  Vec2 pt(doc::DeviceId g, double hz, double pan) const {
    const panel::Element& e = curveElement(g);
    const Vec2 l = panel::panCurvePoint(e, hz, pan);
    return at(g, {e.rect().x0 + l.x, e.rect().y0 + l.y});
  }
  // SI.7: the handle `id` (kImagerMonoLowElement / kImagerMonoHighElement) as shown; the device points of its tab's centre,
  // and of that centre once its line lies at `hz`; a value block's frequency, and set.
  panel::MonoEdgeShown edge(doc::DeviceId g, uint32_t id) const {
    panel::GroupPanelFace& f = face(g);
    const int32_t i = f.indexOf(id);
    REQUIRE(i >= 0);
    panel::MonoEdgeShown s;
    REQUIRE(panel::monoEdgeShown(f.element(static_cast<size_t>(i)), s));
    return s;
  }
  Vec2 tab(doc::DeviceId g, uint32_t id) const {
    const Rect r = curveElement(g).rect(), q = edge(g, id).tab;  // (the image's, the curve's and the handles' rect is one)
    return at(g, {r.x0 + 0.5f * (q.x0 + q.x1), r.y0 + 0.5f * (q.y0 + q.y1)});
  }
  Vec2 tabAt(doc::DeviceId g, uint32_t id, double hz) const {
    const Vec2 p = tab(g, id);
    return {p.x, p.y + pt(g, hz, 0.0).y - pt(g, edge(g, id).hz, 0.0).y};
  }
  double hzOf(doc::DeviceId block) const {
    const doc::Device* b = doc::findDevice(*ctx.doc(), block).device;
    REQUIRE(b != nullptr);
    return dsp::evalCurve(*b->curve(doc::kValueParam), b->param(doc::kValueParam)->value);
  }
  void setHz(doc::DeviceId block, double hz) {
    const dsp::Curve c = *doc::findDevice(*ctx.doc(), block).device->curve(doc::kValueParam);
    REQUIRE(ctx.store().dispatch(doc::SetDeviceParam{block, std::string(doc::kValueParam), dsp::curvePosition(c, hz)}).ok());
    settle();
  }
  Vec2 elementCentre(doc::DeviceId g, uint32_t id) const {
    panel::GroupPanelFace& f = face(g);
    const int32_t i = f.indexOf(id);
    REQUIRE(i >= 0);
    const Rect r = f.element(static_cast<size_t>(i)).rect();
    return at(g, {0.5f * (r.x0 + r.x1), 0.5f * (r.y0 + r.y1)});
  }
  Menu* menu() const { return dynamic_cast<Menu*>(shell->overlay().top()); }
  void settle() {
    d.step();
    view().sync();
    d.tree().layoutNow();
    d.step();
  }
  void choose(const std::string& label) {
    Menu* m = menu();
    REQUIRE(m != nullptr);
    int32_t k = -1;
    for (size_t i = 0; i < m->items().size(); ++i)
      if (m->items()[i].label == label) k = static_cast<int32_t>(i);
    REQUIRE_MESSAGE(k >= 0, "no item " << label);
    const IRect r = m->itemRect(k);
    d.click({static_cast<float>(r.x) + 0.5f * static_cast<float>(r.w), static_cast<float>(r.y) + 0.5f * static_cast<float>(r.h)});
    settle();
  }
  // The right-click menu at (hz, pan), then its item `label`.
  void menuAt(doc::DeviceId g, double hz, double pan, const std::string& label) {
    d.click(pt(g, hz, pan), mod::kNone, PointerButton::Right);
    settle();
    choose(label);
  }
  void doubleClick(Vec2 p) {
    d.click(p);
    d.down(p, PointerButton::Left, mod::kNone, 2);
    d.up(p, PointerButton::Left, mod::kNone, 2);
    settle();
  }
  // A held drag through `via` (the pointer stays down: the caller releases), `steps` moves per leg.
  void stroke(const std::vector<Vec2>& via, int steps = 6, Mods m = mod::kNone) {
    REQUIRE(via.size() >= 2);
    d.move(via.front());
    d.down(via.front(), PointerButton::Left, m);
    for (size_t i = 1; i < via.size(); ++i)
      for (int k = 1; k <= steps; ++k) {
        const float u = static_cast<float>(k) / static_cast<float>(steps);
        d.move({via[i - 1].x + (via[i].x - via[i - 1].x) * u, via[i - 1].y + (via[i].y - via[i - 1].y) * u}, m);
      }
  }
};

bool ascending(const std::vector<dsp::ImagerNode>& n) {
  for (size_t i = 1; i < n.size(); ++i)
    if (!(n[i].freq > n[i - 1].freq)) return false;
  return true;
}

// The Stereo Imager's face alone in a plain tree (as Standalone does a panel), 2×; SI.7: Mono Low and Mono High.
Image faceImage(double monoLow = doc::kImagerMonoLowOffHz, double monoHigh = doc::kImagerMonoHighOffHz) {
  FakeTransport port;
  ViewContext ctx{port};
  ctx.setDeviceLibrary(&devLib());
  doc::DocumentStore& st = ctx.store();
  auto t = doc::ops::createTrack(*st.current(), st.ids(), doc::TrackKind::Audio, {}, "Face");
  REQUIRE(t.ok());
  REQUIRE(st.dispatch(t->command).ok());
  doc::IdSource local;
  doc::StereoImagerOptions o;
  o.preset = doc::ImagerPreset::BassCentre;
  o.monoLow = monoLow, o.monoHigh = monoHigh;
  doc::StereoImagerRoles roles;
  auto e = doc::ops::pasteBlocks(*st.current(), st.ids(), t->tracks.at(0), doc::stereoImagerBlocks(local, o, &roles));
  REQUIRE(e.ok());
  REQUIRE(st.dispatch(e->command).ok());
  const doc::DeviceId g = e->devices.at(0);
  {  // Scale 150 % (BR.AA: the Scale value block at knob 0.875 of −2 … +2): the drawn curve dimmed, the heard one bright
    const std::optional<doc::StereoImagerInfo> info = doc::stereoImagerInfo(*ctx.doc(), g);
    REQUIRE(info.has_value());
    REQUIRE(info->curve.nodes.size() == 6);
    REQUIRE(st.dispatch(doc::SetDeviceParam{info->roles.scale, std::string(doc::kValueParam), 0.875}).ok());
  }
  const doc::Panel* p = doc::findDevice(*ctx.doc(), g).device->panel.get();
  REQUIRE(p != nullptr);
  constexpr float kScale = 2.0f;
  TestDriver d(static_cast<uint32_t>(p->width * kScale), static_cast<uint32_t>(p->height * kScale), kScale);
  panel::PanelHost* host = nullptr;
  auto f = std::make_unique<panel::GroupPanelFace>(panel::docPanelSource(ctx, g, false),
                                                   panel::makeDocPanelTarget(ctx, g, [&host]() -> Widget* { return host; }));
  host = &d.setRoot<panel::PanelHost>("panel", std::move(f));
  d.tree().layoutNow();
  REQUIRE(d.enableGpu().ok());
  d.advance(0.05);
  auto img = d.render();
  REQUIRE_MESSAGE(img.ok(), (img.ok() ? "" : img.error().message));
  Image out = std::move(*img);
  d.tree().setRoot(std::make_unique<Widget>());
  return out;
}

}  // namespace

TEST_CASE("SI.2 stereo imager face: a freehand stroke on the image writes nodes while held, one undo step on release; undo restores; a second stroke replaces only its span — real dispatch") {
  Ui u;
  const doc::DeviceId g = u.place();
  CHECK(u.node(g).groupPanel);
  CHECK(u.nodes(g).empty());
  {
    const panel::PanCurveShown s = u.shown(g);
    CHECK(s.handles.empty());
    REQUIRE(s.line.size() > 10);
    for (const Vec2& q : s.line) CHECK(q.x == doctest::Approx(s.centreX));  // a flat curve: on the centre line
    CHECK(s.eff.empty());
  }
  const size_t h0 = u.history();
  // 200 Hz half left → 800 Hz centre → 1.6 kHz half right → 3.2 kHz a little right.
  u.stroke({u.pt(g, 200.0, -0.5), u.pt(g, 400.0, -0.6), u.pt(g, 800.0, 0.0), u.pt(g, 1600.0, 0.5), u.pt(g, 3200.0, 0.3)});
  u.settle();
  CHECK(u.shown(g).drawing);
  CHECK(u.nodes(g).size() >= 3);  // held: the document (and so the DSP) already follows
  CHECK(u.history() == h0);       // ... with no undo step yet
  u.d.up(u.pt(g, 3200.0, 0.3));
  u.settle();
  CHECK(u.history() == h0 + 1);
  CHECK_FALSE(u.shown(g).drawing);
  const std::vector<dsp::ImagerNode> drawn = u.nodes(g);
  REQUIRE(drawn.size() >= 4);
  CHECK(drawn.size() <= 16);  // simplified: five straight legs, not a node a row
  CHECK(ascending(drawn));
  CHECK(drawn.front().freq == doctest::Approx(200.0).epsilon(0.03));
  CHECK(drawn.back().freq == doctest::Approx(3200.0).epsilon(0.03));
  CHECK(u.pan(g, 200.0) == doctest::Approx(-0.5).epsilon(0.05));
  CHECK(u.pan(g, 400.0) == doctest::Approx(-0.6).epsilon(0.05));
  CHECK(std::fabs(u.pan(g, 800.0)) < 0.05);
  CHECK(u.pan(g, 1600.0) == doctest::Approx(0.5).epsilon(0.05));
  CHECK(u.pan(g, 3200.0) == doctest::Approx(0.3).epsilon(0.05));
  {
    const panel::PanCurveShown s = u.shown(g);
    CHECK(s.handles.size() == drawn.size());
    CHECK(s.nodes == drawn);
    // Repainting what has not changed builds nothing.
    u.view().canvas().markDirty();
    u.settle();
    u.settle();
    CHECK(u.shown(g).builds == s.builds);
  }

  // A second stroke, 500 Hz … 1.2 kHz hard left: what lies outside that span stays node for node.
  u.stroke({u.pt(g, 500.0, -0.8), u.pt(g, 1200.0, -0.8)});
  u.d.up(u.pt(g, 1200.0, -0.8));
  u.settle();
  CHECK(u.history() == h0 + 2);
  const std::vector<dsp::ImagerNode> second = u.nodes(g);
  CHECK(ascending(second));
  for (const dsp::ImagerNode& n : drawn) {
    const bool kept = std::find(second.begin(), second.end(), n) != second.end();
    if (n.freq < 490.0 || n.freq > 1225.0) CHECK(kept);
    if (n.freq > 510.0 && n.freq < 1175.0) CHECK_FALSE(kept);
  }
  CHECK(u.pan(g, 800.0) == doctest::Approx(-0.8).epsilon(0.05));
  CHECK(u.pan(g, 200.0) == doctest::Approx(-0.5).epsilon(0.05));
  CHECK(u.pan(g, 3200.0) == doctest::Approx(0.3).epsilon(0.05));

  // Undo: the first stroke's curve exactly; again: flat.
  REQUIRE(u.ctx.undo());
  u.settle();
  CHECK(u.nodes(g) == drawn);
  REQUIRE(u.ctx.undo());
  u.settle();
  CHECK(u.nodes(g).empty());
  CHECK(u.shown(g).handles.empty());

  // A click that does not travel draws nothing (no step).
  u.d.click(u.pt(g, 1000.0, 0.4));
  u.settle();
  CHECK(u.history() == h0);
  CHECK(u.nodes(g).empty());
}

TEST_CASE("SI.2 stereo imager face: a stroke that turns back in frequency stays a function (the latest x per frequency); Esc cancels a stroke — real dispatch") {
  Ui u;
  const doc::DeviceId g = u.place();
  const size_t h0 = u.history();
  // Up at half right from 300 Hz to 3 kHz, across to half left, back DOWN to 1 kHz.
  u.stroke({u.pt(g, 300.0, 0.5), u.pt(g, 3000.0, 0.5), u.pt(g, 3000.0, -0.5), u.pt(g, 1000.0, -0.5)}, 10);
  u.d.up(u.pt(g, 1000.0, -0.5));
  u.settle();
  CHECK(u.history() == h0 + 1);
  const std::vector<dsp::ImagerNode> n = u.nodes(g);
  REQUIRE(n.size() >= 3);
  CHECK(ascending(n));  // one pan per frequency
  CHECK(n.front().freq == doctest::Approx(300.0).epsilon(0.03));
  CHECK(n.back().freq == doctest::Approx(3000.0).epsilon(0.03));
  CHECK(u.pan(g, 500.0) == doctest::Approx(0.5).epsilon(0.05));    // not gone over again
  CHECK(u.pan(g, 2000.0) == doctest::Approx(-0.5).epsilon(0.05));  // the way back overwrote the way up
  CHECK(u.pan(g, 1300.0) == doctest::Approx(-0.5).epsilon(0.05));
  // The drawn line too: one x per y.
  const panel::PanCurveShown s = u.shown(g);
  for (size_t i = 1; i < s.line.size(); ++i) CHECK(s.line[i].y <= s.line[i - 1].y);

  // Esc during a stroke: nothing changes, no step.
  u.stroke({u.pt(g, 100.0, -0.9), u.pt(g, 8000.0, -0.9)});
  u.settle();
  CHECK(u.nodes(g) != n);
  u.d.press("Escape");
  u.settle();
  u.d.up(u.pt(g, 8000.0, -0.9));
  u.settle();
  CHECK(u.nodes(g) == n);
  CHECK(u.history() == h0 + 1);
}

TEST_CASE("SI.2 stereo imager face: the right-click menu (presets, Reset curve), a node dragged (Ctrl: frequency kept, Shift: fine), double-click deletes / adds — real dispatch") {
  Ui u;
  const doc::DeviceId g = u.place();
  size_t h = u.history();
  // The menu: Reset curve (nothing to reset yet) and the presets.
  u.d.click(u.pt(g, 1000.0, 0.0), mod::kNone, PointerButton::Right);
  u.settle();
  REQUIRE(u.menu() != nullptr);
  {
    std::vector<std::string> labels;
    for (const MenuItem& m : u.menu()->items())
      if (!m.separator) labels.push_back(m.label);
    CHECK(labels == std::vector<std::string>{"Reset curve", "Init", "Bass Centre", "Alternating", "Tilt", "Pseudo Stereo"});
    CHECK_FALSE(u.menu()->items()[0].enabled);
  }
  CHECK(u.history() == h);
  u.choose("Tilt");
  CHECK(u.history() == ++h);
  const std::vector<dsp::ImagerNode> tilt = doc::imagerPresetCurve(doc::ImagerPreset::Tilt).nodes;
  REQUIRE(tilt.size() == 2);
  CHECK(u.nodes(g) == tilt);
  u.settle();
  CHECK(u.shown(g).handles.size() == 2);

  // Drag the upper node (12 kHz, 0.7) to 5 kHz, a little left: one step.
  u.stroke({u.pt(g, 12000.0, 0.7), u.pt(g, 5000.0, -0.2)});
  u.settle();
  CHECK(u.history() == h);  // held
  CHECK(u.nodes(g)[1].freq == doctest::Approx(5000.0).epsilon(0.03));
  u.d.up(u.pt(g, 5000.0, -0.2));
  u.settle();
  CHECK(u.history() == ++h);
  {
    const std::vector<dsp::ImagerNode> n = u.nodes(g);
    REQUIRE(n.size() == 2);
    CHECK(n[0] == tilt[0]);
    CHECK(n[1].freq == doctest::Approx(5000.0).epsilon(0.03));
    CHECK(n[1].pan == doctest::Approx(-0.2).epsilon(0.05));
  }
  // Ctrl: its frequency stays; only the pan moves.
  {
    const dsp::ImagerNode before = u.nodes(g)[1];
    u.stroke({u.pt(g, before.freq, before.pan), u.pt(g, 9000.0, 0.4)}, 6, mod::kCtrl);
    u.d.up(u.pt(g, 9000.0, 0.4), PointerButton::Left, mod::kCtrl);
    u.settle();
    CHECK(u.history() == ++h);
    const dsp::ImagerNode after = u.nodes(g)[1];
    CHECK(after.freq == before.freq);
    CHECK(after.pan == doctest::Approx(0.4).epsilon(0.05));
  }
  // Shift: a tenth of the pointer's travel.
  {
    const dsp::ImagerNode before = u.nodes(g)[1];
    const Vec2 a = u.pt(g, before.freq, before.pan);
    u.stroke({a, {a.x - 60.0f, a.y}}, 6, mod::kShift);
    u.d.up({a.x - 60.0f, a.y}, PointerButton::Left, mod::kShift);
    u.settle();
    CHECK(u.history() == ++h);
    const dsp::ImagerNode after = u.nodes(g)[1];
    const Vec2 b = u.pt(g, after.freq, after.pan);
    CHECK(b.x - a.x == doctest::Approx(-6.0f).epsilon(0.05));
    CHECK(after.freq == doctest::Approx(before.freq).epsilon(1e-6));
  }
  // A node cannot cross its neighbour: dragged far below the lower node it stops just above it.
  {
    const dsp::ImagerNode before = u.nodes(g)[1];
    u.stroke({u.pt(g, before.freq, before.pan), u.pt(g, 30.0, before.pan)});
    u.d.up(u.pt(g, 30.0, before.pan));
    u.settle();
    CHECK(u.history() == ++h);
    const std::vector<dsp::ImagerNode> n = u.nodes(g);
    REQUIRE(n.size() == 2);
    CHECK(n[1].freq > n[0].freq);
    CHECK(n[1].freq < n[0].freq * 1.01);
    REQUIRE(u.ctx.undo());
    --h;
    u.settle();
    CHECK(u.nodes(g)[1] == before);
  }

  // Double-click the empty plot at 1 kHz: a node there, ON the curve (nothing sounds different yet).
  {
    const std::vector<dsp::ImagerNode> before = u.nodes(g);
    const double p1k = u.pan(g, 1000.0);
    u.doubleClick(u.pt(g, 1000.0, p1k + 0.5));  // (anywhere at that frequency off the nodes)
    CHECK(u.history() == ++h);
    const std::vector<dsp::ImagerNode> n = u.nodes(g);
    REQUIRE(n.size() == 3);
    CHECK(n[1].freq == doctest::Approx(1000.0).epsilon(0.02));
    CHECK(n[1].pan == doctest::Approx(dsp::imagerPan(before, n[1].freq)).epsilon(1e-9));
    // Double-click that node: deleted.
    u.doubleClick(u.pt(g, n[1].freq, n[1].pan));
    CHECK(u.history() == ++h);
    CHECK(u.nodes(g) == before);
  }
  // Right-click a node: Delete node.
  {
    const dsp::ImagerNode low = u.nodes(g)[0];
    u.d.click(u.pt(g, low.freq, low.pan), mod::kNone, PointerButton::Right);
    u.settle();
    REQUIRE(u.menu() != nullptr);
    CHECK(u.menu()->items()[0].label == "Delete node");
    u.choose("Delete node");
    CHECK(u.history() == ++h);
    CHECK(u.nodes(g).size() == 1);
  }
  // Reset curve: flat, Scale and Boost kept.
  u.menuAt(g, 300.0, -0.5, "Reset curve");
  CHECK(u.history() == ++h);
  CHECK(u.nodes(g).empty());
  CHECK(u.scaleOf(g) == 1.0);
  CHECK(u.info(g).curve.boost);
  REQUIRE(u.ctx.undo());
  u.settle();
  CHECK(u.nodes(g).size() == 1);

  // The display's own chips still take their presses (the curve is over the plot, not over them): FREEZE freezes.
  {
    panel::GroupPanelFace& f = u.face(g);
    const int32_t i = f.indexOf(doc::kImagerImageElement);
    REQUIRE(i >= 0);
    const Rect r = f.element(static_cast<size_t>(i)).rect();
    const std::shared_ptr<MetaFace> image = f.target().engineFace(doc::dataBinding(u.info(g).roles.image), "stereo_image", nullptr);
    REQUIRE(image != nullptr);
    StereoShown st;
    REQUIRE(stereoShown(*image, st));
    CHECK_FALSE(st.frozen);
    const size_t h1 = u.history();
    const std::vector<dsp::ImagerNode> before = u.nodes(g);
    const Vec2 chip = u.at(g, {r.x1 - 30.0f, r.y0 + 15.0f});  // (analyser_face.h freezeChip: x w − 49 … w − 11, y 9 … 21)
    u.d.click(chip);
    u.settle();
    REQUIRE(stereoShown(*image, st));
    CHECK(st.frozen);
    u.d.click(chip);
    u.settle();
    REQUIRE(stereoShown(*image, st));
    CHECK_FALSE(st.frozen);
    CHECK(u.history() == h1);
    CHECK(u.nodes(g) == before);
  }
}

TEST_CASE("SI.2 stereo imager face: Scale is written while dragged (one step on release); negative, the heard line is the drawn curve mirrored; double-click = 100 % — real dispatch") {
  Ui u;
  const doc::DeviceId g = u.place();
  u.menuAt(g, 1000.0, 0.0, "Bass Centre");
  u.settle();
  const doc::DeviceId scaleBlock = u.info(g).roles.scale;
  {
    const panel::PanCurveShown s = u.shown(g);
    CHECK(s.scale == 1.0);
    CHECK(s.eff.empty());  // 100 %: one line
    CHECK(s.handles.size() == 6);
  }
  // Drag the Scale slider down: the data follows the drag, the step comes with the release.
  const size_t h0 = u.history();
  const Vec2 k = u.elementCentre(g, doc::kImagerScaleElement);
  u.d.move(k);
  u.d.down(k);
  for (int i = 1; i <= 10; ++i) u.d.move({k.x, k.y + 6.0f * static_cast<float>(i)});
  u.settle();
  const double held = u.scaleOf(g);
  CHECK(held < 0.0);          // written while held (heard while it is dragged)
  CHECK(u.history() == h0);   // ... inside the gesture
  CHECK(u.shown(g).scale == held);
  u.d.up({k.x, k.y + 60.0f});
  u.settle();
  CHECK(u.history() == h0 + 1);
  CHECK(u.scaleOf(g) == held);
  {
    const panel::PanCurveShown s = u.shown(g);
    REQUIRE(s.eff.size() == s.line.size());
    for (size_t i = 0; i < s.line.size(); ++i) {  // negative: every point on the other side of the centre line
      const float a = s.line[i].x - s.centreX, b = s.eff[i].x - s.centreX;
      if (std::fabs(a) > 1.0f) CHECK(a * b < 0.0f);
      CHECK(s.eff[i].y == s.line[i].y);
    }
  }
  REQUIRE(u.ctx.undo());
  u.settle();
  CHECK(u.scaleOf(g) == 1.0);
  CHECK(u.history() == h0);

  // Exactly −100 % (set through the panel's target, as a typed value is): the mirror image, point for point.
  panel::PanelTarget& t = u.face(g).target();
  const doc::Binding scale = doc::controlBinding(scaleBlock, std::string(doc::kValueParam));
  t.setOnce(scale, 0.25, "Scale");  // (−2 … +2: a quarter of the travel is −1)
  u.settle();
  CHECK(u.scaleOf(g) == doctest::Approx(-1.0));
  {
    const panel::PanCurveShown s = u.shown(g);
    REQUIRE(s.eff.size() == s.line.size());
    float widest = 0.0f;
    for (size_t i = 0; i < s.line.size(); ++i) {
      CHECK(s.eff[i].x - s.centreX == doctest::Approx(-(s.line[i].x - s.centreX)).epsilon(1e-4));
      widest = std::max(widest, std::fabs(s.line[i].x - s.centreX));
    }
    CHECK(widest > 20.0f);  // (a real curve: not the centre line mirrored onto itself)
    // What is drawn is what the DSP does: the heard line through dsp::imagerPanEff.
    const dsp::ImagerCurve c = u.info(g).curve;
    const panel::Element& e = u.curveElement(g);
    for (const double hz : {150.0, 900.0, 2400.0, 6000.0}) {
      const Vec2 want = panel::panCurvePoint(e, hz, dsp::imagerPanEff(c, u.scaleOf(g), hz));
      float best = 1e9f;
      for (const Vec2& q : s.eff) best = std::min(best, std::fabs(q.y - want.y) + std::fabs(q.x - want.x));
      CHECK(best < 0.01f);  // (every node's own frequency is a sample point)
    }
  }
  // Double-click the slider: back to 100 % (the general reset), the second line gone.
  const size_t h1 = u.history();
  u.doubleClick(k);
  CHECK(u.scaleOf(g) == 1.0);
  CHECK(u.history() == h1 + 1);
  CHECK(u.shown(g).eff.empty());
}

TEST_CASE("SI.4 stereo imager face: the Phase Scope is its compact strip (no chips); Freeze, Settings and (SI.6) the view are its right-click menu — real dispatch") {
  Ui u;
  const doc::DeviceId g = u.place();
  panel::GroupPanelFace& f = u.face(g);
  const int32_t i = f.indexOf(doc::kImagerScopeElement);
  REQUIRE(i >= 0);
  const Rect r = f.element(static_cast<size_t>(i)).rect();
  CHECK(r.y1 - r.y0 == 70.0f);  // (150 before SI.4, 50 before SI.6)
  CHECK(r.y1 <= doc::kImagerPanelH - 8.0f);
  const std::shared_ptr<MetaFace> scope = f.target().engineFace(doc::dataBinding(u.info(g).roles.scope), "phase_scope", nullptr);
  REQUIRE(scope != nullptr);
  CHECK(scope->worldSize().x == 280.0f);
  CHECK(scope->worldSize().y == 70.0f);
  StereoShown st;
  REQUIRE(stereoShown(*scope, st));
  CHECK_FALSE(st.frozen);

  // No chips: a click where FREEZE was (and anywhere along the strip's top) changes nothing.
  for (const float dx : {30.0f, 62.0f, 100.0f}) {
    u.d.click(u.at(g, {r.x1 - dx, r.y0 + 15.0f}));
    u.settle();
    REQUIRE(stereoShown(*scope, st));
    CHECK_FALSE(st.frozen);
    CHECK_FALSE(scope->popupRect().has_value());
  }
  CHECK(u.menu() == nullptr);

  // The right-click menu: Settings, Freeze (unchecked), the two views (SI.6: Spectrum is on).
  const Vec2 mid = u.at(g, {0.5f * (r.x0 + r.x1), 0.5f * (r.y0 + r.y1)});
  auto open = [&] {
    u.d.click(mid, mod::kNone, PointerButton::Right);
    u.settle();
    REQUIRE(u.menu() != nullptr);
    REQUIRE(u.menu()->items().size() == 4);
    CHECK(u.menu()->items()[0].label == "Settings");
    CHECK(u.menu()->items()[1].label == "Freeze");
    CHECK(u.menu()->items()[2].label == "View: Spectrum");
    CHECK(u.menu()->items()[3].label == "View: Phase");
  };
  open();
  CHECK_FALSE(u.menu()->items()[0].checked);
  CHECK_FALSE(u.menu()->items()[1].checked);
  u.choose("Freeze");
  REQUIRE(stereoShown(*scope, st));
  CHECK(st.frozen);
  open();
  CHECK(u.menu()->items()[1].checked);
  u.choose("Freeze");
  REQUIRE(stereoShown(*scope, st));
  CHECK_FALSE(st.frozen);

  // SI.6: the view: the menu switches it, one undo step; the one it is on already changes nothing.
  CHECK(st.spectrumView);
  const size_t h0 = u.history();
  open();
  CHECK(u.menu()->items()[2].checked);
  CHECK_FALSE(u.menu()->items()[3].checked);
  u.choose("View: Spectrum");
  CHECK(u.history() == h0);
  open();
  u.choose("View: Phase");
  REQUIRE(stereoShown(*scope, st));
  CHECK_FALSE(st.spectrumView);
  CHECK(u.history() == h0 + 1);
  open();
  CHECK_FALSE(u.menu()->items()[2].checked);
  CHECK(u.menu()->items()[3].checked);
  u.choose("View: Spectrum");
  REQUIRE(stereoShown(*scope, st));
  CHECK(st.spectrumView);
  CHECK(u.history() == h0 + 2);

  // Settings: the sheet opens BESIDE the strip (never over it), at the full face's height, ending at the strip's
  // bottom; a press on one of its rows reaches the face (FFT size cycles); Settings again closes it.
  open();
  u.choose("Settings");
  {
    const std::optional<Rect> pop = scope->popupRect();
    REQUIRE(pop.has_value());
    CHECK((pop->x0 >= 280.0f || pop->x1 <= 0.0f));
    CHECK(pop->y1 - pop->y0 == 150.0f);
    CHECK(pop->y1 == 70.0f);
    REQUIRE(stereoShown(*scope, st));
    // The ANALYSIS tab, then its second row (Window: a click steps it).
    auto press = [&](int32_t part) {
      for (float y = pop->y0 + 1.0f; y < pop->y1; y += 1.0f)
        for (float x = pop->x0 + 1.0f; x < pop->x1; x += 2.0f)
          if (scope->hitTest({x, y}, 1.0f) == part) {
            u.d.click(u.at(g, {r.x0 + x, r.y0 + y}));
            u.settle();
            return true;
          }
      return false;
    };
    const dsp::SpecWindow win0 = st.config.window;
    REQUIRE(press(sheet::kTabBase));
    REQUIRE(press(sheet::kRowBase + 1));
    REQUIRE(stereoShown(*scope, st));
    CHECK(st.config.window != win0);
    // SI.6: the DISPLAY tab's first row is the view; a click steps it.
    REQUIRE(press(sheet::kTabBase + 1));
    REQUIRE(press(sheet::kRowBase));
    REQUIRE(stereoShown(*scope, st));
    CHECK_FALSE(st.spectrumView);
    REQUIRE(press(sheet::kRowBase));
    REQUIRE(stereoShown(*scope, st));
    CHECK(st.spectrumView);
  }
  open();
  CHECK(u.menu()->items()[0].checked);
  u.choose("Settings");
  CHECK_FALSE(scope->popupRect().has_value());
}

TEST_CASE("SI.7 stereo imager face: Mono Low's tab dragged up from the image's bottom edge and Mono High's down from its top — the value follows, one undo step, Shift fine; back at the edge or a double-click: off — real dispatch") {
  Ui u;
  const doc::DeviceId g = u.place();
  const doc::DeviceId lowBlock = u.info(g).roles.monoLow, highBlock = u.info(g).roles.monoHigh;
  REQUIRE(lowBlock.valid());
  REQUIRE(highBlock.valid());
  const uint32_t low = doc::kImagerMonoLowElement, high = doc::kImagerMonoHighElement;
  {  // At rest: off, the tabs inside the plot at the middle of its edges.
    const panel::MonoEdgeShown lo = u.edge(g, low), hi = u.edge(g, high);
    CHECK_FALSE(lo.on);
    CHECK_FALSE(hi.on);
    CHECK(hi.high);
    CHECK(lo.hz == doctest::Approx(20.0));
    CHECK(hi.hz == doctest::Approx(20000.0));
    CHECK(lo.tab.y1 == doctest::Approx(lo.plot.y1));
    CHECK(hi.tab.y0 == doctest::Approx(hi.plot.y0));
    CHECK(0.5f * (lo.tab.x0 + lo.tab.x1) == doctest::Approx(0.5f * (lo.plot.x0 + lo.plot.x1)));
  }
  size_t h = u.history();
  {
    const Vec2 to = u.tabAt(g, low, 120.0);
    u.stroke({u.tab(g, low), to});
    u.settle();
    CHECK(u.hzOf(lowBlock) == doctest::Approx(120.0).epsilon(0.02));  // held: heard while it is dragged
    CHECK(u.history() == h);
    u.d.up(to);
    u.settle();
  }
  CHECK(u.history() == ++h);
  CHECK(u.hzOf(lowBlock) == doctest::Approx(120.0).epsilon(0.02));
  CHECK(u.hzOf(highBlock) == doctest::Approx(20000.0));
  CHECK(u.nodes(g).empty());  // (nothing drawn)
  {
    const panel::MonoEdgeShown lo = u.edge(g, low);
    CHECK(lo.on);
    CHECK(lo.y == doctest::Approx(panel::panCurvePoint(u.curveElement(g), 120.0, 0.0).y).epsilon(0.01));  // on the image's axis
    CHECK(lo.tab.y0 == doctest::Approx(lo.y));  // under its line
  }
  {  // The high one, its mirror image.
    const Vec2 to = u.tabAt(g, high, 8000.0);
    u.stroke({u.tab(g, high), to});
    u.d.up(to);
    u.settle();
    CHECK(u.history() == ++h);
    CHECK(u.hzOf(highBlock) == doctest::Approx(8000.0).epsilon(0.02));
    const panel::MonoEdgeShown hi = u.edge(g, high);
    CHECK(hi.on);
    CHECK(hi.tab.y1 == doctest::Approx(hi.y));  // on its line
  }
  {  // Shift: a tenth of the pointer's way.
    const Vec2 a = u.tab(g, low), to{a.x, a.y - 60.0f};
    u.stroke({a, to}, 6, mod::kShift);
    u.d.up(to, PointerButton::Left, mod::kShift);
    u.settle();
    CHECK(u.history() == ++h);
    CHECK(u.tab(g, low).y - a.y == doctest::Approx(-6.0f).epsilon(0.05));
  }
  {  // Down past the edge: exactly off.
    const Vec2 a = u.tab(g, low), to{a.x, u.pt(g, 20.0, 0.0).y + 12.0f};
    u.stroke({a, to});
    u.d.up(to);
    u.settle();
    CHECK(u.history() == ++h);
    CHECK_FALSE(u.edge(g, low).on);
    CHECK(doc::findDevice(*u.ctx.doc(), lowBlock).device->param(doc::kValueParam)->value == 0.0);
  }
  REQUIRE(u.ctx.undo());
  u.settle();
  --h;
  CHECK(u.edge(g, low).on);
  u.doubleClick(u.tab(g, low));  // off, one step
  CHECK(u.history() == ++h);
  CHECK_FALSE(u.edge(g, low).on);
  u.doubleClick(u.tab(g, high));
  CHECK(u.history() == ++h);
  CHECK_FALSE(u.edge(g, high).on);
}

TEST_CASE("SI.7 stereo imager face: beside and under the mono handles the image is still the pan curve's and the display's; a right-click on a tab is the control's menu — real dispatch") {
  Ui u;
  const doc::DeviceId g = u.place();
  const doc::DeviceId lowBlock = u.info(g).roles.monoLow, highBlock = u.info(g).roles.monoHigh;
  u.setHz(lowBlock, 300.0);
  u.setHz(highBlock, 8000.0);
  CHECK(u.edge(g, doc::kImagerMonoLowElement).on);
  auto handlesStay = [&] {
    CHECK(u.hzOf(lowBlock) == doctest::Approx(300.0));
    CHECK(u.hzOf(highBlock) == doctest::Approx(8000.0));
  };
  size_t h = u.history();
  // A stroke in the tinted part below Mono Low: nodes.
  u.stroke({u.pt(g, 60.0, -0.6), u.pt(g, 200.0, -0.6)});
  u.d.up(u.pt(g, 200.0, -0.6));
  u.settle();
  CHECK(u.history() == ++h);
  REQUIRE(u.nodes(g).size() >= 2);
  CHECK(u.pan(g, 100.0) == doctest::Approx(-0.6).epsilon(0.05));
  handlesStay();
  // A node there, dragged.
  {
    const dsp::ImagerNode n = u.nodes(g).front();
    u.stroke({u.pt(g, n.freq, n.pan), u.pt(g, n.freq, 0.5)});
    u.d.up(u.pt(g, n.freq, 0.5));
    u.settle();
    CHECK(u.history() == ++h);
    CHECK(u.nodes(g).front().pan == doctest::Approx(0.5).epsilon(0.05));
    handlesStay();
  }
  // A stroke that comes from the plot and passes over the tab goes on drawing.
  {
    const Vec2 tab = u.tab(g, doc::kImagerMonoLowElement);
    const Vec2 end = u.pt(g, 100.0, 0.4);
    u.stroke({u.pt(g, 1500.0, -0.5), tab, end}, 8);
    u.d.up(end);
    u.settle();
    CHECK(u.history() == ++h);
    CHECK(std::fabs(u.pan(g, 270.0)) < 0.2);  // (through the middle at the tab)
    handlesStay();
  }
  // Right-click: in the tinted part the curve's menu, on the tab the control's.
  auto labels = [&] {
    std::vector<std::string> out;
    REQUIRE(u.menu() != nullptr);
    for (const MenuItem& m : u.menu()->items()) out.push_back(m.label);
    return out;
  };
  auto has = [](const std::vector<std::string>& v, const char* s) { return std::find(v.begin(), v.end(), s) != v.end(); };
  u.d.click(u.pt(g, 40.0, 0.7), mod::kNone, PointerButton::Right);
  u.settle();
  CHECK(has(labels(), "Reset curve"));
  u.shell->overlay().closeAll();
  u.settle();
  u.d.click(u.tab(g, doc::kImagerMonoLowElement), mod::kNone, PointerButton::Right);
  u.settle();
  CHECK_FALSE(has(labels(), "Reset curve"));
  CHECK(has(labels(), "MIDI Learn"));
  u.shell->overlay().closeAll();
  u.settle();
  CHECK(u.history() == h);
  // FREEZE, under the tint of Mono High: still the display's.
  {
    panel::GroupPanelFace& f = u.face(g);
    const Rect r = u.curveElement(g).rect();
    const std::shared_ptr<MetaFace> image = f.target().engineFace(doc::dataBinding(u.info(g).roles.image), "stereo_image", nullptr);
    REQUIRE(image != nullptr);
    CHECK(u.edge(g, doc::kImagerMonoHighElement).y > 21.0f);  // (its line lies below the chips)
    u.d.click(u.at(g, {r.x1 - 30.0f, r.y0 + 15.0f}));
    u.settle();
    StereoShown st;
    REQUIRE(stereoShown(*image, st));
    CHECK(st.frozen);
    CHECK(u.history() == h);
    handlesStay();
  }
}

TEST_CASE("SI.7 stereo imager face: in the mono parts the bright line runs into the centre, as the sound does; the drawn curve goes on there, dimmed, its nodes still dragged; rebuilt only when a frequency changes — real dispatch") {
  Ui u;
  const doc::DeviceId g = u.place();
  const doc::DeviceId lowBlock = u.info(g).roles.monoLow, highBlock = u.info(g).roles.monoHigh;
  // No curve: what is heard is on the centre line already, one line is enough.
  u.setHz(lowBlock, 300.0);
  CHECK(u.shown(g).eff.empty());
  u.setHz(lowBlock, 20.0);
  // Everything to the left.
  u.stroke({u.pt(g, 25.0, -0.8), u.pt(g, 18000.0, -0.8)}, 12);
  u.d.up(u.pt(g, 18000.0, -0.8));
  u.settle();
  REQUIRE(u.nodes(g).size() >= 2);
  CHECK(u.shown(g).eff.empty());  // Scale 100 %, both off: one line
  // How far from the centre a line is at hz, of the drawn curve's way there.
  auto part = [&](double hz) {
    const panel::PanCurveShown s = u.shown(g);
    REQUIRE(s.eff.size() == s.line.size());
    const float y = panel::panCurvePoint(u.curveElement(g), hz, 0.0).y;
    size_t at = 0;
    for (size_t i = 1; i < s.line.size(); ++i)
      if (std::fabs(s.line[i].y - y) < std::fabs(s.line[at].y - y)) at = i;
    CHECK(s.eff[at].y == s.line[at].y);
    REQUIRE(s.line[at].x < s.centreX - 5.0f);  // (the drawn one is where it was)
    return (s.eff[at].x - s.centreX) / (s.line[at].x - s.centreX);
  };
  const uint64_t builds = u.shown(g).builds;
  u.setHz(lowBlock, 300.0);
  CHECK(u.shown(g).builds == builds + 1);
  CHECK(std::fabs(part(40.0)) < 0.01f);
  CHECK(std::fabs(part(150.0)) < 0.2f);
  CHECK(part(300.0) > 0.5f);  // (half the side is left there: still most of the way to the left)
  CHECK(part(300.0) < 0.95f);
  CHECK(part(1500.0) == doctest::Approx(1.0f).epsilon(0.01));
  CHECK(part(15000.0) == doctest::Approx(1.0f).epsilon(0.01));
  u.setHz(highBlock, 5000.0);
  CHECK(u.shown(g).builds == builds + 2);
  CHECK(std::fabs(part(40.0)) < 0.01f);
  CHECK(std::fabs(part(16000.0)) < 0.05f);
  CHECK(part(1200.0) > 0.95f);
  for (int k = 0; k < 3; ++k) u.settle();
  CHECK(u.shown(g).builds == builds + 2);  // (a repaint builds nothing)
  // Met: the whole line is the centre's.
  u.setHz(highBlock, 300.0);
  for (const Vec2& q : u.shown(g).eff) CHECK(q.x == doctest::Approx(u.shown(g).centreX));
  u.setHz(highBlock, 5000.0);
  // The node in the mono part is where it was drawn, and is dragged there.
  const size_t h = u.history();
  const dsp::ImagerNode n = u.nodes(g).front();
  CHECK(n.freq < 100.0);
  CHECK(u.shown(g).handles.front().x == doctest::Approx(panel::panCurvePoint(u.curveElement(g), n.freq, n.pan).x));
  u.stroke({u.pt(g, n.freq, n.pan), u.pt(g, n.freq, 0.5)});
  u.d.up(u.pt(g, n.freq, 0.5));
  u.settle();
  CHECK(u.history() == h + 1);
  CHECK(u.nodes(g).front().pan == doctest::Approx(0.5).epsilon(0.05));
  u.setHz(lowBlock, 20.0);
  u.setHz(highBlock, 20000.0);
  CHECK(u.shown(g).eff.empty());
}

TEST_CASE("SI.7 stereo imager face: the mono handles meet and do not cross; where they lie on each other the one that can move is taken — real dispatch") {
  Ui u;
  const doc::DeviceId g = u.place();
  const doc::DeviceId lowBlock = u.info(g).roles.monoLow, highBlock = u.info(g).roles.monoHigh;
  const uint32_t low = doc::kImagerMonoLowElement, high = doc::kImagerMonoHighElement;
  auto drag = [&](uint32_t id, double hz) {
    const Vec2 to = u.tabAt(g, id, hz);
    u.stroke({u.tab(g, id), to});
    u.d.up(to);
    u.settle();
  };
  u.setHz(highBlock, 1000.0);
  drag(low, 5000.0);  // stops at the other
  CHECK(u.hzOf(lowBlock) == doctest::Approx(1000.0).epsilon(1e-6));
  CHECK(u.hzOf(highBlock) == doctest::Approx(1000.0).epsilon(1e-6));
  {
    const panel::MonoEdgeShown lo = u.edge(g, low), hi = u.edge(g, high);
    CHECK(lo.y == doctest::Approx(hi.y));
    CHECK(hi.tab.y1 <= lo.tab.y0 + 0.01f);  // one above the line, one below: both can be taken
  }
  drag(low, 100.0);
  CHECK(u.hzOf(lowBlock) == doctest::Approx(100.0).epsilon(0.02));
  drag(low, 1000.0);
  drag(high, 3000.0);
  CHECK(u.hzOf(highBlock) == doctest::Approx(3000.0).epsilon(0.02));
  CHECK(u.hzOf(lowBlock) == doctest::Approx(1000.0).epsilon(0.02));
  // Met at the bottom: the tabs are one place; Mono Low is at its end, so the press is Mono High's.
  u.setHz(lowBlock, 20.0);
  u.setHz(highBlock, 20.0);
  CHECK(u.edge(g, low).tab.y0 == doctest::Approx(u.edge(g, high).tab.y0));
  drag(high, 500.0);
  CHECK(u.hzOf(highBlock) == doctest::Approx(500.0).epsilon(0.02));
  CHECK(u.hzOf(lowBlock) == doctest::Approx(20.0));
  // Met at the top: Mono Low's.
  u.setHz(highBlock, 20000.0);
  u.setHz(lowBlock, 20000.0);
  drag(low, 500.0);
  CHECK(u.hzOf(lowBlock) == doctest::Approx(500.0).epsilon(0.02));
  CHECK(u.hzOf(highBlock) == doctest::Approx(20000.0));
}

TEST_CASE("render: the Stereo Imager's face matches its golden") { checkImage("stereo-imager-face", faceImage()); }

TEST_CASE("render: the Stereo Imager's face with Mono Low at 120 Hz and Mono High at 12 kHz matches its golden (SI.7)") {
  checkImage("stereo-imager-mono", faceImage(120.0, 12000.0));
}
