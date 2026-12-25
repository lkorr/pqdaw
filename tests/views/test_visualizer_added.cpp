// VS.52: hearing only what the effects add (src/views/src/visualizer/visualizer_added.cpp, added_sign.h), in the real shell with the real mixer
// and by real clicks and keys: the S of Added in the highlight's card and in the mixer bar, one or the other with the tracks' solos, the
// sign in the title bar, "Show only soloed", and all that ends it. What is heard: tests/app/test_visualizer_added.cpp.
// "VS.52 added pictures" (slow) leaves visualizer_added_*.png in the test's working directory for a person to look at.

#include <doctest/doctest.h>

#include <cmath>
#include <initializer_list>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "../../src/views/src/mixer/internal.h"
#include "../../src/views/src/visualizer/visualizer_window.h"
#include "pq/document/commands.h"
#include "pq/ui/image.h"
#include "pq/ui/overlay.h"
#include "pq/ui/test_driver.h"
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

constexpr auto kBeat = static_cast<double>(kPpq);

dsp::SourceColumn tone(float hz, float db) {
  dsp::SourceColumn c;
  const auto row = static_cast<uint32_t>(dsp::sourceRowOf(hz));
  c.power[row] = std::pow(10.0f, 0.1f * db);
  c.width[row / dsp::SourceColumn::kWidthRows] = 0.2f;
  c.frames = 512.0;
  c.silent = false;
  return c;
}

// Drums (Kick, Snare), Bass and Pad, a tone at 500 Hz each over 16 beats, the chains of Drums and of the master, After on.
struct Desk {
  FakeTransport transport;
  ViewContext ctx{transport};
  FixedMeterSource meters;
  vtest::TestVisualizerPort port;
  TestDriver d;
  std::unique_ptr<Shell> shell;
  VisualizerWindow* w = nullptr;

  explicit Desk(float width = 1400.0f, float height = 640.0f) : d(1400, 1100) {
    ctx.newProject();
    std::vector<doc::TrackId> old;
    for (const doc::TrackPtr& t : ctx.doc()->tracks) old.push_back(t->id);
    ctx.setVisualizerPort(&port);
    ViewPrefs p = ctx.viewPrefs();
    p.visualizerFollow = false, p.visualizerFindRegion = true, p.visualizerStereo = false;
    p.visualizerX = 0.0f, p.visualizerY = 440.0f, p.visualizerW = width, p.visualizerH = height;
    ctx.setViewPrefs(p);
    auto s = Shell::create(d.tree(), ctx);
    REQUIRE_MESSAGE(s.ok(), (s.ok() ? "" : s.error().message));
    shell = std::move(*s);
    setMeterSource(ctx, &meters);  // (the shell's one MixerController; the mixer view itself is shelved, SV.1)
    ctx.setDetailVisible(false);
    for (const doc::TrackId t : old) REQUIRE(ctx.store().dispatch(doc::RemoveTrack{t}).ok());
    const doc::TrackId drums = track("Drums", 0xEF7B7B, -24.0f, doc::TrackKind::Group);
    track("Kick", 0xEF7B7B, -26.0f, doc::TrackKind::Audio, drums), track("Snare", 0xE0B32A, -28.0f, doc::TrackKind::Audio, drums);
    track("Bass", 0x4BB416, -20.0f), track("Pad", 0x8499F0, -23.0f);
    chain(master(), {"Drums", "Bass", "Pad"}, 20), chain(drums, {"Kick", "Snare"}, 30);
    d.tree().layoutNow();
    toggleVisualizer(shell->overlay(), ctx);
    w = findVisualizer(shell->overlay());
    REQUIRE(w != nullptr);
    d.tree().layoutNow();
    w->setSound(VisualizerWindow::Sound::After, true);
    w->print().setTimeView(0.0, static_cast<double>(w->print().plotRect().w) / (4.0 * static_cast<double>(kTicksPerWhole)));
    d.advance(0.1);
  }
  ~Desk() {
    setMeterSource(ctx, nullptr);
    d.tree().setRoot(std::make_unique<Widget>());
  }

  doc::TrackId master() const { return ctx.doc()->master->id; }
  void write(uint32_t source, const dsp::SourceColumn& c) { port.store.write(source, 0.0, 16.0 * kBeat, 1, c), port.store.flush(source); }
  doc::TrackId track(const std::string& name, uint32_t rgb, float db, doc::TrackKind kind = doc::TrackKind::Audio, doc::TrackId parent = {}) {
    doc::Track t = doc::makeTrack(ctx.store().ids().track(), kind, name);
    t.colour = doc::Colour{rgb};
    const doc::TrackId id = t.id;
    REQUIRE(ctx.store().dispatch(doc::AddTrack{std::make_shared<const doc::Track>(std::move(t)), parent}).ok());
    VisualizerSource s;
    s.source = static_cast<uint32_t>(port.list.size());
    s.track = id, s.parent = parent, s.name = name, s.rgb = rgb, s.revision = 1;
    s.group = kind == doc::TrackKind::Group;
    port.list.push_back(s);
    write(s.source, tone(500.0f, db));
    return id;
  }
  void chain(doc::TrackId of, std::initializer_list<const char*> members, uint32_t first) {
    VisualizerChain c;
    c.track = of;
    c.before = first, c.after = first + 1, c.gain = first + 2, c.added = first + 3;
    for (const char* m : members) c.members.push_back(port.byName(m)->source);
    write(c.before, tone(500.0f, -17.0f)), write(c.after, tone(500.0f, -16.0f)), write(c.added, tone(500.0f, -27.0f));
    dsp::SourceColumn gain;
    gain.power.fill(std::pow(10.0f, 0.1f * VisualizerChain::kGainDb)), gain.frames = 512.0;
    write(c.gain, gain);
    port.chains[of.value] = c;
  }

  HighlightReadout& card() const { return w->readout(); }
  void around() {
    const auto at = [&](double beat, float hz) { return Vec2{w->print().xOfTick(beat * kBeat), w->print().yOfRow(static_cast<double>(dsp::sourceRowOf(hz)))}; };
    d.drag(at(4.0, 300.0f), at(8.0, 900.0f), 6, mod::kShift);
    d.leave();
    d.advance(0.3);
  }
  IRect cardS(const std::string& name) const {
    for (size_t i = 0; i < card().rows().size(); ++i)
      if (card().rows()[i].name == name) return card().soloRect(i);
    FAIL("no row " << name);
    return {};
  }
  void click(const IRect& r) {
    REQUIRE_FALSE(r.empty());
    d.click(centre(r));
    d.advance(0.1);
  }
  void name(const char* n, bool open = false) {
    for (size_t i = 0; i < w->legend().items().size(); ++i)
      if (w->legend().items()[i].name == n) {
        const Vec2 p = centre(w->legend().itemRect(i));
        open ? d.doubleClick(p) : d.click(p);
        d.advance(0.1);
        return;
      }
    FAIL("no name " << n);
  }
  MixerStrip& strip(const char* n) const {
    MixerStrip* const s = w->bar().strip(port.list[static_cast<size_t>(source(n))].track);
    REQUIRE(s != nullptr);
    return *s;
  }
  int source(const char* n) const {
    for (size_t i = 0; i < port.list.size(); ++i)
      if (port.list[i].name == n) return static_cast<int>(i);
    FAIL("no track " << n);
    return 0;
  }
  IRect stripS() const { return w->bar().addedSolo().rect(); }
  void showToo(bool on) {
    ViewPrefs p = ctx.viewPrefs();
    p.visualizerSoloShows = on;
    ctx.setViewPrefs(p);
  }
  std::string soloed() const {
    std::string out;
    doc::forEachTrack(*ctx.doc(), [&](const doc::Track& t, const doc::Track*) { if (ctx.soloHeard(t)) out += (out.empty() ? "" : " ") + t.name; });
    return out;
  }
  // What the picture is of.
  std::string drawn() const {
    std::string out;
    for (const uint32_t i : w->drawn()) out += (out.empty() ? "" : " ") + port.list[i].name;
    return out.empty() ? "Added" : out;
  }
  // The port, the sign and the strip's S say the same.
  bool heard() const {
    const bool on = port.addedAlone.valid();
    CHECK(w->addedSign().visible() == on);
    CHECK(w->bar().addedSolo().on() == on);
    return on;
  }
};

const std::string kAll = "Drums Bass Pad";

}  // namespace

TEST_CASE("VS.52 added: the card's S: on, off, and one or the other with the tracks'; no edit, and the pictures stay") {
  Desk k;
  CHECK_FALSE(k.heard());
  k.around();
  const size_t steps = k.ctx.store().history().cursor();
  k.d.move(centre(k.cardS("Added")));
  CHECK(std::string(k.card().info().title) == kAddedSoloTitle);
  k.click(k.cardS("Added"));
  CHECK(k.port.addedAlone == k.master());
  CHECK(k.heard());
  CHECK(k.w->addedSign().text() == "Only what " + k.ctx.doc()->master->name + " adds is heard");
  CHECK(k.soloed().empty());
  CHECK(k.drawn() == kAll);
  k.click(k.cardS("Added"));
  CHECK_FALSE(k.heard());
  // A track's ends it, and the other way round.
  k.click(k.cardS("Added"));
  k.click(k.cardS("Bass"));
  CHECK_FALSE(k.heard());
  CHECK(k.soloed() == "Bass");
  k.click(k.cardS("Added"));
  CHECK(k.heard());
  CHECK(k.soloed().empty());
  CHECK(k.ctx.store().history().cursor() == steps);
}

TEST_CASE("VS.52 added: from the card it ends with the highlight; from the strip it does not") {
  Desk k;
  k.around();
  k.click(k.cardS("Added"));
  REQUIRE(k.heard());
  k.d.press("Escape");
  k.d.advance(0.1);
  CHECK_FALSE(k.card().tool(HighlightReadout::On::Song).has());
  CHECK_FALSE(k.heard());
  k.click(k.stripS());
  CHECK(k.heard());
  k.around();
  k.d.press("Escape");
  k.d.advance(0.1);
  CHECK(k.heard());
  k.click(k.stripS());
  CHECK_FALSE(k.heard());
}

TEST_CASE("VS.52 added: the strip's S is where the tracks have theirs, only while Added and the mixer are there") {
  Desk k;
  const IRect s = k.stripS(), bass = k.strip("Bass").solo()->rect();
  CHECK(k.w->bar().addedSolo().visible());
  CHECK(s.y == bass.y);
  CHECK(s.w == bass.w);
  CHECK(s.h == bass.h);
  CHECK(s.x - bass.x == 2 * (bass.x - k.strip("Drums").solo()->rect().x));  // (Drums, Bass, Pad, Added)
  k.w->setSound(VisualizerWindow::Sound::After, false);
  k.d.advance(0.1);
  CHECK_FALSE(k.w->bar().addedSolo().visible());
  k.w->setSound(VisualizerWindow::Sound::After, true);
  k.w->bar().setMixing(false);
  k.d.advance(0.1);
  CHECK_FALSE(k.w->bar().addedSolo().visible());
}

TEST_CASE("VS.52 added: the strip's S is in sight and works in a low window, and in the smallest one there is, whatever is shown") {
  float width = 1400.0f, height = 250.0f;
  bool group = false;
  SUBCASE("low and wide: one line to a strip") {}
  SUBCASE("the smallest") { width = height = 1.0f; }
  SUBCASE("the smallest, in a group") { width = height = 1.0f, group = true; }
  SUBCASE("narrow, but high: whole strips") { width = 1.0f, height = 640.0f; }
  Desk k(width, height);
  if (width < 2.0f) CHECK(k.w->rect().w == static_cast<int32_t>(VisualizerWindow::kMinW));
  if (group) {
    k.name("Drums", true);
    REQUIRE(k.w->bar().strip(k.port.list[static_cast<size_t>(k.source("Kick"))].track) != nullptr);
  }
  const auto inSight = [&] {
    const IRect s = k.stripS();
    return k.w->bar().addedSolo().visible() && !s.empty() && intersect(s, k.w->bar().scroller().rect()) == s && intersect(s, k.w->rect()) == s;
  };
  REQUIRE(k.w->bar().addedSolo().visible());
  CHECK(inSight());
  MixerStrip& beside = k.strip(group ? "Kick" : "Drums");
  CHECK((beside.rect().h < 40) == (height < 600.0f));  // (one line, or whole strips)
  CHECK(k.stripS().y == beside.solo()->rect().y);
  CHECK(k.stripS().h == beside.solo()->rect().h);
  CHECK(intersect(k.stripS(), beside.rect()).empty());
  k.click(k.stripS());
  CHECK(k.heard());
  CHECK(k.port.addedAlone == (group ? k.port.list[static_cast<size_t>(k.source("Drums"))].track : k.master()));
  CHECK(inSight());
  // The sign is whole, and in the title bar.
  const IRect sign = k.w->addedSign().rect();
  CHECK(sign.w == k.w->addedSign().width());
  CHECK(intersect(sign, k.w->rect()) == sign);
  if (height < 2.0f) {  // the card has room for the loudest one and "others": the one that is heard has its row all the same
    k.around();
    k.click(k.cardS("Added"));
    CHECK_FALSE(k.heard());
    k.click(k.stripS());
    CHECK(k.heard());
  }
  k.click(k.stripS());
  CHECK_FALSE(k.heard());
}

TEST_CASE("VS.52 added: the sign is in the title bar, and a click on it ends it") {
  Desk k;
  k.click(k.stripS());
  REQUIRE(k.heard());
  const IRect r = k.w->addedSign().rect(), title{k.w->rect().x, k.w->rect().y, k.w->rect().w, k.w->print().rect().y - k.w->rect().y};
  CHECK(r.y >= title.y);
  CHECK(r.right() < k.w->closeButton().rect().x);
  CHECK(r.bottom() <= k.w->closeButton().rect().bottom() + 6);
  CHECK(r.w >= k.w->addedSign().width() - 1);
  const IRect was = k.w->rect();
  k.click(r);
  CHECK_FALSE(k.heard());
  CHECK(k.ctx.status() == "The whole mix is heard again");
  CHECK(k.w->rect() == was);
}

TEST_CASE("VS.52 added: what ends it") {
  Desk k;
  k.click(k.stripS());
  REQUIRE(k.heard());
  SUBCASE("After is switched off") {
    k.w->setSound(VisualizerWindow::Sound::After, false);
    k.d.advance(0.1);
    CHECK_FALSE(k.heard());
  }
  SUBCASE("another group is shown") {
    k.name("Drums", true);
    CHECK(k.drawn() == "Kick Snare");
    CHECK_FALSE(k.heard());
    k.click(k.stripS());
    CHECK(k.port.addedAlone == k.port.byName("Drums")->track);
    CHECK(k.w->addedSign().text() == "Only what Drums adds is heard");
  }
  SUBCASE("a track is soloed in the mixer") {
    k.click(k.strip("Bass").solo()->rect());
    CHECK(k.soloed() == "Bass");
    CHECK_FALSE(k.heard());
    CHECK(k.ctx.status().find("whole mix") == std::string::npos);
    // And with that solo on: what the effects add to it. Until it is let go.
    k.click(k.stripS());
    CHECK(k.heard());
    CHECK(k.soloed() == "Bass");
    k.click(k.strip("Bass").solo()->rect());
    CHECK_FALSE(k.heard());
  }
  SUBCASE("the window is closed") {
    toggleVisualizer(k.shell->overlay(), k.ctx);
    CHECK_FALSE(k.port.addedAlone.valid());
  }
  SUBCASE("another tab is shown, and this one again") {
    k.d.tree().setPresented(false);  // (as ProjectTab::park; the service's own end of it: tests/app/test_visualizer_added.cpp)
    k.port.look(false);
    k.d.advance(0.1);
    CHECK_FALSE(k.port.addedAlone.valid());
    k.d.tree().setPresented(true);
    k.port.look(true);
    k.port.changed();
    k.d.advance(0.3);
    CHECK_FALSE(k.heard());
  }
  SUBCASE("not a minimised application: one goes on listening") {
    k.d.tree().setPresented(false);
    k.d.advance(1.0);
    k.d.tree().setPresented(true);
    k.d.advance(0.3);
    CHECK(k.heard());
  }
  SUBCASE("the engine ended it") {
    k.port.addedAlone = {};
    k.port.changed();
    CHECK_FALSE(k.heard());
  }
  SUBCASE("not a track that is looked at alone, nor an edit") {
    k.name("Bass");
    CHECK(k.drawn() == "Bass");
    REQUIRE(k.ctx.store().dispatch(doc::SetTrackVolume{k.port.byName("Pad")->track, -3.0f}).ok());
    k.d.advance(0.1);
    CHECK(k.heard());
  }
}

TEST_CASE("VS.52 added: Show only soloed: the picture is of Added alone, and as it was once that ends") {
  Desk k;
  k.showToo(true);
  SUBCASE("all are shown") {
    k.click(k.stripS());
    CHECK(k.heard());
    CHECK(k.drawn() == "Added");
    k.click(k.stripS());
    CHECK(k.drawn() == kAll);
  }
  SUBCASE("one was looked at alone") {
    k.name("Bass");
    k.click(k.stripS());
    CHECK(k.drawn() == "Added");
    k.click(k.w->addedSign().rect());
    CHECK(k.drawn() == "Bass");
  }
  SUBCASE("Esc in the picture ends both, after the highlight") {
    k.around();  // (the picture has the keys; an S leaves them where they are, as in the mixer)
    k.click(k.stripS());
    k.d.press("Escape");
    k.d.advance(0.1);
    CHECK(k.heard());
    CHECK(k.drawn() == "Added");
    k.d.press("Escape");
    k.d.advance(0.1);
    CHECK_FALSE(k.heard());
    CHECK(k.drawn() == kAll);
  }
  SUBCASE("from the card, and from row to row") {
    k.around();
    k.click(k.cardS("Added"));
    CHECK(k.drawn() == "Added");
    k.click(k.cardS("Bass"));
    CHECK_FALSE(k.heard());
    CHECK(k.drawn() == "Bass");
    k.click(k.cardS("Added"));
    CHECK(k.heard());
    CHECK(k.soloed().empty());
    CHECK(k.drawn() == "Added");
    k.click(k.card().showsRect());
    CHECK(k.heard());
    CHECK(k.drawn() == kAll);
    k.click(k.card().showsRect());
    CHECK(k.drawn() == "Added");
    k.d.press("Escape");
    k.d.advance(0.1);
    CHECK_FALSE(k.heard());
    CHECK(k.drawn() == kAll);
  }
  SUBCASE("one was looked at alone, and After is switched off") {
    k.name("Bass");
    k.click(k.stripS());
    CHECK(k.drawn() == "Added");
    k.w->setSound(VisualizerWindow::Sound::After, false);
    k.d.advance(0.1);
    CHECK_FALSE(k.heard());
    CHECK(k.drawn() == "Bass");
  }
  SUBCASE("another group is shown: all of it, not Added alone") {
    k.click(k.stripS());
    k.name("Drums", true);
    CHECK_FALSE(k.heard());
    CHECK(k.drawn() == "Kick Snare");
  }
}

TEST_CASE("VS.52 added pictures" * doctest::test_suite("slow")) {
  const auto save = [](Desk& k, const std::string& name) {
    Image img;
    for (int i = 0; i < 4; ++i) {
      auto r = k.d.render();
      REQUIRE_MESSAGE(r.ok(), (r.ok() ? "" : r.error().message));
      img = std::move(*r);
    }
    REQUIRE(writePng("visualizer_added_" + name + ".png", img).ok());
  };
  Desk k;
  REQUIRE(k.d.enableGpu().ok());
  k.around();
  save(k, "off");
  k.click(k.cardS("Added"));
  save(k, "card");
  k.click(k.card().showsRect());
  save(k, "shown");
  // The smallest window, soloed from the strip: that, and with a highlight's card.
  Desk small(1.0f, 1.0f);
  REQUIRE(small.d.enableGpu().ok());
  small.click(small.stripS());
  save(small, "small_strip");
  small.around();
  REQUIRE_FALSE(small.cardS("Added").empty());
  save(small, "small_card");
}
