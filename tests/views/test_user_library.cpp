// T5.11: the user library in the views (pq/views/browser/library.h "T5.11", library_load.h) over a User Library in
// %TEMP% (never the real Documents): Save Preset / Save as Default Preset / Save as New Device from the Device view, the
// default preset applied to a new device, presets listed under their device in Instruments / Audio Effects, loading
// presets, user devices, tunings and clips from the browser (one undo step each), hot-swap of a device's preset (wires
// kept) and of a tuning, the filter / tag chips and tag editing, the resizable width, a saved file reaching the browser
// through the real indexer (≤ 500 ms in `perf`), the golden browser-hotswap. T5.12: clips dragged out of the
// arrangement become a Clips payload; dropped on a browser folder they are saved as .pqclip (an audio clip with a copy
// of its sample).

#include <doctest/doctest.h>

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <functional>
#include <span>
#include <string>
#include <thread>

#include "../../src/views/src/browser/browser_parts.h"  // the panel parts (private to views)
#include "../support/blocks.h"
#include "../support/fake_bin.h"
#include "../ui/golden_check.h"
#include "pq/document/devices.h"
#include "pq/document/edit_clips.h"
#include "pq/document/edit_devices.h"
#include "pq/document/edit_eq_brush.h"
#include "pq/document/edit_meta.h"
#include "pq/document/edit_modules.h"
#include "pq/document/edit_notes.h"
#include "pq/document/edit_panels.h"
#include "pq/document/edit_tracks.h"
#include "pq/document/eq_brush.h"
#include "pq/document/library_files.h"
#include "pq/document/main_path.h"
#include "pq/document/midi_file.h"
#include "pq/document/modules.h"
#include "pq/document/modules_eq.h"
#include "pq/document/paint_eq.h"
#include "pq/document/racks.h"
#include "pq/document/meta.h"
#include "pq/meta/registry.h"
#include "pq/meta/wavetable.h"
#include "pq/library/indexer.h"
#include "pq/library/scan.h"
#include "pq/ui/image.h"
#include "pq/ui/overlay.h"
#include "pq/ui/test_driver.h"
#include "pq/views/arrangement/arrangement.h"
#include "pq/views/browser/browser_panel.h"
#include "pq/views/browser/library.h"
#include "pq/views/browser/library_load.h"
#include "pq/views/device_chain/device_chain.h"
#include "pq/views/panel/block_frame.h"
#include "pq/views/project_patch/project_patch_view.h"
#include "pq/views/fake_transport.h"
#include "pq/views/mos_wheel/mos_wheel.h"
#include "pq/views/shell/shell.h"
#include "pq/views/view_scenes.h"
#include "views_test_util.h"

using namespace pq;
using namespace pq::ui;
using namespace pq::views;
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

std::string u8(const fs::path& p) {
  const std::u8string s = p.u8string();
  return std::string(s.begin(), s.end());
}

// The shell over a MIDI track (default instrument + a Wavetable: GU.11, a native engine — a leaf block with its own
// device presets; the modules are groups) and an audio track, with a User Library in %TEMP%.
struct Lib {
  FakeTransport port;
  ViewContext ctx{port};
  TestDriver d{1400, 900};
  std::unique_ptr<Shell> shell;
  std::string root;
  doc::TrackId keys, audio;
  doc::DeviceId sat;
  explicit Lib(const char* name) {
    root = views::test::tempDir(std::string("userlib_") + name);
    ctx.setDeviceLibrary(&devLib());
    ctx.library().setUserLibrary(root);
    doc::DocumentStore& st = ctx.store();
    keys = run(doc::ops::createTrack(*st.current(), st.ids(), doc::TrackKind::Midi, {}, "Keys")).tracks[0];
    audio = run(doc::ops::createTrack(*st.current(), st.ids(), doc::TrackKind::Audio, {}, "Audio")).tracks[0];
    {  // (without its default instrument group: a native engine appended to it would go into it)
      std::vector<doc::DeviceId> all;
      for (const doc::DevicePtr& x : doc::findTrackPtr(*st.current(), keys)->devices) all.push_back(x->id);
      run(doc::ops::deleteDevices(*st.current(), all));
    }
    sat = run(doc::ops::addMetaDevice(*st.current(), st.ids(), keys, "wavetable")).devices[0];
    reindex();
    ctx.setShelved(kNothingShelved);  // SV.1: the shared code is reached through the Device view
    auto s = Shell::create(d.tree(), ctx);
    REQUIRE_MESSAGE(s.ok(), (s.ok() ? "" : s.error().message));
    shell = std::move(*s);
    ctx.setSelectedTrack(keys);
    ctx.setBrowserVisible(true);
    ctx.setDetailVisible(true);
    ctx.setDetailMode(DetailMode::Device);
    d.tree().layoutNow();
    d.step();
  }
  ~Lib() {
    d.tree().setRoot(std::make_unique<Widget>());
    std::error_code ec;
    fs::remove_all(fs::path(std::u8string(root.begin(), root.end())), ec);
  }
  doc::ops::Edit run(const doc::ops::EditResult& e) {
    REQUIRE_MESSAGE(e.ok(), (e.ok() ? std::string() : e.error().message));
    REQUIRE(ctx.store().dispatch(e->command).ok());
    return *e;
  }
  // A synchronous index of the places (what the indexer would publish).
  void reindex() {
    library::ScanRequest req;
    req.places = ctx.library().places();
    library::DiskSource src;
    library::ScanResult r = library::rebuild(nullptr, req, src, library::probeFile);
    ctx.library().setIndex(r.index);
  }
  BrowserPanel& browser() const {
    BrowserPanel* b = findBrowser(*shell);
    REQUIRE(b != nullptr);
    return *b;
  }
  DeviceChainView& chain() const {
    DeviceChainView* v = findDeviceChain(*shell);
    REQUIRE(v != nullptr);
    return *v;
  }
  const doc::Track& track(doc::TrackId id) const { return *doc::findTrackPtr(*ctx.doc(), id); }
  const doc::Device* device(doc::DeviceId id) const { return doc::findDevice(*ctx.doc(), id).device; }
  size_t history() const { return ctx.store().history().cursor(); }
  std::string path(std::string_view rel) const { return root + "\\" + std::string(rel); }
  bool exists(std::string_view rel) const {
    const std::string p = path(rel);
    return fs::exists(fs::path(std::u8string(p.begin(), p.end())));
  }
  // The Wavetable's position (its meta param).
  double position(doc::DeviceId id) const {
    const meta::Type& t = meta::wavetableType();
    return doc::metaParamValue(*device(id), "", t, static_cast<size_t>(t.paramIndex("position")));
  }
  void setPosition(doc::DeviceId id, double v) { run(doc::ops::setMetaParamValue(*ctx.doc(), id, "", "wavetable", "position", v)); }
  doc::DeviceId lastOnPath(doc::TrackId t) const { return doc::mainPath(*ctx.doc(), track(t)).blocks.back()->id; }
  std::vector<std::string> names() {
    std::vector<std::string> v;
    BrowserPanel& b = browser();
    for (const BrowserRow& r : b.rows()) v.push_back(b.cellText(r, BrowserColumn::Name));
    return v;
  }
};

}  // namespace

TEST_CASE("user library: Save Preset writes Presets/<Device>/, the browser renames it in place; it loads back exactly") {
  Lib l("save");
  l.setPosition(l.sat, 0.7);
  const size_t h0 = l.history();
  REQUIRE(l.chain().savePreset(l.sat, false));
  CHECK(l.history() == h0);  // saving is not an edit
  REQUIRE(l.exists("Presets\\Wavetable\\Wavetable.pqpreset"));
  const std::string file = l.path("Presets\\Wavetable\\Wavetable.pqpreset");
  CHECK(l.ctx.library().pendingRename == file);
  // The index shows it: the browser opens the name field on it.
  l.reindex();
  CHECK(l.ctx.library().pendingRename.empty());
  CHECK(l.browser().selectedPath() == file);
  CHECK(l.browser().list().renaming());
  // The file is the device (ids aside).
  auto f = doc::parsePreset(*doc::readTextFile(file));
  REQUIRE(f.ok());
  CHECK(f->device->patch == "meta:wavetable");
  CHECK(f->device->params == l.device(l.sat)->params);
  REQUIRE(f->device->meta);
  CHECK(*f->device->meta == *l.device(l.sat)->meta);
  // Loaded from the browser into the selected track: one undo step, a new device with the same values.
  l.browser().list().renameField()->onCancel();
  auto id = loadDeviceItem(l.ctx, file, DeviceSlot{l.keys, doc::kAppend});
  REQUIRE(id.ok());
  CHECK(l.history() == h0 + 1);
  CHECK(*id != l.sat);
  CHECK(l.device(*id)->params == l.device(l.sat)->params);
  CHECK(l.position(*id) == doctest::Approx(0.7));
  // A second save does not overwrite the first.
  REQUIRE(l.chain().savePreset(l.sat, false));
  CHECK(l.exists("Presets\\Wavetable\\Wavetable 2.pqpreset"));
}

TEST_CASE("user library: a new device starts from its default preset") {
  Lib l("defaults");
  l.setPosition(l.sat, 0.25);
  REQUIRE(l.chain().savePreset(l.sat, true));
  REQUIRE(l.exists("Defaults\\Wavetable.pqpreset"));
  // (AQ.7: also once the browser has looked at what the file is for: they share one cache)
  CHECK(l.ctx.library().presetPatch(l.path("Defaults\\Wavetable.pqpreset")) == "meta:wavetable");
  doc::DeviceInfo info;
  info.patch = "meta:wavetable";
  info.name = "Wavetable";
  info.kind = doc::DeviceKind::AudioEffect;
  const size_t h0 = l.history();
  REQUIRE(l.chain().addDevice(info));
  CHECK(l.history() == h0 + 1);
  const doc::DeviceId added = l.lastOnPath(l.keys);
  CHECK(added != l.sat);
  CHECK(l.device(added)->patch == "meta:wavetable");
  CHECK(l.position(added) == doctest::Approx(0.25));
  // Another device without a default starts plain (a module: its group as pasted).
  doc::DeviceInfo util;
  util.patch = "module:utility";
  util.name = "Utility";
  util.kind = doc::DeviceKind::AudioEffect;
  REQUIRE(l.chain().addDevice(util));
  const doc::Device* u = l.device(l.lastOnPath(l.keys));
  REQUIRE(u != nullptr);
  CHECK(u->name == "Utility");
  CHECK(u->params.empty());
}

TEST_CASE("user library (AQ.7): a module's preset is the whole module: loaded on the path, swapped in place, a new one's "
          "default") {
  Lib l("module");
  const std::string kv(doc::kValueParam);
  const doc::DeviceId sat = test_blocks::addModule(l.ctx.store(), l.keys, "saturator");
  const auto drive = [&](doc::DeviceId g) { return test_blocks::member(*l.ctx.doc(), g, "Drive"); };
  const auto driveOf = [&](doc::DeviceId g) {
    const doc::Device* d = l.device(drive(g));
    REQUIRE(d != nullptr);
    const doc::DeviceValue* v = d->param(kv);
    return v != nullptr ? v->value : -1.0;
  };
  const auto size = [&](doc::DeviceId g) { return doc::groupMembersDeep(l.track(l.keys).devices, g).size(); };
  l.run(doc::ops::setDeviceParam(*l.ctx.doc(), drive(sat), kv, 0.9));
  const size_t blocks = size(sat);
  REQUIRE(l.device(sat)->panel);
  const size_t face = l.device(sat)->panel->elements.size();
  l.d.tree().layoutNow();
  REQUIRE(l.chain().savePreset(sat, false));
  REQUIRE(l.exists("Presets\\Saturator\\Saturator.pqpreset"));
  const std::string file = l.path("Presets\\Saturator\\Saturator.pqpreset");
  CHECK(l.ctx.library().presetPatch(file) == "module:saturator");  // (it folds under the Saturator's row)
  l.reindex();
  if (l.browser().list().renaming()) l.browser().list().renameField()->onCancel();
  l.run(doc::ops::setDeviceParam(*l.ctx.doc(), drive(sat), kv, 0.2));
  // Loaded: another whole Saturator at the end of the path, one step.
  size_t h = l.history();
  auto id = loadDeviceItem(l.ctx, file, DeviceSlot{l.keys, doc::kAppend});
  REQUIRE_MESSAGE(id.ok(), (id.ok() ? std::string() : id.error().message));
  CHECK(l.history() == h + 1);
  CHECK(l.lastOnPath(l.keys) == *id);
  CHECK(*id != sat);
  CHECK(size(*id) == blocks);
  REQUIRE(l.device(*id)->panel);
  CHECK(l.device(*id)->panel->elements.size() == face);
  CHECK(driveOf(*id) == 0.9);
  CHECK(l.ctx.library().presetName(*id) == "Saturator");
  // Hot-swap from the title bar's menu: the browser lists it, selecting it swaps the first one in place.
  l.d.tree().layoutNow();
  REQUIRE(l.chain().hotSwap(sat));
  BrowserPanel& b = l.browser();
  REQUIRE(b.hotSwap().kind == HotSwapTarget::Kind::Device);
  CHECK(b.hotSwap().label == "Saturator");
  REQUIRE(l.names() == std::vector<std::string>{"Soft Warmth", "Bass Edge", "Crunch", "Saturator.pqpreset"});  // PS.1: the built-in ones first
  const doc::DeviceId knob = drive(sat);
  h = l.history();
  b.select(3);
  CHECK(l.history() == h + 1);
  CHECK(drive(sat) == knob);
  CHECK(driveOf(sat) == 0.9);
  b.setHotSwap({});
  // The default of a new one, from the Device view's menu and in the circuit.
  l.run(doc::ops::setDeviceParam(*l.ctx.doc(), drive(sat), kv, 0.4));
  REQUIRE(hasDefaultPreset(l.ctx, sat));
  REQUIRE(l.chain().savePreset(sat, true));
  REQUIRE(l.exists("Defaults\\Saturator.pqpreset"));
  CHECK(l.ctx.library().presetPatch(l.path("Defaults\\Saturator.pqpreset")) == "module:saturator");
  doc::DeviceInfo info;
  info.patch = "module:saturator";
  info.name = "Saturator";
  info.kind = doc::DeviceKind::AudioEffect;
  REQUIRE(l.chain().addDevice(info));
  CHECK(driveOf(l.lastOnPath(l.keys)) == 0.4);
  CHECK(size(l.lastOnPath(l.keys)) == blocks);
  const doc::BlockSet fresh = newModuleBlocks(l.ctx, *doc::findModule("saturator"));
  CHECK(fresh.devices.size() == blocks + 1);
  const auto it = std::find_if(fresh.devices.begin(), fresh.devices.end(), [](const doc::DevicePtr& d) { return d->name == "Drive"; });
  REQUIRE(it != fresh.devices.end());
  CHECK((*it)->param(kv)->value == 0.4);
}

TEST_CASE("user library (AQ.7): a rack and a group of your own save whole; neither is swapped in place") {
  Lib l("rackpreset");
  const doc::DeviceId rack = l.run(doc::ops::addRack(*l.ctx.doc(), l.ctx.store().ids(), l.keys, false)).devices.at(0);
  l.run(doc::ops::addChain(*l.ctx.doc(), l.ctx.store().ids(), rack));
  const doc::DeviceId util = l.run(doc::ops::addToChain(*l.ctx.doc(), l.ctx.store().ids(), rack, "module:utility",
                                                        doc::DeviceKind::AudioEffect)).devices.at(0);
  l.run(doc::ops::mapMacro(*l.ctx.doc(), l.ctx.store().ids(), rack, 0, test_blocks::member(*l.ctx.doc(), util, "Gain"),
                           std::string(doc::kValueParam)));
  l.d.tree().layoutNow();
  REQUIRE(l.chain().savePreset(rack, false));
  REQUIRE(l.exists("Racks\\Audio Effect Rack.pqpreset"));
  CHECK_FALSE(l.chain().savePreset(rack, true));
  CHECK_FALSE(hasDefaultPreset(l.ctx, rack));
  CHECK_FALSE(l.chain().hotSwap(rack));
  auto id = loadDeviceItem(l.ctx, l.path("Racks\\Audio Effect Rack.pqpreset"), DeviceSlot{l.keys, doc::kAppend});
  REQUIRE_MESSAGE(id.ok(), (id.ok() ? std::string() : id.error().message));
  const std::vector<doc::RackInfo> racks = doc::findRacks(*l.ctx.doc(), l.track(l.keys));
  REQUIRE(racks.size() == 2);
  for (const doc::RackInfo& r : racks) {
    CHECK(r.chains.size() == 2);
    CHECK(r.mappings.size() == 1);
  }
  // A group of your own (the circuit's Ctrl+G) is a group preset.
  const doc::DeviceId sat = test_blocks::addModule(l.ctx.store(), l.keys, "saturator");
  l.run(doc::ops::groupInCircuit(l.ctx.doc(), l.ctx.store().ids(), devLib(), std::vector<doc::DeviceId>{sat}));
  const doc::DeviceId own = l.device(sat)->group;
  REQUIRE(own.valid());
  CHECK(presetItemOf(l.ctx, own).empty());
  l.d.tree().layoutNow();
  REQUIRE(l.chain().savePreset(own, false));
  CHECK(l.exists("Groups\\" + safeStem(l.device(own)->name.empty() ? std::string("Group") : l.device(own)->name) + ".pqpreset"));
  CHECK_FALSE(l.chain().hotSwap(own));
}

// BR25.E (edit_devices.h "SOUND STAYS").
TEST_CASE("user library: a module that does not pass the sound on stands beside the path, however it is added: the free rack shows it, the "
          "status line says what to wire") {
  Lib l("beside");
  l.ctx.setSelectedTrack(l.audio);
  const doc::DeviceId sat = l.run(doc::ops::addDevice(*l.ctx.doc(), l.ctx.store().ids(), l.audio, "module:saturator", doc::DeviceKind::AudioEffect)).devices[0];
  l.d.tree().layoutNow();
  l.d.step();
  BrowserPanel& b = l.browser();
  auto row = [&](const char* name, library::Category in = library::Category::MetaModules) {
    b.setSource({BrowserSource::Kind::Category, static_cast<uint32_t>(in)});
    const auto names = l.names();
    const auto it = std::find(names.begin(), names.end(), name);
    REQUIRE_MESSAGE(it != names.end(), std::string(name));
    b.select(static_cast<int32_t>(it - names.begin()), false);
  };
  auto dropAt = [&](Vec2 at) {
    const DragPayload p = b.selectionPayload();
    l.d.tree().dragEnter(p, {at.x, at.y - 3.0f}, mod::kNone);
    (void)l.d.tree().dragMove(at, mod::kNone);
    CHECK(l.d.tree().dragDrop(at, mod::kNone) == DropEffect::Copy);
  };
  auto middle = [](const IRect& r) { return Vec2{static_cast<float>(r.x) + 0.5f * static_cast<float>(r.w), static_cast<float>(r.y) + 0.5f * static_cast<float>(r.h)}; };
  // `name` was added by `way`: one undo step, the path as it was, the block in the free rack, open and selected there.
  auto beside = [&](const char* way, const char* name, bool listens, const std::function<void()>& add) {
    CAPTURE(std::string(way));
    l.chain().setFreeRackOpen(false);
    l.d.tree().layoutNow();
    const size_t h = l.history();
    add();
    l.d.tree().layoutNow();
    l.d.step();
    CHECK(l.history() == h + 1);
    const std::vector<const doc::Device*> path = doc::mainPath(*l.ctx.doc(), l.track(l.audio)).blocks;
    REQUIRE(path.size() == 1);
    CHECK(path[0]->id == sat);
    doc::DeviceId d;
    for (const doc::DevicePtr& x : l.track(l.audio).devices)
      if (!x->group.valid() && x->name == name) d = x->id;
    REQUIRE(d.valid());
    const doc::WireList& ws = doc::wiresOf(*l.ctx.doc());
    CHECK(std::any_of(ws.begin(), ws.end(), [&](const doc::Wire& w) { return w.from == sat && w.to == d; }) == listens);
    CHECK(l.ctx.status() == std::string(name) + " does not pass the sound on: it stands beside the path" +
                                (listens ? " and listens to it. Drag its output onto a knob" : ". Wire its output onto a knob or into a block"));
    CHECK(l.chain().freeRackOpen());
    const project_patch::ProjectPatchView& r = *l.chain().freeRackView();
    const std::vector<uint32_t>& sel = r.canvas().selection().nodes;
    REQUIRE(sel.size() == 1);
    CHECK(sel[0] == r.scene().sceneNode[r.patch().nodeOf(d)]);
    REQUIRE(l.ctx.undo());
  };
  beside("Enter in the browser", "Noise", false, [&] {
    row("Noise");
    REQUIRE(b.loadSelection());
  });
  beside("a drop on the Device view", "Envelope Follower", true, [&] {
    row("Envelope Follower");
    dropAt(middle(l.chain().rect()));
  });
  beside("a drop on the track", "Transient Detector", true, [&] {
    row("Transient Detector");
    auto* arr = dynamic_cast<ArrangementView*>(l.d.find("main/body/top/track-area/arrangement"));
    REQUIRE(arr != nullptr);
    int32_t lane = -1;
    for (size_t i = 0; i < arr->rows().size(); ++i)
      if (arr->rows()[i].id == l.audio) lane = static_cast<int32_t>(i);
    REQUIRE(lane >= 0);
    dropAt(middle(arr->rowLaneRect(lane)));
  });
  beside("the + menu", "LFO", false, [&] {
    REQUIRE(l.chain().addSlot() != nullptr);
    l.d.click(middle(l.chain().addSlot()->rect()));
    views::test::clickMenuItem(l.d, l.shell->overlay(), "   LFO");
  });
  // What passes it goes in, and says so.
  l.chain().setFreeRackOpen(false);
  row("Utility", library::Category::AudioEffects);
  REQUIRE(b.loadSelection());
  CHECK(l.device(l.lastOnPath(l.audio))->name == "Utility");
  CHECK(l.ctx.status() == "Utility loaded");
  CHECK_FALSE(l.chain().freeRackOpen());
  // With a clip in the detail area, and with that closed, the Device view is not on screen: the rack stays as it is, and so does the
  // height of what is there; the status line says it alone.
  const auto* body = dynamic_cast<const Splitter*>(l.d.find("main/body"));
  REQUIRE(body != nullptr);
  auto unseen = [&](const char* what) {
    CAPTURE(std::string(what));
    l.d.tree().layoutNow();
    l.d.step();
    const float at = body->position();
    const size_t h = l.history(), n = l.track(l.audio).devices.size();
    l.ctx.setStatus("");
    row("LFO", library::Category::AudioEffects);
    REQUIRE(b.loadSelection());
    l.d.tree().layoutNow();
    l.d.step();
    CHECK(l.history() == h + 1);
    CHECK(l.track(l.audio).devices.size() > n);
    CHECK(l.ctx.status() == "LFO does not pass the sound on: it stands beside the path. Wire its output onto a knob or into a block");
    CHECK_FALSE(l.chain().freeRackOpen());
    CHECK(body->position() == at);
    REQUIRE(l.ctx.undo());
  };
  l.ctx.setDetailMode(DetailMode::Clip);
  unseen("a clip is shown there");
  l.ctx.setDetailMode(DetailMode::Device);
  l.ctx.setDetailVisible(false);
  unseen("the detail area is closed");
}

TEST_CASE("user library: Instruments / Audio Effects list the modules and the rack; a row adds its module") {
  // GU.11: the rows are the built-in modules (group presets) and the racks; device presets are a leaf's (a native
  // engine's: its rows are the Meta Modules category's), so no module row folds presets under it any more.
  Lib l("tree");
  BrowserPanel& b = l.browser();
  b.setSource({BrowserSource::Kind::Category, static_cast<uint32_t>(library::Category::AudioEffects)});
  auto names = l.names();
  const auto it = std::find(names.begin(), names.end(), "Saturator");
  REQUIRE(it != names.end());
  CHECK(std::find(names.begin(), names.end(), "Utility") != names.end());
  CHECK(std::find(names.begin(), names.end(), "Audio Effect Rack") != names.end());
  const int32_t row = static_cast<int32_t>(it - names.begin());
  // Enter on the device row adds the module to the selected track (one undo step).
  b.select(row, false);
  const size_t h0 = l.history();
  REQUIRE(b.loadSelection());
  CHECK(l.history() == h0 + 1);
  CHECK(l.device(l.lastOnPath(l.keys))->name == "Saturator");
  CHECK(doc::isGroupDevice(*l.device(l.lastOnPath(l.keys))));
  // Its drag payload names the catalog item; the Device view takes it.
  const DragPayload p = b.selectionPayload();
  REQUIRE(p.paths.size() == 1);
  CHECK(catalogPatchOf(p.paths[0]) == "module:saturator");
  CHECK(l.chain().dragOver(p, {}, mod::kNone).effect == DropEffect::Copy);
  CHECK(l.chain().drop(p, {}, mod::kNone) == DropEffect::Copy);
  CHECK(l.history() == h0 + 2);
  // Instruments: the instrument modules and the Instrument Rack.
  b.setSource({BrowserSource::Kind::Category, static_cast<uint32_t>(library::Category::Instruments)});
  names = l.names();
  CHECK(std::find(names.begin(), names.end(), "Operator") != names.end());
  CHECK(std::find(names.begin(), names.end(), "Instrument Rack") != names.end());
}

TEST_CASE("user library: hot-swap replaces the device's preset in place, keeping its id, position and wires") {
  Lib l("hotswap");
  const doc::DeviceId lfo = l.run(doc::ops::addDevice(*l.ctx.doc(), l.ctx.store().ids(), l.keys, "module:lfo",
                                                      doc::DeviceKind::AudioEffect, doc::ops::kOffPath)).devices[0];
  l.setPosition(l.sat, 0.9);
  REQUIRE(l.chain().savePreset(l.sat, false));  // "Wavetable.pqpreset": position 0.9
  l.setPosition(l.sat, 0.1);
  const doc::WireId w = l.run(doc::ops::connectDepthWire(*l.ctx.doc(), l.ctx.store().ids(), lfo, "y", l.sat, "position")).wires[0];
  l.reindex();
  if (l.browser().list().renaming()) l.browser().list().renameField()->onCancel();
  const uint32_t index = doc::findDevice(*l.ctx.doc(), l.sat).index;
  // The title bar's preset slot puts the browser in hot-swap mode for this device.
  panel::BlockFrame* panel = l.chain().panelOf(l.sat);
  REQUIRE(panel != nullptr);
  REQUIRE(panel->onPresetClick);
  panel->onPresetClick();
  BrowserPanel& b = l.browser();
  CHECK(b.hotSwap().kind == HotSwapTarget::Kind::Device);
  CHECK(b.hotSwapBar().visible());
  REQUIRE(l.names() == std::vector<std::string>{"Wavetable.pqpreset"});
  const size_t h0 = l.history();
  b.select(0);  // selecting loads it in place
  CHECK(l.history() == h0 + 1);
  const doc::DeviceLoc loc = doc::findDevice(*l.ctx.doc(), l.sat);
  REQUIRE(loc.device != nullptr);
  CHECK(loc.index == index);
  CHECK(l.position(l.sat) == doctest::Approx(0.9));
  CHECK(doc::findWire(*l.ctx.doc(), w) != nullptr);
  CHECK(l.ctx.library().presetName(l.sat) == "Wavetable");
  CHECK(panel->presetName() == "Wavetable");
  // Esc leaves hot-swap mode.
  l.d.tree().setFocus(&b.listWidget());
  l.d.press("Escape");
  CHECK(b.hotSwap().kind == HotSwapTarget::Kind::None);
  // M5 review M10: Enter after selecting leaves the mode without loading again (it added a second undo step and lost
  // knob changes made after the selection).
  panel->onPresetClick();
  REQUIRE(b.hotSwap().kind == HotSwapTarget::Kind::Device);
  const size_t h1 = l.history();
  b.select(0);
  CHECK(l.history() == h1 + 1);
  l.setPosition(l.sat, 0.3);  // a knob change after selecting
  const size_t h2 = l.history();
  l.d.tree().setFocus(&b.listWidget());
  l.d.press("Enter");
  CHECK(b.hotSwap().kind == HotSwapTarget::Kind::None);
  CHECK(l.history() == h2);
  CHECK(l.position(l.sat) == doctest::Approx(0.3));
}

TEST_CASE("user library: hot-swap onto an EQ whose painted strokes differ between left and right says what it did, with Undo") {
  Lib l("hotswap-eq");
  const auto save = [&](doc::EqMode mode, bool apart) {  // a preset of an EQ on a track of its own
    const doc::TrackId t = l.run(doc::ops::createTrack(*l.ctx.doc(), l.ctx.store().ids(), doc::TrackKind::Audio, {}, "P")).tracks.at(0);
    const doc::DeviceId from = test_blocks::addModule(l.ctx.store(), t, "eq");
    if (mode != doc::EqMode::Stereo) l.run(doc::ops::setEqMode(*l.ctx.doc(), l.ctx.store().ids(), from, mode));
    if (apart) l.run(doc::ops::removeBand(*l.ctx.doc(), l.ctx.store().ids(), doc::eqInfo(*l.ctx.doc(), from)->bands[0].at(1).group));
    l.ctx.setSelectedTrack(t);
    l.d.tree().layoutNow();
    REQUIRE(l.chain().savePreset(from, false));
    l.reindex();
    if (l.browser().list().renaming()) l.browser().list().renameField()->onCancel();
    l.d.step();  // (its field goes with the next frame)
  };
  save(doc::EqMode::Stereo, false);  // EQ.pqpreset
  save(doc::EqMode::MidSide, true);  // EQ 2.pqpreset
  const doc::TrackId track = l.run(doc::ops::createTrack(*l.ctx.doc(), l.ctx.store().ids(), doc::TrackKind::Audio, {}, "Painted")).tracks.at(0);
  const doc::DeviceId eq = test_blocks::addModule(l.ctx.store(), track, "eq");
  for (const double hz : {400.0, 3000.0}) {
    constexpr double beat = static_cast<double>(kPpq);
    doc::BrushMask m(doc::EqBrush{beat, 1.0, 1.0, hz < 1000.0 ? -6.0 : 6.0});
    for (int k = 0; k <= 8; ++k) m.moveTo((8.0 + k / 2.0) * beat, hz);
    l.run(doc::ops::paintStroke(*l.ctx.doc(), l.ctx.store().ids(), doc::PaintTarget{track, eq}, doc::fitBrush(m)));
  }
  l.run(doc::ops::setEqMode(*l.ctx.doc(), l.ctx.store().ids(), eq, doc::EqMode::LeftRight));
  const doc::PaintEq right = *doc::paintEqSide(*l.ctx.doc(), eq, 1);
  const auto stroke = std::find_if(right.bands.begin(), right.bands.end(), [](const doc::PaintBand& b) { return b.strokes; });
  REQUIRE(stroke != right.bands.end());
  l.run(doc::ops::removeBand(*l.ctx.doc(), l.ctx.store().ids(), stroke->id));
  l.ctx.setSelectedTrack(track);
  l.d.tree().layoutNow();
  REQUIRE(l.chain().hotSwap(eq));
  BrowserPanel& b = l.browser();
  const auto select = [&](const char* file) {
    const std::vector<std::string> names = l.names();
    const auto at = std::find(names.begin(), names.end(), file);
    REQUIRE(at != names.end());
    b.select(static_cast<int32_t>(at - names.begin()));
  };
  const doc::Snapshot before = l.ctx.store().current();
  const auto says = [&](const char* what) { return l.ctx.status().find(what) != std::string::npos; };
  select("EQ.pqpreset");
  CHECK_MESSAGE(says(". The EQ stays in L/R, with the preset on both sides: the painted strokes differ between them."), l.ctx.status());
  REQUIRE(l.ctx.statusAction());
  CHECK(l.ctx.statusAction().label == "Undo");
  l.ctx.runStatusAction();
  CHECK(*l.ctx.doc() == *before);
  select("EQ 2.pqpreset");
  CHECK_MESSAGE(says(". The EQ is in M/S now, its strokes were painted in L/R: those of L act on both sides, 1 of R was left out."), l.ctx.status());
  REQUIRE(l.ctx.statusAction());
  // Not what was done after it.
  l.run(doc::ops::setDevicesActive(*l.ctx.doc(), {&eq, 1}, false));
  const doc::Snapshot later = l.ctx.store().current();
  l.ctx.runStatusAction();
  CHECK(l.ctx.store().current() == later);
  REQUIRE(l.ctx.undo());
  REQUIRE(l.ctx.undo());
  CHECK(*l.ctx.doc() == *before);
}

TEST_CASE("user library (TW.1): going through tunings in Hot-Swap takes the track's notes along, counted from where they were") {
  Lib l("tuning-notes");
  for (const uint32_t n : {5u, 31u}) {
    doc::TuningDef def;
    def.system = *tuning::Edo::make(n);
    l.run(doc::ops::addMainTuning(*l.ctx.doc(), l.ctx.store().ids(), "edo" + std::to_string(n), def, doc::Colour{0x3060C0}));
    REQUIRE(saveTuningToLibrary(l.ctx, TuningTarget::forMain(l.ctx.doc()->tunings->back()->id)).ok());
  }
  l.reindex();
  if (l.browser().list().renaming()) l.browser().list().renameField()->onCancel();
  const doc::ClipRef clip = l.run(doc::ops::insertEmptyClip(*l.ctx.doc(), l.ctx.store().ids(), l.keys, 0, kTicksPerWhole, "N")).clips.at(0);
  doc::Note note;
  note.length = kPpq;
  note.pitch = tuning::PitchId::fromDegree(4);
  l.run(doc::ops::addNotes(*l.ctx.doc(), l.ctx.store().ids(), clip, std::span<const doc::Note>(&note, 1)));
  const auto pitch = [&] { return l.track(l.keys).clips.front().clip->notes.begin()->pitch; };

  HotSwapTarget h;
  h.kind = HotSwapTarget::Kind::Tuning;
  h.tuning = TuningTarget::forTrack(l.keys);
  h.label = "Keys";
  REQUIRE(l.ctx.library().requestHotSwap(h));
  const auto pick = [&](const std::string& file) {
    const std::vector<std::string> names = l.names();
    const auto it = std::find(names.begin(), names.end(), file);
    REQUIRE(it != names.end());
    l.browser().select(static_cast<int32_t>(it - names.begin()));
  };
  const size_t h0 = l.history();
  pick("edo5.pqtuning");
  CHECK(l.history() == h0 + 1);
  CHECK(pitch() == tuning::PitchId::fromDegree(2));  // 400 cents: 480
  pick("edo31.pqtuning");
  CHECK(l.history() == h0 + 2);
  CHECK(pitch() == tuning::PitchId::fromDegree(10));  // 387, from 400 (from 480 it would be 12)
  l.browser().setHotSwap({});
}

TEST_CASE("user library: tunings save to the library and hot-swap onto a track") {
  Lib l("tunings");
  doc::TuningDef def;
  def.system = *tuning::Edo::make(31);
  l.run(doc::ops::addMainTuning(*l.ctx.doc(), l.ctx.store().ids(), "31", def, doc::Colour{0x3060C0}));
  const doc::TuningId t31 = l.ctx.doc()->tunings->back()->id;
  auto saved = saveTuningToLibrary(l.ctx, TuningTarget::forMain(t31));
  REQUIRE(saved.ok());
  CHECK(l.exists("Tunings\\31.pqtuning"));
  l.reindex();
  if (l.browser().list().renaming()) l.browser().list().renameField()->onCancel();
  HotSwapTarget h;
  h.kind = HotSwapTarget::Kind::Tuning;
  h.tuning = TuningTarget::forTrack(l.keys);
  h.label = "Keys";
  REQUIRE(l.ctx.library().requestHotSwap(h));
  BrowserPanel& b = l.browser();
  REQUIRE(l.names() == std::vector<std::string>{"31.pqtuning"});
  const size_t h0 = l.history();
  b.select(0);
  CHECK(l.history() == h0 + 1);
  // TU.3: the hot-swap gives the track's NAMED tuning (Keys inherits the default) that definition; the assignment stays.
  const doc::Track& k = l.track(l.keys);
  CHECK(k.tuning.mode == doc::TuningMode::Inherit);
  const doc::TuningDef* kd = doc::effectiveTuning(*l.ctx.doc(), *doc::findTrack(*l.ctx.doc(), l.keys));
  REQUIRE(kd != nullptr);
  REQUIRE(kd->edo() != nullptr);
  CHECK(kd->edo()->n() == 31);
  CHECK(kd == &doc::defaultTuningOf(*l.ctx.doc())->def);
  // Without a hot-swap target, Enter adds it as a new main tuning.
  b.setHotSwap({});
  const size_t tunings = l.ctx.doc()->tunings->size();
  auto r = loadTuningItem(l.ctx, *saved, nullptr);
  REQUIRE(r.ok());
  CHECK(l.ctx.doc()->tunings->size() == tunings + 1);
}

TEST_CASE("user library: clips save and load (an audio clip copies its sample); clips dropped on a folder save there") {
  Lib l("clips");
  // A note clip and an audio clip (the fixture sample).
  const doc::ClipRef nc = l.run(doc::ops::insertEmptyClip(*l.ctx.doc(), l.ctx.store().ids(), l.keys, 0, kPpq * 4, "Riff")).clips[0];
  const std::string wav = views::test::fixtureDir("audio") + "/samples/vox.wav";
  REQUIRE(fs::exists(fs::path(std::u8string(wav.begin(), wav.end()))));
  doc::SampleRef s;
  s.id = l.ctx.store().ids().sample();
  s.path = wav;
  s.frames = 72000;
  s.rate = 48000.0;
  s.channels = 1;
  s.displayName = "vox";
  const doc::ops::NewAudioClip na{l.audio, 0, s.id, "Kick"};
  const doc::ClipRef ac = l.run(doc::ops::addAudioClips(*l.ctx.doc(), l.ctx.store().ids(), std::span<const doc::SampleRef>(&s, 1),
                                                        std::span<const doc::ops::NewAudioClip>(&na, 1))).clips[0];
  // Dropped on the browser (a Clips payload, as the arrangement makes it): saved into the User Library's Clips folder.
  DragPayload p;
  p.kind = DragKind::Clips;
  p.ids = {packClipRef(nc), packClipRef(ac)};
  const std::vector<std::string> made = l.browser().saveDroppedClips(p, l.path("Clips"), false);
  REQUIRE(made.size() == 2);
  CHECK(l.exists("Clips\\Riff.pqclip"));
  CHECK(l.exists("Clips\\Kick.pqclip"));
  CHECK(l.exists("Clips\\Samples\\vox.wav"));
  auto back = l.ctx.library().readClip(l.path("Clips\\Kick.pqclip"));
  REQUIRE(back.ok());
  REQUIRE(back->sample.has_value());
  const std::string copied = l.path("Clips\\Samples\\vox.wav");
  CHECK(fs::equivalent(fs::path(std::u8string(back->sample->path.begin(), back->sample->path.end())),
                       fs::path(std::u8string(copied.begin(), copied.end()))));
  // Loaded at the start marker: the audio clip onto the audio track (its sample joins the table), one undo step.
  const size_t h0 = l.history();
  auto placed = loadClipItem(l.ctx, l.path("Clips\\Kick.pqclip"), l.audio, kPpq * 8);
  REQUIRE(placed.ok());
  CHECK(l.history() == h0 + 1);
  CHECK(l.track(l.audio).clips.size() == 2);
  CHECK(doc::samplesOf(*l.ctx.doc()).size() == 2);
  // The note clip onto the audio track: a new MIDI track after it takes it (one undo step together).
  const size_t tracks = l.ctx.doc()->tracks.size();
  auto riff = loadClipItem(l.ctx, l.path("Clips\\Riff.pqclip"), l.audio, 0);
  REQUIRE(riff.ok());
  CHECK(l.history() == h0 + 2);
  CHECK(l.ctx.doc()->tracks.size() == tracks + 1);
  // MF.2: a .mid item is a clip item; loaded onto the audio track it imports onto a new MIDI track after it.
  {
    doc::MidiFile mf;
    mf.format = 0;
    doc::MidiTrack mt;
    mt.noteOn(0, 0, 64, 100);
    mt.noteOff(480, 0, 64);
    mf.tracks = {mt};
    const std::vector<uint8_t> bytes = doc::writeMidiFile(mf);
    const std::string mid = l.path("Clips\\Groove.MID");
    std::ofstream(fs::path(std::u8string(mid.begin(), mid.end())), std::ios::binary)
        .write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    CHECK(libraryItemOf(mid) == LibraryItem::Clip);
    auto groove = loadClipItem(l.ctx, mid, l.audio, 0);
    REQUIRE(groove.ok());
    CHECK(l.history() == h0 + 3);
    CHECK(l.ctx.doc()->tracks.size() == tracks + 2);
    const doc::Track* gt = doc::findTrackPtr(*l.ctx.doc(), groove->track);
    REQUIRE(gt != nullptr);
    CHECK(gt->kind == doc::TrackKind::Midi);
    CHECK(gt->name == "Groove");
  }
  // Alt (render) without a renderer: refused with a status message, nothing written.
  CHECK(l.browser().saveDroppedClips(p, l.path("Clips"), true).empty());
  // M5 review M18: a different file with the same name and size (another pack's vox.wav) gets its own copy; the
  // first clip's sample is not reused for it. The same file again reuses its copy.
  {
    const fs::path other = fs::path(l.path("Other")) / "vox.wav";
    fs::create_directories(other.parent_path());
    fs::copy_file(fs::path(std::u8string(wav.begin(), wav.end())), other);
    {
      std::fstream g(other, std::ios::binary | std::ios::in | std::ios::out);
      g.seekp(-16, std::ios::end);
      g.write("0123456789abcdef", 16);  // same size, different bytes
    }
    doc::SampleRef s2 = s;
    s2.id = l.ctx.store().ids().sample();
    const std::u8string ou = other.u8string();
    s2.path = std::string(ou.begin(), ou.end());
    const doc::ops::NewAudioClip n2{l.audio, kPpq * 16, s2.id, "Kick2"};
    const doc::ClipRef ac2 = l.run(doc::ops::addAudioClips(*l.ctx.doc(), l.ctx.store().ids(), std::span<const doc::SampleRef>(&s2, 1),
                                                           std::span<const doc::ops::NewAudioClip>(&n2, 1))).clips[0];
    DragPayload p2;
    p2.kind = DragKind::Clips;
    p2.ids = {packClipRef(ac2), packClipRef(ac)};
    REQUIRE(l.browser().saveDroppedClips(p2, l.path("Clips"), false).size() == 2);
    auto k2 = l.ctx.library().readClip(l.path("Clips\\Kick2.pqclip"));
    REQUIRE(k2.ok());
    REQUIRE(k2->sample.has_value());
    CHECK_FALSE(fs::equivalent(fs::path(std::u8string(k2->sample->path.begin(), k2->sample->path.end())),
                               fs::path(std::u8string(copied.begin(), copied.end()))));
    int wavs = 0;
    for (const auto& e : fs::directory_iterator(fs::path(l.path("Clips\\Samples")))) wavs += e.path().extension() == ".wav" ? 1 : 0;
    CHECK(wavs == 2);  // vox.wav and the other pack's copy; the first file's second save reused its own
  }
}

TEST_CASE("arrangement: clips dragged out of the arrangement become a Clips drag session") {
  Lib l("dragout");
  const doc::ClipRef nc = l.run(doc::ops::insertEmptyClip(*l.ctx.doc(), l.ctx.store().ids(), l.keys, 0, kPpq * 4, "Riff")).clips[0];
  auto* arr = dynamic_cast<ArrangementView*>(l.d.find("main/body/top/track-area/arrangement"));
  REQUIRE(arr != nullptr);
  l.d.tree().layoutNow();
  int32_t row = -1;
  for (size_t i = 0; i < arr->rows().size(); ++i)
    if (arr->rows()[i].id == l.keys) row = static_cast<int32_t>(i);
  REQUIRE(row >= 0);
  const IRect lane = arr->rowLaneRect(row);
  const Vec2 from{arr->xOfTick(kPpq) , static_cast<float>(lane.y + 4)};
  const size_t h0 = l.history();
  l.d.move(from);
  l.d.down(from);
  l.d.move({from.x + 30, from.y});
  CHECK_FALSE(l.d.tree().dragging());  // still a move inside the arrangement
  // Over the browser: the move becomes a Clips payload.
  BrowserPanel& b = l.browser();
  const IRect br = b.listWidget().rect();
  const Vec2 over{static_cast<float>(br.x + br.w / 2), static_cast<float>(br.y + br.h - 4)};
  l.d.move(over);
  REQUIRE(l.d.tree().dragging());
  CHECK(l.d.tree().dragPayload()->kind == DragKind::Clips);
  REQUIRE(l.d.tree().dragPayload()->ids.size() == 1);
  CHECK(unpackClipRef(l.d.tree().dragPayload()->ids[0]).clip == nc.clip);
  CHECK(l.d.tree().dropFeedback().effect == DropEffect::Copy);
  l.d.up(over);
  CHECK(l.history() == h0);  // the clip did not move
  CHECK(l.track(l.keys).clips.at(0).start() == 0);
  CHECK(l.exists("Riff.pqclip"));  // the place shown (the User Library's root)
  // Leaving the window hands the payload to the drag-out handler (the app's OLE drag).
  std::vector<DragPayload> out;
  l.d.tree().setDragOutHandler([&](DragPayload p) { out.push_back(std::move(p)); });
  l.d.move(from);
  l.d.down(from);
  l.d.move({from.x + 30, from.y});
  l.d.move(over);
  REQUIRE(l.d.tree().dragging());
  l.d.move({-20.0f, over.y});
  CHECK_FALSE(l.d.tree().dragging());
  REQUIRE(out.size() == 1);
  CHECK(out[0].kind == DragKind::Clips);
  l.d.up({-20.0f, over.y});
  l.d.tree().setDragOutHandler(nullptr);
}

TEST_CASE("browser: filter chips, tag chips and tag editing") {
  Lib l("chips");
  // Two samples of different lengths in the User Library.
  const std::string src = views::test::fixtureDir("audio") + "/samples";
  std::error_code ec;
  const std::string samplesDir = l.path("Samples");
  fs::create_directories(fs::path(std::u8string(samplesDir.begin(), samplesDir.end())), ec);
  for (const char* f : {"beat.wav", "vox.wav"}) {
    const std::string from = src + "/" + f, to = l.path(std::string("Samples\\") + f);
    fs::copy_file(fs::path(std::u8string(from.begin(), from.end())), fs::path(std::u8string(to.begin(), to.end())), ec);
    REQUIRE_FALSE(ec);
  }
  l.reindex();
  BrowserPanel& b = l.browser();
  b.setSource({BrowserSource::Kind::Category, static_cast<uint32_t>(library::Category::Samples)});
  const size_t all = l.names().size();
  REQUIRE(all == 2);
  // Duration < 1 s: none; 1–10 s: both. Mono: only the vox.
  BrowserFilters f;
  f.duration = 1;
  b.setFilters(f);
  CHECK(l.names().empty());
  f.duration = 2;
  b.setFilters(f);
  CHECK(l.names().size() == 2);
  b.setFilters({});
  // Clicking the channels chip steps it to Mono; a right-click resets it.
  l.d.tree().layoutNow();
  const IRect chip = b.filterChips().chipRect(3);
  REQUIRE_FALSE(chip.empty());
  l.d.click({static_cast<float>(chip.x + 2), static_cast<float>(chip.y + chip.h / 2)});
  CHECK(b.filters().channels == 1);
  CHECK(l.names() == std::vector<std::string>{"vox.wav"});
  CHECK(filterChipLabel(0, 2) == "1\xE2\x80\x93" "10 s");
  l.d.down({static_cast<float>(chip.x + 2), static_cast<float>(chip.y + chip.h / 2)}, PointerButton::Right);
  l.d.up({static_cast<float>(chip.x + 2), static_cast<float>(chip.y + chip.h / 2)}, PointerButton::Right);
  CHECK(b.filters().channels == 0);
  CHECK(l.names().size() == all);
  // A tag typed into the row (the context menu's New Tag…), then its chip filters.
  const int32_t loop = b.rowOf(l.path("Samples\\beat.wav"));
  REQUIRE(loop >= 0);
  b.list().beginTagEdit(loop);
  REQUIRE(b.list().renaming());
  b.list().renameField()->setText("drums");
  b.list().renameField()->onCommit("drums");
  REQUIRE(b.allTags() == std::vector<std::string>{"drums"});
  l.d.step();
  l.d.tree().layoutNow();
  const IRect tag = b.filterChips().chipRect(4);
  REQUIRE_FALSE(tag.empty());
  CHECK(b.filterChips().chipLabel(4) == "#drums");
  l.d.click({static_cast<float>(tag.x + 2), static_cast<float>(tag.y + tag.h / 2)});
  CHECK(b.filters().tags == std::vector<std::string>{"drums"});
  CHECK(l.names() == std::vector<std::string>{"beat.wav"});
}

// SW.6 (SW-A-18): the rename field belongs to a file, not a row: a rescan that re-sorts the list moves the field with
// its file and Enter renames that file; a name with a path in it is refused; a file that leaves the list cancels it.
TEST_CASE("browser (SW.6, real dispatch): rename follows its file across a re-sort, refuses paths, cancels when gone") {
  Lib l("rename");
  const std::string src = views::test::fixtureDir("audio") + "/samples/beat.wav";
  std::error_code ec;
  const std::string samplesDir = l.path("Samples");
  fs::create_directories(fs::path(std::u8string(samplesDir.begin(), samplesDir.end())), ec);
  constexpr char kSep = '\\';
  auto in = [&](const char* name) { return std::string("Samples") + kSep + name; };
  auto copyAs = [&](const char* name) {
    const std::string to = l.path(std::string("Samples\\") + name);
    fs::copy_file(fs::path(std::u8string(src.begin(), src.end())), fs::path(std::u8string(to.begin(), to.end())), ec);
    REQUIRE_FALSE(ec);
  };
  copyAs("m.wav");
  copyAs("z.wav");
  l.reindex();
  BrowserPanel& b = l.browser();
  b.setSource({BrowserSource::Kind::Category, static_cast<uint32_t>(library::Category::Samples)});
  REQUIRE(l.names() == std::vector<std::string>{"m.wav", "z.wav"});
  auto rename = [&](const char* file) {  // right-click the row → Rename
    l.d.tree().layoutNow();
    const int32_t row = b.rowOf(l.path(std::string("Samples\\") + file));
    REQUIRE(row >= 0);
    const IRect r = b.rowRect(row);
    const Vec2 at{static_cast<float>(r.x + 30), static_cast<float>(r.y + r.h / 2)};
    l.d.down(at, PointerButton::Right);
    l.d.up(at, PointerButton::Right);
    views::test::clickMenuItem(l.d, l.shell->overlay(), "Rename");
    REQUIRE(b.list().renaming());
  };
  rename("z.wav");
  CHECK(b.rowOf(l.path(in("z.wav"))) == 1);
  // A rescan lands while the field is open: a new file sorts first, z.wav moves to row 2. The field moves with it.
  copyAs("a.wav");
  l.reindex();
  l.d.step();
  REQUIRE(b.list().renaming());
  const int32_t zRow = b.rowOf(l.path(in("z.wav")));
  CHECK(zRow == 2);
  CHECK(b.list().renameField()->rect().y == b.rowRect(zRow).y);
  CHECK(l.d.type("renamed"));  // replaces the selected stem
  l.d.press("Enter");
  l.d.step();
  CHECK_FALSE(b.list().renaming());
  CHECK(l.exists(in("renamed.wav")));
  CHECK_FALSE(l.exists(in("z.wav")));
  CHECK(l.exists(in("m.wav")));  // (the file now at z's old row is untouched)
  // A name with a path in it is refused: the file stays where it is.
  l.reindex();
  l.d.step();
  rename("m.wav");
  l.d.press("Ctrl+A");
  CHECK(l.d.type(std::string("..") + kSep + "escaped.wav"));
  l.d.press("Enter");
  l.d.step();
  CHECK(l.exists(in("m.wav")));
  CHECK_FALSE(l.exists("escaped.wav"));
  CHECK(l.ctx.status().find("not a valid file name") != std::string::npos);
  rename("m.wav");
  l.d.press("Ctrl+A");
  CHECK(l.d.type("CON.wav"));
  l.d.press("Enter");
  l.d.step();
  CHECK(l.exists(in("m.wav")));
  // The file leaves the list while the field is open: the field is cancelled; nothing else is renamed.
  rename("m.wav");
  const std::string m = l.path(in("m.wav"));
  fs::remove(fs::path(std::u8string(m.begin(), m.end())), ec);
  l.reindex();
  l.d.step();
  l.d.step();
  CHECK_FALSE(b.list().renaming());
  CHECK(l.exists(in("a.wav")));
  CHECK(l.exists(in("renamed.wav")));
}

TEST_CASE("app-10 browser: Delete puts a file in the Recycle Bin; one the bin refuses stays, in the list too, and the status says why") {
  struct Dialogs final : FileDialogs {
    test_support::FakeBin bin{fs::path(views::test::tempDir("userlib_delete_bin"))};
    void chooseProjectToOpen(PathCallback done) override { done({}); }
    void chooseProjectToSave(std::string_view, PathCallback done) override { done({}); }
    SaveChoice askSaveChanges(std::string_view) override { return SaveChoice::Cancel; }
    Status recycle(const std::string& p) override { return bin({fs::path(std::u8string(p.begin(), p.end()))}); }
  } dialogs;
  Lib l("delete");
  l.ctx.setFileDialogs(&dialogs);
  std::error_code ec;
  const std::string src = views::test::fixtureDir("audio") + "/samples/beat.wav";
  fs::create_directories(fs::path(l.path("Samples")), ec);
  for (const char* n : {"Samples\\a.wav", "Samples\\b.wav", "Samples\\c.wav"}) {
    fs::copy_file(fs::path(std::u8string(src.begin(), src.end())), fs::path(l.path(n)), ec);
    REQUIRE_FALSE(ec);
  }
  library::IndexerConfig ic;  // the real one: the list follows the disk, not the menu
  ic.places = l.ctx.library().places();
  library::Indexer indexer(ic);
  indexer.start();
  REQUIRE(indexer.waitIdle(std::chrono::seconds(10)));
  l.ctx.library().setIndexer(&indexer);
  l.ctx.library().indexChanged();
  BrowserPanel& b = l.browser();
  b.setSource({BrowserSource::Kind::Category, static_cast<uint32_t>(library::Category::Samples)});
  REQUIRE(l.names() == std::vector<std::string>{"a.wav", "b.wav", "c.wav"});
  auto del = [&](const char* file) {  // right-click the row → Delete
    l.d.tree().layoutNow();
    const int32_t row = b.rowOf(l.path(std::string("Samples\\") + file));
    REQUIRE(row >= 0);
    const IRect r = b.rowRect(row);
    const Vec2 at{static_cast<float>(r.x + 30), static_cast<float>(r.y + r.h / 2)};
    l.d.down(at, PointerButton::Right);
    l.d.up(at, PointerButton::Right);
    views::test::clickMenuItem(l.d, l.shell->overlay(), "Delete");
  };
  auto listed = [&](const char* gone) {  // the rows once the index has seen `gone` go
    const std::string p = l.path(std::string("Samples\\") + gone);
    for (int i = 0; i < 2000 && indexer.index()->findPath(p) != library::Index::kNone; ++i)
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    l.ctx.library().indexChanged();
    l.d.step();
    return l.names();
  };
  const std::string pa = l.path("Samples\\a.wav"), pb = l.path("Samples\\b.wav"), pc = l.path("Samples\\c.wav");
  // The bin takes this one.
  del("a.wav");
  CHECK_FALSE(l.exists("Samples\\a.wav"));
  CHECK(dialogs.bin.named("a.wav") == 1);
  CHECK(l.ctx.status() == "Moved to the Recycle Bin: " + pa);
  CHECK(listed("a.wav") == std::vector<std::string>{"b.wav", "c.wav"});
  // ... and not this one: it stays on the disk and in the list.
  dialogs.bin->refuse = true;
  del("b.wav");
  CHECK(l.exists("Samples\\b.wav"));
  CHECK(l.ctx.status() == "Not deleted, the Recycle Bin is turned off: " + pb);
  indexer.rescanAll();
  REQUIRE(indexer.waitIdle(std::chrono::seconds(10)));
  l.ctx.library().indexChanged();
  l.d.step();
  CHECK(l.names() == std::vector<std::string>{"b.wav", "c.wav"});
  // One another program took meanwhile (the list has not heard of it yet) is not said to have stayed.
  fs::remove(fs::path(pc), ec);
  REQUIRE_FALSE(ec);
  del("c.wav");
  CHECK(l.ctx.status() == "No longer there: " + pc);
  CHECK(listed("c.wav") == std::vector<std::string>{"b.wav"});
  l.ctx.library().setIndexer(nullptr);
  indexer.stop();
  l.ctx.setFileDialogs(nullptr);
}

TEST_CASE("browser: the right edge resizes the browser (the width is a view preference)") {
  Lib l("width");
  l.d.tree().layoutNow();
  Widget* handle = l.d.find("main/body/top/browser/resize");
  REQUIRE(handle != nullptr);
  const IRect slot = l.d.rect("main/body/top/browser");
  const float s = l.d.tree().scale();
  const Vec2 at{static_cast<float>(handle->rect().x + 1), static_cast<float>(handle->rect().y + 40)};
  l.d.drag(at, {at.x + 100.0f * s, at.y});
  l.d.tree().layoutNow();
  CHECK(l.d.rect("main/body/top/browser").w == slot.w + static_cast<int32_t>(std::lround(100.0f * s)));
  CHECK(l.ctx.viewPrefs().browserWidth == doctest::Approx(440.0f + 100.0f));
  const Vec2 at2{static_cast<float>(handle->rect().x + 1), at.y};
  l.d.drag(at2, {at2.x - 2000.0f, at2.y});  // clamped
  CHECK(l.ctx.viewPrefs().browserWidth == doctest::Approx(300.0f));
}

TEST_CASE("user library: a saved file reaches the browser through the indexer's watcher") {
  Lib l("watch");
  library::IndexerConfig ic;
  ic.places = l.ctx.library().places();
  library::Indexer indexer(ic);
  indexer.start();
  REQUIRE(indexer.waitIdle(std::chrono::seconds(10)));
  l.ctx.library().setIndexer(&indexer);
  const auto t0 = std::chrono::steady_clock::now();
  REQUIRE(l.chain().savePreset(l.sat, false));
  const std::string file = l.path("Presets\\Wavetable\\Wavetable.pqpreset");
  double ms = -1;
  for (int i = 0; i < 1000 && ms < 0; ++i) {
    if (const auto idx = indexer.index(); idx && idx->findPath(file) != library::Index::kNone)
      ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    else std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  REQUIRE(ms >= 0);
  MESSAGE("saved preset indexed after " << ms << " ms");
  l.ctx.library().indexChanged();
  CHECK(l.browser().selectedPath() == file);  // the pending rename found it
  l.ctx.library().setIndexer(nullptr);
  indexer.stop();
}

TEST_CASE("user library: a saved file shows in the browser within 500 ms" * doctest::test_suite("perf")) {
  Lib l("watch_perf");
  library::IndexerConfig ic;
  ic.places = l.ctx.library().places();
  library::Indexer indexer(ic);
  indexer.start();
  REQUIRE(indexer.waitIdle(std::chrono::seconds(10)));
  std::vector<double> ms;
  for (int k = 0; k < 5; ++k) {
    const auto t0 = std::chrono::steady_clock::now();
    auto path = l.ctx.library().savePreset(*l.device(l.sat), "Saturator");
    REQUIRE(path.ok());
    double got = -1;
    for (int i = 0; i < 2000 && got < 0; ++i) {
      if (const auto idx = indexer.index(); idx && idx->findPath(*path) != library::Index::kNone)
        got = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
      else std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    ms.push_back(got);
  }
  std::sort(ms.begin(), ms.end());
  MESSAGE("save → indexed: median " << ms[ms.size() / 2] << " ms, max " << ms.back() << " ms");
  CHECK(ms.back() >= 0);
  CHECK(ms.back() <= 500.0);
  indexer.stop();
}

TEST_CASE("render: browser-hotswap (a device's presets in hot-swap mode) matches the golden") {
  uint32_t w = 0, h = 0;
  viewSceneDefaultSize("browser-hotswap", w, h);
  GpuOptions o;
  o.validation = true;
  auto img = renderViewScene("browser-hotswap", views::test::fixtureDir("audio"), w, h, {}, o);
  REQUIRE_MESSAGE(img.ok(), (img.ok() ? "" : img.error().message));
  const std::string path = std::string(PQ_TEST_DATA_DIR) + "/views/golden/browser-hotswap.png";
  auto ref = readPng(path);
  if (!ref) (void)writePng("browser-hotswap.actual.png", *img);
  REQUIRE_MESSAGE(ref.ok(), (ref.ok() ? "" : ref.error().message));
  ImageDiff d;
  CHECK(pq::ui::test::matchesGolden("browser-hotswap", *img, *ref, true, &d));
  MESSAGE("browser-hotswap: " << pq::ui::test::describe(d));
}
