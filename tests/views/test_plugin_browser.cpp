// VP.7 (docs/plans/VP.md VP.7): plugins in the browser, the plugin device's exposed params and Preferences → Plugins,
// through the real shell (TestDriver pointer / key events into the window, the overlay's menus and popovers), over
// demoPluginCatalog() (pq_test_synth, pq_test_fx as the test plugins describe themselves; no plugin is loaded here —
// pq_tests_app's test_plugin_browser_app.cpp runs the real ones):
//   list      the Plugins category: Instruments / Effects, by vendor, one row per plugin with its format badges (the
//             default first: CLAP for the synth, whose CLAP takes a tuning expression; VST3 for the effect)
//   search    typed into the search field: the matching plugins only
//   add       a double-click adds the default format to the selected track (the + menu's op, one undo step); the row's
//             menu adds the other format; a drag onto the Device view's chain and onto the track's arrangement lane adds it
//   expose    the "+" in the plugin frame's title opens the picker: a click on a param exposes it (a knob on the panel),
//             again removes it; a knob's double-click (reset) keeps it exposed
//   prefs     the Plugins tab: folders, Rescan (background: the progress shown, the button greyed until it ends), the
//             failed list with its reason and Retry, the "Always in a Window" check box
// Goldens: browser-plugins, plugin-panel, plugin-prefs; VP.13b: plugin-node-editor, midi-map.
#include <doctest/doctest.h>

#include <functional>

#include <memory>
#include <string>
#include <vector>

#include "../ui/golden_check.h"
#include "pq/document/edit_tracks.h"
#include "pq/document/main_path.h"
#include "pq/document/plugin_devices.h"
#include "pq/library/plugins.h"
#include "pq/ui/image.h"
#include "pq/ui/test_driver.h"
#include "pq/views/arrangement/arrangement.h"
#include "pq/views/browser/browser_panel.h"
#include "pq/views/browser/demo_index.h"
#include "pq/views/browser/library.h"
#include "pq/views/device_chain/device_chain.h"
#include "pq/views/device_chain/plugin_param_picker.h"
#include "pq/views/fake_transport.h"
#include "pq/views/panel/block_frame.h"
#include "pq/views/prefs/audio_prefs.h"
#include "pq/views/prefs/plugin_prefs.h"
#include "pq/views/shell/shell.h"
#include "pq/views/view_scenes.h"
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

struct Ui {
  FakeTransport port;
  ViewContext ctx{port};
  TestDriver d{1600, 900};
  std::unique_ptr<Shell> shell;
  BrowserPanel* b = nullptr;
  doc::TrackId keys;

  Ui() {
    ctx.setDeviceLibrary(&library());
    ctx.setPluginCatalog([] { return demoPluginCatalog(); });
    ctx.library().setIndex(browserDemoIndex(views::test::fixtureDir("audio") + "/samples", 0));
    doc::DocumentStore& st = ctx.store();
    auto e = doc::ops::createTrack(*st.current(), st.ids(), doc::TrackKind::Midi, {}, "Keys");
    REQUIRE(e.ok());
    REQUIRE(st.dispatch(e->command).ok());
    keys = e->tracks.at(0);
    ctx.setSelectedTrack(keys);
    ctx.setBrowserVisible(true);
    ctx.setShelved(kNothingShelved);  // SV.1: the shared code is reached through the Device view
    auto s = Shell::create(d.tree(), ctx);
    REQUIRE_MESSAGE(s.ok(), (s.ok() ? "" : s.error().message));
    shell = std::move(*s);
    b = findBrowser(*shell);
    REQUIRE(b != nullptr);
    ctx.setDetailVisible(true);
    ctx.setDetailMode(DetailMode::Device);
    d.tree().layoutNow();
    b->setSource({BrowserSource::Kind::Category, static_cast<uint32_t>(library::Category::Plugins)});
    d.tree().layoutNow();
    d.step();
  }
  ~Ui() { d.tree().setRoot(std::make_unique<Widget>()); }

  DeviceChainView& chain() const {
    DeviceChainView* v = findDeviceChain(*shell);
    REQUIRE(v != nullptr);
    return *v;
  }
  ArrangementView& arrangement() const {
    auto* a = dynamic_cast<ArrangementView*>(d.find("main/body/top/track-area/arrangement"));
    REQUIRE(a != nullptr);
    return *a;
  }
  std::vector<std::string> labels() const {
    std::vector<std::string> out;
    for (const BrowserRow& r : b->rows()) out.push_back(b->cellText(r, BrowserColumn::Name));
    return out;
  }
  int32_t rowOf(std::string_view name) const {
    for (size_t i = 0; i < b->rows().size(); ++i)
      if (b->rows()[i].plugin && b->cellText(b->rows()[i], BrowserColumn::Name) == name) return static_cast<int32_t>(i);
    return -1;
  }
  Vec2 rowPoint(int32_t row) {
    d.tree().layoutNow();
    const IRect r = b->rowRect(row);
    return {static_cast<float>(r.x + r.w / 3), static_cast<float>(r.y + r.h / 2)};
  }
  std::vector<const doc::Device*> plugins() const {
    std::vector<const doc::Device*> out;
    for (const doc::DevicePtr& dp : doc::findTrackPtr(*ctx.doc(), keys)->devices)
      if (doc::isPluginDevice(*dp)) out.push_back(dp.get());
    return out;
  }
  const doc::Device* pluginNamed(std::string_view name) const {
    for (const doc::Device* dv : plugins())
      if (dv->plugin && dv->plugin->name == name) return dv;
    return nullptr;
  }
  size_t history() const { return ctx.store().history().cursor(); }
};

}  // namespace

TEST_CASE("VP.7 browser: the Plugins category lists the plugins by kind and vendor, one row each, with format badges") {
  Ui u;
  CHECK(u.labels() == std::vector<std::string>{"Instruments", "pqdaw tests", "pq_test_synth", "Effects", "Echo Works",
                                               "Tape Echo", "pqdaw tests", "pq_test_fx"});
  const int32_t synth = u.rowOf("pq_test_synth"), fx = u.rowOf("pq_test_fx"), echo = u.rowOf("Tape Echo");
  REQUIRE(synth >= 0);
  REQUIRE(fx >= 0);
  // Both formats on one row as tag columns, VST3 then CLAP; PB.2: the default is CLAP whenever there is one, else VST3.
  auto tags = [&](int32_t row) {
    std::string out;
    for (const BrowserPluginTag& t : u.b->pluginTags(u.b->rows()[static_cast<size_t>(row)]))
      out += t.ref < 0 ? std::string("-") : std::string(t.label) + (t.isDefault ? "*" : "");
    return out;
  };
  CHECK(tags(synth) == "VST3CLAP*");
  CHECK(tags(fx) == "VST3CLAP*");
  CHECK(tags(echo) == "VST3*-");  // (VST3 only: the CLAP column empty)
  CHECK(tags(0) == "--");         // (a section: no tags)
  // VP.13b (L22a): the sample filter chips are hidden in the Plugins category.
  bool chipsShown = true;
  std::function<void(ui::Widget&)> walk = [&](ui::Widget& w) {
    if (w.name() == "filters") chipsShown = w.visible();
    for (size_t i = 0; i < w.childCount(); ++i) walk(w.child(i));
  };
  walk(*u.b);
  CHECK_FALSE(chipsShown);
  // A click on a section's triangle folds it (real dispatch).
  const int32_t effects = 3;
  const IRect er = u.b->rowRect(effects);
  u.d.click({static_cast<float>(er.x + 8), static_cast<float>(er.y + er.h / 2)});
  CHECK(u.labels() == std::vector<std::string>{"Instruments", "pqdaw tests", "pq_test_synth", "Effects"});
  u.d.click({static_cast<float>(er.x + 8), static_cast<float>(er.y + er.h / 2)});
  CHECK(u.labels().size() == 8);
}

TEST_CASE("VP.7 browser: search finds plugins by name (and vendor)") {
  Ui u;
  u.d.click(mid(u.b->searchField().rect()));
  u.d.type("fx");
  u.d.step();
  CHECK(u.b->query() == "fx");
  CHECK(u.labels() == std::vector<std::string>{"pq_test_fx"});
  u.b->setQuery("echo works");  // the vendor
  CHECK(u.labels() == std::vector<std::string>{"Tape Echo"});
  u.b->setQuery("zzz");
  CHECK(u.labels().empty());
}

TEST_CASE("VP.7 browser: a double-click adds the default format to the selected track; the row's menu the other one") {
  Ui u;
  const size_t h0 = u.history();
  u.d.doubleClick(u.rowPoint(u.rowOf("pq_test_fx")));
  REQUIRE(u.plugins().size() == 1);
  CHECK(u.history() == h0 + 1);  // one undo step
  const doc::Device* fx = u.pluginNamed("pq_test_fx");
  REQUIRE(fx != nullptr);
  CHECK(fx->plugin->format == "clap");  // PB.2: CLAP whenever there is one
  CHECK(fx->kind == doc::DeviceKind::AudioEffect);
  // The instrument: its CLAP (the default), as the instrument of the MIDI track.
  u.d.doubleClick(u.rowPoint(u.rowOf("pq_test_synth")));
  const doc::Device* synth = u.pluginNamed("pq_test_synth");
  REQUIRE(synth != nullptr);
  CHECK(synth->plugin->format == "clap");
  CHECK(synth->kind == doc::DeviceKind::Instrument);
  // Right-click → "Add as VST3": the effect in its other format.
  u.d.click(u.rowPoint(u.rowOf("pq_test_fx")), mod::kNone, PointerButton::Right);
  u.d.step();
  views::test::clickMenuItem(u.d, u.shell->overlay(), "Add as VST3");
  size_t vst3s = 0;
  for (const doc::Device* dv : u.plugins()) vst3s += dv->plugin->name == "pq_test_fx" && dv->plugin->format == "vst3" ? 1u : 0u;
  CHECK(vst3s == 1);
}

// PB.2: the format tags are plain text columns at the row's end; a click on one adds the plugin in that format (one undo
// step), a click elsewhere on the row only selects it.
TEST_CASE("PB.2 browser: a click on a plugin's format tag adds that format; elsewhere on the row it selects") {
  Ui u;
  const int32_t fx = u.rowOf("pq_test_fx"), echo = u.rowOf("Tape Echo");
  REQUIRE(fx >= 0);
  u.d.tree().layoutNow();
  const size_t h0 = u.history();
  u.d.click(mid(u.b->pluginTagRect(fx, 0)));  // VST3 (not the default)
  REQUIRE(u.plugins().size() == 1);
  CHECK(u.plugins()[0]->plugin->format == "vst3");
  CHECK(u.history() == h0 + 1);
  CHECK(u.b->selected() == fx);
  u.d.click(mid(u.b->pluginTagRect(fx, 1)));  // CLAP
  REQUIRE(u.plugins().size() == 2);
  CHECK(u.plugins()[1]->plugin->format == "clap");
  CHECK(u.history() == h0 + 2);
  // Tape Echo has no CLAP: its CLAP column is empty, a click there only selects the row.
  u.d.click(mid(u.b->pluginTagRect(echo, 1)));
  CHECK(u.plugins().size() == 2);
  CHECK(u.b->selected() == echo);
  CHECK(u.history() == h0 + 2);
  // The tags sit right of the name (inside the row, clear of its text start).
  CHECK(u.b->pluginTagRect(fx, 0).x > u.b->rowRect(fx).x + u.b->rowRect(fx).w / 2);
}

// PB.2: the files the scan could not load are listed at the bottom in a closed "Couldn't load (n)" section; a failed row
// shows its reason on hover. (PB.1: Linux / 32-bit builds are Skipped by the scanner, never in the failed list.)
TEST_CASE("PB.2 browser: Couldn't load (n) — closed at the bottom, opens on a click, its reason on hover") {
  Ui u;
  FakePluginScanPort scan;
  scan.current.failed = {{"D:/Plugins/Broken Synth.vst3", false, "crashed while scanning (0xC0000005)"},
                         {"D:/Plugins/Hang.clap", true, ""}};
  u.ctx.setPluginScanPort(&scan);
  u.ctx.pluginCatalogChanged();  // (a scan finished)
  u.d.step();
  REQUIRE(u.b->failedCount() == 2);
  std::vector<std::string> l = u.labels();
  REQUIRE(l.size() == 9);
  CHECK(l.back() == "Couldn't load (2)");  // closed: no file rows
  const int32_t section = static_cast<int32_t>(l.size()) - 1;
  u.d.tree().layoutNow();
  const IRect sr = u.b->rowRect(section);
  u.d.click({static_cast<float>(sr.x + 8), static_cast<float>(sr.y + sr.h / 2)});  // its triangle
  l = u.labels();
  REQUIRE(l.size() == 11);
  CHECK(l[9] == "Broken Synth.vst3");
  CHECK(l[10] == "Hang.clap");
  CHECK(u.b->rowTooltip(10).find("timed out") != std::string::npos);
  // Hovering a failed row: its reason after the overlay's delay (real pointer moves).
  u.d.tree().layoutNow();
  const IRect fr = u.b->rowRect(9);
  u.d.move({static_cast<float>(fr.x + fr.w / 3), static_cast<float>(fr.y + fr.h / 2)});
  u.d.move({static_cast<float>(fr.x + fr.w / 3 + 2), static_cast<float>(fr.y + fr.h / 2)});
  u.d.advance(1.0);
  u.d.step();
  CHECK(u.shell->overlay().tooltipVisible());
  CHECK(u.b->rowTooltip(9).find("crashed while scanning") != std::string::npos);
  // A double-click adds nothing (the reason goes to the status line).
  const size_t h0 = u.history();
  u.d.doubleClick({static_cast<float>(fr.x + fr.w / 3), static_cast<float>(fr.y + fr.h / 2)});
  CHECK(u.history() == h0);
  CHECK(u.plugins().empty());
  // Search lists the plugins only.
  u.b->setQuery("broken");
  CHECK(u.labels().empty());
  u.ctx.setPluginScanPort(nullptr);
}

TEST_CASE("VP.7 browser: a plugin dragged onto the Device view's chain or onto the track's lane is added there") {
  Ui u;
  const size_t h0 = u.history();
  {  // onto the chain
    const Vec2 from = u.rowPoint(u.rowOf("pq_test_fx"));
    u.d.tree().layoutNow();
    const Vec2 to = mid(u.chain().rect());
    u.d.move(from);
    u.d.down(from);
    u.d.move({from.x + 20, from.y});
    REQUIRE(u.d.tree().dragging());
    REQUIRE(u.d.tree().dragPayload()->kind == DragKind::BrowserItems);
    u.d.move(to);
    CHECK(u.d.tree().dropFeedback().effect == DropEffect::Copy);
    u.d.up(to);
  }
  REQUIRE(u.plugins().size() == 1);
  CHECK(u.history() == h0 + 1);
  {  // onto the track's lane in the arrangement
    const Vec2 from = u.rowPoint(u.rowOf("Tape Echo"));
    ArrangementView& a = u.arrangement();
    int32_t row = -1;
    for (size_t i = 0; i < a.rows().size(); ++i)
      if (a.rows()[i].id == u.keys) row = static_cast<int32_t>(i);
    REQUIRE(row >= 0);
    const IRect lane = a.rowLaneRect(row);
    const Vec2 to{static_cast<float>(lane.x + 120), static_cast<float>(lane.y + lane.h / 2)};
    u.d.move(from);
    u.d.down(from);
    u.d.move({from.x + 20, from.y});
    REQUIRE(u.d.tree().dragging());
    u.d.move(to);
    CHECK(u.d.tree().dropFeedback().effect == DropEffect::Copy);
    u.d.up(to);
  }
  CHECK(u.history() == h0 + 2);
  REQUIRE(u.pluginNamed("Tape Echo") != nullptr);
  CHECK(u.pluginNamed("Tape Echo")->plugin->format == "vst3");
}

TEST_CASE("CV.2 browser: a plugin dragged onto one of several selected tracks leaves them selected; onto another track selects that one") {
  Ui u;
  std::vector<doc::TrackId> more;
  for (const char* name : {"Pad", "Bass"}) {
    auto e = doc::ops::createTrack(*u.ctx.store().current(), u.ctx.store().ids(), doc::TrackKind::Midi, {}, name);
    REQUIRE(e.ok());
    REQUIRE(u.ctx.store().dispatch(e->command).ok());
    more.push_back(e->tracks.at(0));
  }
  const doc::TrackId pad = more[0], bass = more[1];
  const std::vector<doc::TrackId> both{u.keys, pad};
  u.ctx.setSelectedTracks(both, u.keys);
  u.d.tree().layoutNow();
  u.d.step();
  const auto devices = [&](doc::TrackId t) { return doc::findTrackPtr(*u.ctx.doc(), t)->devices.size(); };
  const auto dragOnto = [&](doc::TrackId t) {  // the browser's row, by the pointer, onto the track's lane
    const Vec2 from = u.rowPoint(u.rowOf("Tape Echo"));
    ArrangementView& a = u.arrangement();
    int32_t row = -1;
    for (size_t i = 0; i < a.rows().size(); ++i)
      if (a.rows()[i].id == t) row = static_cast<int32_t>(i);
    REQUIRE(row >= 0);
    const IRect lane = a.rowLaneRect(row);
    const Vec2 to{static_cast<float>(lane.x + 120), static_cast<float>(lane.y + lane.h / 2)};
    u.d.move(from);
    u.d.down(from);
    u.d.move({from.x + 20, from.y});
    REQUIRE(u.d.tree().dragging());
    u.d.move(to);
    CHECK(u.d.tree().dropFeedback().effect == DropEffect::Copy);
    u.d.up(to);
  };

  const size_t inPad = devices(pad), inKeys = devices(u.keys);
  dragOnto(pad);
  CHECK(devices(pad) > inPad);
  CHECK(devices(u.keys) == inKeys);              // the track it was dropped on, not all the selected ones
  CHECK(u.ctx.selectedTrack() == pad);           // its chain is shown
  CHECK(u.ctx.selectedTracks() == both);

  const size_t inBass = devices(bass);
  dragOnto(bass);
  CHECK(devices(bass) > inBass);
  CHECK(u.ctx.selectedTrack() == bass);
  CHECK(u.ctx.selectedTracks() == std::vector<doc::TrackId>{bass});
}

TEST_CASE("VP.7 Device view: the + picker exposes a plugin param as a knob; again removes it; a reset keeps it") {
  Ui u;
  u.d.doubleClick(u.rowPoint(u.rowOf("pq_test_fx")));
  const doc::Device* fx = u.pluginNamed("pq_test_fx");
  REQUIRE(fx != nullptr);
  const doc::DeviceId id = fx->id;
  u.d.step();
  u.d.tree().layoutNow();
  CHECK_FALSE(u.chain().controlRect(id, doc::pluginParamName(1)).has_value());  // nothing exposed: no knob
  const IRect plus = u.chain().exposeButtonOf(id);
  REQUIRE(plus.w > 0);
  u.d.click(mid(plus));
  u.d.step();
  auto* picker = dynamic_cast<PluginParamPicker*>(u.shell->overlay().top());
  REQUIRE(picker != nullptr);
  CHECK(picker->shown() == std::vector<uint32_t>{1, 2, 3});
  // Search narrows it (typed: the field has the focus).
  u.d.type("gai");
  u.d.step();
  CHECK(picker->shown() == std::vector<uint32_t>{1});
  const size_t h0 = u.history();
  u.d.click(mid(picker->rowRect(0)));
  CHECK(u.history() == h0 + 1);
  CHECK(picker->exposed(1));
  CHECK(picker->footerText() == "1 of 3 exposed");
  const doc::Device* d = doc::findDevice(*u.ctx.doc(), id).device;
  REQUIRE(d->param(doc::pluginParamName(1)) != nullptr);
  CHECK(d->param(doc::pluginParamName(1))->value == doctest::Approx(0.5));  // at its default
  u.d.step();
  u.d.tree().layoutNow();
  const std::optional<IRect> knob = u.chain().controlRect(id, doc::pluginParamName(1));
  REQUIRE(knob.has_value());  // the knob on the panel
  // A double-click on the knob (reset) keeps it exposed.
  u.d.keyDown(key::kEscape);  // the picker closes
  u.d.step();
  u.d.tree().layoutNow();
  u.d.doubleClick(mid(*u.chain().controlRect(id, doc::pluginParamName(1))));
  u.d.step();
  u.d.tree().layoutNow();
  CHECK(doc::findDevice(*u.ctx.doc(), id).device->param(doc::pluginParamName(1)) != nullptr);
  CHECK(u.chain().controlRect(id, doc::pluginParamName(1)).has_value());
  // The picker again: a click removes it (the knob goes).
  u.d.click(mid(u.chain().exposeButtonOf(id)));
  u.d.step();
  picker = dynamic_cast<PluginParamPicker*>(u.shell->overlay().top());
  REQUIRE(picker != nullptr);
  REQUIRE(picker->shown().size() == 3);
  u.d.click(mid(picker->rowRect(0)));
  CHECK_FALSE(picker->exposed(1));
  CHECK(doc::findDevice(*u.ctx.doc(), id).device->param(doc::pluginParamName(1)) == nullptr);
  u.d.step();
  u.d.tree().layoutNow();
  CHECK_FALSE(u.chain().controlRect(id, doc::pluginParamName(1)).has_value());
}

TEST_CASE("VP.7 Preferences: the Plugins tab — folders, Rescan in the background, failed files with Retry, window flags") {
  FakeAudioPrefsPort audio = FakeAudioPrefsPort::studio();
  FakePluginScanPort scan;
  scan.current.defaultFolders = {"C:\\Program Files\\Common Files\\VST3"};
  scan.current.folders = {"D:\\Plugins"};
  scan.current.failed = {{"D:\\Plugins\\pq_test_crash.clap", false, "crashed (exception 0xC0000005)"},
                         {"D:\\Plugins\\pq_test_hang.clap", true, "no answer in 20 s"}};
  scan.current.plugins = {{"clap:org.pqdaw.test.synth", "pq_test_synth", "pqdaw tests", "clap", true, false},
                          {"vst3:5051D41A5E3C4B109A7F2C1100000002", "pq_test_fx", "pqdaw tests", "vst3", false, false}};
  scan.holdScans = true;
  scan.fixedOnRetry = {"D:\\Plugins\\pq_test_crash.clap"};
  Ui u;
  u.ctx.setAudioPrefs(&audio);
  u.ctx.setPluginScanPort(&scan);
  PreferencesWindow* w = openPreferences(u.shell->overlay(), audio, &u.ctx);
  REQUIRE(w != nullptr);
  u.d.step();
  u.d.tree().layoutNow();
  w->showTab(PreferencesWindow::Tab::Plugins);
  u.d.tree().layoutNow();
  u.d.step();
  REQUIRE(w->pluginRescan() != nullptr);
  CHECK(w->pluginsShown().failed.size() == 2);
  CHECK(w->pluginScanText() == "2 plugins, 2 failed");
  // Rescan (a real click): the scan runs in the background, the button greys, the progress shows.
  u.d.click(mid(w->pluginRescan()->rect()));
  CHECK(scan.rescans == std::vector<std::string>{"rescan"});
  CHECK_FALSE(w->pluginRescan()->enabled());
  scan.done = 1;
  u.d.advance(0.6);  // the window's 2 Hz poll
  CHECK(w->pluginScanText() == "Scanning 1 / 4\xE2\x80\xA6");
  scan.finishScan();
  u.d.advance(0.6);
  CHECK(w->pluginRescan()->enabled());
  // Retry on the crashed file (its row's button).
  u.d.tree().layoutNow();
  const IRect retry = PreferencesWindow::pluginListAction(*w->pluginFailedList(), 0);
  REQUIRE(retry.w > 0);
  u.d.click(mid(retry));
  REQUIRE(scan.rescans.size() == 2);
  CHECK(scan.rescans[1] == "D:\\Plugins\\pq_test_crash.clap");
  scan.finishScan();
  u.d.advance(0.6);
  CHECK(w->pluginsShown().failed.size() == 1);
  // "Always in a Window" on the synth (the plugin with an editor: a check box).
  u.d.tree().layoutNow();
  const IRect check = PreferencesWindow::pluginListAction(*w->pluginList(), 0);
  REQUIRE(check.w > 0);
  CHECK(PreferencesWindow::pluginListAction(*w->pluginList(), 1).w == 0);  // no editor: no box
  u.d.click(mid(check));
  CHECK(scan.current.plugins[0].windowEditor);
  // Remove the user's folder (the standard one is not removable).
  u.d.click(mid(PreferencesWindow::pluginListRow(*w->pluginFolderList(), 0)));
  CHECK_FALSE(w->pluginRemoveFolder()->enabled());
  u.d.click(mid(PreferencesWindow::pluginListRow(*w->pluginFolderList(), 1)));
  CHECK(w->pluginRemoveFolder()->enabled());
  u.d.click(mid(w->pluginRemoveFolder()->rect()));
  CHECK(scan.current.folders.empty());
}

namespace {
// `project`: the browser scene opens the audio fixture (its samples are the demo index's); the panel scene starts empty.
void checkGolden(const char* scene, bool project) {
  uint32_t w = 0, h = 0;
  viewSceneDefaultSize(scene, w, h);
  GpuOptions o;
  o.validation = true;
  auto img = renderViewScene(scene, project ? views::test::fixtureDir("audio") : std::string(), w, h, {}, o, &library());
  REQUIRE_MESSAGE(img.ok(), (img.ok() ? "" : img.error().message));
  const std::string path = std::string(PQ_TEST_DATA_DIR) + "/views/golden/" + scene + ".png";
  auto ref = readPng(path);
  if (!ref) (void)writePng(std::string(scene) + ".actual.png", *img);
  REQUIRE_MESSAGE(ref.ok(), (ref.ok() ? "" : ref.error().message));
  ImageDiff d;
  CHECK(pq::ui::test::matchesGolden(scene, *img, *ref, true, &d));
  MESSAGE(std::string(scene) << ": " << pq::ui::test::describe(d));
}
}  // namespace

TEST_CASE("render: browser-plugins (the Plugins category, by kind and vendor, format badges) matches the golden") {
  checkGolden("browser-plugins", true);
}

TEST_CASE("render: plugin-node-editor (VP.13b: the synth's editor as a node — title strip, pop-out, close, grip over its "
          "picture) matches the golden") {
  checkGolden("plugin-node-editor", false);
}

TEST_CASE("render: plugin-param-strip (PB.7: the synth's node editor with its parameter strip — two configured params, "
          "an LFO's Depth cable ending on a slider with its range band — and Configure on) matches the golden") {
  checkGolden("plugin-param-strip", false);
}

TEST_CASE("render: midi-map (VP.13b: MIDI Map mode over the Device view — a mapped knob, a picked one) matches the golden") {
  checkGolden("midi-map", false);
}

TEST_CASE("render: plugin-panel (plugin devices with exposed knobs, the params picker, the editor buttons, the pitch-out "
          "row and the empty hint) matches the golden") {
  checkGolden("plugin-panel", false);
}

TEST_CASE("render: plugin-prefs (Preferences → Plugins: folders, a scan running, failed files, window flags) matches the golden") {
  checkGolden("plugin-prefs", false);
}
