// T3.7 ViewContext: project I/O (save → reopen = identical document), unsaved-changes tracking, the dialog-driven
// file actions, undo/redo through History, transport routing through the port, loop sync, grid label, layout state,
// keymap binding.

#include <doctest/doctest.h>

#include <chrono>
#include <fstream>
#include <iterator>
#include <memory>
#include <ostream>
#include <string>
#include <thread>

#include "../support/late_edits.h"
#include "../support/ui_queue.h"
#include "pq/core/file_io.h"
#include "pq/document/commands.h"
#include "pq/document/serialize.h"
#include "pq/views/arrangement/arrangement.h"
#include "pq/views/fake_transport.h"
#include "pq/views/view_context.h"
#include "views_test_util.h"

using namespace pq;
using namespace pq::views;
using pq::views::test::ScriptedDialogs;

namespace {

void checkSameView(const doc::ViewState& a, const doc::ViewState& b) {
  REQUIRE(a.tracks.size() == b.tracks.size());
  for (const auto& [id, v] : a.tracks) {
    auto it = b.tracks.find(id);
    REQUIRE(it != b.tracks.end());
    CHECK(it->second.folded == v.folded);
    CHECK(it->second.height == v.height);
  }
  CHECK(a.lanes.size() == b.lanes.size());
}

}  // namespace

TEST_CASE("view context: picked paths map to project directories") {
  CHECK(projectDirFromPickedPath("C:\\Music\\Song\\project.pqd") == "C:\\Music\\Song");
  CHECK(projectDirFromPickedPath("C:/Music/Song/PROJECT.PQD") == "C:/Music/Song");
  CHECK(projectDirFromPickedPath("C:\\Music\\New Song.pqd") == "C:\\Music\\New Song");
  CHECK(projectDirFromPickedPath("C:\\Music\\Folder\\") == "C:\\Music\\Folder");
  CHECK(projectDirFromPickedPath("relative/dir") == "relative/dir");
  CHECK(projectDirFromPickedPath(".pqd") == ".pqd");
  CHECK(projectDirFromPickedPath("") == "");
  CHECK(projectNameOf("C:\\Music\\Song") == "Song");
  CHECK(projectNameOf("C:/Music/Song/") == "Song");
  CHECK(projectNameOf("") == "Untitled");
}

TEST_CASE("view context: a new context holds the default project, untitled and clean") {
  FakeTransport port;
  ViewContext ctx(port);
  doc::IdSource ids;
  CHECK(*ctx.doc() == *doc::makeDefaultProject(ids));
  CHECK(ctx.projectDir().empty());
  CHECK(ctx.projectName() == "Untitled");
  CHECK_FALSE(ctx.dirty());
  // The loop was handed to the transport once at construction.
  REQUIRE(port.count(FakeTransport::Call::SetLoop) == 1);
  CHECK(port.loop == TransportLoop{ctx.doc()->loop.start, ctx.doc()->loop.end, false});
}

TEST_CASE("view context: save then reopen gives an identical document") {
  FakeTransport port;
  ViewContext ctx(port);
  test::buildRichProject(ctx.store());
  CHECK(ctx.dirty());
  const doc::Snapshot before = ctx.doc();
  const doc::ViewState viewBefore = ctx.store().view();
  const std::string dir = test::tempDir("save_reopen");
  REQUIRE(ctx.saveProjectAs(dir).ok());
  CHECK_FALSE(ctx.dirty());
  CHECK(ctx.projectDir() == dir);
  CHECK(ctx.doc() == before);  // saving does not touch the document

  // A second context (as after a restart) and the same context (Ctrl+O on the open project).
  FakeTransport port2;
  ViewContext other(port2);
  REQUIRE(other.openProject(dir).ok());
  CHECK(*other.doc() == *before);
  checkSameView(other.store().view(), viewBefore);
  CHECK_FALSE(other.dirty());
  CHECK(other.store().history().entries().empty());
  CHECK(other.projectName() == pq::views::projectNameOf(dir));

  REQUIRE(ctx.openProject(dir).ok());
  CHECK(*ctx.doc() == *before);
  checkSameView(ctx.store().view(), viewBefore);
  // New ids continue after the loaded document's largest id.
  CHECK(ctx.store().ids().peek() > doc::maxEntityId(*ctx.doc()));
}

// AQ.4: one bad item in the file costs that item, not the project: it opens without it, says so, and the file as it was
// stays beside it; a good file opens as ever. A save reads back what it wrote.
TEST_CASE("view context: a damaged project opens without the damaged item; the file as it was is kept") {
  FakeTransport port;
  ViewContext ctx(port);
  test::buildRichProject(ctx.store());
  const std::string dir = test::tempDir("one_bad_item");  // (the status names the folder)
  REQUIRE(ctx.saveProjectAs(dir).ok());
  CHECK(ctx.status().rfind("Saved ", 0) == 0);
  CHECK(ctx.status().find("left out") == std::string::npos);
  const doc::Snapshot whole = ctx.doc();
  const auto read = [&](const char* name) {
    std::ifstream f(pq::pathFromUtf8(dir) / name, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(f), {});
  };
  std::string text = read("project.pqd");
  const size_t at = text.find("\"tracks\": [");
  REQUIRE(at != std::string::npos);
  text.insert(at, "\"sparkle\": 3,\n  ");
  {
    std::ofstream f(pq::pathFromUtf8(dir) / "project.pqd", std::ios::binary);
    f << text;
  }
  REQUIRE_FALSE(doc::checkSavedProject(dir).ok());
  for (int again = 0; again < 2; ++again) {  // twice: the same file is kept once
    REQUIRE(ctx.openProject(dir).ok());
    CHECK(*ctx.doc() == *whole);
    CHECK(ctx.status().find("without 1 damaged item") != std::string::npos);
    CHECK(ctx.status().find("sparkle") != std::string::npos);
    CHECK(ctx.status().find("project.before-repair.pqd") != std::string::npos);
    CHECK(read("project.before-repair.pqd") == text);
    CHECK(read("project.before-repair-2.pqd").empty());
  }
  REQUIRE(ctx.saveProject().ok());
  CHECK(doc::checkSavedProject(dir).ok());
  CHECK(read("project.before-repair.pqd") == text);
  REQUIRE(ctx.openProject(dir).ok());
  CHECK(ctx.status().rfind("Opened ", 0) == 0);
  CHECK(ctx.status().find("damaged") == std::string::npos);
}

TEST_CASE("view context: unsaved changes follow the history (undo back to the saved state is clean)") {
  FakeTransport port;
  ViewContext ctx(port);
  int projectNotes = 0;
  auto sub = ctx.observe([&](uint32_t w) { projectNotes += (w & view_change::kProject) ? 1 : 0; });
  const std::string dir = test::tempDir("dirty");
  REQUIRE(ctx.saveProjectAs(dir).ok());
  projectNotes = 0;
  REQUIRE(ctx.store().dispatch(doc::SetLoop{{0, kTicksPerWhole, true}}).ok());
  CHECK(ctx.dirty());
  CHECK(projectNotes == 1);
  REQUIRE(ctx.undo());
  CHECK_FALSE(ctx.dirty());
  CHECK(projectNotes == 2);
  REQUIRE(ctx.redo());
  CHECK(ctx.dirty());
  REQUIRE(ctx.saveProject().ok());
  CHECK_FALSE(ctx.dirty());
  CHECK(projectNotes == 4);
}

TEST_CASE("view context: undo and redo go through the History") {
  FakeTransport port;
  ViewContext ctx(port);
  const doc::Snapshot s0 = ctx.doc();
  REQUIRE(ctx.store().dispatch(doc::SetLoop{{0, kTicksPerWhole, true}}).ok());
  const doc::Snapshot s1 = ctx.doc();
  REQUIRE(ctx.store().dispatch(doc::SetTempoMap{{{0, 99.0, TempoCurve::Step}}}).ok());
  const doc::Snapshot s2 = ctx.doc();
  CHECK(ctx.store().history().cursor() == 2);
  REQUIRE(ctx.undo());
  CHECK(ctx.doc() == s1);  // the stored snapshot pointer, not a re-application
  CHECK(ctx.status() == "Undo Tempo");
  REQUIRE(ctx.undo());
  CHECK(ctx.doc() == s0);
  CHECK_FALSE(ctx.undo());
  REQUIRE(ctx.redo());
  REQUIRE(ctx.redo());
  CHECK(ctx.doc() == s2);
  CHECK(ctx.status() == "Redo Tempo");
  REQUIRE(ctx.undo());
  CHECK(ctx.status() == "Undo Tempo");
  REQUIRE(ctx.store().dispatch(doc::SetLoop{{0, 2 * kTicksPerWhole, true}}).ok());
  CHECK(ctx.status().empty());  // BR22.H: a new edit: the message is not about what was just done
  CHECK_FALSE(ctx.redo());
  // During a gesture undo is refused (and the action is disabled, so its chord falls through).
  REQUIRE(ctx.store().beginGesture("drag").ok());
  CHECK_FALSE(ctx.undo());
  CHECK_FALSE(ctx.actions().enabled(ctx.actions().find("edit.undo")));
  REQUIRE(ctx.store().commitGesture().ok());
  CHECK(ctx.actions().enabled(ctx.actions().find("edit.undo")));
}

TEST_CASE("view context: transport requests go to the port") {
  FakeTransport port;
  ViewContext ctx(port);
  port.calls.clear();
  ctx.setStartMarker(2 * kTicksPerWhole);
  ctx.togglePlay();  // Space while stopped: play from the start marker
  REQUIRE(port.calls.size() == 1);
  CHECK(port.calls[0].call == FakeTransport::Call::Play);
  CHECK(port.calls[0].tick == 2 * kTicksPerWhole);
  CHECK(ctx.playing());
  port.setPlayheadTick(3 * kTicksPerWhole);
  ctx.togglePlay();  // Space while playing: stop
  CHECK(port.calls.back().call == FakeTransport::Call::Stop);
  CHECK_FALSE(ctx.playing());
  ctx.continuePlayback();  // Shift+Space
  CHECK(port.calls.back().call == FakeTransport::Call::Continue);
  CHECK(port.playhead().tick == 3 * kTicksPerWhole);
  ctx.continuePlayback();  // already playing: nothing
  CHECK(port.count(FakeTransport::Call::Continue) == 1);
  ctx.stopButton();  // stop
  CHECK(port.calls.back().call == FakeTransport::Call::Stop);
  CHECK(ctx.startMarker() == 2 * kTicksPerWhole);
  ctx.stopButton();  // stop again while stopped: back to the beginning
  CHECK(port.calls.back().call == FakeTransport::Call::Locate);
  CHECK(port.calls.back().tick == 0);
  CHECK(ctx.startMarker() == 0);
}

TEST_CASE("view context: the transport loop follows the document (edits, undo, open)") {
  FakeTransport port;
  ViewContext ctx(port);
  port.calls.clear();
  REQUIRE(ctx.store().dispatch(doc::SetLoop{{kTicksPerWhole, 2 * kTicksPerWhole, true}}).ok());
  REQUIRE(port.count(FakeTransport::Call::SetLoop) == 1);
  CHECK(port.loop == TransportLoop{kTicksPerWhole, 2 * kTicksPerWhole, true});
  REQUIRE(ctx.store().dispatch(doc::SetTempoMap{{{0, 99.0, TempoCurve::Step}}}).ok());
  CHECK(port.count(FakeTransport::Call::SetLoop) == 1);  // unrelated edits do not resend it
  REQUIRE(ctx.undo());
  REQUIRE(ctx.undo());
  CHECK(port.loop == TransportLoop{0, 4 * kTicksPerWhole, false});
  REQUIRE(ctx.openProject(test::fixtureDir("small")).ok());
  CHECK(port.loop == TransportLoop{7 * kTicksPerWhole / 8, 4 * 7 * kTicksPerWhole / 8, true});  // bar 2 → bar 5 of 7/8
}

TEST_CASE("view context: opening stops playback, resets the start marker and reports errors") {
  FakeTransport port;
  ViewContext ctx(port);
  ctx.setStartMarker(kTicksPerWhole);
  ctx.togglePlay();
  REQUIRE(ctx.playing());
  REQUIRE(ctx.openProject(test::fixtureDir("empty")).ok());
  CHECK_FALSE(ctx.playing());
  CHECK(ctx.startMarker() == 0);
  CHECK(ctx.status() == "Opened empty");
  const doc::Snapshot loaded = ctx.doc();
  auto bad = ctx.openProject(test::fixtureDir("does-not-exist"));
  CHECK_FALSE(bad.ok());
  CHECK(ctx.doc() == loaded);  // unchanged
  CHECK(ctx.status().rfind("Could not open", 0) == 0);
  // SW.U4: and what to do next (no project file there: pick the folder that holds one), the open set kept
  CHECK(ctx.status().find("Pick the folder that holds its project.pqd") != std::string::npos);
  CHECK(ctx.status().find("the open set is unchanged") != std::string::npos);
}

TEST_CASE("view context: file actions use the dialogs; unsaved changes are asked about") {
  FakeTransport port;
  ViewContext ctx(port);
  ScriptedDialogs dlg;
  // Without dialogs, open / save-as are disabled and save of an untitled project reports it.
  CHECK_FALSE(ctx.actions().enabled(ctx.actions().find("file.open")));
  CHECK_FALSE(ctx.actions().enabled(ctx.actions().find("file.saveAs")));
  ctx.setFileDialogs(&dlg);
  CHECK(ctx.actions().enabled(ctx.actions().find("file.open")));

  // Ctrl+S on an untitled project = Save As.
  dlg.savePath = test::tempDir("dialog_save") + "/project.pqd";
  REQUIRE(ctx.store().dispatch(doc::SetLoop{{0, kTicksPerWhole, true}}).ok());
  REQUIRE(ctx.actions().invoke(ctx.actions().find("file.save")));
  CHECK(dlg.saves == 1);
  CHECK(ctx.projectDir() == projectDirFromPickedPath(dlg.savePath));
  CHECK_FALSE(ctx.dirty());
  // Ctrl+S on a titled project saves without asking.
  REQUIRE(ctx.store().dispatch(doc::SetLoop{{0, 2 * kTicksPerWhole, true}}).ok());
  ctx.actions().invoke(ctx.actions().find("file.save"));
  CHECK(dlg.saves == 1);
  CHECK_FALSE(ctx.dirty());

  // Ctrl+N with unsaved changes: Cancel keeps everything.
  REQUIRE(ctx.store().dispatch(doc::SetLoop{{0, 3 * kTicksPerWhole, true}}).ok());
  const doc::Snapshot edited = ctx.doc();
  dlg.choice = SaveChoice::Cancel;
  ctx.actions().invoke(ctx.actions().find("file.new"));
  CHECK(dlg.asks == 1);
  CHECK(ctx.doc() == edited);
  // Save: saves to the project, then starts the new one.
  dlg.choice = SaveChoice::Save;
  ctx.actions().invoke(ctx.actions().find("file.new"));
  CHECK(dlg.asks == 2);
  CHECK(ctx.projectDir().empty());
  CHECK_FALSE(ctx.dirty());
  FakeTransport p2;
  ViewContext check(p2);
  REQUIRE(check.openProject(projectDirFromPickedPath(dlg.savePath)).ok());
  CHECK(*check.doc() == *edited);

  // Ctrl+O: picks a project.pqd; Discard drops the unsaved edit.
  REQUIRE(ctx.store().dispatch(doc::SetLoop{{0, 5 * kTicksPerWhole, true}}).ok());
  dlg.choice = SaveChoice::Discard;
  dlg.openPath = test::fixtureDir("small") + "/project.pqd";
  ctx.actions().invoke(ctx.actions().find("file.open"));
  CHECK(dlg.opens == 1);
  CHECK(ctx.projectName() == "small");
  CHECK(ctx.doc()->timeline->tempo.front().bpm == 96.5);
  // A cancelled dialog (empty path) does nothing.
  dlg.openPath.clear();
  const doc::Snapshot s = ctx.doc();
  ctx.actions().invoke(ctx.actions().find("file.open"));
  CHECK(ctx.doc() == s);

  // Quit: nothing unsaved → go ahead; unsaved + Cancel → stay; unsaved + Save on a titled project → saved, go ahead.
  CHECK(ctx.confirmQuit({}));
  REQUIRE(ctx.store().dispatch(doc::SetLoop{{0, 6 * kTicksPerWhole, true}}).ok());
  dlg.choice = SaveChoice::Cancel;
  CHECK_FALSE(ctx.confirmQuit({}));
  ctx.newProject();
  REQUIRE(ctx.store().dispatch(doc::SetLoop{{0, 6 * kTicksPerWhole, true}}).ok());
  dlg.choice = SaveChoice::Save;  // untitled: Save As runs, then the continuation (the app pushes its quit)
  dlg.savePath = test::tempDir("dialog_quit");
  int quits = 0;
  CHECK_FALSE(ctx.confirmQuit([&] { ++quits; }));
  CHECK(quits == 1);
  CHECK_FALSE(ctx.dirty());
}

// The EQ brush's strokes while they are still being worked out (doc::LateEdits): nothing else is unsaved.
TEST_CASE("VS.5: quitting, saving and opening while an edit is still being worked out: asked about, and saved whole") {
  FakeTransport port;
  ViewContext ctx(port);
  ScriptedDialogs dlg;
  ctx.setFileDialogs(&dlg);
  pq::test_support::FakeLateEdits late(ctx.store());
  const doc::TrackId master = ctx.doc()->master->id;
  const std::string dir = test::tempDir("late_quit");
  REQUIRE(ctx.saveProjectAs(dir).ok());
  const auto saved = [&] {
    FakeTransport p;
    ViewContext check(p);
    REQUIRE(check.openProject(dir).ok());
    return check.doc()->master->mixer.volumeDb;
  };
  // Asked, though the document itself is the saved one; Cancel leaves everything as it is, still being worked out.
  REQUIRE_FALSE(ctx.dirty());
  late.add(doc::SetTrackVolume{master, -3.0f});
  CHECK(ctx.dirty());
  dlg.choice = SaveChoice::Cancel;
  CHECK_FALSE(ctx.confirmQuit({}));
  CHECK(dlg.asks == 1);
  CHECK(late.late() == 1);
  dlg.choice = SaveChoice::Save;
  CHECK(ctx.confirmQuit({}));
  CHECK(saved() == -3.0f);
  CHECK_FALSE(ctx.dirty());
  // While a knob is held (a gesture of the store) they wait for its end: a save ends it, and has both.
  REQUIRE(ctx.store().beginGesture("Tempo").ok());
  REQUIRE(ctx.store().dispatch(doc::SetLoop{{0, kTicksPerWhole, true}}).ok());
  late.add(doc::SetTrackVolume{master, -4.0f});
  CHECK(ctx.confirmQuit({}));
  CHECK(late.late() == 0);
  CHECK_FALSE(ctx.store().inGesture());
  CHECK(saved() == -4.0f);
  CHECK(ctx.store().history().undoLabel() != "Tempo");  // (two steps, the late one after it)
  REQUIRE(ctx.undo());
  CHECK(ctx.store().history().undoLabel() == "Tempo");
  REQUIRE(ctx.saveProject().ok());
  // New and Open ask as well; Save has it in the file, and nothing of it reaches the next project.
  for (const bool open : {false, true}) {
    CAPTURE(open);
    REQUIRE(ctx.openProject(dir).ok());
    late.add(doc::SetTrackVolume{ctx.doc()->master->id, -5.0f});
    dlg.openPath = test::fixtureDir("small") + "/project.pqd";
    const int asks = dlg.asks;
    open ? ctx.requestOpen() : ctx.requestNew();  // (as the dialogs' own buttons call them: no action before them)
    CHECK(dlg.asks == asks + 1);
    CHECK(late.late() == 0);
    CHECK(ctx.doc()->master->mixer.volumeDb != -5.0f);
    CHECK(saved() == -5.0f);
    REQUIRE(ctx.openProject(dir).ok());
    REQUIRE(ctx.store().dispatch(doc::SetTrackVolume{ctx.doc()->master->id, -1.0f}).ok());
    REQUIRE(ctx.saveProject().ok());
  }
  // Discard: the user's word.
  late.add(doc::SetTrackVolume{ctx.doc()->master->id, -6.0f});
  dlg.choice = SaveChoice::Discard;
  CHECK(ctx.confirmQuit({}));
  CHECK(saved() == -1.0f);
}

TEST_CASE("view context: grid label") {
  FakeTransport port;
  ViewContext ctx(port);
  CHECK(ctx.gridLabel() == "Adaptive (Medium)");
  GridSpec g;
  g.mode = GridMode::Fixed;
  g.fixedExp = 3;
  ctx.setGrid(g);
  CHECK(ctx.gridLabel() == "1/8");
  g.tuplet = 3;
  ctx.setGrid(g);
  CHECK(ctx.gridLabel() == "1/8T");
  g.snap = false;
  ctx.setGrid(g);
  CHECK(ctx.gridLabel() == "1/8T \xC2\xB7 Snap off");
  g.fixedExp = -2;
  g.tuplet = 1;
  g.snap = true;
  ctx.setGrid(g);
  CHECK(ctx.gridLabel() == "4 Bars");
  g.off = true;
  ctx.setGrid(g);
  CHECK(ctx.gridLabel() == "Off");
  ctx.setGrid(GridSpec{});
  ctx.setResolvedGrid(GridDivision{0, 16, 1});
  CHECK(ctx.gridLabel() == "1/16 Medium");  // GZ.1: an adaptive grid names its density
  ctx.setGrid(ctx.grid().narrowed());
  CHECK(ctx.gridLabel() == "1/16 Narrow");
  ctx.setGrid(ctx.grid().snapToggled());
  CHECK(ctx.gridLabel() == "1/16 \xC2\xB7 Snap off");
}

TEST_CASE("GZ.1: the grid is kept in the view preferences, without Snap and Off") {
  FakeTransport port;
  ViewContext ctx(port);
  int saved = 0, grids = 0;
  ctx.setViewPrefsListener([&](const ViewPrefs&) { ++saved; });
  const auto sub = ctx.observe([&](uint32_t what) { grids += (what & view_change::kGrid) != 0 ? 1 : 0; });
  GridSpec g;
  g.level = -2;
  g.tuplet = 3;
  g.snap = false;
  g.off = true;
  ctx.setGrid(g);
  CHECK(ctx.grid() == g);
  CHECK(saved == 1);
  CHECK(grids == 1);
  GridSpec kept = g;
  kept.snap = true;
  kept.off = false;
  CHECK(ctx.viewPrefs().grid == kept);
  ctx.setGrid(g.snapToggled());  // nothing new to keep
  CHECK(saved == 1);
  // The next start, or another project's tab: it has the grid, and its own Snap.
  ViewContext next(port);
  next.setGrid(next.grid().snapToggled());
  next.setViewPrefs(ctx.viewPrefs());
  CHECK(next.grid().level == -2);
  CHECK(next.grid().tuplet == 3);
  CHECK_FALSE(next.grid().snap);
  CHECK_FALSE(next.grid().off);
  // Another preference changed leaves the grid alone.
  ViewPrefs p = next.viewPrefs();
  p.browserWidth = 300.0f;
  const GridSpec before = next.grid();
  next.setViewPrefs(p);
  CHECK(next.grid() == before);
}

TEST_CASE("view context: layout state and its notifications") {
  FakeTransport port;
  ViewContext ctx(port);
  ctx.setShelved(kNothingShelved);  // SV.1: clip / device
  uint32_t seen = 0;
  int calls = 0;
  auto sub = ctx.observe([&](uint32_t w) {
    seen |= w;
    ++calls;
  });
  // T3.x-fix-look: the detail view starts collapsed (Live: it opens when a clip is opened); the first toggle shows it.
  CHECK_FALSE(ctx.detailVisible());
  CHECK(ctx.detailMode() == DetailMode::Clip);
  ctx.toggleClipDevice();
  CHECK(ctx.detailVisible());
  CHECK(ctx.detailMode() == DetailMode::Clip);
  ctx.toggleClipDevice();
  CHECK(ctx.detailMode() == DetailMode::Device);
  ctx.toggleClipDevice();
  CHECK(ctx.detailMode() == DetailMode::Clip);
  ctx.setDetailVisible(false);
  ctx.toggleClipDevice();  // shows the detail view again, same mode
  CHECK(ctx.detailVisible());
  CHECK(ctx.detailMode() == DetailMode::Clip);
  CHECK(seen == view_change::kLayout);
  CHECK(calls == 5);
  sub.reset();
  ctx.toggleClipDevice();
  CHECK(calls == 5);  // unsubscribed
}

// ---- BR25: ViewContext::applyFromBackground ------------------------------------------------------------------------------

namespace {

// A context with the app's poster, and edits that say when they ran.
struct Background {
  pq::test_support::UiQueue ui;
  FakeTransport port;
  ViewContext ctx{port};
  std::string ran;
  Background() { ctx.setUiPoster(ui.poster()); }
  doc::DocumentStore& store() { return ctx.store(); }
  size_t history() { return store().history().cursor(); }
  float volume() const { return ctx.doc()->master->mixer.volumeDb; }
  void drag(float db) { REQUIRE(store().dispatch(doc::SetTrackVolume{ctx.doc()->master->id, db}).ok()); }
  // An edit of its own: the loop's end, in bars.
  bool apply(char name, int bars) {
    return ctx.applyFromBackground([this, name, bars] {
      CHECK_FALSE(store().inGesture());
      ran += name;
      REQUIRE(store().dispatch(doc::SetLoop{{0, bars * kTicksPerWhole, true}}).ok());
    });
  }
};

}  // namespace

TEST_CASE("BR25 background edits: at once without a gesture; else after its end, in their order, each a step of its own") {
  enum class End { Kept, TakenBack, Nothing };
  for (const End end : {End::Kept, End::TakenBack, End::Nothing}) {
    CAPTURE(static_cast<int>(end));
    Background b;
    CHECK(b.apply('a', 5));
    CHECK(b.ran == "a");
    const size_t h = b.history();
    const float volume = b.volume();
    REQUIRE(b.store().beginGesture("Drag").ok());
    CHECK_FALSE(b.apply('b', 6));
    if (end != End::Nothing)
      for (int k = 1; k <= 50; ++k) b.drag(-0.1f * static_cast<float>(k));
    CHECK_FALSE(b.apply('c', 7));
    CHECK(b.ctx.waitingEdits() == 2);
    CHECK(b.ui.pump() == 0);  // nothing is posted, nothing looks, while they wait
    CHECK(b.ran == "a");
    if (end == End::TakenBack) REQUIRE(b.store().cancelGesture().ok());
    else REQUIRE(b.store().commitGesture().ok());
    CHECK(b.ran == "a");         // not inside whoever ended it
    CHECK_FALSE(b.apply('d', 8));  // not before those that came first
    CHECK(b.ui.pump() == 1);
    CHECK(b.ran == "abcd");
    CHECK(b.ctx.waitingEdits() == 0);
    CHECK(b.volume() == doctest::Approx(end == End::Kept ? -5.0f : volume));
    CHECK(b.history() == h + 3 + (end == End::Kept ? 1 : 0));
    REQUIRE(b.store().undo());
    CHECK(b.ctx.doc()->loop.end == 7 * kTicksPerWhole);
    // None waits any more: gestures are nobody's business again.
    (void)b.ui.pump();
    REQUIRE(b.store().beginGesture("Drag").ok());
    REQUIRE(b.store().commitGesture().ok());
    CHECK(b.ui.pump() == 0);
    CHECK(b.apply('e', 9));
  }
}

TEST_CASE("BR25 background edits: a gesture that begins before they could run holds them back again") {
  Background b;
  REQUIRE(b.store().beginGesture("One").ok());
  CHECK_FALSE(b.apply('a', 5));
  REQUIRE(b.store().commitGesture().ok());
  REQUIRE(b.store().beginGesture("Two").ok());
  CHECK(b.ui.pump() == 1);
  CHECK(b.ran.empty());
  b.ctx.applyWaitingEdits();
  CHECK(b.ran.empty());
  REQUIRE(b.store().cancelGesture().ok());
  CHECK(b.ui.pump() == 1);
  CHECK(b.ran == "a");
}

TEST_CASE("BR25 background edits: another project opened meanwhile ends the gesture and is seen; a context that goes takes them along") {
  Background b;
  const uint64_t was = b.store().serial();
  uint64_t seen = 0;
  REQUIRE(b.store().beginGesture("Drag").ok());
  CHECK_FALSE(b.ctx.applyFromBackground([&] { seen = b.store().serial(); }));
  b.ctx.newProject();
  CHECK(seen == 0);
  CHECK(b.ui.until([&] { return seen != 0; }, 5.0));
  CHECK(seen != was);
  CHECK(seen == b.store().serial());
  // Gone with its context, also when it was posted already.
  pq::test_support::UiQueue ui;
  FakeTransport port;
  auto gone = std::make_unique<ViewContext>(port);
  gone->setUiPoster(ui.poster());
  int ran = 0;
  REQUIRE(gone->store().beginGesture("Drag").ok());
  CHECK_FALSE(gone->applyFromBackground([&ran] { ++ran; }));
  REQUIRE(gone->store().commitGesture().ok());
  gone.reset();
  CHECK(ui.pump() == 1);
  CHECK(ran == 0);
}

TEST_CASE("view context: the default keymap binds every implemented action; scope ids are stable") {
  FakeTransport port;
  ViewContext ctx(port);
  ctx.setShelved(kNothingShelved);  // SV.1: every key of the file
  const ui::ScopeId arr = ctx.scope("arrangement");
  // Views register their actions before the keymap is applied (the shell installs them first): since T3.8 the
  // arrangement's (Z / X / zoom / follow) are implemented bindings, so a bare context cannot bind the default file.
  CHECK_FALSE(ctx.applyDefaultKeymap().ok());
  ArrangementView arrangement(ctx);
  REQUIRE(ctx.applyDefaultKeymap().ok());
  CHECK(ctx.keymap().lookup(arr, *ui::parseChord("Z")) == "arrangement.zoomToSelection");
  CHECK(ctx.scope("arrangement") == arr);
  for (std::string_view id : ViewContext::kGlobalActions) CHECK_MESSAGE(ctx.actions().find(id) != ui::kNoAction, id);
  auto chord = [](std::string_view c) { return *ui::parseChord(c); };
  CHECK(ctx.keymap().lookup(ui::kGlobalScope, chord("Space")) == "transport.playStop");
  CHECK(ctx.keymap().lookup(ui::kGlobalScope, chord("Shift+Space")) == "transport.continue");
  CHECK(ctx.keymap().lookup(ui::kGlobalScope, chord("Ctrl+Z")) == "edit.undo");
  CHECK(ctx.keymap().lookup(ui::kGlobalScope, chord("Ctrl+Shift+Z")) == "edit.redo");
  CHECK(ctx.keymap().lookup(ui::kGlobalScope, chord("Ctrl+Y")) == "edit.redo");
  CHECK(ctx.keymap().lookup(ui::kGlobalScope, chord("Ctrl+S")) == "file.save");
  CHECK(ctx.keymap().lookup(ui::kGlobalScope, chord("Shift+Tab")) == "view.toggleClipDevice");
  // Live 12: Ctrl+T inserts an audio track (T5.3), Ctrl+Shift+T a MIDI track (T3.x-fix-look).
  CHECK(ctx.keymap().lookup(ui::kGlobalScope, chord("Ctrl+T")) == "track.newAudio");
  CHECK(ctx.keymap().lookup(ui::kGlobalScope, chord("Ctrl+Shift+T")) == "track.newMidi");
  // Applying again (after more views registered actions) replaces the bindings instead of failing on duplicates.
  REQUIRE(ctx.applyDefaultKeymap().ok());
  CHECK(ctx.scope("arrangement") == arr);
  // An implemented binding without a registered action fails.
  ui::KeymapFile f;
  f.entries.push_back({"global", "Ctrl+Q", *ui::parseChord("Ctrl+Q"), "nobody.registered", "implemented", ""});
  CHECK_FALSE(ctx.applyKeymap(f).ok());
}

// ---- OPT H4: what a save wrote is checked beside the UI ---------------------------------------------------------------------

namespace {

// A document its own file would not give back whole (a rule no command keeps is not known, so it is made by hand).
doc::Snapshot unreadable(const doc::Project& whole) {
  auto p = std::make_shared<doc::Project>(whole);
  p->controlMappings = std::make_shared<const doc::ControlMappingList>(doc::ControlMappingList{doc::controlMappingFor(
      doc::ParamRef::track(doc::ParamKind::TrackVolume, doc::TrackId{999999}), "", "", 0, doc::ControlSourceKind::Cc, 7)});
  return p;
}
bool warned(const ViewContext& ctx) { return ctx.status().find("left out when it is opened again") != std::string::npos; }

}  // namespace

TEST_CASE("OPT H4 view context: a save is over before its file is checked; a fault is still said") {
  const std::string dir = test::tempDir("save_check");
  Background b;
  b.store().reset(unreadable(*b.ctx.doc()));
  REQUIRE(b.ctx.saveProjectAs(dir).ok());
  CHECK(b.ctx.status().rfind("Saved ", 0) == 0);
  CHECK_FALSE(warned(b.ctx));
  REQUIRE(b.ui.until([&] { return warned(b.ctx); }));
  CHECK(b.ctx.status().find("$.controlMappings[0]") != std::string::npos);
  CHECK_FALSE(b.ctx.dirty());
  // Without a poster it is said at once (tools, tests).
  FakeTransport port;
  ViewContext plain(port);
  plain.store().reset(unreadable(*plain.doc()));
  REQUIRE(plain.saveProjectAs(test::tempDir("save_check_plain")).ok());
  CHECK(warned(plain));
}

TEST_CASE("OPT H4 view context: saved again while the check runs, the last save is the one that counts") {
  const std::string dir = test::tempDir("save_check_twice");
  Background b;
  const doc::Snapshot good = b.ctx.doc();
  const auto save = [&](const doc::Snapshot& p) {
    b.store().reset(p);
    REQUIRE(b.ctx.saveProjectAs(dir).ok());  // (nothing holds the file of the save before)
  };
  // Three saves before the UI hears of any check: the first's fault is not said, that file is gone.
  save(unreadable(*good));
  save(unreadable(*good));
  save(good);
  size_t posted = 0;  // the first's and the last's; the one between was never read
  for (int k = 0; posted < 2 && k < 30000; ++k) {
    posted += b.ui.pump();
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  REQUIRE(posted == 2);
  CHECK_FALSE(warned(b.ctx));
  std::this_thread::sleep_for(std::chrono::milliseconds(50));
  CHECK(b.ui.pump() == 0);
  CHECK(doc::loadProject(dir).ok());
  save(good);
  save(unreadable(*good));
  REQUIRE(b.ui.until([&] { return warned(b.ctx); }));
}

TEST_CASE("OPT H4 view context: a project closed while its save is checked") {
  const std::string dir = test::tempDir("save_check_closed");
  pq::test_support::UiQueue ui;
  {
    FakeTransport port;
    ViewContext ctx(port);
    ctx.setUiPoster(ui.poster());
    ctx.store().reset(unreadable(*ctx.doc()));
    REQUIRE(ctx.saveProjectAs(dir).ok());
    REQUIRE(ctx.saveProjectAs(dir).ok());  // (one runs, one waits)
  }
  CHECK(ui.pump() == 1);  // what was posted finds the context gone; the one that waited was dropped
}
