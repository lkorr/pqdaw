// SW.U2 (docs/plans/UX.md "SW"): the hover-help audit. Every interactive element of every built-in module's panel (and of
// every group panel nested in one: the Wavetable Synth's tabs, the Sampler's sections, the Drum Sampler's pads …) says
// what it does in the info view: its body is more than the bare readout ("1.00 kHz. Drag …") a control without help
// gives. A new stock control without help (doc::controlHelp, the element's own "help" style field or its own describe)
// fails here, named as "<module key> › <kind> "<title>"".
#include <doctest/doctest.h>

#include <map>
#include <functional>
#include <memory>
#include <regex>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#include "pq/document/devices.h"
#include "pq/document/edit_devices.h"
#include "pq/document/edit_tracks.h"
#include "pq/document/modules.h"
#include "pq/document/modules_imager.h"
#include "pq/document/panel.h"
#include "pq/ui/overlay.h"
#include "pq/ui/test_driver.h"
#include "pq/views/arrangement/arrangement.h"
#include "pq/views/circuit/node_catalog.h"
#include "pq/views/fake_transport.h"
#include "pq/views/panel/element.h"
#include "pq/views/panel/group_panel_face.h"
#include "pq/views/project_patch/project_patch_view.h"
#include "pq/views/shell/shell.h"
#include "pq/views/view_context.h"
#include "views_test_util.h"
#include "../../src/views/src/shell/shell_widgets.h"

using namespace pq;
using namespace pq::ui;
using namespace pq::views;

namespace {

const doc::DeviceLibrary& devLib() {
  static std::unique_ptr<doc::DeviceLibrary> lib = [] {
    auto r = doc::loadDeviceLibrary(std::string(PQ_TEST_DATA_DIR) + "/../stdlib");
    REQUIRE_MESSAGE(r.ok(), (r.ok() ? std::string() : r.error().message));
    return std::move(*r);
  }();
  return *lib;
}

// Group `g`'s panel's interactive elements whose info body is empty or only the readout, keyed "<module> › <kind>
// "<title>"" (→ one example body).
void auditGroup(ViewContext& ctx, doc::DeviceId g, std::map<std::string, std::string>& missing, int& checked) {
  const doc::Device* gd = doc::findDevice(*ctx.doc(), g).device;
  if (gd == nullptr || gd->panel == nullptr || gd->panel->elements.empty()) return;
  const std::string where = gd->module.empty() ? "(" + gd->name + ")" : gd->module;
  TestDriver d(400, 300, 1.0f);
  panel::PanelHost* host = nullptr;
  auto f = std::make_unique<panel::GroupPanelFace>(panel::docPanelSource(ctx, g),
                                                   panel::makeDocPanelTarget(ctx, g, [&host]() -> Widget* { return host; }));
  panel::GroupPanelFace* face = f.get();
  host = &d.setRoot<panel::PanelHost>("panel", std::move(f));
  d.tree().layoutNow();
  for (size_t i = 0; i < face->elementCount(); ++i) {
    const panel::Element& e = face->element(i);
    if (!e.interactive() || e.desc().kind == "embed") continue;  // (an embedded panel is audited as its own group)
    ++checked;
    std::string title, body;
    e.describe(face->target(), title, body);
    // Bare: no text, or the generic text (Element::describe: the value, its range, the gestures) with no help line
    // before it ("<help>. Now: <value> …") — an element with a describe of its own says more than that.
    bool bare = body.empty();
    if (!bare && e.binding() != nullptr && face->target().info(*e.binding()).valid) {
      std::string t0, base;
      e.Element::describe(face->target(), t0, base);
      bare = base.find(". Now: ") == std::string::npos && body.starts_with(base);
    }
    std::string key;  // (what doc::controlHelp is asked for)
    if (const doc::Binding* b = e.binding()) {
      const doc::Device* bd = doc::findDevice(*ctx.doc(), b->device).device;
      key = " [" + (b->name == "value" || b->name == doc::kActiveSetting ? (bd ? bd->name : std::string("?")) : b->name) + "]";
    }
    if (bare) missing.emplace(where + " › " + e.desc().kind + " \"" + title + "\"" + key, body);
  }
  d.tree().setRoot(std::make_unique<Widget>());
}

}  // namespace

TEST_CASE("SW.U2 help audit: every interactive element of every built-in module's panels says what it does") {
  std::map<std::string, std::string> missing;
  int checked = 0;
  for (const doc::ModuleInfo& m : doc::moduleInfos()) {
    CAPTURE(m.name);
    FakeTransport port;
    ViewContext ctx{port};
    ctx.setDeviceLibrary(&devLib());
    doc::DocumentStore& st = ctx.store();
    auto t = doc::ops::createTrack(*st.current(), st.ids(), doc::TrackKind::Audio, {}, "Audio");
    REQUIRE(t.ok());
    REQUIRE(st.dispatch(t->command).ok());
    auto e = doc::ops::pasteBlocks(*st.current(), st.ids(), t->tracks.at(0), doc::moduleBlocks(m.kind));
    REQUIRE_MESSAGE(e.ok(), (e.ok() ? std::string() : e.error().message));
    REQUIRE(st.dispatch(e->command).ok());
    for (const doc::DevicePtr& dv : doc::findTrackPtr(*ctx.doc(), t->tracks.at(0))->devices)
      if (dv && doc::isGroupDevice(*dv)) auditGroup(ctx, dv->id, missing, checked);
  }
  std::ostringstream s;
  for (const auto& [k, body] : missing) s << "\n  " << k << ": " << body.substr(0, 60);
  MESSAGE("interactive elements checked: " << checked);
  CHECK_MESSAGE(missing.empty(), missing.size() << " stock controls without help:" << s.str());
}

// ---- SW.U3: menu entries and ports ----------------------------------------------------------------------------------

namespace {

constexpr const char* kArr = "main/body/top/track-area/arrangement";
constexpr const char* kInfo = "main/body/bottom/info";

// Every entry of menu `m` and of its submenus (opened as the user opens them) has a help line (Menu::helpFor: its own,
// the stock table's for its label, or its submenu item's); the ones without, as "<path> > <label>".
void walkMenu(Menu& m, const std::string& path, std::set<std::string>& missing, int& checked, int depth = 0) {
  for (int32_t i = 0; i < static_cast<int32_t>(m.items().size()); ++i) {
    const MenuItem& it = m.items()[static_cast<size_t>(i)];
    if (it.separator) continue;
    ++checked;
    m.setHighlighted(i);
    if (m.helpFor(i).empty()) missing.insert(path + " > " + it.label);
    if (!it.submenu.empty() && depth < 4)
      if (Menu* sub = m.openSubmenu()) {
        walkMenu(*sub, path + " > " + it.label, missing, checked, depth + 1);
        m.closeSubmenu();
      }
  }
}

Menu* topMenu(Shell& shell) {
  for (size_t i = shell.overlay().childCount(); i-- > 0;)
    if (auto* m = dynamic_cast<Menu*>(&shell.overlay().child(i))) return m;
  return nullptr;
}

// Right-clicks at `p` (real dispatch) and audits the menu that opens (as `what`); closes it.
void auditAt(TestDriver& d, Shell& shell, Vec2 p, const std::string& what, std::set<std::string>& missing, int& checked) {
  CAPTURE(what);
  d.click(p, mod::kNone, PointerButton::Right);
  d.step();
  Menu* m = topMenu(shell);
  REQUIRE_MESSAGE(m != nullptr, what);
  walkMenu(*m, what, missing, checked);
  shell.overlay().closeAll();
  d.step();
}

std::string listOf(const std::set<std::string>& s) {
  std::ostringstream o;
  for (const std::string& k : s) o << "\n  " << k;
  return o.str();
}

doc::TrackId trackWithModule(ViewContext& ctx, doc::ModuleKind k) {
  doc::DocumentStore& st = ctx.store();
  auto t = doc::ops::createTrack(*st.current(), st.ids(), doc::TrackKind::Audio, {}, "Audio");
  REQUIRE(t.ok());
  REQUIRE(st.dispatch(t->command).ok());
  auto e = doc::ops::pasteBlocks(*st.current(), st.ids(), t->tracks.at(0), doc::moduleBlocks(k));
  REQUIRE_MESSAGE(e.ok(), (e.ok() ? std::string() : e.error().message));
  REQUIRE(st.dispatch(e->command).ok());
  return t->tracks.at(0);
}

}  // namespace

TEST_CASE("SW.U3 help audit: every stock menu entry says what it does (menu bar, arrangement and patch context menus)") {
  std::set<std::string> missing;
  int checked = 0;
  {  // The menu bar; the arrangement's track header, clip and lane menus (the arrangement fixture).
    FakeTransport port;
    ViewContext ctx{port};
    ctx.setDeviceLibrary(&devLib());
    REQUIRE(ctx.openProject(views::test::fixtureDir("arrangement")).ok());
    TestDriver d(1280, 800);
    auto s = Shell::create(d.tree(), ctx);
    REQUIRE(s.ok());
    Shell& shell = **s;
    d.tree().layoutNow();
    auto* bar = dynamic_cast<shell::MenuBar*>(d.find("main/menu-bar"));
    REQUIRE(bar != nullptr);
    for (int32_t i = 0; i < shell::MenuBar::kMenus; ++i) {
      const IRect t = bar->titleRect(i);
      d.click({t.x + t.w * 0.5f, t.y + t.h * 0.5f});
      d.step();
      Menu* m = bar->openMenu();
      REQUIRE(m != nullptr);
      walkMenu(*m, "Menu bar", missing, checked);
      shell.overlay().closeAll();
      d.step();
    }
    auto* arr = dynamic_cast<ArrangementView*>(d.find(kArr));
    REQUIRE(arr != nullptr);
    const doc::Track* first = nullptr;
    const doc::Track* withClip = nullptr;
    doc::forEachTrack(*ctx.doc(), [&](const doc::Track& t, const doc::Track*) {
      if (first == nullptr && t.kind != doc::TrackKind::Master) first = &t;
      if (withClip == nullptr && !t.clips.empty()) withClip = &t;
    });
    REQUIRE(first != nullptr);
    REQUIRE(withClip != nullptr);
    TrackHeader* h = arr->header(first->id);
    REQUIRE(h != nullptr);
    const IRect tr = h->titleRect();
    auditAt(d, shell, {tr.x + tr.w * 0.5f, tr.y + tr.h * 0.5f}, "Track header", missing, checked);
    int32_t row = -1;
    const auto rows = arr->rows();
    for (size_t i = 0; i < rows.size(); ++i)
      if (rows[i].id == withClip->id) row = static_cast<int32_t>(i);
    REQUIRE(row >= 0);
    arr->revealRow(row);
    d.tree().layoutNow();
    const IRect lane = arr->rowLaneRect(row);
    const float cx = arr->xOfTick(static_cast<double>(withClip->clips.front().start())) + 6.0f;
    auditAt(d, shell, {cx, lane.y + 7.0f}, "Clip", missing, checked);
    auditAt(d, shell, {static_cast<float>(lane.right() - 6), lane.bottom() - 8.0f}, "Lane", missing, checked);
  }
  {  // The project patch: a module block, its band's empty space, a mixer face.
    FakeTransport port;
    ViewContext ctx{port};
    ctx.setDeviceLibrary(&devLib());
    REQUIRE(project_patch::buildSketchProject(ctx.store()).ok());
    const doc::TrackId lfoTrack = trackWithModule(ctx, doc::ModuleKind::Lfo);
    TestDriver d(1280, 800);
    auto s = Shell::create(d.tree(), ctx);
    REQUIRE(s.ok());
    Shell& shell = **s;
    project_patch::ProjectPatchView* v = findProjectPatch(shell);
    REQUIRE(v != nullptr);
    v->setShown(true, false);
    v->focusBand(lfoTrack, false);
    d.tree().layoutNow();
    const project_patch::ProjectPatch& pp = v->patch();
    const project_patch::ProjectCanvas& c = v->canvas();
    const uint32_t band = pp.bandOf(lfoTrack);
    REQUIRE(band != project_patch::kNone);
    uint32_t device = project_patch::kNone, mixer = project_patch::kNone;
    for (uint32_t i = 0; i < pp.nodes.size(); ++i) {
      const project_patch::Node& n = pp.nodes[i];
      if (n.band != band) continue;
      if (n.kind == project_patch::NodeKind::Mixer && mixer == project_patch::kNone) mixer = i;
      if (n.kind == project_patch::NodeKind::Device && n.group && device == project_patch::kNone) device = i;
    }
    REQUIRE(device != project_patch::kNone);
    REQUIRE(mixer != project_patch::kNone);
    const project_patch::Node& dn = pp.nodes[device];
    // (a panel block's title bar: its body holds controls)
    auditAt(d, shell, c.toDevice({dn.x + dn.w * 0.5f, dn.y + 4.0f}), "Patch block", missing, checked);
    const project_patch::Band& b = pp.bands[band];
    Vec2 empty{-1.0f, -1.0f};
    const IRect cr = c.rect();
    for (float y = b.y + project_patch::metrics::kTitle + 4.0f; y < b.y + b.h - 2.0f && empty.x < 0.0f; y += 5.0f)
      for (float x = b.x0 + 4.0f; x < b.x1 && empty.x < 0.0f; x += 7.0f) {
        const Vec2 p = c.toDevice({x, y});
        if (p.x < cr.x + 4 || p.y < cr.y + 4 || p.x > cr.right() - 4 || p.y > cr.bottom() - 4) continue;
        if (c.nodeAt(p) == project_patch::kNone && c.bandAt(p) == band && c.hitTest(p).kind == circuit::CanvasHit::Kind::None && v->laneAt(p) == project_patch::kNone &&
            c.laneEdgeAt(p).kind == project_patch::ProjectCanvas::LaneEdgeHit::Kind::None &&
            !(v->ruler() && v->ruler()->visible() && v->ruler()->rect().contains(p)))
          empty = p;
      }
    REQUIRE(empty.x >= 0.0f);
    auditAt(d, shell, empty, "Patch band", missing, checked);
    const project_patch::Node& mn = pp.nodes[mixer];
    auditAt(d, shell, c.toDevice({mn.x + 40.0f * mn.scale, mn.y + 64.0f * mn.scale}), "Patch mixer", missing, checked);
  }
  MESSAGE("menu entries checked: " << checked);
  CHECK(checked > 100);
  CHECK_MESSAGE(missing.empty(), missing.size() << " stock menu entries without help:" << listOf(missing));
}

// Real dispatch: the pointer on a menu entry shows its line in the shell's info view (the menu bar's Options menu).
TEST_CASE("SW.U3: hovering a menu entry shows its help in the info view") {
  FakeTransport port;
  ViewContext ctx{port};
  TestDriver d(1280, 800);
  auto s = Shell::create(d.tree(), ctx);
  REQUIRE(s.ok());
  d.tree().layoutNow();
  auto* bar = dynamic_cast<shell::MenuBar*>(d.find("main/menu-bar"));
  auto* info = dynamic_cast<shell::InfoView*>(d.find(kInfo));
  REQUIRE(bar != nullptr);
  REQUIRE(info != nullptr);
  const IRect t = bar->titleRect(4);  // Options (its grid entries are always enabled)
  d.click({t.x + t.w * 0.5f, t.y + t.h * 0.5f});
  d.step();
  Menu* m = bar->openMenu();
  REQUIRE(m != nullptr);
  auto entryAfter = [&](int32_t from) {
    for (int32_t i = from + 1; i < static_cast<int32_t>(m->items().size()); ++i)
      if (m->selectable(i)) return i;
    return -1;
  };
  const int32_t k = entryAfter(-1);
  REQUIRE(k >= 0);
  const IRect r = m->itemRect(k);
  d.move({r.x + r.w * 0.5f, r.y + r.h * 0.5f});
  d.step();
  CHECK(m->highlighted() == k);
  CHECK(info->title() == m->items()[static_cast<size_t>(k)].label);
  REQUIRE_FALSE(m->helpFor(k).empty());
  CHECK(info->body().find(std::string(m->helpFor(k))) == 0);
  // The next entry: the text follows while the pointer stays on the menu.
  const int32_t k2 = entryAfter(k);
  REQUIRE(k2 >= 0);
  const IRect r2 = m->itemRect(k2);
  d.move({r2.x + r2.w * 0.5f, r2.y + r2.h * 0.5f});
  d.step();
  CHECK(info->title() == m->items()[static_cast<size_t>(k2)].label);
}

// The Tab menu (the node menu): every stock catalog entry has the description its highlighted row shows in the info
// view (NodeMenu::info), in both catalogs (the project patch's, the circuit editor's).
TEST_CASE("SW.U3 help audit: every Tab-menu entry has a description") {
  std::set<std::string> missing;
  size_t checked = 0;
  for (const auto scope : {circuit::NodeCatalog::Scope::Project, circuit::NodeCatalog::Scope::Circuit}) {
    const auto cat = circuit::nodeCatalog(scope, &devLib());
    REQUIRE(cat != nullptr);
    for (const circuit::NodeEntry& e : cat->entries) {
      ++checked;
      if (e.description.empty()) missing.insert(e.key);
    }
  }
  MESSAGE("Tab-menu entries checked: " << checked);
  CHECK(checked > 100);
  CHECK_MESSAGE(missing.empty(), missing.size() << " Tab-menu entries without a description:" << listOf(missing));
}

// Every built-in module's main input and output, and every jack on its panels, has a port help line.
TEST_CASE("SW.U3 help audit: every built-in module's ports say what they carry") {
  std::set<std::string> missing;
  int checked = 0;
  for (const doc::ModuleInfo& m : doc::moduleInfos()) {
    CAPTURE(m.name);
    for (const char* p : {"In", "Out"}) {
      ++checked;
      if (doc::portHelp(m.key, p).empty()) missing.insert(std::string(m.key) + " > " + p);
    }
    FakeTransport port;
    ViewContext ctx{port};
    ctx.setDeviceLibrary(&devLib());
    const doc::TrackId t = trackWithModule(ctx, m.kind);
    for (const doc::DevicePtr& dv : doc::findTrackPtr(*ctx.doc(), t)->devices) {
      if (!dv || !doc::isGroupDevice(*dv) || !dv->hasPanel()) continue;
      for (const doc::PanelElement& el : dv->panel->elements) {
        if (el.kind != "jack" || el.binding(0) == nullptr) continue;
        ++checked;
        if (doc::jackHelp(*ctx.doc(), *dv, *el.binding(0)).empty())
          missing.insert(std::string(m.key) + " > " + (dv->module.empty() ? "(" + dv->name + ")" : dv->module) + " jack " +
                         doc::jackKey(*ctx.doc(), *dv, *el.binding(0)));
      }
    }
  }
  MESSAGE("ports checked: " << checked);
  CHECK_MESSAGE(missing.empty(), missing.size() << " stock ports without help:" << listOf(missing));
}

// Real dispatch: the pointer on a module's pins in the project patch (the Envelope Follower: its Out is a jack on its
// panel, its In the block's main pin) shows the port's line in the info view.
TEST_CASE("SW.U3: hovering a module's port in the project patch shows what it carries") {
  FakeTransport port;
  ViewContext ctx{port};
  ctx.setDeviceLibrary(&devLib());
  const doc::TrackId t = trackWithModule(ctx, doc::ModuleKind::EnvelopeFollower);
  TestDriver d(1280, 800);
  auto s = Shell::create(d.tree(), ctx);
  REQUIRE(s.ok());
  project_patch::ProjectPatchView* v = findProjectPatch(**s);
  REQUIRE(v != nullptr);
  v->setShown(true, false);
  v->focusBand(t, false);
  d.tree().layoutNow();
  d.step();
  auto* info = dynamic_cast<shell::InfoView*>(d.find(kInfo));
  REQUIRE(info != nullptr);
  const project_patch::ProjectPatch& pp = v->patch();
  uint32_t ef = project_patch::kNone;
  for (uint32_t i = 0; i < pp.nodes.size(); ++i)
    if (pp.nodes[i].kind == project_patch::NodeKind::Device && pp.nodes[i].group)
      if (const doc::Device* g = doc::findDevice(*ctx.doc(), pp.nodes[i].device).device; g != nullptr && g->module == "envelope_follower") ef = i;
  REQUIRE(ef != project_patch::kNone);
  const project_patch::Node& n = pp.nodes[ef];
  const int32_t out = n.output("y");
  REQUIRE(out >= 0);
  CHECK(n.outputs[static_cast<size_t>(out)].jack);
  d.move(v->canvas().toDevice(v->canvas().portWorld(ef, static_cast<uint32_t>(out), false)));
  d.step();
  CAPTURE(info->title());
  CAPTURE(info->body());
  CHECK(info->title().ends_with("output Out"));
  CHECK(info->body().find(std::string(doc::portHelp("envelope_follower", "Out"))) == 0);
  const uint32_t in = static_cast<uint32_t>(std::max(n.mainIn, 0));
  REQUIRE(in < n.inputs.size());
  REQUIRE_FALSE(n.inputs[in].anchored);
  d.move(v->canvas().toDevice(v->canvas().portWorld(ef, in, true)));
  d.step();
  CAPTURE(info->title());
  CHECK(info->title().ends_with("input In"));
  CHECK(info->body().find(std::string(doc::portHelp("envelope_follower", "In"))) == 0);
}

TEST_CASE("help audit (audit ux-16): no help text of the main window names a milestone of the project") {
  FakeTransport port;
  ViewContext ctx{port};
  TestDriver d(1600, 900);
  REQUIRE(ctx.openProject(pq::views::test::fixtureDir("mixer")).ok());
  auto s = Shell::create(d.tree(), ctx);
  REQUIRE(s.ok());
  ctx.setBrowserVisible(true);
  ctx.setDetailVisible(true);
  d.tree().layoutNow();
  const std::regex milestone("\\bM[0-9]+\\b");
  int told = 0;
  bool arm = false, sync = false;
  std::function<void(const Widget&)> walk = [&](const Widget& w) {
    const InfoText t = infoFor(&w);
    if (!t.body.empty()) {
      ++told;
      arm = arm || t.title == "Arm Recording";
      sync = sync || t.title == "Raw / Sync";
      const std::string body(t.body);
      CAPTURE(body);
      CHECK_FALSE(std::regex_search(body, milestone));
    }
    for (size_t i = 0; i < w.childCount(); ++i) walk(w.child(i));
  };
  walk(*d.root());
  CHECK(told > 20);
  CHECK(arm);
  CHECK(sync);
}
