// VS.33: the Visualizer follows the arrangement's selection (src/views/src/visualizer/visualizer_follow.cpp), in the real shell and by
// real clicks on the arrangement's headers and clips and on the names in the window: what is selected is what is shown, the names select
// there; the hand at work in the window, the tool, the highlight and a solo of its card while the selection changes; a mixer's solo;
// another project; an EQ opened from its device; the button Follow, on, off and remembered.

#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <functional>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "../../src/views/src/visualizer/eq_brush_tool.h"
#include "../../src/views/src/visualizer/eq_lines.h"
#include "../../src/views/src/visualizer/highlight_readout.h"
#include "../../src/views/src/visualizer/visualizer_window.h"
#include "pq/document/commands.h"
#include "pq/document/edit_tracks.h"
#include "pq/ui/image.h"
#include "pq/ui/overlay.h"
#include "pq/ui/test_driver.h"
#include "pq/views/arrangement/arrangement.h"
#include "pq/views/fake_transport.h"
#include "pq/views/shell/shell.h"
#include "pq/views/view_steps.h"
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
constexpr auto kBeat = static_cast<double>(kPpq);
constexpr doc::TrackId kNobody{0xABCDEF};

// The project "arrangement": Drums, Bass, Keys (Piano, Pads (Strings)), FX (Riser), the master; a tone at 500 Hz of each over 16 beats.
struct Both {
  FakeTransport transport;
  ViewContext ctx{transport};
  vtest::TestVisualizerPort port;
  TestDriver d{1400, 1300};  // (the window in the middle: rows above it, the master under it)
  std::unique_ptr<Shell> shell;
  ArrangementView* arr = nullptr;
  VisualizerWindow* w = nullptr;

  explicit Both(bool opened = true) {
    REQUIRE(ctx.openProject(views::test::fixtureDir("arrangement")).ok());
    ctx.setVisualizerPort(&port);
    auto s = Shell::create(d.tree(), ctx);
    REQUIRE_MESSAGE(s.ok(), (s.ok() ? "" : s.error().message));
    shell = std::move(*s);
    arr = dynamic_cast<ArrangementView*>(d.find("main/body/top/track-area/arrangement"));
    REQUIRE(arr != nullptr);
    ctx.setDetailVisible(false);
    d.tree().layoutNow();
    arr->setTimeView(0.0, 40.0 / static_cast<double>(kBar));
    list();
    if (opened) open();
  }
  ~Both() { d.tree().setRoot(std::make_unique<Widget>()); }

  // What the service would list: every track there is.
  void list() {
    port.list.clear();
    doc::forEachTrack(*ctx.doc(), [&](const doc::Track& t, const doc::Track* parent) {
      if (t.kind == doc::TrackKind::Master) return;
      VisualizerSource s;
      s.source = static_cast<uint32_t>(port.list.size());
      s.track = t.id, s.name = t.name, s.rgb = t.colour.rgb;
      if (parent != nullptr) s.parent = parent->id;
      s.group = t.kind == doc::TrackKind::Group, s.isReturn = t.kind == doc::TrackKind::Return;
      port.list.push_back(s);
      dsp::SourceColumn c;
      const auto at500 = static_cast<uint32_t>(dsp::sourceRowOf(500.0f));
      c.power[at500] = std::pow(10.0f, -2.0f - 0.1f * static_cast<float>(s.source));
      c.width[at500 / dsp::SourceColumn::kWidthRows] = 0.2f;
      c.frames = 512.0, c.silent = false;
      port.store.write(s.source, 0.0, 16.0 * kBeat, s.revision, c);
      port.store.flush(s.source);
    });
  }
  void open() {
    ViewPrefs p = ctx.viewPrefs();
    p.visualizerX = 0.0f, p.visualizerY = 560.0f, p.visualizerW = 1400.0f, p.visualizerH = 420.0f;
    p.visualizerStereo = false;
    ctx.setViewPrefs(p);
    toggleVisualizer(shell->overlay(), ctx);
    w = findVisualizer(shell->overlay());
    REQUIRE(w != nullptr);
    d.tree().layoutNow();
    w->print().setTimeView(0.0, 1390.0 / (4.0 * static_cast<double>(kBar)));
    d.advance(0.1);
  }
  void close() {
    toggleVisualizer(shell->overlay(), ctx);
    d.advance(0.1);
    REQUIRE(findVisualizer(shell->overlay()) == nullptr);
    w = nullptr;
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
  // The row in view, above the window.
  int32_t row(const std::string& name) {
    const doc::TrackId t = id(name);
    const auto rows = arr->rows();
    for (size_t i = 0; i < rows.size(); ++i)
      if (rows[i].id == t) {
        arr->revealRow(static_cast<int32_t>(i));
        d.tree().layoutNow();
        return static_cast<int32_t>(i);
      }
    FAIL("no row " << name);
    return -1;
  }
  void clickAt(Vec2 at, Mods m) {
    REQUIRE((w == nullptr || !w->rect().contains(at)));
    d.click(at, m);
    d.advance(0.1);
  }
  void header(const std::string& name, Mods m = mod::kNone) {
    if (name != "Master") (void)row(name);  // (that one is pinned below)
    const IRect r = arr->header(id(name))->rect();
    clickAt({static_cast<float>(r.x + 40), static_cast<float>(r.y + 5)}, m);
  }
  void clip(const std::string& name, size_t i, Mods m = mod::kNone) {
    const IRect lane = arr->rowLaneRect(row(name));
    const doc::Track& t = *doc::findTrackPtr(*ctx.doc(), id(name));
    REQUIRE(i < t.clips.size());
    clickAt({arr->xOfTick(static_cast<double>(t.clips[i].start() + kBar / 2)) + 0.5f, static_cast<float>(lane.y + 7)}, m);
    REQUIRE(arr->selection().clips.size() >= 1);
  }
  // On a name in the window; twice as fast as it gets, on one place.
  IRect place(const std::string& name) const {
    for (size_t i = 0; i < w->legend().items().size(); ++i)
      if (w->legend().items()[i].name == name) return w->legend().itemRect(i);
    FAIL("no name " << name);
    return {};
  }
  void pick(const std::string& name) {
    d.click(centre(place(name)));
    d.advance(0.1);
  }
  void all() {
    REQUIRE_FALSE(w->back().backRect().empty());
    d.click(centre(w->back().backRect()));
    d.advance(0.1);
  }
  void esc() {
    d.tree().setFocus(&w->print());
    REQUIRE(d.keyDown(key::kEscape) != KeyResult::Unhandled);
    d.advance(0.1);
    REQUIRE(findVisualizer(shell->overlay()) == w);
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
    CHECK(arr->selection().tracks == ctx.selectedTracks());  // one selection, everywhere
    return joined(v);
  }
  // As the mixer's button does it.
  void solo(const std::string& name) {
    const doc::TrackId t = id(name);
    const doc::ops::EditResult e = ctx.pressSolo({&t, 1}, false);
    REQUIRE(e.ok());
    if (!e->empty()) REQUIRE(ctx.store().dispatch(e->command).ok());
    d.advance(0.1);
  }
  Vec2 at(double beat, float hz) const { return {w->print().xOfTick(beat * kBeat), w->print().yOfRow(static_cast<double>(dsp::sourceRowOf(hz)))}; }
  // Whether the window looked at what is to be shown at all, since the last question.
  bool refreshed() { return std::exchange(port.shown, kNobody) != kNobody; }
  HighlightReadout& card() const { return w->readout(); }
  std::string rows() const {
    std::vector<std::string> v;
    for (const auto& r : card().rows()) v.push_back(r.name);
    std::sort(v.begin(), v.end());
    return joined(v);
  }
  void press(const std::string& name) {
    for (size_t i = 0; i < card().rows().size(); ++i)
      if (card().rows()[i].name == name) {
        const IRect s = card().soloRect(i);
        REQUIRE_FALSE(s.empty());
        d.click(centre(s));
        d.advance(0.1);
        return;
      }
    FAIL("no row " << name);
  }
  void around() {
    d.drag(at(4.0, 300.0f), at(8.0, 800.0f), 6, mod::kShift);
    d.leave();
    d.advance(0.3);
    REQUIRE(card().tool(HighlightReadout::On::Song).has());
  }
};

}  // namespace

TEST_CASE("VS.33 follow: what is selected in the arrangement is what the Visualizer shows") {
  Both b;
  CHECK(b.w->followToggle().on());
  CHECK(b.selected() == "");
  CHECK(b.drawn() == "Drums Bass Keys FX");
  // A track by its header, and by one of its clips: alone; the names are of all that is beside it.
  b.header("Bass");
  CHECK(b.drawn() == "Bass");
  CHECK(b.names() == "Drums Bass Keys FX");
  CHECK(b.w->target().track == b.id("Bass"));
  b.clip("Drums", 0);
  CHECK(b.drawn() == "Drums");
  CHECK(b.w->target().track == b.id("Drums"));
  // A group: its tracks one by one; the EQ is the group's.
  b.header("Keys");
  CHECK(b.drawn() == "Piano Pads");
  CHECK(b.names() == "Piano Pads");
  CHECK(b.w->target().track == b.id("Keys"));
  b.clip("Piano", 0);
  CHECK(b.drawn() == "Piano");
  CHECK(b.names() == "Piano Pads");
  b.header("Pads");
  CHECK(b.drawn() == "Strings");
  // The master: everything, and its EQ.
  b.header("Master");
  CHECK(b.selected() == "Master");
  CHECK(b.drawn() == "Drums Bass Keys FX");
  CHECK(b.w->target().track == b.id("Master"));
  // Several: those, wherever they are. A group and one that is in it: the group.
  b.header("Bass");
  b.header("Piano", mod::kCtrl);
  CHECK(b.drawn() == "Bass Piano");
  CHECK(b.names() == "Bass Piano");
  CHECK_FALSE(b.w->target().track.valid());
  b.header("Keys", mod::kCtrl);
  CHECK(b.drawn() == "Bass Keys");
  b.header("Bass", mod::kCtrl);
  CHECK(b.selected() == "Keys Piano");
  CHECK(b.drawn() == "Piano Pads");
  // Another one of them is worked on (a block of it clicked in the circuit: CV.2): all of them are still what is seen, and nothing is looked up.
  b.header("Bass");
  b.header("Piano", mod::kCtrl);
  REQUIRE(b.drawn() == "Bass Piano");
  REQUIRE(b.ctx.selectedTrack() == b.id("Bass"));
  (void)b.refreshed();
  b.ctx.setSelectedTracks(b.arr->selection().tracks, b.id("Piano"));
  b.d.advance(0.1);
  CHECK(b.ctx.selectedTrack() == b.id("Piano"));
  CHECK(b.selected() == "Bass Piano");
  CHECK(b.drawn() == "Bass Piano");
  CHECK_FALSE(b.refreshed());
  b.header("Drums", mod::kCtrl);  // selected in the arrangement again: the first one, as ever
  CHECK(b.ctx.selectedTrack() == b.id("Drums"));
  // It opens on what is selected.
  b.header("Drums");
  b.close();
  b.clip("Bass", 1);
  b.open();
  CHECK(b.drawn() == "Bass");
}

TEST_CASE("VS.33 follow: the names of the Visualizer select in the arrangement") {
  Both b;
  b.pick("Bass");
  CHECK(b.selected() == "Bass");
  CHECK(b.drawn() == "Bass");
  b.pick("Drums");
  CHECK(b.selected() == "Drums");
  CHECK(b.drawn() == "Drums");
  b.pick("Drums");  // the lit one again: what it is a part of
  CHECK(b.selected() == "Master");
  CHECK(b.drawn() == "Drums Bass Keys FX");
  // A group by a click or a double-click; the second click is not one on what is there now.
  for (const bool twice : {false, true}) {
    CAPTURE(twice);
    if (twice) b.d.doubleClick(centre(b.place("Keys"))), b.d.advance(0.1);
    else b.pick("Keys");
    CHECK(b.selected() == "Keys");
    CHECK(b.drawn() == "Piano Pads");
    b.all();
    CHECK(b.selected() == "Master");
    CHECK(b.drawn() == "Drums Bass Keys FX");
  }
  // In a group: the lit one again is the group; All is the master from anywhere; Esc goes up by one.
  b.pick("Keys");
  b.pick("Piano");
  CHECK(b.drawn() == "Piano");
  b.pick("Piano");
  CHECK(b.selected() == "Keys");
  b.pick("Pads");
  b.pick("Strings");
  CHECK(b.selected() == "Strings");
  b.all();
  CHECK(b.selected() == "Master");
  b.header("Strings");
  for (const char* up : {"Pads", "Keys", "Master"}) {
    b.esc();
    CHECK(b.selected() == up);
  }
  CHECK(b.drawn() == "Drums Bass Keys FX");
}

TEST_CASE("VS.33 follow (BR25.B): Shift+click on a name selects all tracks up to it, Ctrl+click one more or less, as on the headers") {
  Both b;
  const auto pick = [&](const std::string& name, Mods m) {
    b.d.click(centre(b.place(name)), m);
    b.d.advance(0.1);
  };
  b.pick("Bass");
  pick("FX", mod::kShift);
  CHECK(b.selected() == "Bass Keys Piano Pads Strings FX");  // (Keys is open in the arrangement: what is in it is listed there)
  CHECK(b.drawn() == "Bass Keys FX");
  pick("Bass", mod::kCtrl);
  CHECK(b.drawn() == "Keys FX");
  b.header("Piano");
  pick("Pads", mod::kShift);
  CHECK(b.selected() == "Piano Pads");
  CHECK(b.drawn() == "Piano Pads");
  pick("Pads", mod::kCtrl);
  CHECK(b.selected() == "Piano");
  // A plain click is one track again. With Follow off the names select nothing, held key or not.
  b.header("Drums");
  b.pick("Bass");
  CHECK(b.selected() == "Bass");
  b.d.click(centre(b.w->followToggle().rect()));
  b.d.advance(0.1);
  REQUIRE_FALSE(b.w->followToggle().on());
  pick("Drums", mod::kShift);
  CHECK(b.selected() == "Bass");
}

TEST_CASE("VS.33 follow: the same track again, or another clip of it, changes nothing; a clip stays selected") {
  Both b;
  b.clip("Bass", 0);
  (void)b.refreshed();
  b.clip("Bass", 1);
  CHECK_FALSE(b.refreshed());
  b.header("Bass");
  CHECK_FALSE(b.refreshed());
  b.clip("Drums", 0);
  CHECK(b.refreshed());
  // (An EQ of that track opened: nothing else is to be selected for it.)
  const auto clips = b.arr->selection().clips.size();
  openVisualizer(b.shell->overlay(), b.ctx, b.id("Drums"));
  CHECK(b.arr->selection().clips.size() == clips);
  CHECK(b.w->tools().mode() == PlotMode::EqLine);
}

TEST_CASE("VS.33 follow: never under a hand that is at work in the window, and the tool stays in it") {
  Both b;
  b.header("Bass");
  b.w->tools().setMode(PlotMode::EqBrush);
  b.d.advance(0.1);
  const auto painted = [&](const char* name) { return doc::paintEq(*b.ctx.doc(), doc::PaintTarget{b.id(name)}).has_value(); };
  b.d.move(b.at(2.0, 500.0f));
  b.d.down(b.at(2.0, 500.0f));
  b.d.move(b.at(3.0, 500.0f));
  REQUIRE(b.w->brush().holding());
  b.arr->selectTrack(b.id("Drums"), mod::kNone, false);  // (by a key, or another window)
  b.d.advance(0.3);
  CHECK(b.drawn() == "Bass");
  b.d.move(b.at(4.0, 500.0f));
  CHECK(b.w->brush().holding());
  b.d.up(b.at(4.0, 500.0f));
  for (int i = 0; i < 2000 && b.w->brush().waiting() != 0; ++i) b.d.advance(0.016);
  b.d.advance(0.1);
  CHECK(b.drawn() == "Drums");
  CHECK(painted("Bass"));
  CHECK_FALSE(painted("Drums"));
  CHECK(b.w->tools().mode() == PlotMode::EqBrush);
  // Further out, too: the hand is not on the picture.
  b.header("Master");
  CHECK(b.w->tools().mode() == PlotMode::EqBrush);
  CHECK(b.w->target().track == b.id("Master"));
  // Two that share no EQ: nothing to draw on; with the next one it is in the hand again.
  b.header("Bass");
  b.header("Piano", mod::kCtrl);
  CHECK(b.w->tools().mode() == PlotMode::Find);
  b.header("Drums");
  CHECK(b.w->tools().mode() == PlotMode::EqBrush);
  // Not later, after it could have been taken again.
  b.header("Bass");
  b.header("Piano", mod::kCtrl);
  REQUIRE(b.w->tools().mode() == PlotMode::Find);
  b.d.click(centre(b.w->followToggle().rect()));
  b.all();
  REQUIRE(b.drawn() == "Drums Bass Keys FX");
  b.d.click(centre(b.w->followToggle().rect()));
  b.d.advance(0.1);
  b.header("Drums");
  CHECK(b.drawn() == "Drums");
  CHECK(b.w->tools().mode() == PlotMode::Find);
  // A highlight that is being drawn; and one selection after the other: the last one counts.
  b.w->tools().setMode(PlotMode::Find);
  b.d.move(b.at(4.0, 300.0f), mod::kShift);
  b.d.down(b.at(4.0, 300.0f), PointerButton::Left, mod::kShift);
  b.d.move(b.at(6.0, 600.0f), mod::kShift);
  b.arr->selectTrack(b.id("Keys"), mod::kNone, false);
  b.arr->selectTrack(b.id("Bass"), mod::kNone, false);
  b.d.advance(0.2);
  CHECK(b.drawn() == "Drums");
  b.d.move(b.at(8.0, 800.0f), mod::kShift);
  b.d.up(b.at(8.0, 800.0f), PointerButton::Left, mod::kShift);
  b.d.advance(0.2);
  CHECK(b.drawn() == "Bass");
  // It stays, and is measured on what is shown now.
  CHECK(b.card().tool(HighlightReadout::On::Song).has());
  b.header("Keys");
  b.d.advance(0.3);
  CHECK(b.card().tool(HighlightReadout::On::Song).has());
  CHECK(b.rows() == "Pads Piano");
}

TEST_CASE("VS.33 follow: a solo of the mixer is shown where nothing narrower is selected") {
  Both b;
  b.solo("Bass");
  CHECK(b.drawn() == "Bass");
  b.header("Drums");
  CHECK(b.drawn() == "Drums");
  b.header("Keys");
  CHECK(b.drawn() == "Piano Pads");
  b.solo("FX");
  CHECK(b.drawn() == "Piano Pads");  // (it was thrown away with every change of the solo)
  b.header("Master");
  CHECK(b.drawn() == "Riser");
  // The master's EQ opened from its device: everything, in spite of the solo; until something is selected again.
  openVisualizer(b.shell->overlay(), b.ctx, b.id("Master"));
  b.d.advance(0.1);
  CHECK(b.drawn() == "Drums Bass Keys FX");
  CHECK(b.w->target().track == b.id("Master"));
  b.all();
  CHECK(b.drawn() == "Riser");
  b.solo("FX");
  CHECK(b.drawn() == "Drums Bass Keys FX");
  // VS.34: in the selected group, who is soloed; its own EQ opened from its device: all of it, until something is selected again.
  b.header("Keys");
  b.solo("Piano");
  CHECK(b.drawn() == "Piano");
  CHECK(b.w->target().track == b.id("Piano"));
  openVisualizer(b.shell->overlay(), b.ctx, b.id("Keys"));
  b.d.advance(0.1);
  CHECK(b.drawn() == "Piano Pads");
  CHECK(b.w->target().track == b.id("Keys"));
  b.header("Bass");
  CHECK(b.drawn() == "Bass");
  b.header("Keys");
  CHECK(b.drawn() == "Piano");
  b.solo("Piano");
  CHECK(b.drawn() == "Piano Pads");
}

TEST_CASE("VS.33 follow: the solo of the highlight's card while the selection changes") {
  for (const bool shows : {false, true}) {
    CAPTURE(shows);
    Both b;
    ViewPrefs p = b.ctx.viewPrefs();
    p.visualizerSoloShows = shows;
    b.ctx.setViewPrefs(p);
    b.header("Master");
    b.around();
    b.press("Bass");
    REQUIRE(b.card().solo().on());
    CHECK(b.drawn() == (shows ? "Bass" : "Drums Bass Keys FX"));
    // One beside it, in the arrangement: he is seen, the solo goes on with the Bass, whose S is still there.
    b.header("Drums");
    CHECK(b.drawn() == "Drums");
    CHECK(b.rows() == "Bass Drums FX Keys");
    CHECK(b.card().solo().soloed(b.id("Bass")));
    // By the names of the card, and by the list.
    b.pick("Drums");
    CHECK(b.selected() == "Master");
    CHECK(b.drawn() == (shows ? "Bass" : "Drums Bass Keys FX"));
    CHECK(b.card().solo().on());
    // Where there is no Bass: it ends, as it does with a group that is opened in the names.
    b.header("Keys");
    CHECK_FALSE(b.card().solo().on());
    CHECK(b.drawn() == "Piano Pads");
    CHECK(b.rows() == "Pads Piano");
    // Ended by its own button: what is selected is seen, as before it.
    b.press("Piano");
    b.press("Piano");
    CHECK_FALSE(b.card().solo().on());
    CHECK(b.drawn() == "Piano Pads");
    CHECK(b.selected() == "Keys");
  }
}

TEST_CASE("VS.33 follow: an EQ that is opened selects its track; another project begins with everything") {
  Both b;
  b.header("Drums");
  openVisualizer(b.shell->overlay(), b.ctx, b.id("Strings"));
  b.d.advance(0.1);
  CHECK(b.selected() == "Strings");
  CHECK(b.drawn() == "Strings");
  CHECK(b.w->tools().mode() == PlotMode::EqLine);
  // The tracks of the next project have the same ids.
  b.header("Bass");
  REQUIRE(b.ctx.openProject(views::test::fixtureDir("arrangement")).ok());
  if (b.port.changed) b.port.changed();
  b.d.advance(0.1);
  CHECK(b.drawn() == "Drums Bass Keys FX");
  b.header("Bass");
  CHECK(b.drawn() == "Bass");
}

TEST_CASE("VS.33 follow: switched off, what is shown stays and the names pick for themselves; it is remembered") {
  Both b;
  b.header("Keys");
  const auto toggle = [&] {
    b.d.click(centre(b.w->followToggle().rect()));
    b.d.advance(0.1);
  };
  toggle();
  CHECK_FALSE(b.ctx.viewPrefs().visualizerFollow);
  CHECK(b.drawn() == "Piano Pads");
  b.header("Bass");
  CHECK(b.drawn() == "Piano Pads");
  b.pick("Piano");
  CHECK(b.drawn() == "Piano");
  CHECK(b.selected() == "Bass");
  b.all();  // (undoes the last pick, then the next)
  CHECK(b.drawn() == "Piano Pads");
  b.all();
  CHECK(b.drawn() == "Drums Bass Keys FX");
  // A new window is as the last one was.
  b.close();
  b.open();
  CHECK_FALSE(b.w->followToggle().on());
  CHECK(b.drawn() == "Drums Bass Keys FX");
  // On again: what is selected.
  toggle();
  CHECK(b.ctx.viewPrefs().visualizerFollow);
  CHECK(b.drawn() == "Bass");
  // Several, and off: just those, and there is a way back from them.
  b.header("Drums", mod::kCtrl);
  toggle();
  CHECK(b.drawn() == "Drums Bass");
  b.all();
  CHECK(b.drawn() == "Drums Bass Keys FX");
}

TEST_CASE("VS.33 follow: the button and the names are apart in every window, and the names have their room") {
  Both b;
  for (const char* name : {"Master", "Strings"}) {
    b.header(name);
    for (float wide = VisualizerWindow::kMinW; wide <= 1400.0f; wide += 20.0f) {
      CAPTURE(wide);
      b.w->setGeometry({0.0f, 560.0f, wide, 420.0f});
      b.w->parent()->invalidateArrange();
      b.d.tree().layoutNow();
      const Legend& names = b.w->legend();
      const IRect follow = b.w->followToggle().rect(), &all = names.rect();
      CHECK(all.w >= 170);
      CHECK(follow.x >= b.w->rect().x);
      for (size_t i = 0; i < names.items().size(); ++i) {
        CHECK(intersect(names.itemRect(i), follow).empty());
        CHECK(names.itemRect(i).right() <= all.right());
        CHECK(names.itemRect(i).bottom() <= all.bottom());
      }
      CHECK(intersect(names.backRect(), follow).empty());
      for (const char* other : {"show-stereo", "show-spectrogram", "marks", "flat", "summed", "after", "find"}) {
        const Widget* o = b.w->find(other) != nullptr ? b.w->find(other) : b.w->tools().find(other);
        REQUIRE(o != nullptr);
        CHECK(intersect(o->rect(), follow).empty());
        CHECK(intersect(o->rect(), all).empty());
      }
    }
  }
}

// Leaves visualizer_follow_*.png in the test's working directory for a person to look at.
// VS.32: Ctrl+Z in the window. What is seen, and what is selected for it, are one step.
TEST_CASE("VS.33 follow: a name that is clicked in the window is one step to take back, the selection with it; selecting in the arrangement is none") {
  Both b;
  const auto undo = [&] { REQUIRE(b.d.press("Ctrl+Z") == KeyResult::Action); b.d.advance(0.1); };
  const auto redo = [&] { REQUIRE(b.d.press("Ctrl+Y") == KeyResult::Action); b.d.advance(0.1); };
  const auto is = [&] { return b.selected() + " | " + b.drawn() + " | " + b.names(); };
  const doc::Snapshot doc = b.ctx.doc();
  b.header("Bass");
  CHECK(b.w->steps().size() == 0);
  std::vector<std::string> was{is()}, name;
  const auto step = [&](const char* label, const std::function<void()>& act) {
    CAPTURE(label);
    act();
    CHECK(b.w->steps().cursor() == was.size());
    CHECK(b.ctx.undoLabel() == label);
    was.push_back(is());
    CHECK(was.back() != was[was.size() - 2]);
    name.push_back(label);
  };
  step("Show Drums", [&] { b.pick("Drums"); });
  step("Open Keys", [&] { b.pick("Keys"); });
  step("Show Piano", [&] { b.pick("Piano"); });
  step("Show All", [&] { b.esc(); });
  step("Leave Keys", [&] { b.esc(); });
  step("Open Keys", [&] { b.d.doubleClick(centre(b.place("Keys"))), b.d.advance(0.1); });
  step("Open Pads", [&] { b.pick("Pads"); });
  step("Leave Pads", [&] { b.all(); });
  for (int twice = 0; twice < 2; ++twice) {
    for (size_t i = was.size() - 1; i > 0; --i) {
      CAPTURE(i);
      undo();
      CHECK(is() == was[i - 1]);
      CHECK(b.ctx.status() == "Undo " + name[i - 1]);
    }
    CHECK_FALSE(b.ctx.canUndo());
    if (twice == 1) break;
    for (size_t i = 1; i < was.size(); ++i) {
      CAPTURE(i);
      redo();
      CHECK(is() == was[i]);
    }
  }
  CHECK(b.ctx.doc() == doc);
  // Several tracks, and a clip, that were selected in the arrangement are selected again.
  b.header("Bass");
  b.header("Piano", mod::kCtrl);
  b.pick("Bass");
  CHECK(b.ctx.undoLabel() == "Show Bass");
  undo();
  CHECK(is() == "Bass Piano | Bass Piano | Bass Piano");
  b.clip("Bass", 1);
  const doc::ClipRef clip = b.arr->selection().clips.front();
  b.pick("Drums");
  REQUIRE(b.arr->selection().clips.empty());
  undo();
  REQUIRE(b.arr->selection().clips.size() == 1);
  CHECK(b.arr->selection().clips.front().clip == clip.clip);
  CHECK(b.drawn() == "Bass");
}

TEST_CASE("VS.33 follow: what was selected in the arrangement since stays when another step is taken back; a track that is gone is left out") {
  Both b;
  const auto undo = [&] { REQUIRE(b.d.press("Ctrl+Z") == KeyResult::Action); b.d.advance(0.6); };
  b.pick("Drums");
  b.d.drag(b.at(8.0, 300.0f), b.at(4.0, 300.0f), 6, mod::kNone, PointerButton::Middle);  // (to the left: it begins at the start of the song)
  REQUIRE(b.w->steps().size() == 2);
  b.header("Bass");
  b.d.tree().setFocus(&b.w->print());
  undo();  // (the picture was moved)
  CHECK(b.drawn() == "Bass");
  undo();  // (the Drums were shown: before that it was everything)
  CHECK(b.selected() == "");
  CHECK(b.drawn() == "Drums Bass Keys FX");
  // A step and the track it is about, each taken back: they come again in the order they went.
  const auto redo = [&] { REQUIRE(b.d.press("Ctrl+Y") == KeyResult::Action); b.d.advance(0.6); };
  const auto listed = [&] { b.list(), b.port.changed(), b.d.advance(0.1); };
  doc::Track t = doc::makeTrack(b.ctx.store().ids().track(), doc::TrackKind::Audio, "New");
  REQUIRE(b.ctx.store().dispatch(doc::AddTrack{std::make_shared<const doc::Track>(std::move(t)), {}}).ok());
  listed();
  b.pick("New");
  CHECK(b.drawn() == "New");
  undo();
  REQUIRE(b.ctx.store().undo());  // from elsewhere
  listed();
  CHECK(b.ctx.redoLabel() == "Add Track");
  redo();
  listed();
  CHECK(b.ctx.redoLabel() == "Show New");
  redo();
  CHECK(b.selected() == "New");
  CHECK(b.drawn() == "New");
  // The track goes from elsewhere while another one is shown: the steps to it and from it are there, both ways, and it is left out in them.
  b.pick("Drums");
  REQUIRE(b.ctx.store().undo());
  listed();
  CHECK(b.drawn() == "Drums");
  const auto everything = [&] {
    CHECK(b.selected() == "");
    CHECK(b.drawn() == "Drums Bass Keys FX");
  };
  CHECK(b.ctx.undoLabel() == "Show Drums");
  undo();
  everything();
  CHECK(b.ctx.undoLabel() == "Show New");
  undo();
  everything();
  CHECK(b.ctx.redoLabel() == "Show New");
  redo();
  everything();
  CHECK(b.ctx.redoLabel() == "Show Drums");
  redo();
  CHECK(b.selected() == "Drums");
  CHECK(b.drawn() == "Drums");
  CHECK(b.ctx.redoLabel() == "Add Track");
}

TEST_CASE("VS.33 follow: a name taken back while the pictures follow a solo of the card is not there again when that ends") {
  for (const bool follow : {false, true}) {
    CAPTURE(follow);
    Both b;
    ViewPrefs p = b.ctx.viewPrefs();
    p.visualizerSoloShows = true;
    b.ctx.setViewPrefs(p);
    if (!follow) b.d.click(centre(b.w->followToggle().rect())), b.d.advance(0.1);
    b.around();
    b.pick("Drums");
    b.press("Bass");
    REQUIRE(b.card().solo().on());
    CHECK(b.drawn() == "Bass");
    CHECK(b.ctx.undoLabel() == "Show Drums");
    REQUIRE(b.d.press("Ctrl+Z") == KeyResult::Action);
    b.d.advance(0.1);
    if (b.card().solo().on()) {
      CHECK(b.drawn() == "Bass");
      b.press("Bass");
    }
    CHECK_FALSE(b.card().solo().on());
    CHECK(b.drawn() == "Drums Bass Keys FX");
  }
}

TEST_CASE("VS.33 follow: the button Follow is a step, and so are the names while it is off") {
  Both b;
  const auto undo = [&] { REQUIRE(b.d.press("Ctrl+Z") == KeyResult::Action); b.d.advance(0.1); };
  const auto redo = [&] { REQUIRE(b.d.press("Ctrl+Y") == KeyResult::Action); b.d.advance(0.1); };
  b.header("Keys");
  b.d.click(centre(b.w->followToggle().rect()));
  b.d.advance(0.1);
  CHECK(b.ctx.undoLabel() == "Follow Selection");
  b.pick("Piano");
  CHECK(b.ctx.undoLabel() == "Show Piano");
  b.all();
  CHECK(b.ctx.undoLabel() == "Show All");
  b.all();
  CHECK(b.ctx.undoLabel() == "Leave Keys");
  CHECK(b.drawn() == "Drums Bass Keys FX");
  b.header("Bass");
  b.d.tree().setFocus(&b.w->print());
  for (const char* back : {"Piano Pads", "Piano", "Piano Pads"}) {
    undo();
    CHECK(b.drawn() == back);
    CHECK(b.selected() == "Bass");  // (they have not selected anything)
  }
  undo();
  CHECK(b.w->followToggle().on());
  CHECK(b.ctx.viewPrefs().visualizerFollow);
  CHECK(b.drawn() == "Bass");  // what is selected now
  redo();
  CHECK_FALSE(b.w->followToggle().on());
  CHECK(b.drawn() == "Piano Pads");
  redo();
  CHECK(b.drawn() == "Piano");
}

TEST_CASE("VS.33 follow pictures" * doctest::test_suite("slow")) {
  Both b;
  REQUIRE(b.d.enableGpu().ok());
  const auto save = [&](const std::string& name) {
    Image img;
    for (int i = 0; i < 4; ++i) {
      auto r = b.d.render();
      REQUIRE_MESSAGE(r.ok(), (r.ok() ? "" : r.error().message));
      img = std::move(*r);
    }
    REQUIRE(writePng("visualizer_follow_" + name + ".png", img).ok());
  };
  b.clip("Bass", 0);
  save("track");
  b.header("Keys");
  save("group");
  b.w->setGeometry({200.0f, 560.0f, 380.0f, 400.0f});
  b.w->parent()->invalidateArrange();
  b.d.tree().layoutNow();
  b.header("Master");
  save("narrow");
}
