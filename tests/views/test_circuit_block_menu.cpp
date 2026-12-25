// SV.1b: what only the Device view's menu had, on a block of the circuit, by real keys, clicks and typing in the app's shell
// over a User Library in %TEMP%: Rename in place (Ctrl+R and the menu; blocks and groups), Save Preset (the browser takes its
// name), Save as Default Preset, Hot-Swap Presets. (The same code as the Device view's: library_load.h, rename_field.h.)

#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "../../src/views/src/browser/browser_parts.h"  // the panel parts (private to views)
#include "../support/blocks.h"
#include "pq/document/devices.h"
#include "pq/document/edit_devices.h"
#include "pq/document/edit_panels.h"
#include "pq/document/edit_tracks.h"
#include "pq/document/main_path.h"
#include "pq/library/scan.h"
#include "pq/ui/controls.h"
#include "pq/ui/overlay.h"
#include "pq/ui/test_driver.h"
#include "pq/views/browser/browser_panel.h"
#include "pq/views/browser/library.h"
#include "pq/views/fake_transport.h"
#include "pq/views/project_patch/project_patch_view.h"
#include "pq/views/shell/shell.h"
#include "views_test_util.h"

using namespace pq;
using namespace pq::ui;
using namespace pq::views;
using namespace pq::views::project_patch;
using pq::views::test::clickMenuItem;
namespace fs = std::filesystem;

namespace {

const doc::DeviceLibrary& library() {
  static std::unique_ptr<doc::DeviceLibrary> lib = [] {
    auto r = doc::loadDeviceLibrary(std::string(PQ_TEST_DATA_DIR) + "/../stdlib");
    REQUIRE_MESSAGE(r.ok(), (r.ok() ? std::string() : r.error().message));
    return std::move(*r);
  }();
  return *lib;
}

// An audio track with a plain block, a Saturator (closed: drawn as its panel) and a plain block on its path, in the circuit.
struct Blocks {
  FakeTransport transport;
  ViewContext ctx{transport};
  TestDriver d{1600, 1000};
  std::unique_ptr<Shell> shell;
  std::string root;
  doc::TrackId track;
  doc::DeviceId a, sat, b;

  explicit Blocks(const char* name) {
    root = views::test::tempDir(std::string("blockmenu_") + name);
    ctx.setDeviceLibrary(&library());
    ctx.library().setUserLibrary(root);
    doc::DocumentStore& st = ctx.store();
    track = run(doc::ops::createTrack(*st.current(), st.ids(), doc::TrackKind::Audio, {}, "Audio")).tracks.at(0);
    a = atom();
    sat = test_blocks::addModule(st, track, "saturator");
    b = atom();
    reindex();
    auto s = Shell::create(d.tree(), ctx);
    REQUIRE_MESSAGE(s.ok(), (s.ok() ? "" : s.error().message));
    shell = std::move(*s);
    ctx.setSelectedTrack(track);
    ctx.setBrowserVisible(true);
    view().setPushAnimated(false);
    view().setShown(true, false);
    view().sync();
    view().setGroupOpen(sat, false);
    show();
    REQUIRE(path() == std::vector<doc::DeviceId>{a, sat, b});
  }
  ~Blocks() {
    d.tree().setRoot(std::make_unique<Widget>());
    std::error_code ec;
    fs::remove_all(fs::path(root), ec);
  }
  doc::ops::Edit run(const doc::ops::EditResult& e) {
    REQUIRE_MESSAGE(e.ok(), (e.ok() ? std::string() : e.error().message));
    REQUIRE(ctx.store().dispatch(e->command).ok());
    return *e;
  }
  doc::DeviceId atom() {
    doc::DocumentStore& st = ctx.store();
    return run(doc::ops::addDevice(*st.current(), st.ids(), track, "atom:tanh", doc::DeviceKind::AudioEffect, doc::kAppend)).devices.at(0);
  }
  // A synchronous index of the User Library (what the indexer would publish).
  void reindex() {
    library::ScanRequest req;
    req.places = ctx.library().places();
    library::DiskSource src;
    library::ScanResult r = library::rebuild(nullptr, req, src, library::probeFile);
    ctx.library().setIndex(r.index);
  }
  ProjectPatchView& view() const {
    ProjectPatchView* v = findProjectPatch(*shell);
    REQUIRE(v != nullptr);
    return *v;
  }
  ProjectCanvas& canvas() const { return view().canvas(); }
  BrowserPanel& browser() const {
    BrowserPanel* p = findBrowser(*shell);
    REQUIRE(p != nullptr);
    return *p;
  }
  // The track's band in the canvas, below and right of its corner.
  void show() {
    d.step();
    view().sync();
    d.tree().layoutNow();
    const ProjectPatch& pp = view().patch();
    const Band& bd = pp.bands[pp.bandOf(track)];
    const IRect r = canvas().rect();
    circuit::CircuitCanvas::View v;
    v.zoom = std::min({1.0, static_cast<double>(r.w) / static_cast<double>(bd.x1 + 300.0f - bd.x0), static_cast<double>(r.h) / static_cast<double>(bd.h + 240.0f)});
    v.x = bd.x0 - 40.0f, v.y = bd.y - 80.0f;
    canvas().setView(v);
    d.tree().layoutNow();
    d.step();
  }
  const Node& node(doc::DeviceId id) const {
    const uint32_t n = view().patch().nodeOf(id);
    REQUIRE(n != kNone);
    REQUIRE(view().patch().nodes[n].device == id);
    return view().patch().nodes[n];
  }
  Vec2 at(doc::DeviceId id) const {
    const Node& n = node(id);
    const Vec2 v = canvas().toDevice({n.x + 0.5f * n.w, n.y + 0.5f * n.h});
    REQUIRE(canvas().rect().contains(v));
    return v;
  }
  Vec2 titleOf(doc::DeviceId group) {  // an opened group's title strip, near enough to be hit (far out its edge resizes)
    const Node& n = node(group);
    circuit::CircuitCanvas::View near;
    near.zoom = 1.0, near.x = n.x - 40.0f, near.y = n.y - 60.0f;
    canvas().setView(near);
    d.tree().layoutNow();
    d.step();
    const Vec2 v = canvas().toDevice({n.x + std::min(0.3f * n.w, 200.0f), n.y + 0.5f * metrics::kCapsuleTitle});
    REQUIRE(canvas().rect().contains(v));
    return v;
  }
  void menu(Vec2 at, std::string_view label) {
    d.click(at, mod::kNone, PointerButton::Right);
    d.step();
    clickMenuItem(d, shell->overlay(), label);
    d.tree().layoutNow();
  }
  std::vector<std::string> menuLabels(Vec2 at) {
    d.click(at, mod::kNone, PointerButton::Right);
    d.step();
    std::vector<std::string> out;
    auto* m = dynamic_cast<Menu*>(shell->overlay().top());
    REQUIRE(m != nullptr);
    for (const MenuItem& it : m->items()) out.push_back(it.label);
    d.press("Escape");
    d.step();
    return out;
  }
  void press(const char* chord) {
    d.press(chord);
    d.step();
    d.tree().layoutNow();
  }
  TextEdit* field() const {
    for (size_t i = 0; i < canvas().childCount(); ++i)
      if (canvas().child(i).name() == "rename") return dynamic_cast<TextEdit*>(&canvas().child(i));
    return nullptr;
  }
  const doc::Device& device(doc::DeviceId id) const {
    const doc::Device* q = doc::findDevice(*ctx.doc(), id).device;
    REQUIRE(q != nullptr);
    return *q;
  }
  const std::string& name(doc::DeviceId id) const { return device(id).name; }
  double drive() const { return device(test_blocks::member(*ctx.doc(), sat, "Drive")).param(doc::kValueParam)->value; }
  void setDrive(double v) {
    run(doc::ops::setDeviceParam(*ctx.doc(), test_blocks::member(*ctx.doc(), sat, "Drive"), std::string(doc::kValueParam), v));
  }
  std::vector<doc::DeviceId> path() const {
    std::vector<doc::DeviceId> v;
    for (const doc::Device* q : doc::mainPath(*ctx.doc(), *doc::findTrackPtr(*ctx.doc(), track)).blocks) v.push_back(q->id);
    return v;
  }
  // The cables between `id` and blocks outside it.
  std::vector<doc::WireId> cables(doc::DeviceId id) const {
    std::vector<doc::WireId> v;
    for (const doc::Wire& w : doc::wiresOf(*ctx.doc()))
      if (w.from == id || w.to == id) v.push_back(w.id);
    return v;
  }
  size_t history() const { return ctx.store().history().cursor(); }
  std::string file(std::string_view rel) const { return root + "\\" + std::string(rel); }
  bool exists(std::string_view rel) const { return fs::exists(fs::path(file(rel))); }
};

bool has(const std::vector<std::string>& v, std::string_view s) { return std::find(v.begin(), v.end(), s) != v.end(); }

}  // namespace

TEST_CASE("circuit block (SV.1b, real dispatch): Ctrl+R types its name in place; Enter or a click elsewhere is one undo step, Esc leaves it") {
  Blocks u("rename");
  const std::string old = u.name(u.a);
  u.d.click(u.at(u.a));
  REQUIRE(u.view().selectedDevices() == std::vector<doc::DeviceId>{u.a});
  const size_t h = u.history();
  u.press("Ctrl+R");
  TextEdit* f = u.field();
  REQUIRE(f != nullptr);
  CHECK(u.canvas().renaming());
  CHECK(u.d.tree().focus() == f);
  // Over the block's top, and with it when the canvas moves.
  const IRect r = f->rect();
  const Vec2 mid = u.at(u.a);
  CHECK(std::abs(static_cast<float>(r.x) + 0.5f * static_cast<float>(r.w) - mid.x) <= 1.5f);
  CHECK(static_cast<float>(r.y) <= mid.y);
  circuit::CircuitCanvas::View v = u.canvas().view();
  v.x -= 40.0 / static_cast<double>(u.canvas().deviceScale());
  u.canvas().setView(v);
  u.d.tree().layoutNow();
  CHECK(std::abs(f->rect().x - r.x - 40) <= 1);
  u.d.type("Warm");
  CHECK(u.history() == h);
  u.press("Enter");
  CHECK(u.name(u.a) == "Warm");
  CHECK(u.history() == h + 1);
  CHECK_FALSE(u.canvas().renaming());
  CHECK(u.field() == nullptr);
  CHECK(u.d.tree().focus() == &u.canvas());
  REQUIRE(u.ctx.undo());
  CHECK(u.name(u.a) == old);
  REQUIRE(u.ctx.redo());
  CHECK(u.name(u.a) == "Warm");
  u.show();
  // Esc.
  u.d.click(u.at(u.a));
  u.press("Ctrl+R");
  REQUIRE(u.field() != nullptr);
  u.d.type("Cold");
  u.press("Escape");
  CHECK(u.name(u.a) == "Warm");
  CHECK(u.history() == h + 1);
  CHECK(u.field() == nullptr);
  // A click elsewhere takes the name, as in every text field; with nothing typed it changes nothing.
  u.press("Ctrl+R");
  REQUIRE(u.field() != nullptr);
  u.d.click(u.at(u.b));
  u.d.step();
  CHECK(u.name(u.a) == "Warm");
  CHECK(u.history() == h + 1);
  CHECK(u.field() == nullptr);
  u.d.click(u.at(u.a));
  u.press("Ctrl+R");
  REQUIRE(u.field() != nullptr);
  u.d.type("Cold");
  u.d.click(u.at(u.b));
  u.d.step();
  CHECK(u.name(u.a) == "Cold");
  CHECK(u.history() == h + 2);
  CHECK(u.field() == nullptr);
  // Two selected: nothing to rename.
  u.d.click(u.at(u.a));
  u.d.click(u.at(u.b), mod::kCtrl);
  REQUIRE(u.view().selectedDevices().size() == 2);
  u.press("Ctrl+R");
  CHECK(u.field() == nullptr);
  // The block goes while its name is typed: so does the field.
  u.d.click(u.at(u.b));
  u.press("Ctrl+R");
  REQUIRE(u.field() != nullptr);
  const doc::DeviceId one[1] = {u.b};
  u.run(doc::ops::deleteDevices(*u.ctx.doc(), one));
  u.view().sync();
  u.d.step();
  u.d.step();
  CHECK(u.field() == nullptr);
  CHECK_FALSE(u.canvas().renaming());
}

TEST_CASE("circuit block (SV.1b, real dispatch): Rename in the menu, of a closed and of an opened group") {
  Blocks u("rename_group");
  size_t h = u.history();
  u.menu(u.at(u.sat), "Rename");
  REQUIRE(u.field() != nullptr);
  CHECK(u.d.tree().focus() == u.field());
  u.d.type("Dirt");
  u.press("Enter");
  CHECK(u.name(u.sat) == "Dirt");
  CHECK(u.history() == ++h);
  // Opened: over its title strip.
  u.view().setGroupOpen(u.sat, true);
  u.show();
  const Vec2 title = u.titleOf(u.sat);
  u.d.click(title);
  u.d.step();
  REQUIRE(u.view().selectedDevices() == std::vector<doc::DeviceId>{u.sat});
  u.press("Ctrl+R");
  REQUIRE(u.field() != nullptr);
  const IRect r = u.field()->rect();
  CHECK(static_cast<float>(r.y) <= title.y);
  CHECK(static_cast<float>(r.bottom()) >= title.y);
  u.d.type("Grit");
  u.press("Enter");
  CHECK(u.name(u.sat) == "Grit");
  CHECK(u.history() == ++h);
}

TEST_CASE("circuit block (SV.1b, real dispatch): Save Preset writes the file, the browser takes its name; Save as Default Preset") {
  Blocks u("save");
  const size_t h = u.history();
  // PS.1: a module asks for the name first (its own, selected); a plain block's goes to the browser, which asks there.
  u.menu(u.at(u.sat), "Save Preset");
  CHECK(u.history() == h);
  CHECK_FALSE(u.exists("Presets\\Saturator\\Saturator.pqpreset"));
  u.press("Enter");
  REQUIRE(u.exists("Presets\\Saturator\\Saturator.pqpreset"));
  CHECK(u.history() == h + 1);  // it has that preset now
  CHECK(u.ctx.library().pendingRename.empty());
  CHECK(u.ctx.status().rfind("Preset saved: ", 0) == 0);
  u.reindex();
  u.menu(u.at(u.a), "Save Preset");
  CHECK(u.history() == h + 1);  // no edit
  const std::string file = u.ctx.library().pendingRename;
  REQUIRE_FALSE(file.empty());
  CHECK(u.ctx.status().rfind("Preset saved: ", 0) == 0);
  u.reindex();  // the index has it: the browser opens the name field on it
  CHECK(u.ctx.library().pendingRename.empty());
  CHECK(u.browser().selectedPath() == file);
  REQUIRE(u.browser().list().renaming());
  u.browser().list().renameField()->onCancel();
  u.d.step();
  u.menu(u.at(u.sat), "Save as Default Preset");
  CHECK(u.exists("Defaults\\Saturator.pqpreset"));
  // A plain block has them too, a group of one's own its one entry.
  const std::vector<std::string> plain = u.menuLabels(u.at(u.a));
  CHECK(has(plain, "Save Preset"));
  CHECK_FALSE(has(plain, "Save as Group Preset"));
  u.d.click(u.at(u.a));
  u.press("Ctrl+G");
  const doc::DeviceId own = u.device(u.a).group;
  REQUIRE(own.valid());
  u.view().setGroupOpen(own, false);
  u.show();
  const std::vector<std::string> labels = u.menuLabels(u.at(own));
  CHECK(has(labels, "Rename"));
  CHECK(has(labels, "Save as Group Preset"));
  CHECK_FALSE(has(labels, "Save Preset"));
  CHECK_FALSE(has(labels, "Save as Default Preset"));
  CHECK_FALSE(has(labels, "Hot-Swap Presets\xE2\x80\xA6"));
}

TEST_CASE("circuit block (SV.1b, real dispatch): Show Presets in Browser swaps the picked preset in, one undo step, its cables kept") {
  Blocks u("swap");
  u.setDrive(0.9);
  u.menu(u.at(u.sat), "Save Preset");
  u.press("Enter");
  u.reindex();
  u.setDrive(0.2);
  u.show();
  const std::vector<doc::DeviceId> path = u.path();
  const std::vector<doc::WireId> cables = u.cables(u.sat);
  REQUIRE_FALSE(cables.empty());
  const size_t h = u.history();
  u.menu(u.at(u.sat), "Show Presets in Browser");
  BrowserPanel& br = u.browser();
  REQUIRE(br.hotSwap().kind == HotSwapTarget::Kind::Device);
  CHECK(br.hotSwap().device == u.sat);
  // The user's one, among those that ship with the program.
  int32_t own = -1, mine = 0;
  for (size_t i = 0; i < br.rows().size(); ++i)
    if (!br.rows()[i].virtualRow()) own = static_cast<int32_t>(i), ++mine;
  REQUIRE(mine == 1);
  u.d.tree().layoutNow();
  const IRect row = br.rowRect(own);
  u.d.click({static_cast<float>(row.x + row.w / 3), static_cast<float>(row.y + row.h / 2)});
  u.d.step();
  CHECK(u.history() == h + 1);
  CHECK(u.drive() == 0.9);
  CHECK(u.path() == path);
  CHECK(u.cables(u.sat) == cables);
  REQUIRE(u.ctx.undo());
  CHECK(u.drive() == 0.2);
}
