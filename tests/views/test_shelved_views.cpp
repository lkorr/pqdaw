// SV.1 (pq/views/shelved.h): the app as it starts, with the Device view and the mixer view shelved, by real keys, clicks and
// drags. Nothing opens either view; what was reached through them goes on without them: the clip panel and its height, the
// volumes in the track headers and under the Visualizer, the meters, the circuit modes, blocks copied and deleted in the
// circuit, the Create menu's racks. (The views themselves: the suite "shelved".)

#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "../../src/views/src/shell/shell_widgets.h"
#include "../../src/views/src/visualizer/source_bar.h"
#include "../../src/views/src/visualizer/visualizer_window.h"
#include "../support/blocks.h"
#include "pq/document/commands.h"
#include "pq/document/devices.h"
#include "pq/document/edit_devices.h"
#include "pq/document/edit_tracks.h"
#include "pq/document/main_path.h"
#include "pq/ui/controls.h"
#include "pq/ui/overlay.h"
#include "pq/ui/test_driver.h"
#include "pq/views/arrangement/arrangement.h"
#include "pq/views/device_chain/device_chain.h"
#include "pq/views/fake_transport.h"
#include "pq/views/mixer/mixer.h"
#include "pq/views/project_patch/inline_circuit.h"
#include "pq/views/project_patch/project_patch_view.h"
#include "pq/views/shelved.h"
#include "pq/views/shell/shell.h"
#include "views_test_util.h"
#include "visualizer_stage.h"

using namespace pq;
using namespace pq::ui;
using namespace pq::views;
using namespace pq::views::project_patch;
using pq::views::test::clickMenuItem;
using pq::views::vtest::centre;

namespace {

const doc::DeviceLibrary& library() {
  static std::unique_ptr<doc::DeviceLibrary> lib = [] {
    auto r = doc::loadDeviceLibrary(std::string(PQ_TEST_DATA_DIR) + "/../stdlib");
    REQUIRE_MESSAGE(r.ok(), (r.ok() ? std::string() : r.error().message));
    return std::move(*r);
  }();
  return *lib;
}

// The app's shell over the sketch project (Group: Keys, Pad; Mod; the return Space), with a context as it comes: nothing said about
// the shelved views.
struct App {
  FakeTransport transport;
  ViewContext ctx{transport};
  FixedMeterSource meters;
  vtest::TestVisualizerPort port;
  TestDriver d{1600, 1000};
  std::unique_ptr<Shell> shell;
  ArrangementView* arr = nullptr;
  ProjectPatchView* circuit = nullptr;

  App() {
    ctx.setDeviceLibrary(&library());
    const Status built = buildSketchProject(ctx.store());
    REQUIRE_MESSAGE(built.ok(), (built.ok() ? std::string() : built.error().message));
    ctx.setVisualizerPort(&port);
    auto s = Shell::create(d.tree(), ctx);
    REQUIRE_MESSAGE(s.ok(), (s.ok() ? "" : s.error().message));
    shell = std::move(*s);
    d.tree().layoutNow();
    arr = dynamic_cast<ArrangementView*>(d.find("main/body/top/track-area/arrangement"));
    circuit = findProjectPatch(*shell);
    REQUIRE(arr != nullptr);
    REQUIRE(circuit != nullptr);
    circuit->setPushAnimated(false);
  }
  ~App() {
    setMeterSource(ctx, nullptr);
    d.tree().setRoot(std::make_unique<Widget>());
  }

  const doc::Track& track(std::string_view name) const {
    const doc::Track* found = nullptr;
    doc::forEachTrack(*ctx.doc(), [&](const doc::Track& t, const doc::Track*) {
      if (t.name == name) found = &t;
    });
    REQUIRE_MESSAGE(found != nullptr, name);
    return *found;
  }
  void selectTrack(std::string_view name) {
    arr->selectTrack(track(name).id);
    d.tree().setFocus(arr);
    d.step();
  }
  std::vector<doc::DeviceId> path(std::string_view name) const {
    std::vector<doc::DeviceId> v;
    for (const doc::Device* q : doc::mainPath(*ctx.doc(), track(name)).blocks) v.push_back(q->id);
    return v;
  }
  KeyResult key(const char* chord) {
    const KeyResult r = d.press(chord);
    d.step();
    d.tree().layoutNow();
    return r;
  }
  template <class W>
  W& get(std::string_view p) {
    auto* w = dynamic_cast<W*>(d.find(p));
    REQUIRE_MESSAGE(w != nullptr, p);
    return *w;
  }
  void setMode(CircuitMode m) {
    ViewPrefs p = ctx.viewPrefs();
    p.circuitMode = m;
    ctx.setViewPrefs(p);
    d.step();
  }
  size_t history() const { return ctx.store().history().cursor(); }
  bool panelShown() { return d.find("main/body/bottom")->visible(); }
  void checkNeitherShown() {
    CHECK(findMixer(*shell) == nullptr);
    CHECK(findDeviceChain(*shell) == nullptr);
    CHECK_FALSE(shell->slot(ShellSlot::Mixer).visible());
    CHECK_FALSE(shell->slot(ShellSlot::DeviceDetail).visible());
    CHECK(arr->visible());
    CHECK(ctx.detailMode() == DetailMode::Clip);
  }
};

// Every entry of a menu and of what opens from it.
template <class F>
void eachItem(const std::vector<MenuItem>& items, const F& f) {
  for (const MenuItem& m : items) {
    f(m);
    eachItem(m.submenu, f);
    eachItem(m.context, f);
  }
}

}  // namespace

TEST_CASE("shelved views (SV.1, real dispatch): Shift+X, Ctrl+Alt+M and Shift+Tab are free and show neither view") {
  App a;
  CHECK(a.ctx.shelved() == ShelvedViews{});
  a.checkNeitherShown();
  for (const Keymap::Binding& b : a.ctx.keymap().bindings()) CHECK_MESSAGE(!opensShelvedView(a.ctx.shelved(), b.action), formatChord(b.chord));
  for (const char* chord : {"Shift+X", "Ctrl+Alt+M", "Shift+Tab"}) {
    CAPTURE(chord);
    a.d.tree().setFocus(a.arr);
    CHECK(a.key(chord) != KeyResult::Action);
    a.checkNeitherShown();
    CHECK_FALSE(a.panelShown());
  }
  // Asked for by name, and the state set directly: nothing either.
  for (const char* action : {"view.toggleMixer", "view.toggleClipDevice"}) {
    CAPTURE(action);
    if (const ActionIndex i = a.ctx.actions().find(action); i != kNoAction) CHECK_FALSE(a.ctx.actions().invoke(i));
    a.d.step();
    a.checkNeitherShown();
  }
  a.ctx.setDetailMode(DetailMode::Device);
  a.d.step();
  a.checkNeitherShown();
}

TEST_CASE("shelved views (SV.1, real dispatch): the clip panel opens and closes by its keys and its button; there is no Device button") {
  App a;
  CHECK_FALSE(a.get<Toggle>("main/status-bar/view-device").visible());
  Toggle& clip = a.get<Toggle>("main/status-bar/view-clip");
  CHECK(clip.visible());
  // SV.1b: no hole where the Device button stood: Clip is the bar's last, at its right end (its padding: 4).
  const IRect bar = a.d.find("main/status-bar")->rect();
  CHECK(bar.right() - clip.rect().right() == static_cast<int32_t>(std::lround(4.0f * a.d.tree().scale())));
  a.d.tree().setFocus(a.arr);
  for (const char* chord : {"Shift+D", "Ctrl+Alt+L"}) {
    CAPTURE(chord);
    CHECK(a.key(chord) == KeyResult::Action);
    CHECK(a.panelShown());
    CHECK(a.shell->slot(ShellSlot::ClipDetail).visible());
    CHECK(clip.on());
    a.checkNeitherShown();
    CHECK(a.key(chord) == KeyResult::Action);
    CHECK_FALSE(a.panelShown());
    CHECK_FALSE(clip.on());
  }
  a.d.click(centre(clip.rect()));
  a.d.step();
  CHECK(a.panelShown());
  a.checkNeitherShown();
  // Its edge sets its height, which is remembered; a double click takes it back.
  a.d.tree().layoutNow();
  Splitter& body = a.get<Splitter>("main/body");
  CHECK(body.position() == doctest::Approx(kDetailHeight));
  const auto grip = [&] {
    const IRect r = body.handleRect();
    return Vec2{static_cast<float>(r.x) + 300.0f, static_cast<float>(r.y) + 0.5f * static_cast<float>(r.h)};
  };
  const Vec2 g = grip();
  a.d.drag(g, {g.x, g.y - 60.0f}, 6);
  a.d.step();
  CHECK(body.position() == doctest::Approx(kDetailHeight + 60.0f).epsilon(0.02));
  CHECK(a.ctx.viewPrefs().deviceViewHeight == doctest::Approx(body.position()));
  a.d.tree().layoutNow();
  a.d.doubleClick(grip());
  a.d.step();
  CHECK(a.ctx.viewPrefs().deviceViewHeight == 0.0f);
  CHECK(body.position() == doctest::Approx(kDetailHeight));
  a.d.tree().layoutNow();
  a.d.click(centre(clip.rect()));
  a.d.step();
  CHECK_FALSE(a.panelShown());
}

TEST_CASE("shelved views (SV.1, real dispatch): no menu names them; with nothing shelved the same menus do") {
  App a;
  auto& bar = a.get<shell::MenuBar>("main/menu-bar");
  const auto names = [&](const ShelvedViews& shelved) {
    int n = 0;
    a.ctx.setShelved(shelved);  // (the menus are made as they open)
    for (int32_t i = 0; i < shell::MenuBar::kMenus; ++i) {
      a.d.click(centre(bar.titleRect(i)));
      a.d.step();
      REQUIRE(bar.openMenu() != nullptr);
      CHECK(bar.openIndex() == i);
      eachItem(bar.openMenu()->items(), [&](const MenuItem& m) {
        const bool named = opensShelvedView({}, m.action) || m.action == "view.cycleCables" || m.label.find("Device View") != std::string::npos ||
                           m.label.find("Arrangement / Mixer") != std::string::npos || m.label == "In device" || m.label == "Circuit Layout" ||
                           m.label == "Classic" || m.label == "Keep Circuit Mixers in View";
        if (!named) return;
        ++n;
        if (shelved == ShelvedViews{}) FAIL_CHECK("in a menu: " << m.label);
      });
      a.key("Esc");
      REQUIRE(bar.openMenu() == nullptr);
    }
    return n;
  };
  CHECK(names({}) == 0);
  CHECK(names(kNothingShelved) == 7);  // the mixer, clip / device, In device, the cables; OPT K: the layouts, Classic in it, its mixers' column
}

TEST_CASE("shelved views (SV.1, real dispatch): the volume in a track header is the mixer's, and its meter is read, without the mixer view") {
  App a;
  const doc::TrackId keys = a.track("Keys").id;
  TrackHeader* h = a.arr->header(keys);
  REQUIRE(h != nullptr);
  REQUIRE(h->mixerSection().childCount() == 1);
  auto& strip = static_cast<MixerStrip&>(h->mixerSection().child(0));
  REQUIRE(strip.volume() != nullptr);
  const float before = a.track("Keys").mixer.volumeDb;
  const size_t steps = a.history();
  const Vec2 c = centre(strip.volume()->rect());
  a.d.drag(c, {c.x, c.y + 24.0f}, 8);
  a.d.step();
  CHECK(a.track("Keys").mixer.volumeDb < before);
  CHECK(a.history() == steps + 1);
  CHECK(a.key("Ctrl+Z") == KeyResult::Action);
  CHECK(a.track("Keys").mixer.volumeDb == before);
  // The meter: read while there is sound, and not at all after.
  MeterLevels loud;
  loud.rmsDb[0] = loud.rmsDb[1] = -10.0f, loud.peakDb[0] = loud.peakDb[1] = -3.0f;
  a.meters.set(keys, loud);
  a.meters.setLive(true);
  setMeterSource(a.ctx, &a.meters);
  a.d.advance(0.5);
  CHECK(strip.meter()->levels() == loud);
  CHECK(a.meters.reads() >= 10);
  a.meters.setLive(false);
  a.d.advance(0.2);
  const uint64_t reads = a.meters.reads();
  a.d.advance(1.0);
  CHECK(a.meters.reads() == reads);
  // The transport starts: read again, with no view to wake them.
  a.meters.setLive(true);
  a.d.tree().setFocus(a.arr);
  CHECK(a.key("Space") == KeyResult::Action);
  a.d.advance(0.5);
  CHECK(a.meters.reads() > reads);
  a.checkNeitherShown();
}

TEST_CASE("shelved views (SV.1, real dispatch): the Visualizer's volumes come on and a fader there moves the track's volume, without the mixer view") {
  App a;
  doc::forEachTrack(*a.ctx.doc(), [&](const doc::Track& t, const doc::Track* parent) {
    VisualizerSource s;
    s.source = static_cast<uint32_t>(a.port.list.size());
    s.track = t.id, s.name = t.name, s.rgb = 0x4BB416;
    if (parent != nullptr) s.parent = parent->id;
    s.group = t.kind == doc::TrackKind::Group, s.isReturn = t.kind == doc::TrackKind::Return;
    a.port.list.push_back(s);
    dsp::SourceColumn c;  // a tone, so that there is something of it to show
    c.power[static_cast<size_t>(dsp::sourceRowOf(500.0f))] = 0.01f;
    c.frames = 512.0, c.silent = false;
    a.port.store.write(s.source, 0.0, 32.0 * static_cast<double>(kPpq), s.revision, c);
    a.port.store.flush(s.source);
  });
  setMeterSource(a.ctx, &a.meters);
  ViewPrefs p = a.ctx.viewPrefs();
  p.visualizerX = 0.0f, p.visualizerY = 460.0f, p.visualizerW = 1400.0f, p.visualizerH = 460.0f;
  p.visualizerMixer = false;
  a.ctx.setViewPrefs(p);
  a.d.tree().setFocus(a.arr);
  CHECK(a.key("Shift+V") == KeyResult::Action);
  visualizer::VisualizerWindow* w = visualizer::findVisualizer(a.shell->overlay());
  REQUIRE(w != nullptr);
  a.d.advance(0.1);
  a.checkNeitherShown();
  const doc::TrackId mod = a.track("Mod").id;  // (a name of its own in the bar: in no group)
  CHECK(w->bar().hasMixer());
  CHECK(w->bar().strip(mod) == nullptr);
  // The volumes on.
  REQUIRE(w->mixerToggle().visible());
  a.d.click(centre(w->mixerToggle().rect()));
  a.d.advance(0.1);
  CHECK(w->bar().mixing());
  MixerStrip* s = w->bar().strip(mod);
  REQUIRE(s != nullptr);
  REQUIRE(s->fader() != nullptr);
  // A fader down and let go: the document's volume, one step; the header shows it.
  const float before = a.track("Mod").mixer.volumeDb;
  const size_t steps = a.history();
  const Vec2 at = centre(s->fader()->thumbRect());
  REQUIRE(s->fader()->rect().contains(at));
  a.d.drag(at, {at.x, at.y + 8.0f}, 8);
  a.d.advance(0.1);
  const float after = a.track("Mod").mixer.volumeDb;
  CHECK(after < before - 1.0f);
  CHECK(a.history() == steps + 1);
  CHECK(s->fader()->value() == doctest::Approx(volumeToFader(after)).epsilon(1e-6));
  TrackHeader* h = a.arr->header(mod);
  REQUIRE(h != nullptr);
  CHECK(static_cast<MixerStrip&>(h->mixerSection().child(0)).volume()->value() == doctest::Approx(volumeToFader(after)).epsilon(1e-6));
  CHECK(a.key("Ctrl+Z") == KeyResult::Action);
  CHECK(a.track("Mod").mixer.volumeDb == before);
}

TEST_CASE("shelved views (SV.1, real dispatch): the circuit set to open In device opens in its window; the setting is kept") {
  App a;
  a.setMode(CircuitMode::DeviceStrip);
  CHECK(a.ctx.circuitMode() == CircuitMode::Floating);
  CHECK(a.ctx.viewPrefs().circuitMode == CircuitMode::DeviceStrip);
  a.selectTrack("Keys");
  CHECK(a.key("Ctrl+W") == KeyResult::Action);
  CHECK(a.circuit->shown());
  CHECK(a.circuit->floating());
  CHECK_FALSE(a.panelShown());
  a.checkNeitherShown();
  CHECK(a.key("Ctrl+W") == KeyResult::Action);
  CHECK_FALSE(a.circuit->shown());
  a.ctx.setShelved(kNothingShelved);
  CHECK(a.ctx.circuitMode() == CircuitMode::DeviceStrip);
}

TEST_CASE("shelved views (SV.1, real dispatch): the circuit In track goes by the selected track; a return's opens in place and closes by the key") {
  App a;
  InlineCircuits* in = inlineCircuits(*a.shell);
  REQUIRE(in != nullptr);
  a.setMode(CircuitMode::TrackRow);
  a.selectTrack("Keys");
  const doc::DeviceId instrument = a.path("Keys").front();
  CHECK(in->target() == instrument);
  CHECK(a.key("Ctrl+W") == KeyResult::Action);
  CHECK(in->isOpen(instrument));
  CHECK_FALSE(a.circuit->shown());
  CHECK(a.key("Ctrl+W") == KeyResult::Action);
  CHECK_FALSE(in->isOpen(instrument));
  // A return has no row of its own to open one under.
  a.selectTrack("Space");
  REQUIRE(in->target() == a.path("Space").front());
  CHECK(a.key("Ctrl+W") == KeyResult::Action);
  a.d.advance(1.0);
  CHECK(a.circuit->shown());
  CHECK_FALSE(a.shell->slot(ShellSlot::DeviceDetail).visible());
  CHECK(a.key("Ctrl+W") == KeyResult::Action);
  a.d.advance(1.0);
  CHECK_FALSE(a.circuit->shown());
  a.checkNeitherShown();
}

TEST_CASE("shelved views (SV.1, real dispatch): blocks are copied, pasted, duplicated, cut and deleted in the circuit") {
  App a;
  const auto run = [&](const doc::ops::EditResult& e) {
    REQUIRE_MESSAGE(e.ok(), (e.ok() ? "" : e.error().message));
    REQUIRE(a.ctx.store().dispatch(e->command).ok());
    return *e;
  };
  // A track with one plain block on its path (beside the sketch's).
  const doc::TrackId t = run(doc::ops::createTrack(*a.ctx.doc(), a.ctx.store().ids(), doc::TrackKind::Audio, {}, "Plain")).tracks.at(0);
  const doc::DeviceId one =
      run(doc::ops::addDevice(*a.ctx.doc(), a.ctx.store().ids(), t, "atom:tanh", doc::DeviceKind::AudioEffect, doc::kAppend)).devices.at(0);
  a.selectTrack("Plain");
  a.circuit->setShown(true, false);
  a.circuit->sync();
  a.d.tree().layoutNow();
  ProjectCanvas& canvas = a.circuit->canvas();
  const auto see = [&] {
    a.d.step();
    a.circuit->sync();
    const ProjectPatch& pp = a.circuit->patch();
    const Band& b = pp.bands[pp.bandOf(t)];
    const IRect r = canvas.rect();
    circuit::CircuitCanvas::View v;
    v.zoom = std::min({1.0, static_cast<double>(r.w) / static_cast<double>(b.x1 + 500.0f - b.x0), static_cast<double>(r.h) / static_cast<double>(b.h + 80.0f)});
    v.x = b.x0 - 40.0f, v.y = b.y - 40.0f;
    canvas.setView(v);
    a.d.tree().layoutNow();
    a.d.step();
  };
  const auto at = [&](doc::DeviceId id, float fx) {
    const uint32_t n = a.circuit->patch().nodeOf(id);
    REQUIRE(n != kNone);
    const Node& q = a.circuit->patch().nodes[n];
    const Vec2 v = canvas.toDevice({q.x + fx * q.w, q.y + 0.5f * q.h});
    REQUIRE(canvas.rect().contains(v));
    return v;
  };
  using Ids = std::vector<doc::DeviceId>;
  see();
  REQUIRE(a.path("Plain") == Ids{one});
  size_t h = a.history();
  // Copied, and pasted over its right half: after it.
  a.d.click(at(one, 0.5f));
  REQUIRE(a.d.tree().focus() == &canvas);
  a.d.press("Ctrl+C");
  CHECK(a.history() == h);
  a.d.move(at(one, 0.75f));
  a.d.press("Ctrl+V");
  see();
  CHECK(a.history() == ++h);
  Ids now = a.path("Plain");
  REQUIRE(now.size() == 2);
  CHECK(now[0] == one);
  // The copy deleted.
  a.d.click(at(now[1], 0.5f));
  a.d.press("Delete");
  see();
  CHECK(a.history() == ++h);
  CHECK(a.path("Plain") == Ids{one});
  // Duplicated, and that one cut.
  a.d.click(at(one, 0.5f));
  a.d.press("Ctrl+D");
  see();
  CHECK(a.history() == ++h);
  now = a.path("Plain");
  REQUIRE(now.size() == 2);
  a.d.click(at(now[1], 0.5f));
  a.d.press("Ctrl+X");
  see();
  CHECK(a.history() == ++h);
  CHECK(a.path("Plain") == Ids{one});
  CHECK_FALSE(a.shell->slot(ShellSlot::Mixer).visible());
  CHECK_FALSE(a.shell->slot(ShellSlot::DeviceDetail).visible());
}

TEST_CASE("shelved views (SV.1, real dispatch): Create's racks and arpeggiator go to the end of the selected track's chain") {
  App a;
  auto& bar = a.get<shell::MenuBar>("main/menu-bar");
  a.selectTrack("Pad");
  const std::vector<doc::DeviceId> before = a.path("Pad");
  size_t h = a.history();
  a.d.click(centre(bar.titleRect(2)));
  clickMenuItem(a.d, a.shell->overlay(), "Insert Audio Effect Rack");
  CHECK(a.history() == ++h);
  const std::vector<doc::DeviceId> after = a.path("Pad");
  REQUIRE(after.size() == before.size() + 1);
  CHECK(std::equal(before.begin(), before.end(), after.begin()));
  const size_t devices = a.track("Pad").devices.size();
  a.d.click(centre(bar.titleRect(2)));
  clickMenuItem(a.d, a.shell->overlay(), "Insert Arpeggiator");
  CHECK(a.history() == ++h);
  CHECK(a.track("Pad").devices.size() > devices);
  // Not on a track without notes.
  a.selectTrack("Space");
  const ActionIndex arp = a.ctx.actions().find("device.addArpeggiator");
  REQUIRE(arp != kNoAction);
  CHECK_FALSE(a.ctx.actions().enabled(arp));
  a.checkNeitherShown();
}
