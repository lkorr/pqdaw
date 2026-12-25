// PS.1 (pq/views/browser/preset_menu.h): a module's presets where it stands, through REAL DISPATCH in the shell's project patch view.
//   - the strip under a closed module's face shows "Presets"; a click opens the list (Default, the built-in ones, the user's)
//   - a click on one swaps it in place: one undo step, the module's id and the cable into a control stay; its name on the strip,
//     with a star once a value was changed; undo brings all back
//   - Down puts the next one in place without an undo step, Esc brings back exactly what was there, Enter keeps it (one step)
//   - Save Preset… writes a file, found again in the list; the same name replaces it only at the second Enter; a preset called as a
//     built-in one is a file of the user's beside it
//   - the browser's search and the Tab picker's find a built-in preset by its name and place the module with it
#include <doctest/doctest.h>

#include <algorithm>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

#include "../support/blocks.h"
#include "pq/core/file_io.h"
#include "pq/document/edit_panels.h"
#include "pq/document/devices.h"
#include "pq/document/edit_devices.h"
#include "pq/document/edit_tracks.h"
#include "pq/document/library_files.h"
#include "pq/document/module_presets.h"
#include "pq/document/modules.h"
#include "pq/document/modules_eq.h"
#include "pq/document/panel.h"
#include "pq/library/indexer.h"
#include "pq/library/scan.h"
#include "pq/ui/controls.h"
#include "pq/ui/overlay.h"
#include "pq/ui/test_driver.h"
#include "pq/views/browser/browser_panel.h"
#include "pq/views/browser/library.h"
#include "pq/views/browser/library_load.h"
#include "pq/views/browser/preset_menu.h"
#include "pq/views/circuit/node_catalog.h"
#include "pq/views/circuit/node_menu.h"
#include "pq/views/fake_transport.h"
#include "pq/views/panel/element.h"
#include "pq/views/panel/group_panel_face.h"
#include "pq/views/project_patch/project_patch_view.h"
#include "pq/views/shell/shell.h"
#include "views_test_util.h"

using namespace pq;
using namespace pq::ui;
using namespace pq::views;
using namespace pq::views::project_patch;
namespace fs = std::filesystem;

namespace {

const doc::DeviceLibrary& devLib() {
  static std::unique_ptr<doc::DeviceLibrary> lib = [] {
    auto r = doc::loadDeviceLibrary(std::string(PQ_TEST_DATA_DIR) + "/../stdlib");
    REQUIRE_MESSAGE(r.ok(), (r.ok() ? std::string() : r.error().message));
    return std::move(*r);
  }();
  return *lib;
}

// An audio track with a Compressor in the project patch, a User Library in %TEMP%.
struct Ui {
  FakeTransport port;
  ViewContext ctx{port};
  TestDriver d{1600, 900};
  std::unique_ptr<Shell> shell;
  std::string root;
  doc::TrackId track;
  doc::DeviceId comp;

  explicit Ui(const char* name) {
    circuit::clearRecentNodes();
    root = views::test::tempDir(std::string("module_presets_") + name);
    ctx.setDeviceLibrary(&devLib());
    ctx.library().setUserLibrary(root);
    doc::DocumentStore& st = ctx.store();
    track = run(doc::ops::createTrack(*st.current(), st.ids(), doc::TrackKind::Audio, {}, "Audio")).tracks.at(0);
    comp = test_blocks::addModule(st, track, "compressor");
    reindex();
    auto s = Shell::create(d.tree(), ctx);
    REQUIRE_MESSAGE(s.ok(), (s.ok() ? "" : s.error().message));
    shell = std::move(*s);
    ctx.setSelectedTrack(track);
    d.tree().layoutNow();
    view().setPushAnimated(false);
    view().setShown(true, false);
    d.tree().layoutNow();
    view().focusBand(track, false);
    settle();
    show();
    d.tree().setFocus(&view().canvas());
  }
  ~Ui() {
    d.tree().setRoot(std::make_unique<Widget>());
    std::error_code ec;
    fs::remove_all(pathFromUtf8(root), ec);
  }
  doc::ops::Edit run(const doc::ops::EditResult& e) {
    REQUIRE_MESSAGE(e.ok(), (e.ok() ? std::string() : e.error().message));
    REQUIRE(ctx.store().dispatch(e->command).ok());
    return *e;
  }
  void reindex() {
    library::ScanRequest req;
    req.places = ctx.library().places();
    library::DiskSource src;
    ctx.library().setIndex(library::rebuild(nullptr, req, src, library::probeFile).index);
  }
  ProjectPatchView& view() const {
    ProjectPatchView* v = findProjectPatch(*shell);
    REQUIRE(v != nullptr);
    return *v;
  }
  void settle() {
    d.step();
    view().sync();
    d.tree().layoutNow();
    d.step();
  }
  void show() {  // the Compressor at 1:1, clear of the canvas's edges
    const Node& n = node();
    circuit::CircuitCanvas::View v;
    v.zoom = 1.0;
    v.x = n.x - 80.0f;
    v.y = n.y - 60.0f;
    view().canvas().setView(v);
    settle();
  }
  const Node& node() const {
    const uint32_t n = view().patch().nodeOf(comp);
    REQUIRE(n != kNone);
    return view().patch().nodes[n];
  }
  panel::GroupPanelFace& face() const {
    auto* p = dynamic_cast<panel::GroupPanelFace*>(view().canvas().panelOn(view().scene().sceneNode[view().patch().nodeOf(comp)]));
    REQUIRE(p != nullptr);
    return *p;
  }
  void clickSlot() {
    const int32_t i = face().indexOf(doc::kStripPresetId);
    REQUIRE(i >= 0);
    const Rect r = face().element(static_cast<size_t>(i)).rect();
    const Node& n = node();
    d.click(view().canvas().toDevice({n.x + 0.5f * (r.x0 + r.x1) * n.scale, n.y + 0.5f * (r.y0 + r.y1) * n.scale}));
    d.step();
  }
  Menu& menu() const {
    auto* m = dynamic_cast<Menu*>(shell->overlay().top());
    REQUIRE(m != nullptr);
    return *m;
  }
  int32_t item(const std::string& label) const {
    const std::vector<MenuItem>& items = menu().items();
    for (size_t i = 0; i < items.size(); ++i)
      if (items[i].label == label) return static_cast<int32_t>(i);
    return -1;
  }
  void choose(const std::string& label) {
    const int32_t i = item(label);
    REQUIRE_MESSAGE(i >= 0, "no item " << label);
    const IRect r = menu().itemRect(i);
    d.click({static_cast<float>(r.x + r.w / 2), static_cast<float>(r.y + r.h / 2)});
    settle();
  }
  double units(const char* control, doc::DeviceId of) const {
    return doc::valueBlockUnits(*doc::findDevice(*ctx.doc(), test_blocks::member(*ctx.doc(), of, control)).device);
  }
  double threshold() const { return units("Threshold", comp); }
  size_t history() const { return ctx.store().history().cursor(); }
  std::string slot() { return presetSlotText(ctx, comp); }
  bool exists(const char* rel) const { return fs::exists(pathFromUtf8(root + "\\" + rel)); }
};

}  // namespace

TEST_CASE("PS.1 module presets: a click on the strip lists them; one chosen is swapped in place, one undo step, cables kept") {
  Ui u("swap");
  const doc::DeviceId lfo = u.run(doc::ops::addDevice(*u.ctx.doc(), u.ctx.store().ids(), u.track, "module:lfo", doc::DeviceKind::AudioEffect,
                                                      doc::ops::kOffPath)).devices.at(0);
  const doc::DeviceId target = test_blocks::member(*u.ctx.doc(), u.comp, "Threshold");
  const doc::WireId wire = u.run(doc::ops::connectDepthWire(*u.ctx.doc(), u.ctx.store().ids(), lfo, "y", target, std::string(doc::kValueParam))).wires.at(0);
  u.settle();
  u.show();
  CHECK(u.slot() == "Presets");
  const double before = u.threshold();
  REQUIRE(before != doctest::Approx(-24.0));
  u.clickSlot();
  std::vector<std::string> builtIn;
  for (const doc::FactoryPreset& f : doc::factoryPresets())
    if (f.module == "compressor") builtIn.push_back(f.name);
  REQUIRE(builtIn.size() >= 2);
  int32_t last = u.item("Default");
  CHECK(last == 0);
  for (const std::string& name : builtIn) {  // in the table's order
    CHECK(u.item(name) > last);
    last = u.item(name);
  }
  CHECK(u.item("Yours") < 0);
  const size_t h0 = u.history();
  u.choose("Vocal Level");
  CHECK(u.history() == h0 + 1);
  CHECK(u.threshold() == doctest::Approx(-24.0).epsilon(1e-4));
  CHECK(test_blocks::member(*u.ctx.doc(), u.comp, "Threshold") == target);
  CHECK(doc::findWire(*u.ctx.doc(), wire) != nullptr);
  CHECK(u.slot() == "Vocal Level");
  // Changed: a star; the list says it and ticks it.
  u.run(doc::ops::setDeviceParam(*u.ctx.doc(), target, std::string(doc::kValueParam), 0.95));
  u.settle();
  CHECK(u.slot() == "Vocal Level*");
  u.clickSlot();
  const int32_t at = u.item("Vocal Level (modified)");
  REQUIRE(at >= 0);
  CHECK(u.menu().items()[static_cast<size_t>(at)].checked);
  u.d.press("Escape");
  u.settle();
  CHECK(u.shell->overlay().openCount() == 0);
  REQUIRE(u.ctx.undo());
  CHECK(u.slot() == "Vocal Level");
  REQUIRE(u.ctx.undo());
  CHECK(u.slot() == "Presets");
  CHECK(u.threshold() == doctest::Approx(before));
}

TEST_CASE("PS.1 module presets: the arrows put the next one in place; Esc brings back what was there, Enter keeps one step") {
  Ui u("step");
  const doc::Snapshot before = u.ctx.doc();
  const size_t h0 = u.history();
  u.clickSlot();
  u.menu().setHighlighted(u.item("Default"));
  REQUIRE(u.d.press("Down") == KeyResult::Widget);
  u.d.step();
  CHECK(u.slot() == "Vocal Level");
  CHECK(u.threshold() == doctest::Approx(-24.0).epsilon(1e-4));
  u.d.press("Down");
  u.d.step();
  CHECK(u.slot() == "Drum Punch");
  CHECK(u.threshold() == doctest::Approx(-18.0).epsilon(1e-4));
  CHECK(u.history() == h0);  // nothing kept yet
  u.d.press("Escape");
  u.settle();
  CHECK(u.ctx.doc() == before);
  CHECK(u.history() == h0);
  CHECK_FALSE(u.ctx.store().inGesture());
  // A press outside is an Esc.
  u.clickSlot();
  u.menu().setHighlighted(u.item("Default"));
  u.d.press("Down");
  CHECK(u.ctx.store().inGesture());
  u.d.click({3.0f, 890.0f});
  u.settle();
  CHECK(u.ctx.doc() == before);
  CHECK_FALSE(u.ctx.store().inGesture());
  // Enter keeps what is in place: one step for all that was tried.
  u.clickSlot();
  u.menu().setHighlighted(u.item("Default"));
  u.d.press("Down");
  u.d.press("Down");
  u.d.press("Return");
  u.settle();
  CHECK(u.shell->overlay().openCount() == 0);
  CHECK(u.history() == h0 + 1);
  CHECK(u.slot() == "Drum Punch");
  REQUIRE(u.ctx.undo());
  CHECK(u.ctx.doc() == before);
}

TEST_CASE("PS.1 module presets: Save Preset… is found again, replaces one only when asked twice, never a built-in one") {
  Ui u("save");
  const doc::DeviceId knob = test_blocks::member(*u.ctx.doc(), u.comp, "Threshold");
  const std::string kv(doc::kValueParam), entry = "Save Preset\xE2\x80\xA6";
  u.run(doc::ops::setDeviceParam(*u.ctx.doc(), knob, kv, 0.3));
  const double mine = u.threshold();
  u.settle();
  u.clickSlot();
  u.choose(entry);
  REQUIRE(u.shell->overlay().openCount() == 1);
  REQUIRE(u.d.type("My Comp"));
  u.d.press("Return");
  u.settle();
  CHECK(u.shell->overlay().openCount() == 0);
  REQUIRE(u.exists("Presets\\Compressor\\My Comp.pqpreset"));
  CHECK(u.slot() == "My Comp");
  u.reindex();
  u.run(doc::ops::setDeviceParam(*u.ctx.doc(), knob, kv, 0.8));
  u.settle();
  // The name again: the first Enter asks, Esc saves nothing.
  const auto text = doc::readTextFile(u.root + "\\Presets\\Compressor\\My Comp.pqpreset");
  u.clickSlot();
  u.choose(entry);
  REQUIRE(u.d.type("My Comp"));
  u.d.press("Return");
  CHECK(u.shell->overlay().openCount() == 1);
  u.d.press("Escape");
  u.settle();
  CHECK(u.shell->overlay().openCount() == 0);
  CHECK(*doc::readTextFile(u.root + "\\Presets\\Compressor\\My Comp.pqpreset") == *text);
  // Chosen from the list: the saved value is back.
  u.clickSlot();
  CHECK(u.item("Yours") > 0);
  u.choose("My Comp (modified)");
  CHECK(u.threshold() == doctest::Approx(mine));
  CHECK(u.slot() == "My Comp");
  // Twice Enter: replaced, no second file.
  u.run(doc::ops::setDeviceParam(*u.ctx.doc(), knob, kv, 0.8));
  u.settle();
  u.clickSlot();
  u.choose(entry);
  REQUIRE(u.d.type("My Comp"));
  u.d.press("Return");
  u.d.press("Return");
  u.settle();
  CHECK(*doc::readTextFile(u.root + "\\Presets\\Compressor\\My Comp.pqpreset") != *text);
  CHECK_FALSE(u.exists("Presets\\Compressor\\My Comp 2.pqpreset"));
  CHECK(u.slot() == "My Comp");
  // A click elsewhere saves nothing.
  u.clickSlot();
  u.choose(entry);
  REQUIRE(u.d.type("Not This"));
  u.d.click({3.0f, 890.0f});
  u.settle();
  CHECK_FALSE(u.exists("Presets\\Compressor\\Not This.pqpreset"));
  // Called as a built-in one: a file of the user's; the built-in one is what it was and both are listed.
  u.clickSlot();
  u.choose(entry);
  REQUIRE(u.d.type("Vocal Level"));
  u.d.press("Return");
  u.settle();
  CHECK(u.exists("Presets\\Compressor\\Vocal Level.pqpreset"));
  u.reindex();
  u.clickSlot();
  const std::vector<MenuItem>& items = u.menu().items();
  CHECK(std::count_if(items.begin(), items.end(), [](const MenuItem& m) { return m.label == "Vocal Level"; }) == 2);
  const int32_t builtIn = u.item("Vocal Level");
  CHECK_FALSE(items[static_cast<size_t>(builtIn)].checked);  // (the user's is the one it has)
  u.choose("Vocal Level");
  CHECK(u.threshold() == doctest::Approx(-24.0).epsilon(1e-4));
}

TEST_CASE("PS.1 module presets: the browser's search and the Tab picker find a built-in preset and place the module with it") {
  Ui u("find");
  u.ctx.setBrowserVisible(true);
  u.d.tree().layoutNow();
  BrowserPanel* b = findBrowser(*u.shell);
  REQUIRE(b != nullptr);
  b->setSource({BrowserSource::Kind::All, 0});
  b->setQuery("vocal lev");
  b->waitForSearch();
  REQUIRE_FALSE(b->rows().empty());
  CHECK(b->rows()[0].factory);
  CHECK(b->cellText(b->rows()[0], BrowserColumn::Name) == "Vocal Level (Compressor)");
  b->select(0, false);
  const auto comps = [&] {
    std::vector<doc::DeviceId> v;
    for (const doc::DevicePtr& x : doc::findTrackPtr(*u.ctx.doc(), u.track)->devices)
      if (x->module == "compressor") v.push_back(x->id);
    return v;
  };
  const size_t h0 = u.history();
  REQUIRE(b->loadSelection());
  CHECK(u.history() == h0 + 1);
  REQUIRE(comps().size() == 2);
  CHECK(u.units("Threshold", comps()[1]) == doctest::Approx(-24.0).epsilon(1e-4));
  CHECK(presetSlotText(u.ctx, comps()[1]) == "Vocal Level");
  REQUIRE(u.ctx.undo());
  // The module's row unfolds into them.
  b->setQuery("");
  b->setSource({BrowserSource::Kind::Category, static_cast<uint32_t>(library::Category::MetaModules)});
  const auto row = [&](const std::string& name) {
    for (size_t i = 0; i < b->rows().size(); ++i)
      if (b->cellText(b->rows()[i], BrowserColumn::Name) == name) return static_cast<int32_t>(i);
    return int32_t{-1};
  };
  REQUIRE(row("Compressor") >= 0);
  CHECK(row("Vocal Level") < 0);
  b->setRowOpen(b->rows()[static_cast<size_t>(row("Compressor"))], true);
  CHECK(row("Vocal Level") == row("Compressor") + 1);
  // Dropped on the module in the circuit: put in place there.
  b->select(row("Drum Punch"), false);
  const size_t h1 = u.history();
  const Node& on = u.node();
  CHECK(u.view().canvas().drop(b->selectionPayload(), u.view().canvas().toDevice({on.x + 0.5f * on.w, on.y + 0.4f * on.h}), mod::kNone) ==
        DropEffect::Copy);
  u.settle();
  CHECK(u.history() == h1 + 1);
  CHECK(u.slot() == "Drum Punch");
  CHECK(comps().size() == 1);
  // Tab over the canvas.
  u.settle();
  u.d.tree().setFocus(&u.view().canvas());
  const Node& n = u.node();
  u.d.move(u.view().canvas().toDevice({n.x + 0.5f * n.w, n.y + n.h + 120.0f}));
  REQUIRE(u.d.press("Tab") == KeyResult::Widget);
  u.d.step();
  auto* menu = dynamic_cast<circuit::NodeMenu*>(u.shell->overlay().top());
  REQUIRE(menu != nullptr);
  REQUIRE(u.d.type("vocal level"));
  REQUIRE(menu->highlightedEntry() != nullptr);
  CHECK(menu->highlightedEntry()->name == "Vocal Level");
  CHECK(menu->highlightedEntry()->detail == "Compressor");
  u.d.press("Return");
  u.settle();
  REQUIRE(comps().size() == 2);
  for (const doc::DeviceId id : comps())
    if (id != u.comp) CHECK(presetSlotText(u.ctx, id) == "Vocal Level");
}
