// VP.7 (docs/plans/VP.md VP.7): the browser's Plugins, the "+" picker, device presets and Preferences → Plugins with the
// REAL test plugins (tests/plugins/test_plugins) behind a real playback link, by real dispatch into the shell:
//   browser   pq_test_synth (an instrument) and pq_test_fx (an effect) as described in-process, both formats on one row
//             each; a double-click makes the plugin's instance in the link
//   expose    "+" → a click on "gain" → a knob; a drag of the knob reaches the plugin as a param point (its log)
//   presets   Save Preset holds the instance's state (pq_test_synth: its note-on counter); loading the preset makes an
//             instance with that state
//   prefs     a real scan (child processes, a temporary cache) of a folder with pq_test_fx and pq_test_crash: the crash
//             listed as failed with its reason; Rescan and Retry run in the background and list it again
#include <doctest/doctest.h>

#include <windows.h>

#include <atomic>
#include <chrono>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include "../plugins/plugin_test_util.h"
#include "pq/app/plugin_pool.h"
#include "pq/app/plugin_scanner.h"
#include "pq/app/project_link.h"
#include "pq/core/rt_scope.h"
#include "pq/document/edit_ops.h"
#include "pq/document/plugin_devices.h"
#include "pq/plugins/hosted_plugin.h"
#include "pq/ui/test_driver.h"
#include "pq/views/browser/browser_panel.h"
#include "pq/views/browser/library.h"
#include "pq/views/browser/library_load.h"
#include "pq/views/device_chain/device_chain.h"
#include "pq/views/device_chain/plugin_param_picker.h"
#include "pq/views/prefs/audio_prefs.h"
#include "pq/views/shell/shell.h"
#include "pq/views/view_context.h"

using namespace pq;
using pq::plugins::PluginFormat;

namespace {

ui::Vec2 mid(const ui::IRect& r) { return {static_cast<float>(r.x) + static_cast<float>(r.w) / 2.0f, static_cast<float>(r.y) + static_cast<float>(r.h) / 2.0f}; }

std::vector<doc::PluginRef> testCatalog() {
  std::vector<doc::PluginRef> out;
  for (PluginFormat f : {PluginFormat::Vst3, PluginFormat::Clap})
    for (const std::string& path : {pqt::synthPath(f), pqt::fxPath(f)}) {
      const plugins::PluginDescriptor d = pqt::describeOne(path);
      REQUIRE_MESSAGE(!d.uid.empty(), path);
      out.push_back(app::pluginRefOf(d));
    }
  return out;
}

struct App {
  std::unique_ptr<app::ProjectLink> link;
  std::unique_ptr<views::ViewContext> ctx;
  ui::TestDriver d{1600, 900};
  std::unique_ptr<views::Shell> shell;
  views::BrowserPanel* b = nullptr;
  doc::TrackId keys;
  std::vector<doc::PluginRef> catalog = testCatalog();

  App() {
    app::LinkConfig c;
    c.compileThread = false;
    c.sleepAfterMs = 0.0f;
    c.jit = false;
    c.blockFrames = 256;
    doc::IdSource ids;
    auto l = app::ProjectLink::create(c, doc::makeDefaultProject(ids));
    REQUIRE_MESSAGE(l.ok(), (l.ok() ? std::string() : l.error().message));
    link = std::move(*l);
    ctx = std::make_unique<views::ViewContext>(*link);
    link->attach(*ctx);
    ctx->setDeviceLibrary(&link->devices());
    ctx->setPluginCatalog([this] { return catalog; });
    keys = midiTrack("Synth");
    ctx->setSelectedTrack(keys);
    ctx->setBrowserVisible(true);
    auto s = views::Shell::create(d.tree(), *ctx);
    REQUIRE_MESSAGE(s.ok(), (s.ok() ? "" : s.error().message));
    shell = std::move(*s);
    b = views::findBrowser(*shell);
    REQUIRE(b != nullptr);
    ctx->setDetailVisible(true);
    ctx->setDetailMode(views::DetailMode::Device);
    d.tree().layoutNow();
    b->setSource({views::BrowserSource::Kind::Category, static_cast<uint32_t>(library::Category::Plugins)});
    d.tree().layoutNow();
    d.step();
  }
  ~App() {
    d.tree().setRoot(std::make_unique<ui::Widget>());
    shell.reset();
    link->detach();
  }
  doc::TrackId midiTrack(const char* name) {
    doc::DocumentStore& st = ctx->store();
    auto t = doc::ops::createTrack(*ctx->doc(), st.ids(), doc::TrackKind::Midi, {}, name);
    REQUIRE(t.ok());
    REQUIRE(st.dispatch(t->command).ok());
    return t->tracks[0];
  }
  int32_t rowOf(std::string_view name) const {
    for (size_t i = 0; i < b->rows().size(); ++i)
      if (b->rows()[i].plugin && b->cellText(b->rows()[i], views::BrowserColumn::Name) == name) return static_cast<int32_t>(i);
    return -1;
  }
  ui::Vec2 rowPoint(int32_t row) {
    d.tree().layoutNow();
    const ui::IRect r = b->rowRect(row);
    return {static_cast<float>(r.x + r.w / 3), static_cast<float>(r.y + r.h / 2)};
  }
  doc::DeviceId pluginOn(doc::TrackId t, std::string_view name) const {
    for (const doc::DevicePtr& dp : doc::findTrackPtr(*ctx->doc(), t)->devices)
      if (doc::isPluginDevice(*dp) && dp->plugin->name == name) return dp->id;
    return {};
  }
  views::DeviceChainView& chain() const {
    views::DeviceChainView* v = views::findDeviceChain(*shell);
    REQUIRE(v != nullptr);
    return *v;
  }
  void blocks(int n) {
    const uint32_t frames = link->engine().config().blockFrames;
    std::vector<float> l(frames), r(frames);
    for (int k = 0; k < n; ++k) {
      float* ch[2] = {l.data(), r.data()};
      RtScope rt;
      link->engine().process(engine::AudioBlock{nullptr, 0, ch, 2, frames, int64_t(k) * frames});
    }
  }
};

}  // namespace

TEST_CASE("VP.7 app: the browser lists the test plugins (one row per plugin, both formats) and a double-click makes the instance") {
  App a;
  const int32_t synth = a.rowOf("pq_test_synth"), fx = a.rowOf("pq_test_fx");
  REQUIRE(synth >= 0);
  REQUIRE(fx >= 0);
  CHECK(synth < fx);  // Instruments first
  // The synth's CLAP takes a tuning expression (VP.5): its default; the effect: VST3.
  CHECK(a.b->pluginBadges(a.b->rows()[static_cast<size_t>(synth)]) == std::vector<std::string>{"CLAP", "VST3"});
  CHECK(a.b->pluginBadges(a.b->rows()[static_cast<size_t>(fx)]) == std::vector<std::string>{"VST3", "CLAP"});
  a.d.doubleClick(a.rowPoint(fx));
  a.link->flush();
  const doc::DeviceId id = a.pluginOn(a.keys, "pq_test_fx");
  REQUIRE(id.valid());
  plugins::HostedPlugin* h = a.link->pluginPool()->find(id);
  REQUIRE(h != nullptr);
  REQUIRE(h->instance() != nullptr);  // loaded
  CHECK(h->descriptor().format == PluginFormat::Vst3);
}

TEST_CASE("VP.7 app: the + picker exposes pq_test_synth's gain; dragging its knob reaches the plugin") {
  App a;
  a.d.doubleClick(a.rowPoint(a.rowOf("pq_test_synth")));
  a.link->flush();
  const doc::DeviceId id = a.pluginOn(a.keys, "pq_test_synth");
  REQUIRE(id.valid());
  REQUIRE(a.link->pluginPool()->find(id) != nullptr);
  const std::string path = a.link->pluginPool()->find(id)->descriptor().path;
  a.d.step();
  a.d.tree().layoutNow();
  a.d.click(mid(a.chain().exposeButtonOf(id)));
  a.d.step();
  auto* picker = dynamic_cast<views::PluginParamPicker*>(a.shell->overlay().top());
  REQUIRE(picker != nullptr);
  size_t gain = picker->shown().size();
  for (size_t i = 0; i < picker->shown().size(); ++i)
    if (picker->shown()[i] == 1) gain = i;
  REQUIRE(gain < picker->shown().size());
  a.d.click(mid(picker->rowRect(gain)));
  REQUIRE(picker->exposed(1));
  a.d.keyDown(ui::key::kEscape);
  a.link->flush();
  a.d.step();
  a.d.tree().layoutNow();
  const std::optional<ui::IRect> knob = a.chain().controlRect(id, doc::pluginParamName(1));
  REQUIRE(knob.has_value());
  a.blocks(4);
  (void)pqt::drainLog(path);
  // A drag up on the knob: a param write (no recompile), a point at the next block.
  const ui::Vec2 k = mid(*knob);
  a.d.drag(k, {k.x, k.y - 40.0f}, 6);
  a.link->flush();
  const double v = doc::findDevice(*a.ctx->doc(), id).device->param(doc::pluginParamName(1))->value;
  CHECK(v > 0.55);
  a.blocks(4);
  bool saw = false;
  for (const PqTestLogEntry& e : pqt::drainLog(path))
    if (e.kind == kPqLogParam && e.paramId == 1 && std::fabs(e.value - v) < 1e-6) saw = true;
  CHECK(saw);
}

TEST_CASE("VP.7 app: a plugin device preset holds the instance's state; loading it gives a new instance that state") {
  App a;
  pqt::TempDir lib("vp7_presets");
  a.ctx->library().setUserLibrary(lib.str());
  a.d.doubleClick(a.rowPoint(a.rowOf("pq_test_synth")));  // its CLAP
  a.link->flush();
  const doc::DeviceId id = a.pluginOn(a.keys, "pq_test_synth");
  REQUIRE(id.valid());
  plugins::HostedPlugin* h = a.link->pluginPool()->find(id);
  REQUIRE(h != nullptr);
  REQUIRE(h->instance() != nullptr);
  const std::string path = h->descriptor().path;
  // The CLAP synth's state ends with its note-on counter (after gain and latency): set to 7, as 7 note-ons would.
  auto st0 = h->instance()->saveState();
  REQUIRE(st0.ok());
  std::vector<uint8_t> blob = *st0;
  const uint64_t counter = 7;
  REQUIRE(blob.size() >= sizeof counter);
  std::memcpy(blob.data() + blob.size() - sizeof counter, &counter, sizeof counter);
  const Status ls = h->instance()->loadState(blob);
  REQUIRE_MESSAGE(ls.ok(), (ls.ok() ? std::string() : ls.error().message));
  auto counterFn = pqt::pluginFn<PqTestCounterFn>(path, "pq_test_plugin_counter");
  REQUIRE(counterFn != nullptr);
  REQUIRE(counterFn() == 7);
  auto saved = views::saveDevicePreset(*a.ctx, id, false);
  REQUIRE_MESSAGE(saved.ok(), (saved.ok() ? std::string() : saved.error().message));
  {
    std::ifstream f(std::filesystem::path(std::u8string(saved->begin(), saved->end())));
    std::stringstream ss;
    ss << f.rdbuf();
    CHECK(ss.str().find("\"pluginState\"") != std::string::npos);
  }
  // Loaded onto another MIDI track (the browser's load: one undo step); the instance made last is the new one.
  const doc::TrackId other = a.midiTrack("Other");
  auto loaded = views::loadDeviceItem(*a.ctx, *saved, views::DeviceSlot{other, doc::kAppend, {}});
  REQUIRE_MESSAGE(loaded.ok(), (loaded.ok() ? std::string() : loaded.error().message));
  a.link->flush();
  plugins::HostedPlugin* h2 = a.link->pluginPool()->find(*loaded);
  REQUIRE(h2 != nullptr);
  REQUIRE(h2->instance() != nullptr);
  CHECK(h2 != h);
  CHECK(counterFn() == 7);  // pq_test_plugin_counter: the most recently created instance's state
  auto st = h2->instance()->saveState();
  REQUIRE(st.ok());
  CHECK(*st == blob);
  CHECK(a.ctx->library().presetName(*loaded) == "pq_test_synth");
}

TEST_CASE("VP.7 app: Preferences → Plugins over a real scan: pq_test_crash failed with its reason, Rescan and Retry") {
  // A folder with pq_test_fx (CLAP) and pq_test_crash (both formats): no hanging plugin, so the scan is quick.
  pqt::TempDir dir("vp7_scan");
  namespace fs = std::filesystem;
  fs::create_directories(dir.path / "plugins");
  fs::copy_file(pqt::fxPath(PluginFormat::Clap), dir.path / "plugins" / "pq_test_fx.clap");
  for (const char* f : {"pq_test_crash.clap", "pq_test_crash.vst3"})
    fs::copy(fs::path(pqt::pluginsDir()) / "crash" / f, dir.path / "plugins" / f, fs::copy_options::recursive);
  app::PluginScanner::Config sc;
  sc.childExe = pqt::scanExe();
  sc.cacheFile = (dir.path / "cache.json").string();
  sc.defaultFolders = {(dir.path / "plugins").string()};
  sc.timeoutMs = 10000;
  std::atomic<int> finished{0};
  sc.onFinished = [&finished] { ++finished; };
  app::PluginScanner scan(std::move(sc));
  scan.start();
  scan.wait();
  REQUIRE(finished.load() == 1);

  App a;
  a.catalog = scan.catalog();
  a.ctx->setPluginScanPort(&scan);
  a.ctx->pluginCatalogChanged();
  a.d.step();
  CHECK(a.rowOf("pq_test_fx") >= 0);
  CHECK(a.rowOf("pq_test_crash") < 0);
  views::FakeAudioPrefsPort audio = views::FakeAudioPrefsPort::studio();
  views::PreferencesWindow* w = views::openPreferences(a.shell->overlay(), audio, a.ctx.get());
  REQUIRE(w != nullptr);
  w->showTab(views::PreferencesWindow::Tab::Plugins);
  a.d.tree().layoutNow();
  a.d.step();
  const views::PluginScanState& s = w->pluginsShown();
  REQUIRE(s.failed.size() == 2);
  for (const views::PluginScanFile& f : s.failed) {
    CHECK(f.path.find("pq_test_crash") != std::string::npos);
    CHECK_FALSE(f.reason.empty());
    CHECK_FALSE(f.timedOut);
  }
  REQUIRE(s.plugins.size() == 1);
  CHECK(s.plugins[0].name == "pq_test_fx");
  CHECK(w->pluginScanText() == "1 plugin, 2 failed");
  // Rescan (a real click): in the background; then the same lists.
  a.d.click(mid(w->pluginRescan()->rect()));
  scan.wait();
  CHECK(finished.load() == 2);
  a.d.advance(0.6);
  CHECK(w->pluginRescan()->enabled());
  CHECK(w->pluginsShown().failed.size() == 2);
  // Retry the first failed file: a child scans it again (it crashes again: still failed, with its reason).
  const std::string first = w->pluginsShown().failed[0].path;
  a.d.tree().layoutNow();
  a.d.click(mid(views::PreferencesWindow::pluginListAction(*w->pluginFailedList(), 0)));
  scan.wait();
  CHECK(finished.load() == 3);
  a.d.advance(0.6);
  REQUIRE(w->pluginsShown().failed.size() == 2);
  CHECK(w->pluginsShown().failed[0].path == first);
}
