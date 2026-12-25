// VS.34: the small mixer along the Visualizer's bottom (src/views/src/visualizer/source_bar.h), in the real shell with the real mixer and by
// real drags, clicks and keys: a control turned there is the mixer's (the arrangement's header and the mixer view show it, one undo step,
// the automation's mark), and nothing else: not the selection, the picture, or the tool. A name does what it did at the top. A folded
// group, a track that goes while its fader is held, solos, low and narrow windows, the button Mixer; the meters while the window shows.

#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "../../src/views/src/visualizer/eq_brush_tool.h"
#include "../../src/views/src/visualizer/visualizer_window.h"
#include "pq/document/commands.h"
#include "pq/document/edit_tracks.h"
#include "pq/ui/image.h"
#include "pq/ui/overlay.h"
#include "pq/ui/test_driver.h"
#include "pq/views/arrangement/arrangement.h"
#include "pq/views/fake_transport.h"
#include "pq/views/mixer/mixer.h"
#include "pq/views/shell/shell.h"
#include "pq/views/visualizer.h"
#include "views_test_util.h"
#include "visualizer_stage.h"

using namespace pq;
using namespace pq::ui;
using namespace pq::views;
using namespace pq::views::visualizer;
using pq::views::vtest::centre;

namespace {

constexpr Ticks kBar = kTicksPerWhole;

// The app's shell with the tracks of a small song, their prints, the mixer's meters and the Visualizer's window over the lower part.
struct Desk {
  FakeTransport transport;
  ViewContext ctx{transport};
  FixedMeterSource meters;
  vtest::TestVisualizerPort port;
  TestDriver d;
  std::unique_ptr<Shell> shell;
  ArrangementView* arr = nullptr;
  MixerView* mixer = nullptr;
  VisualizerWindow* w = nullptr;

  // (SV.1: as the app is, without the mixer view; `mixer` is null then)
  explicit Desk(uint32_t width = 1400, uint32_t height = 1100, const ShelvedViews& shelved = {}) : d(width, height) {
    ctx.setShelved(shelved);
    ctx.newProject();
    std::vector<doc::TrackId> old;
    for (const doc::TrackPtr& t : ctx.doc()->tracks) old.push_back(t->id);
    ctx.setVisualizerPort(&port);
    auto s = Shell::create(d.tree(), ctx);
    REQUIRE_MESSAGE(s.ok(), (s.ok() ? "" : s.error().message));
    shell = std::move(*s);
    arr = dynamic_cast<ArrangementView*>(d.find("main/body/top/track-area/arrangement"));
    mixer = findMixer(*shell);
    REQUIRE(arr != nullptr);
    REQUIRE((mixer == nullptr) == shelved.mixerView);
    ctx.setDetailVisible(false);
    setMeterSource(ctx, &meters);
    for (const doc::TrackId t : old) REQUIRE(ctx.store().dispatch(doc::RemoveTrack{t}).ok());
  }
  ~Desk() {
    setMeterSource(ctx, nullptr);
    d.tree().setRoot(std::make_unique<Widget>());
  }

  // A track that plays one of visualizer_fixture.h's instruments over eight bars (none: a tone).
  doc::TrackId track(const std::string& name, uint32_t rgb, const std::string& plays = {}, doc::TrackId parent = {}, doc::TrackKind kind = doc::TrackKind::Audio, float level = -18.0f) {
    doc::Track t = doc::makeTrack(ctx.store().ids().track(), kind, name);
    t.colour = doc::Colour{rgb};
    const doc::TrackId id = t.id;
    REQUIRE(ctx.store().dispatch(doc::AddTrack{std::make_shared<const doc::Track>(std::move(t)), parent}).ok());
    VisualizerSource s;
    s.source = static_cast<uint32_t>(port.list.size());
    s.track = id, s.parent = parent, s.name = name, s.rgb = rgb;
    s.group = kind == doc::TrackKind::Group, s.isReturn = kind == doc::TrackKind::Return;
    port.list.push_back(s);
    if (!plays.empty()) {
      vtest::print(port.store, s.source, 1, plays, 0.0, 32.0);
    } else {
      dsp::SourceColumn c;
      const auto at = static_cast<uint32_t>(dsp::sourceRowOf(500.0f));
      c.power[at] = std::pow(10.0f, -2.0f - 0.1f * static_cast<float>(s.source));
      c.width[at / dsp::SourceColumn::kWidthRows] = 0.2f;
      c.frames = 512.0, c.silent = false;
      port.store.write(s.source, 0.0, 32.0 * static_cast<double>(kPpq), s.revision, c);
      port.store.flush(s.source);
    }
    MeterLevels l;
    l.rmsDb[0] = level, l.rmsDb[1] = level - 1.5f, l.peakDb[0] = level + 8.0f, l.peakDb[1] = level + 6.0f;
    meters.set(id, l);
    return id;
  }
  // Drums (Kick, Snare, Hats), Bass, Keys; tones.
  void few() {
    const doc::TrackId drums = track("Drums", 0xEF7B7B, {}, {}, doc::TrackKind::Group);
    track("Kick", 0xEF7B7B, {}, drums), track("Snare", 0xE0B32A, {}, drums), track("Hats", 0x18ADC4, {}, drums);
    track("Bass", 0x4BB416), track("Keys", 0x8499F0);
  }
  void open(float width = 1400.0f, float height = 460.0f, bool stereo = false) {
    ViewPrefs p = ctx.viewPrefs();
    p.visualizerX = 0.0f, p.visualizerY = 560.0f, p.visualizerW = width, p.visualizerH = height;
    p.visualizerStereo = stereo;
    ctx.setViewPrefs(p);
    d.tree().layoutNow();
    toggleVisualizer(shell->overlay(), ctx);
    w = findVisualizer(shell->overlay());
    REQUIRE(w != nullptr);
    d.tree().layoutNow();
    w->print().setTimeView(0.0, static_cast<double>(w->print().plotRect().w) / (8.0 * static_cast<double>(kBar)));
    d.advance(0.1);
  }
  void size(float width, float height) {
    w->setGeometry({0.0f, 560.0f, width, height});
    w->parent()->invalidateArrange();
    d.tree().layoutNow();
    d.advance(0.1);
  }

  doc::TrackId id(const std::string& name) const {
    if (name == "Master") return ctx.doc()->master->id;
    doc::TrackId out;
    doc::forEachTrack(*ctx.doc(), [&](const doc::Track& t, const doc::Track*) {
      if (t.name == name) out = t.id;
    });
    REQUIRE_MESSAGE(out.valid(), name);
    return out;
  }
  const doc::Track& in(const std::string& name) const { return name == "Master" ? *ctx.doc()->master : *doc::findTrackPtr(*ctx.doc(), id(name)); }
  MixerStrip& strip(const std::string& name) {
    MixerStrip* s = w->bar().strip(id(name));
    REQUIRE_MESSAGE(s != nullptr, name);
    return *s;
  }
  // The same track's in the arrangement and in the mixer view.
  MixerStrip& header(const std::string& name) {
    TrackHeader* h = arr->header(id(name));
    REQUIRE_MESSAGE(h != nullptr, name);
    return static_cast<MixerStrip&>(h->mixerSection().child(0));
  }
  IRect place(const std::string& name) const {
    for (const Legend* l : {&w->bar().names(), &w->bar().group(), &w->bar().master()})
      for (size_t i = 0; i < l->items().size() && l->visible(); ++i)
        if (l->items()[i].name == name) return l->itemRect(i);
    FAIL("no name " << name);
    return {};
  }
  void pick(const std::string& name) {
    d.click(centre(place(name)));
    d.advance(0.1);
  }
  static std::string joined(const std::vector<std::string>& v) {
    std::string out;
    for (const std::string& s : v) out += (out.empty() ? "" : " ") + s;
    return out;
  }
  std::string drawn() const {
    std::vector<std::string> v;
    for (const uint32_t i : w->drawn()) v.push_back(port.list[i].name);
    return joined(v);
  }
  std::string names() const {
    std::vector<std::string> v;
    for (const Legend::Item& i : w->legend().items()) v.push_back(i.name);
    return joined(v);
  }
  std::string selected() const {
    std::vector<std::string> v;
    for (const doc::TrackId t : arr->selection().tracks) v.push_back(ctx.doc()->master->id == t ? std::string("Master") : doc::findTrackPtr(*ctx.doc(), t)->name);
    return joined(v);
  }
  size_t history() const { return ctx.store().history().cursor(); }
  void save(const std::string& name) {
    Image img;
    for (int i = 0; i < 4; ++i) {
      auto r = d.render();
      REQUIRE_MESSAGE(r.ok(), (r.ok() ? "" : r.error().message));
      img = std::move(*r);
    }
    REQUIRE(writePng("visualizer_mixer_" + name + ".png", img).ok());
  }
};

}  // namespace

TEST_CASE("VS.34 mixer: a fader dragged under the picture is the mixer's: the arrangement and the mixer view show it, it is one undo step, and nothing else changes") {
  Desk k(1400, 1100, kNothingShelved);
  k.few();
  k.open();
  CHECK(k.names() == "Drums Bass Keys");
  // Something is selected and a tool in hand.
  k.pick("Keys");
  CHECK(k.selected() == "Keys");
  k.w->tools().setMode(PlotMode::EqBrush);
  REQUIRE(k.w->tools().mode() == PlotMode::EqBrush);
  const std::string drawn = k.drawn();
  CHECK(drawn == "Keys");
  const double from = k.w->print().xOfTick(0.0);
  const size_t h = k.history();
  MixerStrip& s = k.strip("Bass");
  REQUIRE(s.fader() != nullptr);
  const Vec2 at = centre(s.fader()->thumbRect());
  k.d.down(at);
  for (int i = 1; i <= 8; ++i) k.d.move({at.x, at.y + static_cast<float>(i)});
  const float held = k.in("Bass").mixer.volumeDb;
  CHECK(held < -3.0f);
  CHECK(k.header("Bass").volume()->value() == doctest::Approx(volumeToFader(held)).epsilon(1e-6));  // while it moves
  k.d.up({at.x, at.y + 8.0f});
  k.d.advance(0.1);
  CHECK(k.history() == h + 1);
  CHECK(k.ctx.store().history().entries()[h].changes.paramOnly());
  CHECK(k.in("Bass").mixer.volumeDb == held);
  CHECK(s.volume()->value() == doctest::Approx(volumeToFader(held)).epsilon(1e-6));
  CHECK(k.header("Bass").volume()->value() == doctest::Approx(volumeToFader(held)).epsilon(1e-6));
  CHECK(k.selected() == "Keys");
  CHECK(k.drawn() == drawn);
  CHECK(k.w->tools().mode() == PlotMode::EqBrush);
  CHECK(k.w->print().xOfTick(0.0) == from);
  CHECK(k.w->bar().strip(k.id("Bass")) == &s);
  CHECK(k.d.tree().focus() == &k.w->print());  // its keys work on
  // The mixer view.
  CHECK(k.d.press("Ctrl+Alt+M") == KeyResult::Action);
  k.d.advance(0.1);
  REQUIRE(k.mixer->strip(k.id("Bass")) != nullptr);
  CHECK(k.mixer->strip(k.id("Bass"))->fader()->value() == doctest::Approx(volumeToFader(held)).epsilon(1e-6));
  // Ctrl+Z: one, all of it; here too.
  CHECK(k.d.press("Ctrl+Z") == KeyResult::Action);
  k.d.advance(0.1);
  CHECK(k.history() == h);
  CHECK(k.in("Bass").mixer.volumeDb == 0.0f);
  CHECK(s.fader()->value() == doctest::Approx(volumeToFader(0.0)).epsilon(1e-6));
  CHECK(k.selected() == "Keys");
  // And back: what is turned over there moves here.
  REQUIRE(k.ctx.store().dispatch(doc::SetTrackVolume{k.id("Bass"), -12.0f}).ok());
  CHECK(s.fader()->value() == doctest::Approx(volumeToFader(-12.0)).epsilon(1e-6));
  REQUIRE(k.ctx.store().dispatch(doc::SetTrackVolume{k.id("Master"), -2.0f}).ok());
  CHECK(k.strip("Master").fader()->value() == doctest::Approx(volumeToFader(-2.0)).epsilon(1e-6));
}

TEST_CASE("VS.34 mixer: the volume and pan boxes, the activator and the master; a press between the controls does nothing") {
  Desk k;
  k.few();
  k.open();
  MixerStrip& s = k.strip("Bass");
  size_t h = k.history();
  const Vec2 pan = centre(s.pan()->rect());
  k.d.drag(pan, {pan.x, pan.y - 20.0f});
  CHECK(k.in("Bass").mixer.pan > 0.05f);
  CHECK(k.history() == h + 1);
  const Vec2 box = centre(s.volume()->rect());
  k.d.drag(box, {box.x, box.y + 20.0f});
  CHECK(k.in("Bass").mixer.volumeDb < -0.5f);
  CHECK(s.fader()->value() == doctest::Approx(volumeToFader(k.in("Bass").mixer.volumeDb)).epsilon(1e-6));
  CHECK(k.history() == h + 2);
  // A number typed into the box.
  k.d.click(box);
  CHECK(k.d.tree().focus() == s.volume());
  CHECK(k.d.press("Return") != KeyResult::Unhandled);
  CHECK(k.d.type("-7"));
  CHECK(k.d.press("Return") != KeyResult::Unhandled);
  CHECK(k.in("Bass").mixer.volumeDb == doctest::Approx(-7.0f));
  h = k.history();
  k.d.click(centre(s.activator()->rect()));
  CHECK(k.in("Bass").mixer.mute);
  CHECK_FALSE(s.activator()->on());
  CHECK_FALSE(k.header("Bass").activator()->on());
  CHECK(k.history() == h + 1);
  // The master has a volume and a pan, no buttons.
  MixerStrip& m = k.strip("Master");
  CHECK(m.solo() == nullptr);
  CHECK(m.activator() == nullptr);
  const Vec2 cap = centre(m.fader()->thumbRect());
  k.d.drag(cap, {cap.x, cap.y + 6.0f});
  CHECK(k.in("Master").mixer.volumeDb < -1.0f);
  h = k.history();
  k.d.click({static_cast<float>(m.rect().right() - 12), static_cast<float>(m.rect().bottom() - 4)});
  k.d.click(centre(s.meter()->rect()));
  CHECK(k.history() == h);
  CHECK(k.selected() == "");
  CHECK(k.drawn() == "Drums Bass Keys");
}

TEST_CASE("VS.34 mixer: an automated volume has its mark there; a hand on the fader overrides it, as anywhere") {
  Desk k;
  k.few();
  const auto point = [&](Ticks at, float v) { return doc::Breakpoint{at, v, 0.0f, k.ctx.store().ids().breakpoint()}; };
  auto lane = std::make_shared<doc::AutomationLane>();
  lane->id = k.ctx.store().ids().lane();
  lane->param = doc::ParamRef::track(doc::ParamKind::TrackVolume, k.id("Bass"));
  lane->points = {point(0, 0.0f), point(4 * kPpq, -6.0f)};
  k.open();
  CHECK(k.strip("Bass").automatedMask() == 0u);
  REQUIRE(k.ctx.store().dispatch(doc::AddAutomationLane{k.id("Bass"), lane}).ok());
  k.d.advance(0.1);
  MixerStrip& s = k.strip("Bass");
  CHECK(s.automatedMask() == 1u);
  CHECK(s.overriddenMask() == 0u);
  CHECK(k.strip("Keys").automatedMask() == 0u);
  const Vec2 cap = centre(s.fader()->thumbRect());
  k.d.drag(cap, {cap.x, cap.y + 6.0f});
  k.d.advance(0.1);
  CHECK(s.overriddenMask() == 1u);
  CHECK(k.header("Bass").overriddenMask() == 1u);
  k.ctx.reenableAutomation();
  k.d.advance(0.1);
  CHECK(s.overriddenMask() == 0u);
}

TEST_CASE("VS.34 mixer: a group's tracks with their group at the left, folded or not in the arrangement; its name leads out") {
  Desk k;
  k.few();
  k.open();
  CHECK_FALSE(k.w->bar().group().visible());
  k.arr->toggleFold(k.id("Drums"));
  k.d.advance(0.1);
  CHECK(k.arr->header(k.id("Kick")) == nullptr);
  k.d.doubleClick(centre(k.place("Drums")));
  k.d.advance(0.1);
  CHECK(k.names() == "Kick Snare Hats");
  CHECK(k.drawn() == "Kick Snare Hats");
  CHECK(k.selected() == "Drums");
  REQUIRE(k.w->bar().group().visible());
  CHECK(k.place("Drums").x < k.place("Kick").x);
  // The group's own volume, and one of a track the arrangement has no row of.
  Vec2 cap = centre(k.strip("Drums").fader()->thumbRect());
  k.d.drag(cap, {cap.x, cap.y + 5.0f});
  CHECK(k.in("Drums").mixer.volumeDb < -1.0f);
  cap = centre(k.strip("Kick").fader()->thumbRect());
  k.d.drag(cap, {cap.x, cap.y + 5.0f});
  CHECK(k.in("Kick").mixer.volumeDb < -1.0f);
  CHECK(k.in("Snare").mixer.volumeDb == 0.0f);
  CHECK(k.selected() == "Drums");
  CHECK(k.drawn() == "Kick Snare Hats");
  // Its member alone, by the name; the group's name: all of them again, and then out.
  k.pick("Kick");
  CHECK(k.drawn() == "Kick");
  CHECK(k.names() == "Kick Snare Hats");
  k.pick("Drums");
  CHECK(k.drawn() == "Kick Snare Hats");
  k.pick("Drums");
  CHECK(k.drawn() == "Drums Bass Keys");
  CHECK_FALSE(k.w->bar().group().visible());
  CHECK(k.w->bar().strip(k.id("Kick")) == nullptr);
  // The master's name: everything.
  k.pick("Bass");
  CHECK(k.drawn() == "Bass");
  k.pick("Master");
  CHECK(k.selected() == "Master");
  CHECK(k.drawn() == "Drums Bass Keys");
  // Without Follow the names pick for themselves; the selection stays.
  k.d.click(centre(k.w->followToggle().rect()));
  k.d.doubleClick(centre(k.place("Drums")));
  k.d.advance(0.1);
  CHECK(k.drawn() == "Kick Snare Hats");
  CHECK(k.selected() == "Master");
  k.pick("Snare");
  CHECK(k.drawn() == "Snare");
  k.pick("Drums");
  CHECK(k.names() == "Kick Snare Hats");
  k.pick("Master");
  CHECK(k.drawn() == "Drums Bass Keys");
}

TEST_CASE("VS.34 mixer: a track that goes while its fader is held takes no other one with it") {
  Desk k;
  k.few();
  k.open();
  const Vec2 cap = centre(k.strip("Bass").fader()->thumbRect());
  const doc::TrackId bass = k.id("Bass");
  k.d.down(cap);
  k.d.move({cap.x, cap.y + 4.0f});
  CHECK(k.in("Bass").mixer.volumeDb < -0.5f);
  SUBCASE("it is deleted") {
    REQUIRE(k.ctx.store().dispatch(doc::RemoveTrack{bass}).ok());
    k.port.list.erase(std::remove_if(k.port.list.begin(), k.port.list.end(), [&](const VisualizerSource& s) { return s.track == bass; }), k.port.list.end());
    k.w->refresh();
    k.d.move({cap.x, cap.y + 7.0f});
    k.d.advance(0.1);
    CHECK(k.w->bar().strip(bass) == nullptr);
    k.d.move({cap.x, cap.y + 9.0f});
    k.d.up({cap.x, cap.y + 9.0f});
    k.d.advance(0.1);
    CHECK(k.names() == "Drums Keys");
    CHECK(k.d.tree().captured() == nullptr);
  }
  SUBCASE("it is no longer shown") {
    k.ctx.setSelectedTrack(k.id("Drums"));  // (waits for the hand: visualizer_follow.cpp)
    k.d.move({cap.x, cap.y + 7.0f});
    k.d.advance(0.1);
    const float held = k.in("Bass").mixer.volumeDb;
    k.d.move({cap.x, cap.y + 9.0f});
    CHECK(k.in("Bass").mixer.volumeDb < held);
    k.d.up({cap.x, cap.y + 9.0f});
    k.d.advance(0.1);
    CHECK(k.names() == "Kick Snare Hats");
  }
  SUBCASE("Ctrl+Z under the hand") {
    const size_t before = k.history();
    (void)k.d.press("Ctrl+Z");
    k.d.move({cap.x, cap.y + 7.0f});
    k.d.up({cap.x, cap.y + 7.0f});
    k.d.advance(0.1);
    CHECK(k.in("Bass").mixer.volumeDb < -0.5f);
    CHECK(k.history() == before + 1);
    CHECK(k.d.press("Ctrl+Z") == KeyResult::Action);
    CHECK(k.in("Bass").mixer.volumeDb == 0.0f);
  }
  for (const char* other : {"Drums", "Kick", "Snare", "Hats", "Keys", "Master"}) CHECK_MESSAGE(k.in(other).mixer.volumeDb == 0.0f, other);
  // Everything works on.
  const Vec2 keys = k.names() == "Kick Snare Hats" ? centre(k.strip("Hats").fader()->thumbRect()) : centre(k.strip("Keys").fader()->thumbRect());
  const size_t h = k.history();
  k.d.drag(keys, {keys.x, keys.y + 5.0f});
  CHECK(k.history() == h + 1);
}

TEST_CASE("VS.34 mixer: soloing from strip to strip: the picture shows who is soloed, the strips stay") {
  Desk k;
  k.few();
  k.open();
  k.d.click(centre(k.strip("Bass").solo()->rect()));
  k.d.advance(0.1);
  CHECK(k.in("Bass").mixer.solo);
  CHECK(k.header("Bass").solo()->on());
  CHECK(k.drawn() == "Bass");
  CHECK(k.names() == "Drums Bass Keys");
  CHECK(k.w->legend().items()[0].out);
  CHECK_FALSE(k.w->legend().items()[1].out);
  k.d.click(centre(k.strip("Keys").solo()->rect()));
  k.d.advance(0.1);
  CHECK_FALSE(k.in("Bass").mixer.solo);
  CHECK(k.drawn() == "Keys");
  k.d.click(centre(k.strip("Bass").solo()->rect()), mod::kCtrl);
  k.d.advance(0.1);
  CHECK(k.drawn() == "Bass Keys");
  k.d.click(centre(k.strip("Bass").solo()->rect()), mod::kCtrl);
  k.d.click(centre(k.strip("Keys").solo()->rect()), mod::kCtrl);
  k.d.advance(0.1);
  CHECK(k.drawn() == "Drums Bass Keys");
  CHECK(k.selected() == "");
  // Inside an opened group, too: who is heard is who is seen, the strips stay, and with the end of the solo the group is there again.
  for (const bool follows : {true, false}) {
    CAPTURE(follows);
    if (k.w->followToggle().on() != follows) k.d.click(centre(k.w->followToggle().rect()));
    k.d.advance(0.5);  // (no double-click with the last one)
    k.d.doubleClick(centre(k.place("Drums")));
    k.d.advance(0.1);
    REQUIRE(k.drawn() == "Kick Snare Hats");
    k.d.click(centre(k.strip("Snare").solo()->rect()));
    k.d.advance(0.1);
    CHECK(k.drawn() == "Snare");
    CHECK(k.names() == "Kick Snare Hats");
    CHECK(k.w->legend().items()[0].out);
    CHECK_FALSE(k.w->legend().items()[1].out);
    CHECK(k.w->legend().items()[2].out);
    CHECK(k.w->bar().group().visible());
    k.d.click(centre(k.strip("Hats").solo()->rect()), mod::kCtrl);
    k.d.advance(0.1);
    CHECK(k.drawn() == "Snare Hats");
    k.d.click(centre(k.strip("Kick").solo()->rect()));  // (alone)
    k.d.advance(0.1);
    CHECK(k.drawn() == "Kick");
    CHECK(k.names() == "Kick Snare Hats");
    // One of the others looked at alone, by its name; and back.
    k.pick("Hats");
    CHECK(k.drawn() == "Hats");
    k.d.advance(0.5);
    k.pick("Hats");
    CHECK(k.drawn() == "Kick");
    k.d.click(centre(k.strip("Kick").solo()->rect()));
    k.d.advance(0.1);
    CHECK(k.drawn() == "Kick Snare Hats");
    CHECK(k.selected() == (follows ? "Drums" : "Master"));
    k.pick("Master");
    CHECK(k.drawn() == "Drums Bass Keys");
  }
  k.d.click(centre(k.w->followToggle().rect()));
  k.d.advance(0.5);
  // One group: what is in it, under its own strip; its S ends it.
  k.d.click(centre(k.strip("Drums").solo()->rect()));
  k.d.advance(0.1);
  CHECK(k.names() == "Kick Snare Hats");
  k.d.click(centre(k.strip("Drums").solo()->rect()));
  k.d.advance(0.1);
  CHECK(k.names() == "Drums Bass Keys");
}

TEST_CASE("VS.34 mixer: a solo changes nobody's colour, not of tracks that share one either: who is out of the picture has a name beside the others") {
  Desk k;
  k.few();
  k.track("Bass 2", 0x4BB416), k.track("Bass 3", 0x4BB416);
  k.open();
  const auto colour = [&](const std::string& name) {
    for (const Legend::Item& i : k.w->legend().items())
      if (i.name == name) return i.colour;
    FAIL("no name " << name);
    return Oklch{};
  };
  const std::vector<std::string> all = {"Drums", "Bass", "Keys", "Bass 2", "Bass 3"};
  std::vector<Oklch> was;
  for (const std::string& n : all) was.push_back(colour(n));
  CHECK_FALSE(was[1] == was[3]);
  for (const std::string& n : all) {
    CAPTURE(n);
    k.d.click(centre(k.strip(n).solo()->rect()));
    k.d.advance(0.1);
    if (n == "Drums") {  // (a group: its tracks are listed)
      k.d.click(centre(k.strip(n).solo()->rect()));
      k.d.advance(0.1);
      continue;
    }
    REQUIRE(k.drawn() == n);
    for (size_t i = 0; i < all.size(); ++i) CHECK(colour(all[i]) == was[i]);
  }
}

TEST_CASE("VS.34 mixer: the button Mixer leaves the names alone, and is remembered") {
  Desk k;
  k.few();
  k.open();
  const int32_t high = k.w->bar().rect().h;
  CHECK(high == 64);
  CHECK(k.w->bar().rect().y >= k.w->print().rect().bottom());
  CHECK(k.w->bar().rect().bottom() <= k.w->rect().bottom());
  k.d.click(centre(k.w->mixerToggle().rect()));
  k.d.advance(0.1);
  CHECK_FALSE(k.ctx.viewPrefs().visualizerMixer);
  CHECK(k.w->bar().strip(k.id("Bass")) == nullptr);
  CHECK(k.w->bar().rect().h == static_cast<int32_t>(Legend::kRowH));
  CHECK(k.names() == "Drums Bass Keys");
  k.pick("Bass");
  CHECK(k.drawn() == "Bass");
  k.pick("Bass");
  CHECK(k.drawn() == "Drums Bass Keys");
  toggleVisualizer(k.shell->overlay(), k.ctx);
  k.d.advance(0.1);
  toggleVisualizer(k.shell->overlay(), k.ctx);
  k.w = findVisualizer(k.shell->overlay());
  REQUIRE(k.w != nullptr);
  k.d.advance(0.1);
  CHECK_FALSE(k.w->mixerToggle().on());
  CHECK_FALSE(k.w->bar().mixing());
  k.d.click(centre(k.w->mixerToggle().rect()));
  k.d.advance(0.1);
  CHECK(k.ctx.viewPrefs().visualizerMixer);
  CHECK(k.w->bar().strip(k.id("Bass")) != nullptr);
}

TEST_CASE("VS.34 mixer: its edge makes it higher, as far as the pictures have room; it is remembered, and a double click takes it back") {
  Desk k;
  k.few();
  k.open();
  const auto pull = [&](float by) {
    const Vec2 at = centre(k.w->barEdge().rect());
    k.d.drag(at, {at.x, at.y + by});
    k.d.advance(0.1);
  };
  const auto bar = [&] { return k.w->bar().rect(); };
  const int32_t low = bar().bottom(), picture = k.w->print().rect().h, fader = k.strip("Bass").fader()->rect().h;
  REQUIRE(bar().h == 64);
  // 8 px to take hold of, half of them over the border and half under it.
  const IRect grab = k.w->barEdge().rect();
  CHECK(grab.h == 8);
  CHECK(grab.y == k.w->print().rect().bottom() - 2);
  CHECK(grab.bottom() == bar().y + 2);
  for (const int32_t y : {grab.y, grab.bottom() - 1})
    for (const int32_t x : {grab.x + 2, grab.x + grab.w / 2, grab.right() - 3}) {
      const Vec2 p{static_cast<float>(x) + 0.5f, static_cast<float>(y) + 0.5f};
      CHECK(k.d.tree().hitTest(p) == &k.w->barEdge());
      k.d.move(p);
      CHECK(k.d.tree().cursor() == Cursor::ResizeNS);
    }
  const size_t before = k.history();
  pull(-40.0f);
  CHECK(bar().h == 104);
  CHECK(bar().bottom() == low);
  CHECK(k.w->print().rect().h == picture - 40);
  CHECK(k.strip("Bass").fader()->rect().h == fader + 40);
  CHECK(k.strip("Master").meter()->rect().bottom() <= bar().bottom());
  CHECK(k.ctx.viewPrefs().visualizerMixerH == 104);
  CHECK(k.history() == before);  // (no edit)
  // The hand moves and lets go between two frames.
  const Vec2 at = centre(k.w->barEdge().rect());
  k.d.down(at), k.d.move({at.x, at.y + 10.0f}), k.d.move({at.x, at.y - 16.0f}), k.d.up({at.x, at.y - 16.0f});
  k.d.advance(0.1);
  CHECK(bar().h == 120);
  CHECK(k.ctx.viewPrefs().visualizerMixerH == 120);
  // Esc in a drag: as it was, and what the hand does until it is off does nothing more. The tool and what is seen stay.
  const Vec2 hold = centre(k.w->barEdge().rect());
  k.d.down(hold), k.d.move({hold.x, hold.y + 30.0f});
  k.d.advance(0.1);
  CHECK(bar().h == 90);
  k.w->tools().setMode(PlotMode::EqBrush);
  k.d.press("Escape");
  k.d.move({hold.x, hold.y + 40.0f}), k.d.up({hold.x, hold.y + 40.0f});
  k.d.advance(0.1);
  CHECK(bar().h == 120);
  CHECK(k.ctx.viewPrefs().visualizerMixerH == 120);
  CHECK(k.w->tools().mode() == PlotMode::EqBrush);
  k.w->tools().setMode(PlotMode::Find);
  // Not lower than its controls are, and not higher than 140.
  pull(-300.0f);
  CHECK(bar().h == 140);
  pull(300.0f);
  CHECK(bar().h == 64);
  // In a lower window the pictures have their room first; what the hand did not get is not kept.
  k.size(1400.0f, 380.0f);
  const int32_t print = k.w->print().rect().h;
  pull(-300.0f);
  const int32_t got = bar().h;
  CAPTURE(got);
  CHECK(got > 64);
  CHECK(got < 140);
  CHECK(k.w->print().rect().h < print);
  CHECK(k.ctx.viewPrefs().visualizerMixerH == got);
  k.size(1400.0f, 460.0f);
  CHECK(bar().h == got);
  // In one line there is nothing to pull, and it is as high as it was when there is room again.
  k.size(1400.0f, 280.0f);
  CHECK(bar().h == 22);
  CHECK_FALSE(k.w->barEdge().visible());
  k.size(1400.0f, 460.0f);
  CHECK(bar().h == got);
  CHECK(k.w->barEdge().visible());
  // The next time as well. A double click: as it comes.
  toggleVisualizer(k.shell->overlay(), k.ctx);
  k.d.advance(0.1);
  toggleVisualizer(k.shell->overlay(), k.ctx);
  k.w = findVisualizer(k.shell->overlay());
  REQUIRE(k.w != nullptr);
  k.d.advance(0.1);
  CHECK(bar().h == got);
  const Vec2 edge = centre(k.w->barEdge().rect());
  k.d.click(edge);
  CHECK(bar().h == got);
  k.d.down(edge, PointerButton::Left, mod::kNone, 2);
  k.d.up(edge, PointerButton::Left, mod::kNone, 2);
  k.d.advance(0.1);
  CHECK(bar().h == 64);
  CHECK(k.ctx.viewPrefs().visualizerMixerH == 64);
  // Without the mixer there is none.
  k.d.click(centre(k.w->mixerToggle().rect()));
  k.d.advance(0.1);
  CHECK_FALSE(k.w->barEdge().visible());
}

TEST_CASE("VS.34 mixer: every size of the window and thirty tracks: the strips are in it, scroll, and do not lie over each other") {
  Desk k(1400, 1100);
  k.few();
  for (int i = 0; i < 27; ++i) k.track("Track " + std::to_string(i + 1), 0x4BB416);
  k.open();
  for (const float high : {252.0f, 300.0f, 460.0f})
    for (const float width : {380.0f, 520.0f, 700.0f, 1400.0f}) {
      CAPTURE(high);
      CAPTURE(width);
      k.size(width, high);
      const IRect bar = k.w->bar().rect(), all = k.w->rect(), between = k.w->bar().scroller().rect();
      CHECK(bar.bottom() <= all.bottom());
      CHECK(bar.right() <= all.right() - 14);  // the corner that sizes the window
      CHECK(k.w->print().rect().bottom() <= bar.y);
      CHECK(k.w->print().rect().h >= 100);
      CHECK(k.strip("Master").rect().x >= between.right());
      CHECK(k.strip("Master").rect().right() <= bar.right());
      CHECK(between.w > 40);
      k.w->bar().scroller().scrollTo(0, 0);
      k.d.tree().layoutNow();
      int32_t at = between.x;
      for (const Legend::Item& i : k.w->legend().items()) {
        const MixerStrip& s = *k.w->bar().strip(i.track);
        CHECK(s.rect().x == at);
        at = s.rect().right();
        for (const Widget* c : {static_cast<const Widget*>(s.volume()), static_cast<const Widget*>(s.solo()), static_cast<const Widget*>(s.meter()), static_cast<const Widget*>(s.activator())}) {
          CHECK(c->visible());
          CHECK(intersect(c->rect(), s.nameRect()).empty());
          CHECK(c->rect().bottom() <= bar.bottom());
          CHECK(c->rect().right() <= s.rect().right());
        }
      }
      // The wheel over the names goes along them, to the last one.
      REQUIRE(at > between.right());
      const Vec2 name = {static_cast<float>(between.x + 8), static_cast<float>(between.y + 6)};
      k.d.wheel(name, -100.0f);
      k.d.advance(0.3);
      CHECK(k.w->bar().strip(k.id("Track 27"))->rect().right() <= between.right());
    }
}

TEST_CASE("VS.34 mixer: the meters are read with the mixer's, once for all, and only while the window is there") {
  struct Counted final : MeterSource {
    bool live() const noexcept override { return true; }
    void read(std::span<const doc::TrackId> ids, std::span<MeterLevels> out) noexcept override {
      ++reads, last.assign(ids.begin(), ids.end());
      for (MeterLevels& l : out) l.rmsDb[0] = l.rmsDb[1] = -10.0f, l.peakDb[0] = l.peakDb[1] = -3.0f;
    }
    uint64_t reads = 0;
    std::vector<doc::TrackId> last;
  } source;
  Desk k;
  k.few();
  ViewPrefs p = k.ctx.viewPrefs();
  p.readoutHz = 30;
  k.ctx.setViewPrefs(p);
  setMeterSource(k.ctx, &source);
  k.d.advance(0.5);
  const size_t headers = source.last.size();
  k.open();
  k.d.advance(0.3);
  CHECK(source.last.size() == headers + 4);  // Drums, Bass, Keys, the master
  CHECK(k.strip("Bass").meter()->levels().rmsDb[0] == -10.0f);
  const uint64_t before = source.reads;
  k.d.advance(1.0);
  CHECK(source.reads - before <= 32);
  // Only the names: none of these.
  k.d.click(centre(k.w->mixerToggle().rect()));
  k.d.advance(0.3);
  CHECK(source.last.size() == headers);
  k.d.click(centre(k.w->mixerToggle().rect()));
  k.d.advance(0.3);
  CHECK(source.last.size() == headers + 4);
  toggleVisualizer(k.shell->overlay(), k.ctx);
  k.d.advance(0.3);
  CHECK(source.last.size() == headers);
  setMeterSource(k.ctx, &k.meters);
}

TEST_CASE("VS.34 mixer: where there is no mixer the names stand alone, and there is no button") {
  vtest::Stage s;
  s.track("Bass", 0x4BB416), s.track("Keys", 0x8499F0);
  VisualizerWindow& w = s.open();
  s.d.advance(0.1);
  CHECK_FALSE(w.bar().mixing());
  CHECK_FALSE(w.mixerToggle().visible());
  CHECK(w.legend().items().size() == 2);
  s.d.click(centre(w.legend().itemRect(1)));
  s.d.advance(0.1);
  CHECK(w.drawn() == std::vector<uint32_t>{1});
}

// Leaves visualizer_mixer_*.png in the test's working directory for a person to look at.
TEST_CASE("VS.34 mixer pictures" * doctest::test_suite("slow")) {
  static constexpr struct {
    const char *name, *plays;
    uint32_t rgb;
    float level, volume;
  } kSong[] = {{"Bass", "Bass", 0x4BB416, -14.0f, -4.5f}, {"Pad", "Pad", 0x8499F0, -26.0f, -9.0f}, {"Keys", "Keys", 0x18ADC4, -22.0f, -7.2f}, {"Lead", "Lead", 0xE0B32A, -19.0f, -3.0f},
               {"Vocal", "Vocal", 0xE86CC4, -16.0f, -1.5f}, {"Texture", "Texture", 0xC4C4C4, -34.0f, -14.0f}, {"Sub", "Bass", 0x2F7D0E, -20.0f, -6.0f}, {"Pluck", "Keys", 0x35C9A4, -28.0f, -8.0f},
               {"Strings", "Pad", 0xB08CF5, -30.0f, -12.0f}, {"Choir", "Vocal", 0xF39AD6, -27.0f, -10.0f}, {"Bells", "Lead", 0xF0D27A, -31.0f, -13.0f}, {"Noise", "Texture", 0x8F9AA5, -38.0f, -20.0f},
               {"Keys left hand", "Keys", 0xD2703C, -24.0f, -6.0f}};
  Desk k;
  REQUIRE(k.d.enableGpu().ok());
  const auto volume = [&](const char* name, float db) { REQUIRE(k.ctx.store().dispatch(doc::SetTrackVolume{k.id(name), db}).ok()); };
  MeterLevels all;
  all.rmsDb[0] = all.rmsDb[1] = -10.0f, all.peakDb[0] = all.peakDb[1] = -2.0f;
  k.meters.set(k.id("Master"), all);
  const doc::TrackId drums = k.track("Drums", 0xEF7B7B, "Kick", {}, doc::TrackKind::Group, -11.0f);
  k.track("Kick", 0xEF7B7B, "Kick", drums, doc::TrackKind::Audio, -12.0f), k.track("Snare", 0xF0A35E, "Snare", drums, doc::TrackKind::Audio, -17.0f);
  k.track("Hats", 0x8499F0, "Hats", drums, doc::TrackKind::Audio, -30.0f);
  volume("Drums", -2.0f), volume("Hats", -11.0f);
  k.track(kSong[0].name, kSong[0].rgb, kSong[0].plays, {}, doc::TrackKind::Audio, kSong[0].level);
  volume("Bass", kSong[0].volume);
  k.open(1240.0f);
  k.save("few");
  for (size_t i = 1; i < std::size(kSong); ++i) {
    k.track(kSong[i].name, kSong[i].rgb, kSong[i].plays, {}, doc::TrackKind::Audio, kSong[i].level);
    volume(kSong[i].name, kSong[i].volume);
  }
  k.w->refresh();
  k.d.advance(0.1);
  k.save("song");
  k.d.doubleClick(centre(k.place("Drums")));
  k.d.advance(0.1);
  k.save("group");
  k.d.click(centre(k.strip("Snare").solo()->rect()));
  k.d.advance(0.1);
  k.save("solo");
  k.d.click(centre(k.strip("Snare").solo()->rect()));
  k.pick("Master");
  k.d.click(centre(k.w->mixerToggle().rect()));
  k.d.advance(0.1);
  k.save("names");
  k.d.click(centre(k.w->mixerToggle().rect()));
  k.size(1240.0f, 300.0f);
  k.save("low");
  k.size(420.0f, 460.0f);
  k.save("narrow");
  k.d.resize(1400, 1100, 1.5f);
  k.w->setGeometry({0.0f, 240.0f, 800.0f, 440.0f});
  k.w->parent()->invalidateArrange();
  k.d.tree().layoutNow();
  k.d.advance(0.1);
  k.save("scale");
}
