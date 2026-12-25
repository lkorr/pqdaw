// T3.18 preferences window (Audio tab) over a scripted AudioPrefsPort (FakeAudioPrefsPort::studio: an ASIO driver
// and WASAPI endpoints): Ctrl+, opens and closes it (disabled without a port); every chooser applies its choice at
// once (one apply per choice, the right AudioSettings); ASIO shows one device + Hardware Setup, WASAPI input and
// output devices; a device that is not connected stays visible; the readouts follow the port; a closed window leaves
// no timers (it costs nothing); the goldens audio-prefs / audio-prefs-wasapi, library-, midi-, warp-, record-,
// display-prefs.
#include <doctest/doctest.h>

#include <functional>
#include <limits>
#include <memory>
#include <ostream>
#include <string>
#include <vector>

#include "../ui/golden_check.h"
#include "pq/ui/image.h"
#include "pq/ui/overlay.h"
#include "pq/ui/test_driver.h"
#include "pq/views/browser/library.h"
#include "pq/views/fake_transport.h"
#include "pq/views/prefs/audio_prefs.h"
#include "pq/views/shell/shell.h"
#include "pq/views/view_context.h"
#include "pq/views/view_scenes.h"
#include "views_test_util.h"

using namespace pq;
using namespace pq::ui;
using namespace pq::views;

namespace {

struct Prefs {
  FakeTransport transport;
  ViewContext ctx{transport};
  TestDriver d{1280, 800};
  std::unique_ptr<Shell> shell;
  FakeAudioPrefsPort port = FakeAudioPrefsPort::studio();

  explicit Prefs(bool withPort = true) {
    if (withPort) ctx.setAudioPrefs(&port);
    auto s = Shell::create(d.tree(), ctx);
    REQUIRE_MESSAGE(s.ok(), (s.ok() ? "" : s.error().message));
    shell = std::move(*s);
    d.tree().layoutNow();
  }
  ~Prefs() { d.tree().setRoot(std::make_unique<Widget>()); }

  PreferencesWindow* window() const { return openPreferencesWindow(shell->overlay()); }
  PreferencesWindow& open() {
    d.press("Ctrl+,");
    d.step();
    PreferencesWindow* w = window();
    REQUIRE(w != nullptr);
    return *w;
  }
  // Picks item `i` of a dropdown through its menu, as a click would.
  void pick(Dropdown* dd, int32_t i) {
    REQUIRE(dd != nullptr);
    dd->openMenu();
    auto* menu = dynamic_cast<Menu*>(shell->overlay().top());
    REQUIRE(menu != nullptr);
    menu->choose(i);
    d.step();
  }
  int32_t itemIndex(Dropdown* dd, std::string_view text) {
    for (size_t i = 0; i < dd->items().size(); ++i)
      if (dd->items()[i] == text) return static_cast<int32_t>(i);
    FAIL("no item " << text);
    return -1;
  }
};

}  // namespace

TEST_CASE("prefs: Ctrl+, opens and closes the window; without a port the action is disabled") {
  {
    Prefs p;
    CHECK(p.window() == nullptr);
    PreferencesWindow& w = p.open();
    CHECK(w.shown() == p.port.current);
    p.d.press("Ctrl+,");  // again: closes it
    p.d.step();
    CHECK(p.window() == nullptr);
    p.open();
    p.d.press("Escape");
    p.d.step();
    CHECK(p.window() == nullptr);
  }
  {
    Prefs p(false);
    CHECK_FALSE(p.ctx.actions().enabled(p.ctx.actions().find("app.preferences")));
    p.d.press("Ctrl+,");
    p.d.step();
    CHECK(p.window() == nullptr);
  }
}

TEST_CASE("prefs: ASIO shows one device and Hardware Setup; WASAPI input and output devices") {
  Prefs p;
  PreferencesWindow& w = p.open();
  CHECK(w.find("body/audio/output/label") != nullptr);
  CHECK(static_cast<Label*>(w.find("body/audio/output/label"))->text() == "Audio Device");
  CHECK(w.find("body/audio/hardware")->visible());
  CHECK_FALSE(w.find("body/audio/input")->visible());
  CHECK(w.outputChooser()->items()[static_cast<size_t>(w.outputChooser()->index())] == "Focusrite USB ASIO");
  CHECK(w.rateChooser()->items()[static_cast<size_t>(w.rateChooser()->index())] == "48000");
  CHECK(w.bufferChooser()->items()[static_cast<size_t>(w.bufferChooser()->index())] == "64 Samples");
  CHECK(w.hardwareSetup()->enabled());
  w.hardwareSetup()->onClick();
  CHECK(p.port.panels == 1);
  // Driver type → WASAPI (exclusive): its first device (the system default), the input row, no Hardware Setup.
  p.pick(w.driverChooser(), p.itemIndex(w.driverChooser(), "WASAPI (exclusive)"));
  REQUIRE(p.port.applied.size() == 1);
  const AudioSettings& s = p.port.applied.back();
  CHECK(s.driver == AudioDriverType::WasapiExclusive);
  CHECK(s.outputDevice.empty());
  CHECK(s.sampleRate == 48000);
  CHECK(s.bufferFrames == 144);  // ASIO's 64 is below this device's exclusive minimum: the nearest valid size
  CHECK(static_cast<Label*>(w.find("body/audio/output/label"))->text() == "Audio Output Device");
  CHECK(w.find("body/audio/input")->visible());
  CHECK_FALSE(w.find("body/audio/hardware")->visible());
  CHECK(w.inputChooser()->enabled());  // T6.7b: WASAPI shared capture
  CHECK(w.find("body/audio/channels/inputs") == nullptr);  // T6.7b: the inputs the tracks use open, no count to pick
  CHECK(w.bufferChooser()->items().front() == "144 Samples");  // the exclusive-mode list of this device
}

TEST_CASE("prefs: each chooser applies exactly its choice, once") {
  Prefs p;
  PreferencesWindow& w = p.open();
  p.pick(w.outputChooser(), p.itemIndex(w.outputChooser(), "Voicemeeter Virtual ASIO"));
  REQUIRE(p.port.applied.size() == 1);
  CHECK(p.port.applied[0].outputDevice == "Voicemeeter Virtual ASIO");
  CHECK(p.port.applied[0].outputName == "Voicemeeter Virtual ASIO");
  p.pick(w.rateChooser(), p.itemIndex(w.rateChooser(), "96000"));
  REQUIRE(p.port.applied.size() == 2);
  CHECK(p.port.applied[1].sampleRate == 96000);
  CHECK(p.port.applied[1].outputDevice == "Voicemeeter Virtual ASIO");
  p.pick(w.bufferChooser(), p.itemIndex(w.bufferChooser(), "128 Samples"));
  REQUIRE(p.port.applied.size() == 3);
  CHECK(p.port.applied[2].bufferFrames == 128);
  CHECK(p.port.applied[2].sampleRate == 96000);
  // Choosing what is already chosen applies nothing.
  p.pick(w.bufferChooser(), p.itemIndex(w.bufferChooser(), "128 Samples"));
  CHECK(p.port.applied.size() == 3);
  // The status line follows the port (FakeAudioPrefsPort reports the applied settings as running).
  CHECK(w.statusText().find("96000 Hz") != std::string::npos);
  CHECK(w.statusText().find("128 samples") != std::string::npos);
}

TEST_CASE("prefs (DO.1): Stream Copy: off by default, offers the Windows outputs while an ASIO device plays; hidden on shared WASAPI") {
  Prefs p;
  PreferencesWindow& w = p.open();
  Dropdown* copy = w.streamCopyChooser();
  CHECK(w.find("body/audio/copy")->visible());
  CHECK(copy->index() == 0);
  CHECK(copy->items()[0] == "Off");
  std::vector<AudioDeviceEntry> outs = p.port.outputDevices(AudioDriverType::WasapiShared);
  std::erase_if(outs, [](const AudioDeviceEntry& e) { return e.id.empty(); });  // ("System default" may be what one listens to)
  REQUIRE_FALSE(outs.empty());
  REQUIRE(copy->items().size() == outs.size() + 1);
  p.pick(copy, 1);
  REQUIRE(p.port.applied.size() == 1);
  CHECK(p.port.applied[0].streamCopy == outs[0].id);
  CHECK(p.port.applied[0].streamCopyName == outs[0].name);
  CHECK(p.port.applied[0].driver == AudioDriverType::Asio);
  CHECK(copy->index() == 1);
  p.pick(copy, 0);
  REQUIRE(p.port.applied.size() == 2);
  CHECK(p.port.applied[1].streamCopy.empty());
  CHECK(p.port.applied[1].streamCopyName.empty());
  p.pick(w.driverChooser(), p.itemIndex(w.driverChooser(), "WASAPI (shared)"));
  CHECK_FALSE(w.find("body/audio/copy")->visible());
}

TEST_CASE("prefs (MT.1): Audio Threads offers Auto (the port's count) and 1 … the most; a choice applies it, once") {
  Prefs p;
  PreferencesWindow& w = p.open();
  REQUIRE(w.threadsChooser() != nullptr);
  CHECK(p.itemIndex(w.threadsChooser(), "Auto (4)") == 0);
  CHECK(p.itemIndex(w.threadsChooser(), "7") == 7);
  p.pick(w.threadsChooser(), p.itemIndex(w.threadsChooser(), "4"));
  REQUIRE(p.port.applied.size() == 1);
  CHECK(p.port.applied[0].audioThreads == 4);
  p.pick(w.threadsChooser(), p.itemIndex(w.threadsChooser(), "4"));  // the same again: nothing
  CHECK(p.port.applied.size() == 1);
  p.pick(w.threadsChooser(), p.itemIndex(w.threadsChooser(), "Auto (4)"));
  REQUIRE(p.port.applied.size() == 2);
  CHECK(p.port.applied[1].audioThreads == 0);
}

TEST_CASE("prefs (AF.3): flatten heavy tracks: off by default, each control saved once when it is let go; the space used and Clear") {
  Prefs p;
  p.port.flatBytes = 412ll << 20;
  PreferencesWindow& w = p.open();
  CHECK_FALSE(w.flattenToggle()->on());
  CHECK(w.flattenToggle()->shownText() == "Off");
  CHECK(w.flattenTrack()->valueText() == "one track: 0.3 %");
  CHECK(w.flattenProject()->valueText() == "whole song: 40 %");
  CHECK(w.flattenDisk()->valueText() == "at most 2 GB");
  CHECK(w.flattenUsedText() == "412 MB used");
  auto click = [&](Widget& x) { p.d.click(Vec2{static_cast<float>(x.rect().x + x.rect().w / 2), static_cast<float>(x.rect().y + x.rect().h / 2)}); };
  click(*w.flattenToggle());
  p.d.step();
  CHECK(p.port.flat.on);
  CHECK(w.flattenToggle()->shownText() == "On");
  CHECK(p.port.flatSaves == 1);
  // A drag changes the box many times and is saved once.
  const IRect r = w.flattenTrack()->rect();
  const Vec2 at{static_cast<float>(r.x + r.w / 2), static_cast<float>(r.y + r.h / 2)};
  p.d.drag(at, {at.x, at.y - 30.0f}, 10);
  p.d.step();
  CHECK(p.port.flatSaves == 2);
  CHECK(p.port.flat.trackPercent > 0.3f);
  CHECK(p.port.flat.projectPercent == 40.0f);
  p.port.flatBytes = 3ll << 29;
  p.d.advance(0.6);
  CHECK(w.flattenUsedText() == "1.5 GB used");
  click(*w.flattenClear());
  p.d.step();
  CHECK(p.port.flatClears == 1);
  CHECK(w.flattenUsedText() == "0 MB used");
}

TEST_CASE("prefs: no switch that is off reads On, on any tab") {
  Prefs p;
  PreferencesWindow& w = p.open();
  CHECK_FALSE(w.toneToggle()->on());
  CHECK(w.toneToggle()->shownText() == "Off");
  CHECK(views::test::checkOnOffTexts(w) >= 5);  // the test tone, flatten, auto-warp, autosave, the MTS-ESP master
}

TEST_CASE("cpu meter (AF.3): the info text says what the song would cost with every track live, only while one plays its render") {
  Prefs p;
  const std::function<Control*(Widget&)> find = [&](Widget& w) -> Control* {
    if (w.name() == "cpu") return dynamic_cast<Control*>(&w);
    for (size_t i = 0; i < w.childCount(); ++i)
      if (Control* c = find(w.child(i))) return c;
    return nullptr;
  };
  Control* meter = find(*p.d.tree().root());
  REQUIRE(meter != nullptr);
  CHECK(std::string(meter->info().body).find("every track") == std::string::npos);
  p.port.live = 43.4;
  CHECK(std::string(meter->info().body).find("With every track playing live it would read about 43%") != std::string::npos);
}

TEST_CASE("prefs: a device that is not connected stays visible; device lists refresh on the port's listener") {
  Prefs p;
  p.port.current.outputDevice = "Old Interface ASIO";
  p.port.current.outputName = "Old Interface ASIO";
  PreferencesWindow& w = p.open();
  const std::string shown = w.outputChooser()->items()[static_cast<size_t>(w.outputChooser()->index())];
  CHECK(shown == "Old Interface ASIO (not connected)");
  // Hot-plug: the interface arrives; the app's manager calls the listener.
  p.port.drivers[0].outputs.push_back({"Old Interface ASIO", "Old Interface ASIO", 2, 2, false});
  REQUIRE(p.port.listener);
  p.port.listener();
  CHECK(w.outputChooser()->items()[static_cast<size_t>(w.outputChooser()->index())] == "Old Interface ASIO");
}

TEST_CASE("prefs: test tone, latency and CPU readouts; the poll timer exists only while the window is open") {
  Prefs p;
  const double idleWake = p.d.tree().nextWakeTime();
  PreferencesWindow& w = p.open();
  CHECK(w.latencyText() == "1.65 ms  \xC2\xB7  3.94 ms  \xC2\xB7  5.58 ms");
  CHECK(w.cpuText() == "2.1 %");
  CHECK(w.statusText().find("Running") == 0);
  w.toneToggle()->setOn(true);  // as a click: the toggle flips, then reports it
  w.toneToggle()->onToggle(true);
  CHECK(p.port.tone);
  w.toneVolume()->setValue(-30.0);
  w.toneVolume()->onChange(-30.0);
  CHECK(p.port.toneDb == -30.0f);
  CHECK(p.port.toneHz == 440.0f);
  // Readouts poll at 2 Hz while open.
  CHECK(p.d.tree().nextWakeTime() <= p.d.now() + PreferencesWindow::kPollSeconds + 1e-9);
  p.port.load = 7.26;
  p.d.advance(0.6);
  CHECK(w.cpuText() == "7.3 %");
  p.port.running.state = AudioStatus::State::NoDevice;
  p.port.running.message = "Focusrite USB ASIO: not connected";
  ++p.port.running.revision;
  p.d.advance(0.6);
  CHECK(w.statusText() == "No audio device: the engine runs silently \xE2\x80\x94 Focusrite USB ASIO: not connected");
  CHECK(w.latencyText() == "\xE2\x80\x94");
  // Closed: no timer left (an idle DAW with closed preferences does no periodic work).
  p.d.press("Escape");
  p.d.step();
  p.d.step();
  CHECK(p.window() == nullptr);
  CHECK(p.d.tree().nextWakeTime() == idleWake);
  CHECK_FALSE(p.port.listener);  // the window unhooked itself
}

namespace {

void checkGolden(const char* scene) {
  uint32_t w = 0, h = 0;
  viewSceneDefaultSize(scene, w, h);
  GpuOptions o;
  o.validation = true;
  auto img = renderViewScene(scene, {}, w, h, {}, o);
  REQUIRE_MESSAGE(img.ok(), (img.ok() ? "" : img.error().message));
  const std::string path = std::string(PQ_TEST_DATA_DIR) + "/views/golden/" + scene + ".png";
  auto ref = readPng(path);
  if (!ref) (void)writePng(std::string(scene) + ".actual.png", *img);
  REQUIRE_MESSAGE(ref.ok(), (ref.ok() ? "" : ref.error().message));
  ImageDiff d;
  CHECK(pq::ui::test::matchesGolden(scene, *img, *ref, true, &d));
  MESSAGE(std::string(scene) << ": " << pq::ui::test::describe(d));
}

// The folder picker answers with `next` at once.
struct PickFolder final : FileDialogs {
  std::string next;
  void chooseProjectToOpen(PathCallback done) override { done(std::string()); }
  void chooseProjectToSave(std::string_view, PathCallback done) override { done(std::string()); }
  SaveChoice askSaveChanges(std::string_view) override { return SaveChoice::Cancel; }
  void chooseFolder(PathCallback done) override { done(next); }
};

}  // namespace

TEST_CASE("prefs: the Library tab moves the User Library and adds / removes Places") {
  Prefs p;
  PickFolder dialogs;
  p.ctx.setFileDialogs(&dialogs);
  Library& lib = p.ctx.library();
  lib.setUserLibrary("C:\\Old Library");
  std::string saved;
  lib.setUserLibraryListener([&](const std::string& root) { saved = root; });
  PreferencesWindow& w = p.open();
  w.showTab(PreferencesWindow::Tab::Library);
  CHECK(w.tab() == PreferencesWindow::Tab::Library);
  CHECK(w.userLibraryText() == "C:\\Old Library");
  dialogs.next = "D:/Music/User Library/";
  w.browseUserLibrary()->onClick();
  CHECK(lib.userLibrary() == "D:\\Music\\User Library");
  CHECK(saved == "D:\\Music\\User Library");
  CHECK(lib.places().front().root == "D:\\Music\\User Library");
  CHECK(w.userLibraryText() == "D:\\Music\\User Library");
  dialogs.next = "E:\\Samples";
  w.addFolder()->onClick();
  CHECK(lib.folders() == std::vector<std::string>{"E:\\Samples"});
  CHECK_FALSE(w.removeFolder()->enabled());
  w.selectFolder(0);
  CHECK(w.removeFolder()->enabled());
  w.removeFolder()->onClick();
  CHECK(lib.folders().empty());
  CHECK(w.selectedFolder() == -1);
  p.ctx.setFileDialogs(nullptr);
}

TEST_CASE("prefs: the Samples Folder follows the User Library until chosen; a folder outside it is a place of its own") {
  Prefs p;
  PickFolder dialogs;
  p.ctx.setFileDialogs(&dialogs);
  Library& lib = p.ctx.library();
  lib.setUserLibrary("C:\\Library");
  lib.setFolders({"F:\\Kits"});
  std::string saved;
  lib.setSamplesFolderListener([&](const std::string& root) { saved = root; });
  PreferencesWindow& w = p.open();
  w.showTab(PreferencesWindow::Tab::Library);
  // The default lies in the User Library: no place of its own.
  CHECK(w.samplesFolderText() == "C:\\Library\\Samples");
  CHECK(lib.places().size() == 2);
  dialogs.next = "E:/Samples/";
  w.browseSamplesFolder()->onClick();
  CHECK(saved == "E:\\Samples");
  CHECK(lib.samplesFolder() == "E:\\Samples");
  CHECK(w.samplesFolderText() == "E:\\Samples");
  REQUIRE(lib.places().size() == 3);  // User Library, Samples, F:\Kits
  CHECK(lib.places()[1].root == "E:\\Samples");
  CHECK(lib.places()[1].name == "Samples");
  CHECK(lib.folders() == std::vector<std::string>{"F:\\Kits"});  // not an added folder
  // Inside an added folder (or equal to one): not repeated.
  dialogs.next = "F:\\Kits\\One Shots";
  w.browseSamplesFolder()->onClick();
  CHECK(lib.samplesFolder() == "F:\\Kits\\One Shots");
  CHECK(lib.places().size() == 2);
  p.ctx.setFileDialogs(nullptr);
}

TEST_CASE("render: audio-prefs (ASIO, Focusrite-like device list) matches the golden image") { checkGolden("audio-prefs"); }

TEST_CASE("render: audio-prefs-wasapi (WASAPI exclusive, idle stream) matches the golden image") { checkGolden("audio-prefs-wasapi"); }

TEST_CASE("render: library-prefs (the Library tab: location, three Places, one selected) matches the golden image") {
  checkGolden("library-prefs");
}

TEST_CASE("prefs: the MIDI tab lists the ports (connected and remembered); Track, Remote, Bend and MPE apply at once") {
  Prefs p;
  PreferencesWindow& w = p.open();
  w.showTab(PreferencesWindow::Tab::Midi);
  CHECK(w.tab() == PreferencesWindow::Tab::Midi);
  p.d.step();
  REQUIRE(w.midiRows().size() == 3);
  CHECK(w.midiRows()[0].name == "Launchkey MK2 49");
  CHECK(w.midiRows()[0].track->on());
  CHECK_FALSE(w.midiRows()[1].track->on());
  CHECK(w.midiRows()[1].remote->on());
  CHECK_FALSE(w.midiRows()[2].remote->on());
  // Through real dispatch: a click on the second port's Track switch turns it on; its Remote switch goes by itself.
  auto click = [&](const Widget* t) {
    const IRect r = t->rect();
    p.d.click({static_cast<float>(r.x + r.w / 2), static_cast<float>(r.y + r.h / 2)});
  };
  click(w.midiRows()[1].track);
  CHECK(p.port.midi[1].track);
  CHECK(p.port.midi[1].remote);
  CHECK(w.midiRows()[1].track->on());
  click(w.midiRows()[1].remote);
  CHECK(p.port.midi[1].track);
  CHECK_FALSE(p.port.midi[1].remote);
  CHECK_FALSE(w.midiRows()[1].remote->on());
  // The bend range: ±12 st on the first port.
  p.pick(w.midiRows()[0].bend, p.itemIndex(w.midiRows()[0].bend, "\xC2\xB1" "12 st"));
  CHECK(p.port.midi[0].bendSemitones == 12.0f);
  CHECK(p.port.midi[0].track);
  // VP.10: the MPE mode, keeping the rest.
  CHECK(p.port.midi[0].mpe == MidiMpe::Auto);
  p.pick(w.midiRows()[0].mpe, p.itemIndex(w.midiRows()[0].mpe, "On"));
  CHECK(p.port.midi[0].mpe == MidiMpe::On);
  CHECK(p.port.midi[0].bendSemitones == 12.0f);
  CHECK(p.port.midi[0].track);
  CHECK(p.port.midi[0].remote);
  // A port that went away disappears on the next refresh (the listener).
  p.port.midi.pop_back();
  p.port.listener();
  CHECK(w.midiRows().size() == 2);
}

// VP.11: Preferences -> MIDI -> MTS-ESP through real dispatch: the master switch greyed with the reason while LibMTS is
// missing; on: registered; a refusal shows its message and Reinitialise; the Source chooser sets the project's
// MTS-ESP source (one undo step).
TEST_CASE("prefs (VP.11): the MTS-ESP master switch, its refusal and Reinitialise; the project's source") {
  Prefs p;
  p.port.mts = MtsEspState{};
  p.port.mts.message = "MTS-ESP is not installed (no C:/x/LIBMTS.dll)";
  PreferencesWindow& w = p.open();
  w.showTab(PreferencesWindow::Tab::Midi);
  p.d.step();
  REQUIRE(w.mtsMasterToggle() != nullptr);
  CHECK_FALSE(w.mtsMasterToggle()->enabled());  // greyed: no LibMTS
  CHECK(w.mtsStatusText() == "MTS-ESP is not installed (no C:/x/LIBMTS.dll)");
  CHECK_FALSE(w.mtsReinitialise()->visible());
  auto click = [&](Widget* c) {
    const IRect r = c->rect();
    REQUIRE_FALSE(r.empty());
    p.d.click({static_cast<float>(r.x + r.w / 2), static_cast<float>(r.y + r.h / 2)});
    p.d.step();
  };
  click(w.mtsMasterToggle());
  CHECK_FALSE(p.port.mts.enabled);  // a greyed switch does nothing
  // Installed: on registers.
  p.port.mts.available = true;
  p.port.mts.message.clear();
  p.port.listener();
  CHECK(w.mtsMasterToggle()->enabled());
  CHECK(w.mtsStatusText().empty());  // VP.13b (L22c): off is the unlit switch, no "Off" beside an "On" button
  p.d.tree().layoutNow();
  CHECK(w.mtsMasterToggle()->parent() != nullptr);
  bool besideIt = false;  // the status sits in the switch's row
  for (size_t i = 0; i < w.mtsMasterToggle()->parent()->childCount(); ++i)
    besideIt |= w.mtsMasterToggle()->parent()->child(i).name() == "mts-status";
  CHECK(besideIt);
  click(w.mtsMasterToggle());
  CHECK(p.port.mts.enabled);
  CHECK(w.mtsMasterToggle()->on());
  CHECK(w.mtsStatusText().rfind("Registered as master", 0) == 0);
  // Another master: refused, with Reinitialise (LibMTS over IPC).
  click(w.mtsMasterToggle());
  CHECK_FALSE(p.port.mts.enabled);
  p.port.mtsRefuse = true;
  click(w.mtsMasterToggle());
  p.port.mts.canReinitialise = true;
  p.port.listener();
  CHECK_FALSE(p.port.mts.registered);
  CHECK(w.mtsStatusText() == "Another MTS-ESP master is active");
  REQUIRE(w.mtsReinitialise()->visible());
  p.d.tree().layoutNow();
  click(w.mtsReinitialise());
  CHECK(p.port.mtsReinits == 1);
  CHECK(p.port.mts.registered);
  // The source: "Default tuning (...)", then the MIDI tracks.
  const doc::TrackId lead = p.ctx.store().ids().track();
  REQUIRE(p.ctx.store()
              .dispatch(doc::AddTrack{std::make_shared<const doc::Track>(doc::makeTrack(lead, doc::TrackKind::Midi, "Lead")), {}})
              .ok());
  p.port.listener();
  Dropdown* src = w.mtsSourceChooser();
  REQUIRE(src != nullptr);
  CHECK(src->items().front().rfind("Default tuning", 0) == 0);
  CHECK(src->index() == 0);
  p.pick(src, p.itemIndex(src, "Lead"));
  CHECK(p.ctx.doc()->mtsEspSource == lead);
  REQUIRE(p.ctx.undo());
  CHECK_FALSE(p.ctx.doc()->mtsEspSource.valid());
}

TEST_CASE("render: midi-prefs (the MIDI tab: a port on, one off, one not connected) matches the golden image") {
  checkGolden("midi-prefs");
}

TEST_CASE("render: warp-prefs (the Warp tab at its defaults) matches the golden image") { checkGolden("warp-prefs"); }

TEST_CASE("render: record-prefs (the Record tab at its defaults) matches the golden image") { checkGolden("record-prefs"); }

TEST_CASE("render: display-prefs (OP.2: the Display tab at its defaults) matches the golden image") { checkGolden("display-prefs"); }

TEST_CASE("render: project-prefs (OS.1: the Project tab at its defaults) matches the golden image") { checkGolden("project-prefs"); }

// OS.1: Preferences -> Project -> Feedback-Loop Oversampling, through real dispatch: the chooser shows the project's
// setting (the default marked), a pick dispatches SetLoopOversample (one undo step), an undo shows again.
TEST_CASE("prefs (OS.1): the Project tab's Feedback-Loop Oversampling sets the project's setting, undoably") {
  Prefs p;
  PreferencesWindow& w = p.open();
  w.showTab(PreferencesWindow::Tab::Project);
  CHECK(w.tab() == PreferencesWindow::Tab::Project);
  p.d.step();
  Dropdown* dd = w.loopOversampleChooser();
  REQUIRE(dd != nullptr);
  REQUIRE(dd->items().size() == std::size(doc::kLoopOversampleChoices));
  CHECK(dd->items().front() == "Off");
  CHECK(dd->items()[static_cast<size_t>(dd->index())].find("(default)") != std::string::npos);
  CHECK(doc::kLoopOversampleChoices[static_cast<size_t>(dd->index())] == doc::kDefaultLoopOversample);
  p.pick(dd, 4);  // x16
  CHECK(p.ctx.doc()->loopOversample == 16);
  p.pick(dd, 0);  // Off
  CHECK(p.ctx.doc()->loopOversample == 1);
  REQUIRE(p.ctx.undo());
  CHECK(p.ctx.doc()->loopOversample == 16);
  w.showTab(PreferencesWindow::Tab::Project);  // (re-reads the project; the poll does too while the tab shows)
  CHECK(dd->index() == 4);
}

// OP.2: Preferences → Display → Meter & Visualiser Rate, through real dispatch: two cells, one lit; a click sets
// ViewPrefs::readoutHz and the tree's readout rate at once (no restart); the lit cell stays lit when clicked.
TEST_CASE("prefs (OP.2): the Display tab's rate cells set the readout rate of the tree at once") {
  Prefs p;
  CHECK(p.ctx.viewPrefs().readoutHz == 60);  // BR.AQ: 60 by default
  CHECK(p.d.tree().readoutRate() == 60.0);
  uint32_t heard = 0;
  p.ctx.setViewPrefsListener([&](const ViewPrefs& v) { heard = v.readoutHz; });  // (the app saves the file here)
  PreferencesWindow& w = p.open();
  w.showTab(PreferencesWindow::Tab::Display);
  CHECK(w.tab() == PreferencesWindow::Tab::Display);
  p.d.step();
  REQUIRE(w.readoutRateCell(0) != nullptr);
  REQUIRE(w.readoutRateCell(1) != nullptr);
  CHECK_FALSE(w.readoutRateCell(0)->on());
  CHECK(w.readoutRateCell(1)->on());
  auto click = [&](size_t i) {
    const IRect r = w.readoutRateCell(i)->rect();
    REQUIRE_FALSE(r.empty());
    p.d.click({static_cast<float>(r.x + r.w / 2), static_cast<float>(r.y + r.h / 2)});
  };
  click(0);
  CHECK(p.ctx.viewPrefs().readoutHz == 30);
  CHECK(heard == 30);
  CHECK(p.d.tree().readoutRate() == 30.0);
  CHECK(w.readoutRateCell(0)->on());
  CHECK_FALSE(w.readoutRateCell(1)->on());
  click(0);  // the lit cell: nothing changes, it stays lit
  CHECK(p.ctx.viewPrefs().readoutHz == 30);
  CHECK(w.readoutRateCell(0)->on());
  CHECK_FALSE(w.readoutRateCell(1)->on());
  click(1);
  CHECK(p.ctx.viewPrefs().readoutHz == 60);
  CHECK(heard == 60);
  CHECK(p.d.tree().readoutRate() == 60.0);
  CHECK(w.readoutRateCell(1)->on());
  CHECK_FALSE(w.readoutRateCell(0)->on());
  // A rate set elsewhere (the settings file at startup) reaches the tree too.
  ViewPrefs v = p.ctx.viewPrefs();
  v.readoutHz = 30;
  p.ctx.setViewPrefs(v);
  CHECK(p.d.tree().readoutRate() == 30.0);
}

// PR.1: Preferences → Display → Windows → Clip Editor, through real dispatch: Docked (lit by default) / Floating set
// ViewPrefs::floatingClipEditor (the app saves it); the clip window itself is tests/views/test_clip_window.cpp.
TEST_CASE("prefs (PR.1): the Display tab's Clip Editor cells switch Docked / Floating") {
  Prefs p;
  bool heard = false;
  p.ctx.setViewPrefsListener([&](const ViewPrefs& v) { heard = v.floatingClipEditor; });
  PreferencesWindow& w = p.open();
  w.showTab(PreferencesWindow::Tab::Display);
  p.d.step();
  REQUIRE(w.clipEditorCell(0) != nullptr);
  REQUIRE(w.clipEditorCell(1) != nullptr);
  CHECK(w.clipEditorCell(0)->on());
  CHECK_FALSE(w.clipEditorCell(1)->on());
  auto click = [&](size_t i) {
    const IRect r = w.clipEditorCell(i)->rect();
    REQUIRE_FALSE(r.empty());
    p.d.click({static_cast<float>(r.x + r.w / 2), static_cast<float>(r.y + r.h / 2)});
    p.d.step();
  };
  click(1);
  CHECK(p.ctx.viewPrefs().floatingClipEditor);
  CHECK(heard);
  CHECK(w.clipEditorCell(1)->on());
  CHECK_FALSE(w.clipEditorCell(0)->on());
  click(0);
  CHECK_FALSE(p.ctx.viewPrefs().floatingClipEditor);
  CHECK_FALSE(heard);
  CHECK(w.clipEditorCell(0)->on());
  // ZW.1: the Sample Editor cells (the window itself: tests/views/test_sample_window.cpp).
  REQUIRE(w.sampleEditorCell(0) != nullptr);
  REQUIRE(w.sampleEditorCell(1) != nullptr);
  CHECK(w.sampleEditorCell(0)->on());
  const IRect se = w.sampleEditorCell(1)->rect();
  REQUIRE_FALSE(se.empty());
  p.d.click({static_cast<float>(se.x + se.w / 2), static_cast<float>(se.y + se.h / 2)});
  p.d.step();
  CHECK(p.ctx.viewPrefs().sampleWindow);
  CHECK(w.sampleEditorCell(1)->on());
  CHECK_FALSE(w.sampleEditorCell(0)->on());
  // CW.1: the Circuit cells, the same way.
  REQUIRE(w.circuitCell(0) != nullptr);
  REQUIRE(w.circuitCell(1) != nullptr);
  CHECK(w.circuitCell(0)->on());
  const IRect r = w.circuitCell(1)->rect();
  REQUIRE_FALSE(r.empty());
  p.d.click({static_cast<float>(r.x + r.w / 2), static_cast<float>(r.y + r.h / 2)});
  p.d.step();
  CHECK(p.ctx.viewPrefs().circuitMode == CircuitMode::Floating);
  CHECK(w.circuitCell(1)->on());
  CHECK_FALSE(w.circuitCell(0)->on());
  CHECK_FALSE(w.circuitCell(2)->visible());  // SV.1: In device needs the Device view
  CHECK(w.circuitCell(3)->visible());
}

// SW.U4: no audio device (none opened, or the device lost) reaches the status line once, with what to do next and a
// button that opens Preferences; the device back says so. The same state again says nothing.
TEST_CASE("SW.U4: no audio device is on the status line with an Audio Settings button") {
  FakeTransport transport;
  ViewContext ctx{transport};
  FakeAudioPrefsPort port = FakeAudioPrefsPort::studio();
  port.running.state = AudioStatus::State::Running;
  port.running.deviceName = "Focusrite USB ASIO";
  ctx.setAudioPrefs(&port);
  ctx.setStatus("before");
  ctx.noteAudioStatus();
  CHECK(ctx.status() == "before");  // (running from the start: nothing to say)
  port.running.state = AudioStatus::State::NoDevice;
  port.running.message = "Focusrite USB ASIO: not connected";
  ctx.noteAudioStatus();
  CHECK(ctx.status().starts_with("No audio device: the engine runs silently (Focusrite USB ASIO: not connected)"));
  CHECK(ctx.status().find("Preferences > Audio") != std::string::npos);
  CHECK(ctx.statusAction().label.starts_with("Audio Settings"));
  ctx.setStatus("other");
  ctx.noteAudioStatus();
  CHECK(ctx.status() == "other");
  port.running.state = AudioStatus::State::Running;
  ctx.noteAudioStatus();
  CHECK(ctx.status() == "Audio device running: Focusrite USB ASIO");
}
