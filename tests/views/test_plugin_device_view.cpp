// VP.4b: plugin devices in the Device view through the real shell — the + menu's "Plugins" inserts a plugin by real
// window dispatch (a click on the add slot, a click on the menu item: one undo step, the device on the path, selected),
// and a plugin the playback link could not load (ViewContext::pluginProblem: a missing plugin) shows its frame's title
// in the theme's error colour with the message on a line below it.

#include <doctest/doctest.h>

#include <memory>
#include <string>

#include "pq/document/edit_devices.h"
#include "pq/document/edit_tracks.h"
#include "pq/document/main_path.h"
#include "pq/document/plugin_devices.h"
#include "pq/ui/test_driver.h"
#include "pq/views/device_chain/device_chain.h"
#include "pq/views/fake_transport.h"
#include "pq/views/devices/device_model.h"
#include "pq/views/panel/block_frame.h"
#include "pq/views/panel/group_panel_face.h"
#include "pq/views/shell/shell.h"
#include "views_test_util.h"

using namespace pq;
using namespace pq::ui;
using namespace pq::views;

namespace {

const doc::DeviceLibrary& library() {
  static std::unique_ptr<doc::DeviceLibrary> lib = [] {
    auto r = doc::loadDeviceLibrary(std::string(PQ_TEST_DATA_DIR) + "/../stdlib");
    REQUIRE_MESSAGE(r.ok(), (r.ok() ? std::string() : r.error().message));
    return std::move(*r);
  }();
  return *lib;
}

Vec2 mid(const IRect& r) { return {static_cast<float>(r.x) + static_cast<float>(r.w) / 2.0f, static_cast<float>(r.y) + static_cast<float>(r.h) / 2.0f}; }

// A scanned effect plugin as the catalog lists it (the views need only its description: no plugin is loaded here).
doc::PluginRef fxRef() {
  doc::PluginRef r;
  r.format = "vst3";
  r.uid = "7051D41A5E3C4B109A7F2C1100000002";
  r.name = "Tape Echo";
  r.vendor = "pqdaw tests";
  r.version = "1.0.0";
  r.path = "C:/Program Files/Common Files/VST3/Tape Echo.vst3";
  r.mainIn = 2;
  r.mainOut = 2;
  r.sidechainIn = 0;
  doc::PluginParamRef p;
  p.id = 1;
  p.name = "Mix";
  p.defaultValue = 0.5;
  r.params.push_back(p);
  return r;
}

struct Ui {
  FakeTransport port;
  ViewContext ctx{port};
  TestDriver d{1600, 700};
  std::unique_ptr<Shell> shell;
  doc::TrackId keys;
  std::string problem = "Not installed or did not load (C:/Program Files/Common Files/VST3/Tape Echo.vst3): bypassed";

  Ui() {
    ctx.setDeviceLibrary(&library());
    ctx.setPluginCatalog([] { return std::vector<doc::PluginRef>{fxRef()}; });
    ctx.setPluginProblem([this](doc::DeviceId) { return problem; });  // as the link says of a missing plugin
    doc::DocumentStore& st = ctx.store();
    auto e = doc::ops::createTrack(*st.current(), st.ids(), doc::TrackKind::Midi, {}, "Keys");
    REQUIRE(e.ok());
    REQUIRE(st.dispatch(e->command).ok());
    keys = e->tracks.at(0);
    ctx.setShelved(kNothingShelved);  // SV.1: the shared code is reached through the Device view
    auto s = Shell::create(d.tree(), ctx);
    REQUIRE_MESSAGE(s.ok(), (s.ok() ? "" : s.error().message));
    shell = std::move(*s);
    dynamic_cast<Splitter&>(*d.find("main/body")).setPosition(300.0f);
    ctx.setSelectedTrack(keys);
    ctx.setDetailVisible(true);
    ctx.setDetailMode(DetailMode::Device);
    d.tree().layoutNow();
  }
  ~Ui() { d.tree().setRoot(std::make_unique<Widget>()); }
  DeviceChainView& view() const {
    DeviceChainView* v = findDeviceChain(*shell);
    REQUIRE(v != nullptr);
    return *v;
  }
  std::vector<doc::DeviceId> path() const {
    std::vector<doc::DeviceId> out;
    for (const doc::Device* b : doc::mainPath(*ctx.doc(), *doc::findTrackPtr(*ctx.doc(), keys)).blocks) out.push_back(b->id);
    return out;
  }
};

}  // namespace

TEST_CASE("VP.4b Device view: the + menu's Plugins inserts a plugin; a missing one shows a red title and its message") {
  Ui u;
  const std::vector<doc::DeviceId> before = u.path();
  const size_t undo = u.ctx.store().history().cursor();
  // A real click on the add slot opens the device menu; a real click on the plugin's item inserts it.
  u.d.tree().layoutNow();
  Widget* add = u.view().find("scroll/chain/add");
  REQUIRE(add != nullptr);
  u.d.click(mid(add->rect()));
  u.d.step();
  test::clickMenuItem(u.d, u.shell->overlay(), "   Tape Echo");
  const std::vector<doc::DeviceId> after = u.path();
  REQUIRE(after.size() == before.size() + 1);
  const doc::DeviceId fx = after.back();
  const doc::Device* dev = doc::findDevice(*u.ctx.doc(), fx).device;
  REQUIRE(dev != nullptr);
  CHECK(doc::isPluginDevice(*dev));
  REQUIRE(dev->plugin != nullptr);
  CHECK(dev->plugin->name == "Tape Echo");
  CHECK(u.ctx.store().history().cursor() == undo + 1);  // one undo step

  // Its frame: the problem in the title bar's colour and on its own line.
  u.d.step();
  u.d.tree().layoutNow();
  panel::BlockFrame* f = u.view().panelOf(fx);
  REQUIRE(f != nullptr);
  CHECK(f->error() == u.problem);
  CHECK(f->errorRect().h > 0);
  CHECK(f->errorRect().y >= f->titleRect().bottom());
}

// VP.5: an instrument plugin's panel has a "Pitch out" menu bound to the device's pitchOut setting (MPE / Tuning / Raw;
// the default shown while unset: MPE for a plugin without a tuning expression); choosing an item sets the setting.
TEST_CASE("VP.5 Device view: an instrument plugin's panel carries its pitch-out menu") {
  Ui ui;
  doc::PluginRef synth = fxRef();
  synth.name = "Keys Synth";
  synth.uid = "7051D41A5E3C4B109A7F2C1100000003";
  synth.mainIn = 0;
  synth.noteIn = 1;
  doc::DocumentStore& st = ui.ctx.store();
  auto e = doc::ops::addPluginDevice(*st.current(), st.ids(), ui.keys, synth, true, doc::kAppend);
  REQUIRE(e.ok());
  REQUIRE(st.dispatch(e->command).ok());
  const doc::DeviceId id = e->devices.at(0);
  const doc::Device* d = doc::findDevice(*ui.ctx.doc(), id).device;
  REQUIRE(d != nullptr);
  const graph::Patch* patch = library().patchOf(*d);
  REQUIRE(patch != nullptr);
  const doc::Panel p = panel::leafPanel(devices::signatureOf(*patch), *d);
  const doc::PanelElement* menu = nullptr;
  for (const doc::PanelElement& el : p.elements)
    if (el.kind == "menu" && !el.bindings.empty() && el.bindings[0].name == doc::kPluginPitchOutSetting) menu = &el;
  REQUIRE(menu != nullptr);
  // VP.13b (L22b): a row of its own across the panel's top, the controls below it.
  CHECK(menu->x == 0.0f);
  CHECK(menu->y == 0.0f);
  CHECK(menu->w == p.width);
  for (const doc::PanelElement& el : p.elements)
    if (&el != menu) CHECK(el.y >= menu->y + menu->h);
  const doc::Binding b = menu->bindings[0];
  CHECK(b.kind == doc::BindingKind::Setting);
  auto target = panel::makeDocPanelTarget(ui.ctx, id, [] { return nullptr; });
  const panel::BoundInfo& info = target->info(b);
  REQUIRE(info.choices == std::vector<std::string>{"MPE", "Tuning", "Raw", "MTS-ESP"});  // VP.11: MTS-ESP
  // VP.13a (review L10): Tuning is shown disabled, with why, for a plugin without a tuning expression.
  REQUIRE(info.unavailable.size() == 4);
  CHECK(info.unavailable[0].empty());
  CHECK(info.unavailable[1] == "no tuning expression");
  CHECK(info.unavailable[2].empty());
  CHECK(info.unavailable[3].empty());
  CHECK(target->format(b, target->position(b)) == "MPE");
  target->setOnce(b, 1.0, "Panel Menu");  // the last item: MTS-ESP
  d = doc::findDevice(*ui.ctx.doc(), id).device;
  CHECK(doc::pluginPitchOut(*d) == doc::PluginPitchOut::MtsEsp);
  CHECK(target->format(b, target->position(b)) == "MTS-ESP");
  target->setOnce(b, 2.0 / 3.0, "Panel Menu");  // Raw
  d = doc::findDevice(*ui.ctx.doc(), id).device;
  CHECK(doc::pluginPitchOut(*d) == doc::PluginPitchOut::Raw);
  CHECK(target->format(b, target->position(b)) == "Raw");
  target->setOnce(b, 1.0 / 3.0, "Panel Menu");  // Tuning: this plugin takes no tuning expression (refused, unchanged)
  CHECK(doc::pluginPitchOut(*doc::findDevice(*ui.ctx.doc(), id).device) == doc::PluginPitchOut::Raw);
  // VP.13a: a plugin that takes the expression has every item available.
  doc::PluginRef tuned = synth;
  tuned.uid = "7051D41A5E3C4B109A7F2C1100000004";
  tuned.noteTuning = true;
  auto e2 = doc::ops::addPluginDevice(*st.current(), st.ids(), ui.keys, tuned, true, doc::kAppend);
  REQUIRE(e2.ok());
  REQUIRE(st.dispatch(e2->command).ok());
  auto target2 = panel::makeDocPanelTarget(ui.ctx, e2->devices.at(0), [] { return nullptr; });
  doc::Binding b2 = b;
  b2.device = e2->devices.at(0);
  CHECK(target2->info(b2).unavailable.empty());
}
