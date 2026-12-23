// SW.U4 (docs/plans/UX.md "SW"): the KEYBOARD AUDIT — everything the pointer reaches, the keys reach too, through the
// real window dispatch (TestDriver::keyDown into the UiTree):
//   - every interactive element of every built-in module's panel (and of every group panel nested in one) takes the
//     keyboard focus with Tab and does something on Up, Enter or Space (a value steps, a type-in or a menu opens, a
//     toggle flips) — GroupPanelFace::focusControl / pressFocused;
//   - every entry of every menu-bar menu is reachable with F10 and the arrows (submenus with Right);
//   - the context menus (a clip's, a track's, a project-patch block's) open with the context-menu key (Menu, Shift+F10)
//     on the selection, the same menu a right-click there opens;
//   - the project patch: the arrows walk the blocks, Enter gives the selected block's controls the keys, Esc gives them back.
// A new stock control the keyboard cannot reach or operate fails here, named "<module> › <kind> "<title>"".
#include <doctest/doctest.h>

#include <cstdlib>
#include <map>
#include <memory>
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

std::string listOf(const std::set<std::string>& s) {
  std::ostringstream o;
  for (const std::string& k : s) o << "\n  " << k;
  return o.str();
}

// Group `g`'s panel in a PanelHost (with an overlay layer for its menus), entered with Tab from nothing focused.
// unreached: interactive shown elements Tab never focused; inert: ones with a control where Up, Down, Enter and Space all
// did nothing; displays: ones without a control where the keys did nothing.
void auditGroupKeys(ViewContext& ctx, doc::DeviceId g, std::set<std::string>& unreached, std::set<std::string>& inert,
                    std::set<std::string>& displays, int& checked) {
  const doc::Device* gd = doc::findDevice(*ctx.doc(), g).device;
  if (gd == nullptr || gd->panel == nullptr || gd->panel->elements.empty()) return;
  const std::string where = gd->module.empty() ? "(" + gd->name + ")" : gd->module;
  TestDriver d(480, 360, 1.0f);
  REQUIRE(d.enableGpu().ok());  // (painted, as on screen: displays lay their handles out when they paint)
  Widget& root = d.setRoot<Widget>("root");
  panel::PanelHost* host = nullptr;
  auto f = std::make_unique<panel::GroupPanelFace>(panel::docPanelSource(ctx, g),
                                                   panel::makeDocPanelTarget(ctx, g, [&host]() -> Widget* { return host; }));
  panel::GroupPanelFace* face = f.get();
  host = &root.add<panel::PanelHost>("panel", std::move(f));
  auto& overlay = root.add<OverlayLayer>("overlay");
  d.tree().layoutNow();
  d.step();
  auto name = [&](int32_t i) {
    std::string title, body;
    const panel::Element& e = face->element(static_cast<size_t>(i));
    e.describe(face->target(), title, body);
    return where + " › " + std::string(e.desc().kind) + " \"" + title + "\"";
  };
  // Reach: Tab from nothing focused enters the panel; Tab walks it; past the last control the keys leave it.
  const std::vector<int32_t> order = face->focusOrder();
  std::set<int32_t> visited;
  d.tree().setFocus(nullptr);
  d.keyDown(key::kTab);
  for (size_t guard = 0; guard < 8 * order.size() + 64 && face->keyFocusPart() >= 0; ++guard) {
    visited.insert(face->keyFocusPart());
    d.keyDown(key::kTab);
  }
  for (const int32_t i : order) {
    ++checked;
    if (!visited.contains(i)) unreached.insert(name(i));
  }
  // Operate: each element focused by Tab, then Up, Enter, Space until one of them does something.
  doc::DocumentStore& st = ctx.store();
  for (const int32_t i : order) {
    if (!visited.contains(i)) continue;
    d.tree().setFocus(nullptr);
    face->focusLost();
    d.keyDown(key::kTab);
    for (size_t guard = 0; guard < 8 * order.size() + 64 && face->keyFocusPart() >= 0 && face->keyFocusPart() != i; ++guard) d.keyDown(key::kTab);
    if (face->keyFocusPart() != i) continue;  // (a control before it changed what is shown; it was reached above)
    const panel::Element& e = face->element(static_cast<size_t>(i));
    bool acted = false;
    for (const Key k : {key::kUp, key::kDown, key::kReturn, key::kSpace}) {
      const doc::Project* before = st.current().get();
      const std::string status = ctx.status();
      const std::optional<double> sel = e.selection(face->target());
      const bool used = d.keyDown(k) != KeyResult::Unhandled;
      d.step();
      const bool menu = overlay.top() != nullptr;
      acted = used && (st.current().get() != before || e.selection(face->target()) != sel || face->wantsText() || menu ||
                       face->popupRect().has_value() || face->keyFocusPart() != i || ctx.status() != status);
      if (menu) overlay.closeAll();
      if (face->wantsText()) d.keyDown(key::kEscape);
      if (st.current().get() != before) (void)st.undo();
      d.step();
      if (acted) break;
    }
    if (acted) continue;
    // An element with no control of its own (an analyser's display, a mod source's cable handle, a sample well) has
    // nothing for the keys to set: listed apart, not a failure (its pointer gestures are drags or drops).
    bool controls = false;
    e.visitControls([&](const doc::Binding& b, const Rect&) {
      const panel::BoundInfo& bi = face->target().info(b);
      controls = controls || (b.kind == doc::BindingKind::Control && bi.valid && bi.editable);
    });
    (controls ? inert : displays).insert(name(i));
  }
  d.tree().setRoot(std::make_unique<Widget>());
}

}  // namespace

TEST_CASE("SW.U4 keyboard audit: every interactive element of every built-in module's panels is reached by Tab and operated by keys" *
          doctest::test_suite("slow")) {  // (~60 s: every panel painted)
  std::set<std::string> unreached, inert, displays;
  int checked = 0;
  for (const doc::ModuleInfo& m : doc::moduleInfos()) {
    CAPTURE(m.name);
    FakeTransport port;
    ViewContext ctx{port};
    ctx.setDeviceLibrary(&devLib());
    const doc::TrackId t = trackWithModule(ctx, m.kind);
    std::vector<doc::DeviceId> groups;
    for (const doc::DevicePtr& dv : doc::findTrackPtr(*ctx.doc(), t)->devices)
      if (dv && doc::isGroupDevice(*dv)) groups.push_back(dv->id);
    for (const doc::DeviceId g : groups) auditGroupKeys(ctx, g, unreached, inert, displays, checked);
  }
  MESSAGE("interactive elements checked: " << checked << "; without a control for the keys (displays, cable handles, wells): "
                                           << displays.size() << listOf(displays));
  CHECK(checked > 1000);
  CHECK_MESSAGE(unreached.empty(), unreached.size() << " stock controls Tab does not reach:" << listOf(unreached));
  CHECK_MESSAGE(inert.empty(), inert.size() << " stock controls no key operates (Up, Down, Enter, Space):" << listOf(inert));
}

// ---- the menu bar ---------------------------------------------------------------------------------------------------

namespace {

Menu* topMenu(Shell& shell) {
  OverlayLayer& o = shell.overlay();
  for (size_t i = o.childCount(); i-- > 0;)
    if (auto* m = dynamic_cast<Menu*>(&o.child(i))) return m;
  return nullptr;
}
Menu* deepest(Menu* m) {
  while (m != nullptr && m->submenu() != nullptr) m = m->submenu();
  return m;
}

// Walks menu `m` (it holds the key focus) with Down alone: every selectable entry is highlighted on the way; each
// submenu opens with Right, is walked the same way and closes with Left. Entries never highlighted: `missing`.
void walkKeys(TestDriver& d, Menu& m, const std::string& path, std::set<std::string>& missing, int& checked, int depth = 0) {
  std::set<int32_t> want, seen;
  for (int32_t i = 0; i < static_cast<int32_t>(m.items().size()); ++i)
    if (m.selectable(i)) want.insert(i);
  for (size_t k = 0; k < m.items().size() + 1 && seen.size() < want.size(); ++k) {
    d.keyDown(key::kDown);
    const int32_t h = m.highlighted();
    if (h < 0 || seen.contains(h)) continue;
    seen.insert(h);
    ++checked;
    const MenuItem& it = m.items()[static_cast<size_t>(h)];
    if (!it.submenu.empty() && depth < 4) {
      d.keyDown(key::kRight);
      if (Menu* sub = m.submenu()) {
        walkKeys(d, *sub, path + " > " + it.label, missing, checked, depth + 1);
        d.keyDown(key::kLeft);
      } else {
        missing.insert(path + " > " + it.label + " (Right opened no submenu)");
      }
    }
  }
  for (const int32_t i : want)
    if (!seen.contains(i)) missing.insert(path + " > " + m.items()[static_cast<size_t>(i)].label);
}

}  // namespace

TEST_CASE("SW.U4 keyboard audit: every menu-bar entry is reached with F10 and the arrows") {
  FakeTransport port;
  ViewContext ctx{port};
  ctx.setDeviceLibrary(&devLib());
  REQUIRE(ctx.openProject(views::test::fixtureDir("arrangement")).ok());
  TestDriver d(1280, 800);
  auto s = Shell::create(d.tree(), ctx);
  REQUIRE(s.ok());
  Shell& shell = **s;
  d.tree().layoutNow();
  d.step();
  std::set<std::string> missing;
  int checked = 0;
  d.keyDown(key::kF1 + 9);  // F10: File
  d.step();
  std::set<std::string> titles;
  for (int32_t i = 0; i < shell::MenuBar::kMenus; ++i) {
    Menu* m = topMenu(shell);
    REQUIRE_MESSAGE(m != nullptr, "menu " << i);
    REQUIRE(!m->items().empty());
    const std::string title = "Menu " + std::to_string(i) + " (" + m->items().front().label + "…)";
    titles.insert(title);
    walkKeys(d, *deepest(m), title, missing, checked);
    d.keyDown(key::kRight);  // (on an entry without a submenu: the next menu)
    d.step();
  }
  CHECK(titles.size() == static_cast<size_t>(shell::MenuBar::kMenus));
  d.keyDown(key::kEscape);
  MESSAGE("menu-bar entries reached by keys: " << checked);
  CHECK(checked > 30);  // (the enabled entries of the five menus and their submenus in this fixture)
  CHECK_MESSAGE(missing.empty(), missing.size() << " menu-bar entries the keys do not reach:" << listOf(missing));
}

// ---- context menus --------------------------------------------------------------------------------------------------

namespace {

std::vector<std::string> labels(const Menu& m) {
  std::vector<std::string> out;
  for (const MenuItem& it : m.items()) out.push_back(it.label);
  return out;
}

// The menu the context-menu key `k` (mods `mods`) opens with the focus where it is; closed again.
std::vector<std::string> keyMenu(TestDriver& d, Shell& shell, Key k, Mods mods) {
  d.keyDown(k, mods);
  d.step();
  Menu* m = topMenu(shell);
  REQUIRE(m != nullptr);
  // its entries take the keys at once (Down highlights the first selectable one)
  d.keyDown(key::kDown);
  CHECK(m->highlighted() >= 0);
  std::vector<std::string> out = labels(*m);
  d.keyDown(key::kEscape);
  d.step();
  CHECK(topMenu(shell) == nullptr);
  return out;
}
std::vector<std::string> pointerMenu(TestDriver& d, Shell& shell, Vec2 p) {
  d.click(p, mod::kNone, PointerButton::Right);
  d.step();
  Menu* m = topMenu(shell);
  REQUIRE(m != nullptr);
  std::vector<std::string> out = labels(*m);
  shell.overlay().closeAll();
  d.step();
  return out;
}

}  // namespace

TEST_CASE("SW.U4 keyboard audit: the context-menu key opens the selection's menu (clip, track; Menu and Shift+F10)") {
  FakeTransport port;
  ViewContext ctx{port};
  ctx.setDeviceLibrary(&devLib());
  REQUIRE(ctx.openProject(views::test::fixtureDir("arrangement")).ok());
  TestDriver d(1280, 800);
  auto s = Shell::create(d.tree(), ctx);
  REQUIRE(s.ok());
  Shell& shell = **s;
  d.tree().layoutNow();
  auto* arr = dynamic_cast<ArrangementView*>(d.find("main/body/top/track-area/arrangement"));
  REQUIRE(arr != nullptr);
  const doc::Track* withClip = nullptr;
  doc::forEachTrack(*ctx.doc(), [&](const doc::Track& t, const doc::Track*) {
    if (withClip == nullptr && !t.clips.empty()) withClip = &t;
  });
  REQUIRE(withClip != nullptr);
  int32_t row = -1;
  const auto rows = arr->rows();
  for (size_t i = 0; i < rows.size(); ++i)
    if (rows[i].id == withClip->id) row = static_cast<int32_t>(i);
  REQUIRE(row >= 0);
  arr->revealRow(row);
  d.tree().layoutNow();
  // A clip: selected with the pointer (as a user would), then the key opens the clip's menu.
  const IRect lane = arr->rowLaneRect(row);
  const Vec2 clipAt{arr->xOfTick(static_cast<double>(withClip->clips.front().start())) + 6.0f, lane.y + 7.0f};
  const std::vector<std::string> byPointer = pointerMenu(d, shell, clipAt);
  d.click(clipAt);  // (selects it; the focus goes to the arrangement)
  d.step();
  REQUIRE(arr->selection().clips.size() == 1);
  d.tree().setFocus(arr, true);
  CHECK(keyMenu(d, shell, key::kApplication, mod::kNone) == byPointer);
  CHECK(keyMenu(d, shell, key::kF1 + 9, mod::kShift) == byPointer);
  // A track (no clip selected): its header's menu.
  arr->clearSelection();
  arr->selectTrack(withClip->id);
  d.step();
  TrackHeader* h = arr->header(withClip->id);
  REQUIRE(h != nullptr);
  const IRect tr = h->titleRect();
  const std::vector<std::string> headerMenu = pointerMenu(d, shell, {tr.x + tr.w * 0.5f, tr.y + tr.h * 0.5f});
  arr->clearSelection();
  arr->selectTrack(withClip->id);
  d.tree().setFocus(arr, true);
  d.step();
  CHECK(keyMenu(d, shell, key::kApplication, mod::kNone) == headerMenu);
}

TEST_CASE("SW.U4 keyboard: the project patch — arrows select blocks, Menu opens the block's menu, Enter gives its controls the keys") {
  FakeTransport port;
  ViewContext ctx{port};
  ctx.setDeviceLibrary(&devLib());
  const doc::TrackId t = trackWithModule(ctx, doc::ModuleKind::Lfo);
  TestDriver d(1280, 800);
  auto s = Shell::create(d.tree(), ctx);
  REQUIRE(s.ok());
  Shell& shell = **s;
  project_patch::ProjectPatchView* v = findProjectPatch(shell);
  REQUIRE(v != nullptr);
  v->setShown(true, false);
  v->focusBand(t, false);
  d.tree().layoutNow();
  d.step();
  project_patch::ProjectCanvas& c = v->canvas();
  d.tree().setFocus(&c, true);
  c.clearSelection();
  // The arrows: the block nearest the view's centre first, then neighbours; until the LFO's panel block is selected.
  const project_patch::ProjectPatch& pp = v->patch();
  const project_patch::ProjectScene& ps = v->scene();
  uint32_t lfo = project_patch::kNone;
  for (uint32_t i = 0; i < pp.nodes.size(); ++i)
    if (pp.nodes[i].kind == project_patch::NodeKind::Device && pp.nodes[i].group)
      if (const doc::Device* g = doc::findDevice(*ctx.doc(), pp.nodes[i].device).device; g != nullptr && g->module == "lfo") lfo = i;
  REQUIRE(lfo != project_patch::kNone);
  REQUIRE(lfo < ps.sceneNode.size());
  const uint32_t lfoScene = ps.sceneNode[lfo];
  std::set<uint32_t> walked;
  for (const Key k : {key::kRight, key::kLeft, key::kDown, key::kUp, key::kRight, key::kRight, key::kLeft, key::kLeft, key::kLeft}) {
    if (c.selection().nodes.size() == 1 && c.selection().nodes.front() == lfoScene) break;
    CHECK(d.keyDown(k) != KeyResult::Unhandled);
    REQUIRE(c.selection().nodes.size() == 1);
    walked.insert(c.selection().nodes.front());
  }
  if (!(c.selection().nodes.size() == 1 && c.selection().nodes.front() == lfoScene)) {
    // (the band's layout put it elsewhere: select it directly — the walk above still had to move the selection)
    CHECK(walked.size() >= 2);
    const uint32_t n = lfoScene;
    c.select(std::span<const uint32_t>(&n, 1), {});
  }
  // Menu: the block's menu, as a right-click on its title strip.
  const project_patch::Node& ln = pp.nodes[lfo];
  const std::vector<std::string> byPointer = pointerMenu(d, shell, c.toDevice({ln.x + ln.w * 0.5f, ln.y + 4.0f}));
  c.select(std::span<const uint32_t>(&lfoScene, 1), {});
  d.tree().setFocus(&c, true);
  CHECK(keyMenu(d, shell, key::kApplication, mod::kNone) == byPointer);
  // Enter: the panel's first control takes the keys, its ring shown; Tab moves on, Up steps it (one undo step), Esc
  // gives the keys back to the canvas.
  d.tree().setFocus(&c, true);
  c.select(std::span<const uint32_t>(&lfoScene, 1), {});
  REQUIRE(d.keyDown(key::kReturn) != KeyResult::Unhandled);
  views::Face* face = c.hostedFace(lfoScene);
  REQUIRE(face != nullptr);
  const int32_t first = face->keyFocusPart();
  CHECK(first >= 0);
  d.keyDown(key::kTab);
  CHECK(face->keyFocusPart() >= 0);
  CHECK(face->keyFocusPart() != first);
  d.keyDown(key::kTab, mod::kShift);
  CHECK(face->keyFocusPart() == first);
  const doc::Project* before = ctx.store().current().get();
  d.keyDown(key::kDown);  // (the first control may sit at one end: Up and Down both tried)
  if (ctx.store().current().get() == before) d.keyDown(key::kUp);
  CHECK(ctx.store().current().get() != before);
  d.step();
  face = c.hostedFace(lfoScene);  // (an edit may rebuild the scene's faces)
  REQUIRE(face != nullptr);
  CHECK(face->keyFocusPart() == first);
  d.keyDown(key::kEscape);
  CHECK(face->keyFocusPart() < 0);
  CHECK(c.selection().nodes.size() == 1);  // (the block stays selected: the next Esc deselects)
}

// Tab into a PanelHost from the widget before it: the first control's focus ring is painted in accent.focus.
TEST_CASE("SW.U4: Tab into a panel paints the focused control's ring in accent.focus") {
  FakeTransport port;
  ViewContext ctx{port};
  ctx.setDeviceLibrary(&devLib());
  const doc::TrackId t = trackWithModule(ctx, doc::ModuleKind::Lfo);
  doc::DeviceId g;
  for (const doc::DevicePtr& dv : doc::findTrackPtr(*ctx.doc(), t)->devices)
    if (dv && doc::isGroupDevice(*dv) && dv->hasPanel()) g = dv->id;
  REQUIRE(g.valid());
  TestDriver d(480, 360, 1.0f);
  REQUIRE(d.enableGpu().ok());
  Widget& root = d.setRoot<Widget>("root");
  panel::PanelHost* host = nullptr;
  auto f = std::make_unique<panel::GroupPanelFace>(panel::docPanelSource(ctx, g),
                                                   panel::makeDocPanelTarget(ctx, g, [&host]() -> Widget* { return host; }));
  panel::GroupPanelFace* face = f.get();
  host = &root.add<panel::PanelHost>("panel", std::move(f));
  root.add<OverlayLayer>("overlay");
  d.tree().layoutNow();
  d.step();
  auto ringPixels = [&]() {
    auto img = d.render();
    REQUIRE(img.ok());
    const Rgba want = d.tree().resources()->theme->accent.focus;
    size_t n = 0;
    for (uint32_t y = 0; y < img->height; ++y)
      for (uint32_t x = 0; x < img->width; ++x) {
        const uint8_t* p = img->pixel(x, y);
        n += std::abs(int(p[0]) - int(redOf(want))) <= 6 && std::abs(int(p[1]) - int(greenOf(want))) <= 6 &&
             std::abs(int(p[2]) - int(blueOf(want))) <= 6;
      }
    return n;
  };
  const size_t none = ringPixels();
  d.keyDown(key::kTab);
  REQUIRE(face->keyFocusPart() >= 0);
  d.step();
  CHECK(ringPixels() > none + 20);
  // A pointer press elsewhere on the panel: the ring goes (pointer focus shows none).
  d.click({2.0f, 2.0f});
  d.step();
  CHECK(face->keyFocusPart() < 0);
}

// ---- Tab order ------------------------------------------------------------------------------------------------------

// F6 (TB.5: it was Ctrl+Tab) from nothing focused, in the shell (the arrangement fixture; and with the project patch shown): every stop is a
// shown widget with a rect, a cycle visits each once, and the stops of one region (the control bar, the browser, the
// track area, the detail view …) come together: Tab never leaves a region and comes back within a cycle.
TEST_CASE("SW.U4 keyboard audit: F6 order in the shell is a cycle that visits each region's stops together") {
  for (const bool patch : {false, true}) {
    CAPTURE(patch);
    FakeTransport port;
    ViewContext ctx{port};
    ctx.setDeviceLibrary(&devLib());
    REQUIRE(ctx.openProject(views::test::fixtureDir("arrangement")).ok());
    TestDriver d(1280, 800);
    auto s = Shell::create(d.tree(), ctx);
    REQUIRE(s.ok());
    if (patch) {
      project_patch::ProjectPatchView* v = findProjectPatch(**s);
      REQUIRE(v != nullptr);
      v->setShown(true, false);
    }
    d.tree().layoutNow();
    d.step();
    d.tree().setFocus(nullptr);
    std::vector<Widget*> stops;
    for (int k = 0; k < 400; ++k) {
      d.keyDown(key::kF1 + 5);  // (plain Tab is the views' own: the sample picker, the node menu)
      Widget* f = d.tree().focus();
      REQUIRE(f != nullptr);
      if (!stops.empty() && f == stops.front()) break;
      stops.push_back(f);
    }
    REQUIRE_FALSE(stops.empty());
    CHECK(stops.size() < 400);
    std::set<Widget*> seen;
    std::vector<std::string> regions;
    std::ostringstream order;
    for (Widget* w : stops) {
      const std::string path = w->path();
      order << "\n  " << path;
      CHECK_MESSAGE(seen.insert(w).second, "visited twice: " << path);
      CHECK_MESSAGE((w->rect().w > 0 && w->rect().h > 0), "no rect: " << path);
      size_t cut = 0;  // the region: the path's first three parts ("main/body/top", "main/control-bar" …)
      for (int parts = 0; parts < 3 && cut != std::string::npos; ++parts) cut = path.find('/', cut + 1);
      const std::string region = path.substr(0, cut);
      if (regions.empty() || regions.back() != region) regions.push_back(region);
    }
    MESSAGE("Tab stops: " << stops.size() << order.str());
    std::set<std::string> once;
    for (const std::string& r : regions) CHECK_MESSAGE(once.insert(r).second, "Tab comes back to " << r << order.str());
  }
}
