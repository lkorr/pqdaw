// VS.19: the S buttons of the highlight's card (src/views/src/visualizer/card_solo.h, highlight_readout.h, visualizer_solo.cpp), by real
// clicks and keys: the project's solo as the mixer's button gives it, and what was soloed before when the highlight goes; the
// pictures, the names, the numbers and the tool, that stay (heard only) or follow and come back ("Show only soloed"); what
// others solo; that it is no edit; the stereo image and its numbers while the song plays; narrow cards. That the service prints nothing over a track or
// a sum a solo silences: tests/app/test_visualizer_service.cpp, test_visualizer_sums.cpp.
// "VS.19 solo pictures" (slow) leaves visualizer_solo_*.png in the test's working directory for a person to look at.

#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <map>
#include <random>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "../../src/views/src/visualizer/eq_lines.h"
#include "../../src/views/src/visualizer/highlight_readout.h"
#include "../../src/views/src/visualizer/visualizer_window.h"
#include "pq/document/commands.h"
#include "pq/document/edit_tracks.h"
#include "views_test_util.h"
#include "visualizer_stage.h"

using namespace pq;
using namespace pq::ui;
using namespace pq::views;
using namespace pq::views::visualizer;
using pq::views::vtest::centre;

namespace {

constexpr auto kBeat = static_cast<double>(kPpq);
using On = HighlightReadout::On;

struct Tone {
  float hz = 0.0f, db = 0.0f;
};
dsp::SourceColumn column(std::initializer_list<Tone> tones) {
  dsp::SourceColumn c;
  for (const Tone& t : tones) {
    const auto row = static_cast<uint32_t>(dsp::sourceRowOf(t.hz));
    c.power[row] = std::pow(10.0f, 0.1f * t.db);
    c.width[row / dsp::SourceColumn::kWidthRows] = 0.2f;
  }
  c.frames = 512.0;
  c.silent = tones.size() == 0;
  return c;
}

// Drums (Kick, Snare), Bass, Pad, Keys and an Echo, a tone of known power at 500 Hz each (the Keys' at 3 kHz too) over 16 beats.
struct Card : vtest::Stage {
  VisualizerWindow* w = nullptr;
  explicit Card(bool image = false, uint32_t high = 640) : vtest::Stage(1280, high) {
    stereo = image;
    const doc::TrackId drums = track("Drums", 0xEF7B7B, doc::TrackKind::Group);
    track("Kick", 0xEF7B7B, doc::TrackKind::Audio, drums), track("Snare", 0xF0A35E, doc::TrackKind::Audio, drums);
    track("Bass", 0x4BB416, doc::TrackKind::Audio), track("Pad", 0x8499F0, doc::TrackKind::Audio), track("Keys", 0x18ADC4, doc::TrackKind::Audio);
    track("Echo", 0x9A8F7A, doc::TrackKind::Return);
    const std::pair<const char*, dsp::SourceColumn> sounds[] = {
        {"Drums", column({{500.0f, -30.0f}})}, {"Kick", column({{500.0f, -32.0f}})}, {"Snare", column({{500.0f, -34.0f}})}, {"Bass", column({{500.0f, -20.0f}})},
        {"Pad", column({{500.0f, -23.0f}})}, {"Keys", column({{500.0f, -26.0f}, {3000.0f, -20.0f}})}, {"Echo", column({{500.0f, -40.0f}})}};
    for (const auto& [name, c] : sounds) print(name, 0.0, 16.0, c);
    w = &open({0.0f, 0.0f, 1280.0f, static_cast<float>(high)});
    bars(*w, 0, 4);
    d.advance(0.1);
  }
  void print(const char* name, double beat0, double beat1, const dsp::SourceColumn& c) {
    const VisualizerSource& v = *port.byName(name);
    port.store.write(v.source, beat0 * kBeat, beat1 * kBeat, v.revision, c);
    port.store.flush(v.source);
  }
  HighlightReadout& card() const { return w->readout(); }
  Vec2 at(double beat, float hz) const { return {w->print().xOfTick(beat * kBeat), w->print().yOfRow(static_cast<double>(dsp::sourceRowOf(hz)))}; }
  // A box around that in the spectrogram, by hand; the pointer goes elsewhere.
  void around(double beat0, double beat1, float hz0, float hz1) {
    d.drag(at(beat0, hz0), at(beat1, hz1), 6, mod::kShift);
    d.leave();
    d.advance(0.3);
  }
  size_t row(const std::string& name) const {
    for (size_t i = 0; i < card().rows().size(); ++i)
      if (card().rows()[i].name == name) return i;
    FAIL("no row " << name);
    return 0;
  }
  void press(const std::string& name, Mods m = mod::kNone) {
    const IRect s = card().soloRect(row(name));
    REQUIRE_FALSE(s.empty());
    d.click(centre(s), m);
    d.advance(0.1);
  }
  void shows() {
    REQUIRE_FALSE(card().showsRect().empty());
    d.click(centre(card().showsRect()));
    d.advance(0.1);
  }
  // As the mixer's button does it.
  void mixer(const char* name, bool additive = false) {
    const doc::ops::EditResult e = ctx.pressSolo({&port.byName(name)->track, 1}, additive);
    REQUIRE(e.ok());
    if (!e->empty()) REQUIRE(ctx.store().dispatch(e->command).ok());
    d.advance(0.1);
  }
  // Who is heard as soloed, by the project or by the card.
  std::string soloed() const {
    std::string out;
    doc::forEachTrack(*ctx.doc(), [&](const doc::Track& t, const doc::Track*) { if (ctx.soloHeard(t)) out += (out.empty() ? "" : " ") + t.name; });
    return out;
  }
  std::string drawn() const {
    std::string out;
    for (const uint32_t i : w->drawn()) out += (out.empty() ? "" : " ") + port.list[i].name;
    return out;
  }
  std::string names() const {
    std::string out;
    for (const Legend::Item& i : w->legend().items()) out += (out.empty() ? "" : " ") + i.name;
    return out;
  }
  // The card, all it says but the solo.
  std::string says() const {
    std::string out = card().range() + "|" + card().when();
    for (const HighlightReadout::Row& r : card().rows()) out += "|" + r.name + " " + r.percent + " " + r.below + (r.outdated ? " old" : "");
    for (const std::string& r : card().remarks()) out += "|" + r;
    return out;
  }
  void name(const char* n, bool open = false) {
    for (size_t i = 0; i < w->legend().items().size(); ++i)
      if (w->legend().items()[i].name == n) {
        const Vec2 p = centre(w->legend().itemRect(i));
        open ? d.doubleClick(p) : d.click(p);
        return;
      }
    FAIL("no name " << n);
  }
  size_t steps() const { return ctx.store().history().cursor(); }
};

const std::string kAll = "Drums Bass Pad Keys Echo";

}  // namespace

TEST_CASE("VS.19 solo: a row's S is the mixer's: alone, the next one, off, Ctrl; a group; none where there is no track") {
  Card s;
  s.around(4.0, 8.0, 300.0f, 900.0f);
  const std::string said = s.says();
  CHECK(s.card().rows().size() == 5);
  const size_t before = s.steps();
  s.d.move(centre(s.card().soloRect(s.row("Bass"))));
  CHECK(std::string(s.card().info().title) == "Solo");
  s.press("Bass");
  CHECK(s.soloed() == "Bass");
  CHECK(s.card().solo().on());
  s.press("Pad");
  CHECK(s.soloed() == "Pad");
  s.press("Pad");
  CHECK(s.soloed().empty());
  CHECK_FALSE(s.card().solo().on());
  s.press("Bass");
  s.press("Keys", mod::kCtrl);
  CHECK(s.soloed() == "Bass Keys");
  s.press("Bass", mod::kCtrl);
  CHECK(s.soloed() == "Keys");
  s.press("Drums");
  CHECK(s.soloed() == "Drums");
  CHECK(s.steps() == before);  // (listening is no edit)
  // Two quick ones are two.
  s.d.doubleClick(centre(s.card().soloRect(s.row("Drums"))));
  CHECK(s.soloed() == "Drums");
  s.press("Echo");
  CHECK(s.soloed() == "Echo");
  // The card and the pictures never moved.
  CHECK(s.says() == said);
  CHECK(s.drawn() == kAll);
  CHECK(s.names() == kAll);
  CHECK(s.card().tool(On::Song).has());
  CHECK_FALSE(s.ctx.playing());
}

TEST_CASE("VS.19 solo: no S for the others; what the effects add has one of its own (VS.52), which solos no track") {
  Card s;
  VisualizerChain c;
  c.track = s.ctx.doc()->master->id;
  c.before = 20, c.after = 21, c.gain = 22, c.added = 23;
  for (const VisualizerSource& v : s.port.list)
    if (!v.parent.valid()) c.members.push_back(v.source);
  for (const uint32_t n : {20u, 21u, 23u}) s.port.store.write(n, 0.0, 16.0 * kBeat, 1, column({{500.0f, -18.0f}})), s.port.store.flush(n);
  dsp::SourceColumn gain;
  gain.power.fill(std::pow(10.0f, 0.1f * VisualizerChain::kGainDb)), gain.frames = 512.0;
  s.port.store.write(22, 0.0, 16.0 * kBeat, 1, gain), s.port.store.flush(22);
  s.port.chains[c.track.value] = c;
  s.w->setSound(VisualizerWindow::Sound::After, true);
  s.around(4.0, 8.0, 300.0f, 900.0f);
  REQUIRE(s.card().rows()[s.row("Added")].source >= 0);
  s.press("Added");
  CHECK(s.port.addedAlone == c.track);
  CHECK(s.soloed().empty());
  s.press("Added");
  CHECK_FALSE(s.port.addedAlone.valid());
  CHECK_FALSE(s.card().soloRect(s.row("Bass")).empty());
  // Heard only, and seen too: the numbers after the chain stay, the row of what it adds with them.
  const std::string said = s.says();
  s.press("Bass");
  CHECK(s.says() == said);
  s.shows();
  CHECK(s.drawn() == "Bass");
  CHECK(s.says() == said);
  s.d.press("Escape");
  CHECK(s.drawn() == kAll);
  CHECK(s.soloed().empty());

  vtest::Stage many;
  for (int i = 0; i < 14; ++i) {
    many.track("T" + std::to_string(i), 0x8499F0);
    many.port.store.write(static_cast<uint32_t>(i), 0.0, 16.0 * kBeat, 1, column({{500.0f, -20.0f - static_cast<float>(i)}})), many.port.store.flush(static_cast<uint32_t>(i));
  }
  VisualizerWindow& w = many.open({0, 0, 1280, 640});
  many.bars(w, 0, 4);
  many.d.step();
  many.d.drag({w.print().xOfTick(4.0 * kBeat), w.print().yOfRow(dsp::sourceRowOf(300.0f))}, {w.print().xOfTick(8.0 * kBeat), w.print().yOfRow(dsp::sourceRowOf(900.0f))}, 6, mod::kShift);
  many.d.advance(0.3);
  REQUIRE(w.readout().rows().back().source == -1);
  CHECK(w.readout().soloRect(w.readout().rows().size() - 1).empty());
}

TEST_CASE("VS.19 solo: heard only: not a pixel changes but in the card") {
  Card s;
  REQUIRE(s.d.enableGpu().ok());
  s.name("Drums", true);  // (a group opened, one of it alone)
  s.name("Snare");
  s.around(4.0, 8.0, 300.0f, 900.0f);
  s.d.move(centre(s.card().soloRect(s.row("Kick"))));
  s.d.advance(0.3);
  const Image before = s.picture();
  const IRect card = s.card().card();
  s.press("Kick");
  CHECK(s.soloed() == "Kick");
  CHECK(s.drawn() == "Snare");
  const Image after = s.picture();
  const ImageDiff diff = compareImages(before, after, 0);
  REQUIRE(diff.pixelsOverTolerance > 0);  // (the lit S)
  const IRect lit = s.card().soloRect(s.row("Kick"));
  CHECK(card == s.card().card());
  CHECK(static_cast<int32_t>(diff.boxX0) >= lit.x);
  CHECK(static_cast<int32_t>(diff.boxX1) <= lit.right());
  CHECK(static_cast<int32_t>(diff.boxY0) >= lit.y);
  CHECK(static_cast<int32_t>(diff.boxY1) <= lit.bottom());
}

TEST_CASE("VS.19 solo: it is over with its highlight, and what was soloed before is again") {
  for (const bool before : {false, true}) {
    CAPTURE(before);
    const std::string was = before ? "Bass Pad" : "";
    const auto begin = [&](Card& s) {
      if (before) s.mixer("Bass"), s.mixer("Pad", true);
      s.around(4.0, 8.0, 300.0f, 900.0f);
      s.press(before ? "Pad" : "Keys");
      if (before) {  // (the lit one is off: Bass is what is left of the mixer's)
        CHECK(s.soloed() == "Bass");
        s.press("Bass");
        CHECK(s.soloed().empty());
        s.press("Pad");
      }
      CHECK(s.soloed() == (before ? "Pad" : "Keys"));
    };
    SUBCASE("Esc") {
      Card s;
      begin(s);
      s.d.press("Escape");
      CHECK_FALSE(s.card().tool(On::Song).has());
      CHECK(s.soloed() == was);
      CHECK(visualizerOpen(*s.from));
    }
    SUBCASE("a click beside it") {
      Card s;
      begin(s);
      s.d.click(s.at(1.0, 5000.0f));
      CHECK_FALSE(s.card().tool(On::Song).has());
      CHECK(s.soloed() == was);
    }
    SUBCASE("the window closes") {
      Card s;
      begin(s);
      toggleVisualizer(*s.from, s.ctx);
      CHECK_FALSE(visualizerOpen(*s.from));
      CHECK(s.soloed() == was);
      s.d.advance(0.1);
      CHECK(s.soloed() == was);
    }
    SUBCASE("its view is hidden") {
      Card s;
      begin(s);
      s.d.click(centre(s.w->find("show-spectrogram")->rect()));
      s.d.advance(0.1);
      CHECK(s.card().card().empty());
      CHECK(s.soloed() == was);
    }
  }
}

// TB: another project's tab is shown for a while. This one's tree is not presented (ProjectTab::letGo, park), its sources are not looked at.
TEST_CASE("VS.19 solo: another tab is shown and this one again: the highlight, its card and the lit S are there, and end it") {
  bool shows = false;
  SUBCASE("heard only") {}
  SUBCASE("shown too") { shows = true; }
  Card s;
  s.mixer("Bass"), s.mixer("Pad", true);
  s.around(4.0, 8.0, 300.0f, 900.0f);
  if (shows) s.shows();
  s.press("Bass");  // (off)
  REQUIRE(s.soloed() == "Pad");
  REQUIRE(s.ctx.listening() != nullptr);
  const std::string said = s.says(), drawn = s.drawn();
  const size_t steps = s.steps();
  s.d.tree().cancelInteraction();
  s.d.tree().setPresented(false);
  s.d.advance(1.0);
  CHECK(s.soloed() == "Pad");
  s.port.changed();
  s.d.advance(1.0);
  CHECK(s.soloed() == "Pad");
  s.d.tree().setPresented(true);
  s.d.advance(0.3);
  CHECK(s.card().tool(On::Song).has());
  CHECK_FALSE(s.card().card().empty());
  CHECK(s.soloed() == "Pad");
  CHECK(s.card().solo().soloed(s.port.byName("Pad")->track));
  CHECK_FALSE(s.card().solo().soloed(s.port.byName("Bass")->track));
  CHECK(s.says() == said);
  CHECK(s.drawn() == drawn);
  CHECK(s.steps() == steps);
  s.press("Bass", mod::kCtrl);  // (and it goes on from there: with him it is what the project has)
  CHECK(s.ctx.listening() == nullptr);
  CHECK(s.soloed() == "Bass Pad");
  s.press("Bass");
  REQUIRE(s.soloed() == "Pad");
  s.d.press("Escape");
  CHECK_FALSE(s.card().tool(On::Song).has());
  CHECK(s.ctx.listening() == nullptr);
  CHECK(s.soloed() == "Bass Pad");
}

TEST_CASE("VS.19 solo: a new highlight: it goes on where its track is in there, else it is over") {
  Card s;
  s.around(4.0, 8.0, 300.0f, 900.0f);
  s.press("Bass");
  // While it is drawn nothing changes; in the new one the Bass is, too.
  s.d.move(s.at(9.0, 400.0f));
  s.d.down(s.at(9.0, 400.0f), PointerButton::Left, mod::kShift);
  s.d.move(s.at(10.0, 2500.0f), mod::kShift);
  s.d.advance(0.1);
  CHECK(s.soloed() == "Bass");
  s.d.move(s.at(12.0, 800.0f), mod::kShift);
  s.d.up(s.at(12.0, 800.0f), PointerButton::Left, mod::kShift);
  s.d.advance(0.3);
  CHECK(s.soloed() == "Bass");
  // Moved (dragged inside it) it is another one, too.
  s.d.drag(s.at(11.0, 500.0f), s.at(10.5, 500.0f), 4);
  s.d.advance(0.3);
  CHECK(s.soloed() == "Bass");
  // Up there only the Keys are.
  s.around(9.0, 12.0, 2500.0f, 4000.0f);
  REQUIRE(s.card().rows().size() == 1);
  CHECK(s.soloed().empty());
  s.press("Keys");
  CHECK(s.soloed() == "Keys");
  // Let go of before it was one: the old one is there again, and so is the solo.
  s.d.move(s.at(2.0, 400.0f));
  s.d.down(s.at(2.0, 400.0f), PointerButton::Left, mod::kShift);
  s.d.move(s.at(3.0, 800.0f), mod::kShift);
  s.d.press("Escape");
  s.d.up(s.at(3.0, 800.0f));
  s.d.advance(0.3);
  CHECK(s.card().tool(On::Song).has());
  CHECK(s.soloed() == "Keys");
}

// Else only Pad would be heard while the card says how much of it is Kick and how much Snare, with no S lit.
TEST_CASE("VS.19 solo: the card is about others: a group opened or closed in the names, a track moved into one") {
  bool shows = false;
  SUBCASE("heard only") {}
  SUBCASE("shown too") { shows = true; }
  Card c;
  c.around(4.0, 8.0, 300.0f, 900.0f);
  if (shows) c.shows();
  const doc::TrackId drums = c.port.byName("Drums")->track;
  if (!shows) {  // (else the names are those of who is soloed: there is no group to open)
    c.press("Pad");
    c.name("Drums", true);
    c.d.advance(0.3);
    CHECK(c.drawn() == "Kick Snare");
    CHECK(c.ctx.listening() == nullptr);
    CHECK(c.soloed().empty());
    CHECK_FALSE(c.card().card().empty());  // (the highlight stays)
    c.press("Kick");
    CHECK(c.soloed() == "Kick");
    c.d.click(centre(c.w->back().backRect()));
    c.d.advance(0.3);
    CHECK(c.drawn() == kAll);
    CHECK(c.ctx.listening() == nullptr);
    // A soloed group that is opened: what is heard is what the card is about.
    c.press("Drums");
    c.name("Drums", true);
    c.d.advance(0.3);
    CHECK(c.drawn() == "Kick Snare");
    CHECK(c.soloed() == "Drums");
    c.press("Snare");
    CHECK(c.soloed() == "Snare");
    c.press("Snare");
    CHECK(c.ctx.listening() == nullptr);
    c.press("Kick");
    c.d.click(centre(c.w->back().backRect()));
    c.d.advance(0.3);
    CHECK(c.ctx.listening() == nullptr);
  }
  // Another engine: no sources for a moment. It goes on.
  c.press("Pad");
  const std::vector<VisualizerSource> all = c.port.list;
  c.port.list.clear();
  c.port.changed();
  c.d.advance(0.3);
  c.port.list = all;
  c.port.changed();
  c.d.advance(0.3);
  CHECK(c.soloed() == "Pad");
  REQUIRE(c.ctx.store().dispatch(doc::MoveTrack{c.port.byName("Pad")->track, drums}).ok());
  for (VisualizerSource& v : c.port.list)
    if (v.name == "Pad") v.parent = drums;
  c.port.changed();
  c.d.advance(0.3);
  CHECK(c.ctx.listening() == nullptr);
  CHECK(c.drawn() == "Drums Bass Keys Echo");
  CHECK_FALSE(c.w->following());
}

TEST_CASE("VS.19 solo: what somebody else solos meanwhile is theirs") {
  Card s;
  s.name("Drums", true);
  s.around(4.0, 8.0, 300.0f, 900.0f);
  s.press("Kick");
  CHECK(s.drawn() == "Kick Snare");
  s.mixer("Pad");  // as ever: the pictures follow
  CHECK(s.soloed() == "Pad");
  CHECK(s.drawn() == "Pad");
  CHECK_FALSE(s.card().solo().on());
  CHECK(s.card().rows().size() == 1);
  s.d.press("Escape");
  CHECK_FALSE(s.card().tool(On::Song).has());
  CHECK(s.soloed() == "Pad");  // left alone
  s.mixer("Pad");
  CHECK(s.drawn() == kAll);
  // From the mixer's solo on: the card's is over it, and gives it back.
  s.mixer("Drums");
  CHECK(s.drawn() == "Kick Snare");
  s.around(4.0, 8.0, 300.0f, 900.0f);
  s.press("Snare");
  CHECK(s.soloed() == "Snare");
  CHECK(s.drawn() == "Kick Snare");
  CHECK(s.card().rows().size() == 2);
  s.press("Snare");  // the lit one: not silence for the Drums, but them again
  CHECK(s.soloed() == "Drums");
  s.press("Kick");
  const size_t steps = s.steps();
  s.mixer("Kick");  // ended in the mixer: them again, too
  CHECK(s.soloed() == "Drums");
  CHECK(s.drawn() == "Kick Snare");
  CHECK_FALSE(s.card().solo().on());
  s.press("Kick");  // (alone, and he is deleted)
  const doc::TrackId kick = s.port.byName("Kick")->track;
  std::erase_if(s.port.list, [&](const VisualizerSource& v) { return v.track == kick; });
  REQUIRE(s.ctx.store().dispatch(doc::RemoveTrack{kick}).ok());
  s.port.changed();
  s.d.advance(0.3);
  CHECK(s.soloed() == "Drums");
  CHECK(s.steps() == steps + 1);
  s.d.press("Escape");
  CHECK(s.soloed() == "Drums");
}

// (The document's undo, wherever the focus is: with it in the window the highlight is a step too, VS.32.)
TEST_CASE("VS.19 solo: it is no edit: undo never finds it, what is edited meanwhile stays and is what undo takes back") {
  for (const bool shown : {false, true}) {
    CAPTURE(shown);
    Card s;
    const doc::TrackId pad = s.port.byName("Pad")->track;
    const auto volume = [&] { return doc::findTrackPtr(*s.ctx.doc(), pad)->mixer.volumeDb; };
    const auto turn = [&](float db) { REQUIRE(s.ctx.store().dispatch(doc::SetTrackVolume{pad, db}).ok()); };
    s.mixer("Bass");  // (the mixer's own is a step)
    const size_t steps = s.steps();
    s.around(4.0, 8.0, 300.0f, 900.0f);
    if (shown) s.shows();
    turn(-3.0f);
    s.press("Bass");  // the lit one: everybody
    CHECK(s.soloed().empty());
    CHECK(s.card().solo().on());
    CHECK(s.drawn() == (shown ? kAll : "Bass"));
    turn(-6.0f);
    CHECK(s.steps() == steps + 2);
    // While it is there undo and redo go past it.
    REQUIRE(s.ctx.undoEdit());
    CHECK(volume() == -3.0f);
    REQUIRE(s.ctx.redoEdit());
    CHECK(volume() == -6.0f);
    CHECK(s.soloed().empty());
    CHECK(s.card().solo().on());
    s.d.press("Escape");
    CHECK(s.soloed() == "Bass");
    CHECK(s.drawn() == "Bass");
    CHECK(volume() == -6.0f);
    CHECK(s.steps() == steps + 2);
    // After it: the edits, then the mixer's solo.
    for (const float db : {-3.0f, 0.0f}) {
      REQUIRE(s.ctx.undoEdit());
      CHECK(volume() == db);
      CHECK(s.soloed() == "Bass");
    }
    REQUIRE(s.ctx.undoEdit());
    CHECK(s.soloed().empty());
    CHECK(s.drawn() == kAll);
    // The mixer's undone under the card's: nothing is left to give back.
    REQUIRE(s.ctx.redoEdit());
    s.around(4.0, 8.0, 300.0f, 900.0f);
    s.press("Bass");
    CHECK(s.card().solo().on());
    REQUIRE(s.ctx.undoEdit());
    CHECK_FALSE(s.card().solo().on());
    CHECK(s.drawn() == kAll);
    s.d.press("Escape");
    CHECK(s.soloed().empty());
  }
}

TEST_CASE("VS.19 solo: it is not saved, and leaves nothing to save") {
  Card s;
  const std::string dir = views::test::tempDir("visualizer_solo");
  REQUIRE(s.ctx.saveProjectAs(dir).ok());
  REQUIRE_FALSE(s.ctx.dirty());
  const doc::Snapshot saved = s.ctx.doc();
  s.around(4.0, 8.0, 300.0f, 900.0f);
  s.press("Bass");
  CHECK(s.ctx.doc() == saved);
  CHECK_FALSE(s.ctx.dirty());
  const doc::TrackId pad = s.port.byName("Pad")->track;
  REQUIRE(s.ctx.store().dispatch(doc::SetTrackVolume{pad, -6.0f}).ok());
  CHECK(s.ctx.dirty());
  REQUIRE(s.ctx.saveProject().ok());
  CHECK_FALSE(s.ctx.dirty());
  CHECK(s.soloed() == "Bass");
  s.d.press("Escape");
  CHECK_FALSE(s.ctx.dirty());
  REQUIRE(s.ctx.undoEdit());
  CHECK(s.ctx.doc() == saved);  // the very same
  REQUIRE(s.ctx.openProject(dir).ok());
  CHECK(s.soloed().empty());
  CHECK(doc::findTrackPtr(*s.ctx.doc(), pad)->mixer.volumeDb == -6.0f);
}

TEST_CASE("VS.19 solo: a track that is deleted, another project") {
  Card s;
  s.around(4.0, 8.0, 300.0f, 900.0f);
  s.press("Bass");
  s.press("Pad", mod::kCtrl);
  const doc::TrackId bass = s.port.byName("Bass")->track;
  std::erase_if(s.port.list, [&](const VisualizerSource& v) { return v.track == bass; });
  REQUIRE(s.ctx.store().dispatch(doc::RemoveTrack{bass}).ok());
  s.port.changed();
  s.d.advance(0.3);
  CHECK(s.soloed() == "Pad");
  CHECK(s.card().solo().on());
  CHECK(s.drawn() == "Drums Pad Keys Echo");
  s.d.press("Escape");
  CHECK(s.soloed().empty());

  s.around(4.0, 8.0, 300.0f, 900.0f);
  s.press("Pad");
  const doc::Snapshot soloed = s.ctx.doc();
  s.ctx.store().reset(soloed);  // (it was saved like that)
  s.d.advance(0.2);
  CHECK_FALSE(s.card().tool(On::Song).has());
  CHECK(s.ctx.doc() == soloed);
  CHECK(s.steps() == 0);
}

// Hands on the card, the mixer, undo, the tracks and the switch in any order. The model is who is soloed in the project, by step of the
// history; who is only listened to must have a card and a lit S to end it with, and is gone with them.
TEST_CASE("VS.19 solo: random steps on the card, in the mixer, undo, deleted tracks: the project's solo stays its own, and nobody is left soloed unseen") {
  using Set = std::set<uint32_t>;
  const auto env = [](const char* n, int d) { const char* v = std::getenv(n); return v != nullptr ? std::atoi(v) : d; };
  const int rounds = env("PQ_LISTEN_ROUNDS", 3), from = env("PQ_LISTEN_SEED", 1);
  for (int round = from; round < from + rounds; ++round) {
    CAPTURE(round);
    vtest::Stage s(1280, 760);
    std::mt19937 rng(static_cast<uint32_t>(round));
    const auto of = [&](size_t n) { return static_cast<size_t>(rng() % n); };
    const doc::TrackId g = s.track("Grp", 0xEF7B7B, doc::TrackKind::Group);
    for (int i = 0; i < 3; ++i) s.track("M" + std::to_string(i), 0xEF7B7B, doc::TrackKind::Audio, g);
    for (int i = 0; i < 12; ++i) s.track("T" + std::to_string(i), 0x8499F0, doc::TrackKind::Audio);
    s.track("Ret", 0x9A8F7A, doc::TrackKind::Return);
    const std::vector<VisualizerSource> every = s.port.list;
    for (const VisualizerSource& v : every) {
      s.port.store.write(v.source, 0.0, 16.0 * kBeat, v.revision, column({{v.source % 5 == 4 ? 3000.0f : 500.0f, -20.0f - 0.3f * static_cast<float>(v.source)}}));
      s.port.store.flush(v.source);
    }
    VisualizerWindow& w = s.open({0.0f, 0.0f, 1280.0f, 760.0f});
    s.bars(w, 0, 4);
    s.d.advance(0.1);
    HighlightReadout& card = w.readout();
    doc::DocumentStore& st = s.ctx.store();
    const auto around = [&](float hz1) {
      const auto at = [&](double beat, float hz) { return Vec2{w.print().xOfTick(beat * kBeat), w.print().yOfRow(static_cast<double>(dsp::sourceRowOf(hz)))}; };
      s.d.drag(at(4.0, 300.0f), at(8.0, hz1), 6, mod::kShift);
      s.d.leave();
      s.d.advance(0.3);
    };
    const auto soloes = [&](bool heard) {
      Set out;
      doc::forEachTrack(*s.ctx.doc(), [&](const doc::Track& t, const doc::Track*) { if (heard ? s.ctx.soloHeard(t) : t.mixer.solo) out.insert(t.id.value); });
      return out;
    };
    const auto sync = [&] {  // the service follows the tracks
      s.port.list.clear();
      doc::forEachTrack(*s.ctx.doc(), [&](const doc::Track& t, const doc::Track*) {
        for (const VisualizerSource& v : every)
          if (v.track == t.id) s.port.list.push_back(v);
      });
      s.port.changed();
      s.d.advance(0.3);
    };
    const size_t base = st.history().cursor();
    std::vector<Set> past(base + 1);
    around(900.0f);
    std::string log;
    for (int i = 0; i < 45; ++i) {
      const size_t cursor = st.history().cursor(), what = of(20);
      log += " " + std::to_string(what);
      CAPTURE(log);
      Set project = past[cursor];
      const doc::Snapshot was = s.ctx.doc();
      std::vector<doc::TrackId> all;
      doc::forEachTrack(*was, [&](const doc::Track& t, const doc::Track*) { if (t.kind != doc::TrackKind::Master) all.push_back(t.id); });
      const auto wanted = [&](doc::TrackId t, bool additive) {
        Set want = soloes(true);
        if (want.erase(t.value) != 0) return want;
        if (!additive) want.clear();
        want.insert(t.value);
        return want;
      };
      if (what < 9) {  // an S in the card
        std::vector<size_t> rows;
        for (size_t k = 0; k < card.rows().size(); ++k)
          if (!card.soloRect(k).empty()) rows.push_back(k);
        if (rows.empty()) around(of(2) != 0 ? 900.0f : 4000.0f);
        else {
          const size_t k = rows[of(rows.size())];
          const bool additive = of(2) == 0;
          const auto v = std::find_if(every.begin(), every.end(), [&](const VisualizerSource& x) { return x.name == card.rows()[k].name; });
          REQUIRE(v != every.end());
          const Set want = wanted(v->track, additive);
          s.d.click(centre(card.soloRect(k)), additive ? mod::kCtrl : mod::kNone);
          s.d.advance(0.1);
          CHECK((soloes(true) == want || soloes(true) == project));
          if (want.count(v->track.value) != 0) CHECK(soloes(true) == want);
        }
        CHECK(s.ctx.doc() == was);
      } else if (what < 12) {  // … in the mixer
        const doc::TrackId t = all[of(all.size())];
        const bool additive = of(2) == 0, putOut = s.ctx.listening() != nullptr && soloes(true).count(t.value) != 0 && project.count(t.value) == 0;
        const Set want = wanted(t, additive);
        const doc::ops::EditResult e = s.ctx.pressSolo({&t, 1}, additive);
        REQUIRE(e.ok());
        if (!e->empty()) REQUIRE(st.dispatch(e->command).ok());
        s.d.advance(0.1);
        if (!putOut) {
          CHECK(soloes(true) == want);
          project = want;
        }
      } else if (what < 14) {
        if (card.tool(On::Song).has()) s.d.press("Escape");  // (with nothing left to end it closes the window)
        s.d.advance(0.2);
        CHECK(s.ctx.listening() == nullptr);
        around(900.0f);
      } else if (what == 14 && all.size() > 4) {
        const Set heard = soloes(true);
        doc::TrackId t = all[of(all.size())];
        if (!heard.empty() && of(2) == 0) t = doc::TrackId{*heard.begin()};
        REQUIRE(st.dispatch(doc::RemoveTrack{t}).ok());
        project = soloes(false);
        for (const uint32_t k : past[cursor]) CHECK((project.count(k) != 0 || doc::findTrackPtr(*s.ctx.doc(), doc::TrackId{k}) == nullptr));
        sync();
      } else if (what < 17) {
        if (of(3) == 0) (void)s.ctx.redoEdit();
        else if (cursor > base) (void)s.ctx.undoEdit();
        sync();
        project = past[st.history().cursor()];
      } else if (what == 17) {
        if (!card.showsRect().empty()) s.d.click(centre(card.showsRect()));
        s.d.advance(0.1);
      } else if (what == 18) {
        around(of(2) != 0 ? 900.0f : 4000.0f);
      } else {
        REQUIRE(st.dispatch(doc::SetTrackVolume{all[of(all.size())], -0.1f * static_cast<float>(1 + of(200))}).ok());
        s.d.advance(0.1);
      }
      if (const size_t c = st.history().cursor(); c > cursor && what != 15 && what != 16) past.resize(c), past.push_back(project);
      REQUIRE(soloes(false) == project);
      const Set heard = soloes(true);
      if (heard != project) {
        CHECK_FALSE(card.card().empty());
        const bool more = !std::includes(project.begin(), project.end(), heard.begin(), heard.end());
        CHECK(more == std::any_of(card.rows().begin(), card.rows().end(), [&](const HighlightReadout::Row& r) {
          const auto v = std::find_if(every.begin(), every.end(), [&](const VisualizerSource& x) { return x.name == r.name; });
          return v != every.end() && heard.count(v->track.value) != 0 && project.count(v->track.value) == 0;
        }));
      }
    }
    const Set project = soloes(false);
    toggleVisualizer(*s.from, s.ctx);
    s.d.advance(0.3);
    CHECK(s.ctx.listening() == nullptr);
    CHECK(soloes(true) == project);
  }
}

// ---- Show only soloed --------------------------------------------------------------------------------------------------------

TEST_CASE("VS.19 solo: shown too: the pictures and the names follow it, the card stays, and all is as it was with its end") {
  Card s;
  s.name("Drums", true);
  s.d.press("Escape");
  s.name("Pad");  // one alone
  s.around(4.0, 8.0, 300.0f, 900.0f);
  const std::string said = s.says();
  const IRect card = s.card().card();
  const uint64_t steps = s.steps();
  CHECK_FALSE(s.ctx.viewPrefs().visualizerSoloShows);
  s.shows();
  CHECK(s.ctx.viewPrefs().visualizerSoloShows);
  s.d.move(centre(s.card().showsRect()));
  CHECK(std::string(s.card().info().title) == "Show Only Soloed");
  CHECK(s.steps() == steps);
  CHECK(s.drawn() == "Pad");  // nothing is soloed: nothing to follow
  CHECK(s.names() == kAll);
  CHECK_FALSE(s.w->following());
  s.press("Bass");
  CHECK(s.w->following());
  CHECK(s.drawn() == "Bass");
  CHECK(s.names() == "Bass");
  CHECK(s.says() == said);
  CHECK(s.card().card() == card);
  s.press("Drums");  // a group as its members
  CHECK(s.drawn() == "Kick Snare");
  CHECK(s.names() == "Kick Snare");
  CHECK(s.says() == said);
  s.press("Keys", mod::kCtrl);
  CHECK(s.drawn() == "Drums Keys");
  s.press("Keys", mod::kCtrl);
  s.press("Drums");  // off
  CHECK(s.drawn() == "Pad");
  CHECK(s.names() == kAll);
  CHECK(s.says() == said);
  s.press("Keys");
  CHECK(s.drawn() == "Keys");
  s.d.press("Escape");  // the highlight goes, the solo and what it showed with it
  CHECK(s.soloed().empty());
  CHECK(s.drawn() == "Pad");
  CHECK(s.names() == kAll);
  s.d.press("Escape");
  CHECK(s.drawn() == kAll);
}

TEST_CASE("VS.19 solo: shown too: a track has one colour in the names and in the card; nobody beside it: its own") {
  Card s;
  // A second track in the Bass's colour, and the Pad.
  s.track("Sub", 0x4BB416, doc::TrackKind::Audio);
  s.print("Sub", 0.0, 16.0, column({{500.0f, -25.0f}}));
  s.port.changed();
  s.d.advance(0.1);
  const auto inNames = [&](const std::string& name) {
    for (const Legend::Item& i : s.w->legend().items())
      if (i.name == name) return i.colour;
    FAIL("no name " << name);
    return Oklch{};
  };
  const auto inCard = [&](const std::string& name) {
    for (const HighlightReadout::Source& i : s.card().sources())
      if (i.name == name) return i.colour;
    FAIL("no source " << name);
    return Oklch{};
  };
  const Oklch sub = inNames("Sub"), own = ownColour(0x4BB416);
  CHECK(inNames("Bass") == own);
  CHECK(sub != own);
  s.around(4.0, 8.0, 300.0f, 900.0f);
  CHECK(inCard("Sub") == sub);
  s.shows();
  s.press("Sub");
  CHECK(s.names() == "Sub");
  CHECK(inNames("Sub") == sub);  // (the Bass is still in the card)
  CHECK(inCard("Sub") == sub);
  CHECK(inCard("Bass") == own);
  s.press("Sub");
  s.d.press("Escape");
  // Soloed in the mixer he is alone in the window.
  s.mixer("Sub");
  CHECK(s.names() == "Sub");
  CHECK(inNames("Sub") == own);
  s.mixer("Sub");
  CHECK(inNames("Sub") == sub);
  CHECK(inNames("Bass") == own);
}

TEST_CASE("VS.19 solo: the switch acts at once, on and off, and never on a solo of the mixer") {
  Card s;
  s.name("Drums", true);
  s.around(4.0, 8.0, 300.0f, 900.0f);
  const std::string said = s.says();
  const double a = s.w->print().originTick(), z = s.w->print().pxPerTick();
  s.press("Kick");
  CHECK(s.drawn() == "Kick Snare");
  for (int i = 0; i < 2; ++i) {
    s.shows();
    CHECK(s.drawn() == "Kick");
    CHECK(s.soloed() == "Kick");
    CHECK(s.says() == said);
    s.shows();
    CHECK(s.drawn() == "Kick Snare");
    CHECK(s.soloed() == "Kick");
    CHECK(s.says() == said);
  }
  CHECK(s.w->print().originTick() == a);
  CHECK(s.w->print().pxPerTick() == z);
  s.shows();
  s.press("Snare");
  CHECK(s.drawn() == "Snare");
  s.d.press("Escape");
  CHECK(s.drawn() == "Kick Snare");  // the opened group
  // The mixer's: the pictures follow it whatever the switch says, and nobody's picks come back.
  s.around(4.0, 8.0, 300.0f, 900.0f);
  s.press("Kick");
  s.mixer("Bass");
  CHECK_FALSE(s.w->following());
  CHECK(s.drawn() == "Bass");
  s.shows();
  CHECK(s.drawn() == "Bass");
  s.d.press("Escape");
  CHECK(s.soloed() == "Bass");
  s.mixer("Bass");
  CHECK(s.drawn() == kAll);
}

TEST_CASE("VS.19 solo: shown too: a tool is put away where the EQ under it changes, and is back with the picture") {
  Card s;
  const auto tool = [&](const char* name) { s.d.click(centre(s.w->tools().find(name)->rect())); };
  s.around(4.0, 8.0, 300.0f, 900.0f);
  tool("eq-line");
  REQUIRE(s.w->tools().mode() == PlotMode::EqLine);
  const doc::TrackId master = s.ctx.doc()->master->id;
  CHECK(s.w->target().track == master);
  // Heard only: it stays on what it is on.
  s.press("Bass");
  CHECK(s.w->tools().mode() == PlotMode::EqLine);
  CHECK(s.w->target().track == master);
  s.shows();  // one track: along with it, as with the mixer's solo
  CHECK(s.w->target().track == s.port.byName("Bass")->track);
  CHECK(s.w->tools().mode() == PlotMode::EqLine);
  s.press("Drums");  // all of a group: another chain, put away
  CHECK(s.w->target().track == s.port.byName("Drums")->track);
  CHECK(s.w->tools().mode() == PlotMode::Find);
  s.press("Drums");
  CHECK(s.w->target().track == master);
  CHECK(s.w->tools().mode() == PlotMode::EqLine);  // as it was
  // Another tool taken meanwhile is no part of before: its EQ goes, and it with it.
  tool("find");
  s.press("Bass");
  tool("eq-line");
  s.press("Bass");
  CHECK(s.w->target().track == master);
  CHECK(s.w->tools().mode() == PlotMode::Find);
}

TEST_CASE("VS.19 solo: shown too: a click on the row of somebody who is not soloed shows him, and what was before is back all the same") {
  Card s;
  s.name("Drums", true);
  s.around(4.0, 8.0, 300.0f, 900.0f);
  s.press("Kick");
  s.shows();
  CHECK(s.drawn() == "Kick");
  const std::string said = s.says();
  s.d.click(centre(s.card().eqRect(s.row("Snare"))));
  auto* menu = dynamic_cast<Menu*>(s.layer->top());
  REQUIRE(menu != nullptr);
  for (int32_t i = 0; i < static_cast<int32_t>(menu->items().size()); ++i)
    if (menu->items()[static_cast<size_t>(i)].label == "EQ Line on Snare") {  // to draw on his EQ one has to see him
      s.d.click(centre(menu->itemRect(i)));
      break;
    }
  CHECK(s.drawn() == "Snare");
  CHECK(s.w->target().track == s.port.byName("Snare")->track);
  CHECK(s.w->tools().mode() == PlotMode::EqLine);
  CHECK(s.soloed() == "Kick");  // (heard is what the S say)
  CHECK(s.says() == said);
  const IRect kick = s.card().rowRect(s.row("Kick"));
  s.d.click({static_cast<float>(kick.x + 30), centre(kick).y});
  CHECK(s.drawn() == "Kick");
  CHECK(s.ctx.selectedTrack() == s.port.byName("Kick")->track);
  s.press("Snare");
  CHECK(s.drawn() == "Snare");
  s.press("Snare");
  CHECK(s.drawn() == "Kick Snare");
  CHECK(s.names() == "Kick Snare");
}

TEST_CASE("VS.19 solo: both ways in every view, and the switch is remembered by the window") {
  Card s(true, 800);
  for (const TurnMode m : {TurnMode::Front, TurnMode::Turned, TurnMode::Flat}) {
    CAPTURE(static_cast<int>(m));
    s.d.click(s.at(1.0, 5000.0f));
    s.w->turn().setMode(TurnMode::Flat);
    s.d.advance(1.0);
    s.around(4.0, 8.0, 300.0f, 900.0f);
    s.w->turn().setMode(m);
    s.d.advance(1.0);
    REQUIRE_FALSE(s.card().card().empty());
    s.press("Pad");
    CHECK(s.drawn() == kAll);
    CHECK(s.w->turn().mode() == m);
    s.shows();
    CHECK(s.drawn() == "Pad");
    CHECK(s.w->turn().mode() == m);
    CHECK(s.w->stereo().shown(s.port.byName("Bass")->source, 500.0f).level == 0.0f);
    s.shows();
    CHECK(s.drawn() == kAll);
    s.d.press("Escape");
    CHECK(s.soloed().empty());
  }
  s.around(4.0, 8.0, 300.0f, 900.0f);
  s.shows();
  toggleVisualizer(*s.from, s.ctx);
  s.w = &s.open();
  s.bars(*s.w, 0, 4);
  s.d.advance(0.1);
  s.around(4.0, 8.0, 300.0f, 900.0f);
  s.press("Pad");
  CHECK(s.drawn() == "Pad");
}

TEST_CASE("VS.19 solo: shown too: the numbers go on with the edits of everybody in the card") {
  Card s;
  for (VisualizerSource& v : s.port.list) v.paint = std::make_shared<const PaintLog>(PaintLog{{1, {}}});
  s.port.changed();
  s.around(4.0, 8.0, 300.0f, 900.0f);
  s.shows();
  s.press("Bass");
  const float before = s.card().rows()[s.row("Bass")].share, pad = s.card().rows()[s.row("Pad")].share;
  s.d.click(centre(s.w->tools().find("eq-line")->rect()));
  s.d.click(s.at(14.0, 500.0f));  // (a cut of the Bass, beside the card)
  s.d.advance(0.3);
  REQUIRE(s.w->following());
  const float after = s.card().rows()[s.row("Bass")].share;
  CHECK(after < 0.5f * before);
  CHECK(s.card().rows()[s.row("Pad")].share > pad);
  // As without following.
  s.shows();
  s.d.advance(0.3);
  CHECK(s.card().rows()[s.row("Bass")].share == doctest::Approx(after));
}

// ---- while the song plays ------------------------------------------------------------------------------------------------------

TEST_CASE("VS.19 solo: while it plays the silenced ones stay in the stereo image and in its numbers, as they are printed") {
  Card s(true, 800);
  StereoPane& image = s.w->stereo();
  const auto live = [&](const char* name, float db) { s.port.live[s.port.byName(name)->source] = vtest::steady(column({{500.0f, db}})); };
  constexpr std::pair<const char*, float> kPlaying[] = {{"Drums", -30.0f}, {"Bass", -20.0f}, {"Pad", -23.0f}, {"Keys", -26.0f}, {"Echo", -40.0f}};
  for (const auto& [name, db] : kPlaying) live(name, db);
  s.d.advance(0.5);
  s.ctx.play();
  double beat = 0.0;
  bool alone = false;
  const auto play = [&](double seconds) {
    for (int i = 0; i < static_cast<int>(seconds * 50.0); ++i) {
      const double next = beat + 0.04;
      for (const auto& [name, db] : kPlaying)
        if (!alone || std::string(name) == "Pad") s.print(name, beat, next, column({{500.0f, db}}));  // (a solo prints over nobody else)
      for (auto& [n, c] : s.port.live) c.centre += 960.0;
      beat = next;
      s.transport.setPlayheadTick(static_cast<Ticks>(beat * kBeat));
      s.d.advance(0.02);
    }
  };
  s.d.drag({image.plot().xOf(-0.5f), image.plot().yOf(200.0f)}, {image.plot().xOf(0.5f), image.plot().yOf(1000.0f)}, 4, mod::kShift);
  s.d.leave();
  play(2.0);
  REQUIRE(s.card().when().find("The last second") == 0);
  std::map<std::string, float> shares, levels;
  for (const HighlightReadout::Row& r : s.card().rows()) shares[r.name] = r.share;
  for (const char* n : {"Drums", "Bass", "Pad", "Keys"}) levels[n] = image.shown(s.port.byName(n)->source, 500.0f).level;
  REQUIRE(levels["Bass"] > 0.1f);
  s.press("Pad");
  alone = true;
  for (const char* n : {"Drums", "Bass", "Keys", "Echo"}) s.port.live.erase(s.port.byName(n)->source);  // silent now
  play(3.0);
  CHECK(s.ctx.playing());
  REQUIRE(s.card().rows().size() == shares.size());
  for (const HighlightReadout::Row& r : s.card().rows()) {
    CAPTURE(r.name);
    CHECK(r.share == doctest::Approx(shares[r.name]).epsilon(0.03));
    CHECK_FALSE(r.outdated);
  }
  for (const char* n : {"Drums", "Bass", "Pad", "Keys"}) {
    CAPTURE(n);
    CHECK(image.shown(s.port.byName(n)->source, 500.0f).level == doctest::Approx(levels[n]).epsilon(0.12));
  }
  CHECK(s.card().remarks().empty());
  // Past what was ever played of them they are not known, and the card says who.
  beat = 17.0;
  play(1.6);
  CHECK(image.shown(s.port.byName("Bass")->source, 500.0f).level < 0.05f);
  REQUIRE_FALSE(s.card().remarks().empty());
  CHECK(s.card().remarks().front().find("Not heard here yet, so not counted: Drums, Bass, Keys and 1 more") == 0);
  // The soloed one has its row, also while he pauses: with it goes the way back.
  s.port.live.clear();
  alone = true;
  for (int i = 0; i < 100; ++i) {
    beat += 0.04;
    s.transport.setPlayheadTick(static_cast<Ticks>(beat * kBeat));
    s.d.advance(0.02);
  }
  CHECK(s.soloed() == "Pad");
  REQUIRE_FALSE(s.card().rows().empty());
  CHECK(s.card().rows()[s.row("Pad")].percent == "0 %");
  s.press("Pad");
  CHECK(s.soloed().empty());
  // A solo of the mixer is as ever: only who is heard is there.
  beat = 4.0;
  s.port.live.clear();
  live("Pad", -23.0f);
  s.mixer("Pad");
  play(2.0);
  CHECK(s.names() == "Pad");
}

// ---- its room ------------------------------------------------------------------------------------------------------------------

TEST_CASE("VS.19 solo: in a narrow window the names give way, never the buttons; a soloed one keeps its row") {
  for (const float scale : {1.0f, 2.0f}) {
    CAPTURE(scale);
    vtest::Stage s(static_cast<uint32_t>(620.0f * scale), static_cast<uint32_t>(480.0f * scale), scale);
    for (int i = 0; i < 12; ++i) {
      s.track("A very long track name " + std::to_string(i), 0x8499F0);
      s.port.store.write(static_cast<uint32_t>(i), 0.0, 64.0 * kBeat, 1, column({{500.0f, -20.0f - static_cast<float>(i)}}));
      s.port.store.flush(static_cast<uint32_t>(i));
    }
    VisualizerWindow& w = s.open({100, 100, 380, 230});
    s.bars(w, 0, 20);
    s.d.step();
    s.d.drag({w.print().xOfTick(8.0 * kBeat), w.print().yOfRow(dsp::sourceRowOf(200.0f))}, {w.print().xOfTick(60.0 * kBeat), w.print().yOfRow(dsp::sourceRowOf(1000.0f))}, 6, mod::kShift);
    s.d.leave();
    s.d.advance(0.3);
    const HighlightReadout& card = w.readout();
    const auto fits = [&] {
      const IRect in = card.card();
      REQUIRE_FALSE(in.empty());
      CHECK(intersect(in, card.rect()) == in);
      for (size_t i = 0; i < card.rows().size(); ++i) {
        CHECK(intersect(card.rowRect(i), in) == card.rowRect(i));
        if (card.rows()[i].source < 0) {
          CHECK(card.eqRect(i).empty());  // (the others are no track)
          continue;
        }
        CHECK_FALSE(card.eqRect(i).empty());
        CHECK(intersect(card.eqRect(i), in) == card.eqRect(i));
        const IRect solo = card.soloRect(i);
        CHECK(intersect(solo, in) == solo);
        CHECK(solo.right() < card.eqRect(i).x);
        CHECK(solo.w == static_cast<int32_t>(18.0f * scale));
      }
      CHECK(intersect(card.showsRect(), in) == card.showsRect());
    };
    fits();
    REQUIRE(card.rows().size() == 2);
    s.d.click(centre(card.soloRect(0)));
    s.d.leave();
    s.d.advance(0.2);
    CHECK(card.solo().on());
    fits();
    // Louder ones come by: it stays.
    const std::string name = card.rows()[0].name;
    for (const uint32_t i : {5u, 6u, 7u}) s.port.store.write(i, 0.0, 64.0 * kBeat, 1, column({{500.0f, -5.0f}})), s.port.store.flush(i);
    s.port.changed();
    s.d.advance(0.3);
    fits();
    CHECK(std::any_of(card.rows().begin(), card.rows().end(), [&](const HighlightReadout::Row& r) { return r.name == name; }));
    // Scrolled out of sight the card waits at the edge.
    s.bars(w, 30, 50);
    s.d.advance(0.2);
    fits();
    s.d.press("Escape");
    s.d.advance(0.1);
    CHECK(card.card().empty());
    CHECK_FALSE(card.solo().on());
  }
}

TEST_CASE("VS.19 solo: shown too: nothing moves under the pointer when the list of names gets short") {
  vtest::Stage s(1000, 560);
  for (int i = 0; i < 12; ++i) {
    s.track("A long track name " + std::to_string(i), 0x8499F0);
    s.port.store.write(static_cast<uint32_t>(i), 0.0, 64.0 * kBeat, 1, column({{500.0f, -20.0f - static_cast<float>(i)}}));
    s.port.store.flush(static_cast<uint32_t>(i));
  }
  VisualizerWindow& w = s.open({0, 0, 980, 540});
  s.bars(w, 0, 20);
  s.d.step();
  const int32_t names = w.legend().rect().h, tools = w.tools().rect().y;
  s.d.drag({w.print().xOfTick(8.0 * kBeat), w.print().yOfRow(dsp::sourceRowOf(200.0f))}, {w.print().xOfTick(30.0 * kBeat), w.print().yOfRow(dsp::sourceRowOf(1000.0f))}, 6, mod::kShift);
  s.d.leave();
  s.d.advance(0.3);
  const IRect was = w.readout().card();
  s.d.click(centre(w.readout().showsRect()));
  for (size_t i = 0; i < 3; ++i) {
    s.d.click(centre(w.readout().soloRect(i)));
    s.d.advance(0.2);
    REQUIRE(w.legend().items().size() == 1);
    CHECK(w.readout().card() == was);
    CHECK(w.tools().rect().y == tools);
  }
  s.d.press("Escape");
  s.d.advance(0.1);
  CHECK(w.legend().items().size() == 12);
  CHECK(w.legend().rect().h == names);
  // A mixer's solo gives the room to the picture, as ever.
  const doc::ops::EditResult e = doc::ops::soloTrack(*s.ctx.doc(), s.port.list[0].track, false);
  REQUIRE(e.ok());
  REQUIRE(s.ctx.store().dispatch(e->command).ok());
  s.d.advance(0.1);
  CHECK(w.legend().rect().h < names);
}

TEST_CASE("VS.19 solo pictures" * doctest::test_suite("slow")) {
  const auto rowOf = [](const VisualizerWindow& w, std::string_view name) {
    for (size_t i = 0; i < w.readout().rows().size(); ++i)
      if (w.readout().rows()[i].name == name) return i;
    return size_t{0};
  };
  const auto pictures = [&](const std::string& tag, vtest::Stage& s, VisualizerWindow& w, const char* first, const char* second) {
    s.d.leave();
    s.d.advance(1.0);
    s.save("solo_" + tag + "_none");
    s.d.click(centre(w.readout().soloRect(rowOf(w, first))));
    s.d.leave();
    s.d.advance(1.0);
    s.save("solo_" + tag + "_heard");
    s.d.click(centre(w.readout().showsRect()));
    s.d.leave();
    s.d.advance(1.0);
    s.save("solo_" + tag + "_shown");
    s.d.click(centre(w.readout().soloRect(rowOf(w, second))));
    s.d.leave();
    s.d.advance(1.0);
    s.save("solo_" + tag + "_group");
  };
  {
    vtest::Stage s(1280, 760);
    s.stereo = true;
    REQUIRE(s.d.enableGpu().ok());
    s.song();
    VisualizerWindow& w = s.open({0, 0, 1280, 760});
    s.bars(w, 8, 16);
    s.d.advance(0.5);
    const auto at = [&](double bar, float hz) { return Vec2{w.print().xOfTick(bar * static_cast<double>(vtest::kBar)), w.print().yOfRow(dsp::sourceRowOf(hz))}; };
    s.d.drag(at(9.9, 170.0f), at(11.6, 1500.0f), 5, mod::kShift);
    pictures("song", s, w, "Pad", "Drums");
    w.turn().setMode(TurnMode::Turned);
    s.d.advance(1.5);
    s.save("solo_turned_shown");
    s.d.click(centre(w.readout().showsRect()));
    s.d.leave();
    s.d.advance(1.0);
    s.save("solo_turned_heard");
  }
  {
    vtest::Stage s(620, 480);
    REQUIRE(s.d.enableGpu().ok());
    s.song();
    VisualizerWindow& w = s.open({0, 0, 380, 420});
    s.bars(w, 8, 16);
    s.d.advance(0.5);
    const auto at = [&](double bar, float hz) { return Vec2{w.print().xOfTick(bar * static_cast<double>(vtest::kBar)), w.print().yOfRow(dsp::sourceRowOf(hz))}; };
    s.d.drag(at(9.9, 170.0f), at(11.6, 1500.0f), 5, mod::kShift);
    pictures("narrow", s, w, "Pad", "Drums");
  }
}
