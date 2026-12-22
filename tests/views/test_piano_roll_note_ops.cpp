// BR.AK: the clip box's Legato · ×2 · ÷2 · Arp [step] buttons, through the real shell and pointer dispatch
// (piano_roll_fix.h): the step menu is the Dropdown's overlay menu, each button is one undo step, and with nothing
// selected they act on the whole clip (the document ops are tested in tests/document/test_edit_ops.cpp).

#include <doctest/doctest.h>

#include <string>
#include <vector>

#include "piano_roll_fix.h"

#include "../../src/views/src/piano_roll/roll_state.h"
#include "pq/document/edit_notes.h"

using namespace roll_fix;

namespace {

constexpr const char* kOps = "main/body/bottom/detail/clip/clip-view/clip-box/note-ops";

void clickOp(Roll& r, const std::string& path) {
  const IRect b = r.d.rect(std::string(kOps) + "/" + path);
  REQUIRE_FALSE(b.empty());
  r.d.click(mid(b));
  r.d.step();
  r.d.tree().layoutNow();
}

std::vector<Ticks> starts(const Roll& r) {
  std::vector<Ticks> v;
  for (const doc::Note& n : r.clip().notes) v.push_back(n.start);
  return v;
}

}  // namespace

TEST_CASE("roll note ops: Arp at /5 turns a chord into a cycling run, x2 and /2 scale it, Legato joins notes (clicks)") {
  Roll r;
  r.chord({7, 0, 4}, 0, kQ);  // C E G, one beat
  const size_t h0 = r.history();

  // The step menu: ÷5 (five notes per beat), then Arp: one undo step, nothing selected = the whole clip.
  clickOp(r, "arp-ops/arp-step");
  r.choose(r.topMenu(), "\xC3\xB7" "5");
  CHECK(r.history() == h0);  // choosing a step edits nothing
  clickOp(r, "arp-ops/arpeggiate");
  CHECK(r.history() == h0 + 1);
  REQUIRE(r.noteCount() == 5);
  std::vector<int32_t> degrees;
  size_t i = 0;
  for (const doc::Note& n : r.clip().notes) {
    CHECK(n.start == static_cast<Ticks>(i++) * (kQ / 5));
    CHECK(n.length == kQ / 5);
    degrees.push_back(n.pitch.degree());
  }
  CHECK(degrees == std::vector<int32_t>{0, 4, 7, 0, 4});  // up, cycling
  CHECK(r.view->selection().size() == 5);                 // the run is selected

  // ×2 on the selection, then ÷2 back: exact.
  clickOp(r, "time-ops/double-time");
  CHECK(r.history() == h0 + 2);
  CHECK(starts(r) == std::vector<Ticks>{0, 2 * kQ / 5, 4 * kQ / 5, 6 * kQ / 5, 8 * kQ / 5});
  CHECK(r.clip().notes.begin()->length == 2 * kQ / 5);
  clickOp(r, "time-ops/half-time");
  CHECK(starts(r) == std::vector<Ticks>{0, kQ / 5, 2 * kQ / 5, 3 * kQ / 5, 4 * kQ / 5});

  // Legato after shortening the notes: each ends where the next starts again.
  std::vector<doc::NoteKey> keys;
  for (const doc::Note& n : r.clip().notes) keys.push_back(doc::keyOf(n));
  REQUIRE(r.ctx.store().dispatch(doc::ops::resizeNotes(*r.ctx.doc(), r.ref, keys, doc::ops::NoteEdge::End, -kQ / 10)->command).ok());
  r.d.step();
  CHECK(r.clip().notes.begin()->length == kQ / 10);
  const size_t h1 = r.history();
  clickOp(r, "time-ops/legato");
  CHECK(r.history() == h1 + 1);
  std::vector<Ticks> lengths;
  for (const doc::Note& n : r.clip().notes) lengths.push_back(n.length);
  CHECK(lengths == std::vector<Ticks>{kQ / 5, kQ / 5, kQ / 5, kQ / 5, kQ / 10});  // the last keeps its length

  // Undo walks it all back to the chord.
  while (r.history() > h0) REQUIRE(r.ctx.store().undo());
  r.d.step();
  CHECK(r.noteCount() == 3);
  CHECK(starts(r) == std::vector<Ticks>{0, 0, 0});
}

// BR17.A (ticket 2026-12-17_18-17-11): DU.1 made the copies replace the notes of their pitch they land on (this test
// asserted it); the user wants them on top, selected, nothing removed — as a paste.
TEST_CASE("roll Ctrl+D (DU.1 / BR17.A, real dispatch): the copies go right after the selection, step on with each press, "
          "take the selection, and remove nothing they land on (one step each)") {
  Roll r;
  r.focusNotes();
  // A (degree 4, beat 0), B (degree 4, beat 1: where A's copy lands), C (degree 7, beat 1: another pitch).
  const std::vector<doc::NoteId> ids = r.addNotes({Roll::plain(0, kQ, 4), Roll::plain(kQ, kQ, 4), Roll::plain(kQ, kQ / 2, 7)});
  r.d.click(r.at(static_cast<double>(kQ) / 2.0, 4));  // a click on A selects it (and focuses the notes)
  r.d.step();
  REQUIRE(r.view->selection().size() == 1);
  REQUIRE(r.view->selection()[0] == ids[0].value);
  const size_t h0 = r.history();
  CHECK(r.d.press("Ctrl+D") == KeyResult::Action);
  CHECK(r.history() == h0 + 1);
  CHECK(r.noteCount() == 4);  // A's copy on top of B; B and C stay
  CHECK(r.clip().notes.findById(ids[1]) != nullptr);
  CHECK(r.clip().notes.findById(ids[2]) != nullptr);
  REQUIRE(r.view->selection().size() == 1);
  const doc::Note& copy = r.note(doc::NoteId{r.view->selection()[0]});
  CHECK(copy.start == kQ);
  CHECK(copy.pitch == PitchId::fromDegree(4, 0));
  CHECK(copy.id != ids[1]);
  // Again: one more step to the right, the selection follows.
  CHECK(r.d.press("Ctrl+D") == KeyResult::Action);
  CHECK(r.history() == h0 + 2);
  CHECK(r.note(doc::NoteId{r.view->selection()[0]}).start == 2 * kQ);
  CHECK(r.noteCount() == 5);
  REQUIRE(r.ctx.store().undo());
  REQUIRE(r.ctx.store().undo());
  r.d.step();
  CHECK(r.noteCount() == 3);
}

// BR17.B (ticket 2026-12-17_18-13-52): Ctrl+D copies the TIME SELECTION, as Live does.
TEST_CASE("roll Ctrl+D (BR17.B, real dispatch): clicked notes go one grid-rounded span later; a rubber band leaves a time "
          "range and Ctrl+D tiles by it, the range and the selection moving to the copy; Ctrl+L loops it, again: off") {
  Roll r;
  r.focusNotes();
  GridSpec g;
  g.mode = GridMode::Fixed;
  g.fixedExp = 2;  // 1/4
  r.ctx.setGrid(g);
  r.d.step();
  // A (beat 0, an 8th) and B (beat 1, a 16th): their span ends at 1.25 beats, two beats on the grid.
  const std::vector<doc::NoteId> ids = r.addNotes({Roll::plain(0, kQ / 2, 0), Roll::plain(kQ, kQ / 4, 4)});
  auto starts = [&] {
    std::vector<Ticks> v;
    for (const doc::Note& n : r.clip().notes) v.push_back(n.start);
    return v;
  };
  r.select(ids);
  CHECK_FALSE(r.view->state().timeRange().has_value());
  const size_t h0 = r.history();
  CHECK(r.d.press("Ctrl+D") == KeyResult::Action);
  CHECK(r.history() == h0 + 1);
  CHECK(starts() == std::vector<Ticks>{0, kQ, 2 * kQ, 3 * kQ});
  CHECK(r.view->selection().size() == 2);
  CHECK(r.d.press("Ctrl+D") == KeyResult::Action);
  CHECK(starts() == std::vector<Ticks>{0, kQ, 2 * kQ, 3 * kQ, 4 * kQ, 5 * kQ});
  REQUIRE(r.ctx.store().undo());
  REQUIRE(r.ctx.store().undo());
  r.d.step();

  // A rubber band from a little into beat 0 to the middle of beat 3, over both rows: the range is the four cells it
  // touched (one bar), whatever the notes' lengths.
  r.d.drag(r.at(static_cast<double>(kQ) * 0.1, 9), r.at(static_cast<double>(kQ) * 3.5, -3), 6);
  r.d.step();
  REQUIRE(r.view->selection().size() == 2);
  REQUIRE(r.view->state().timeRange().has_value());
  CHECK(*r.view->state().timeRange() == TickRange{0, 4 * kQ});
  CHECK(r.d.press("Ctrl+D") == KeyResult::Action);
  CHECK(starts() == std::vector<Ticks>{0, kQ, 4 * kQ, 5 * kQ});
  CHECK(*r.view->state().timeRange() == TickRange{4 * kQ, 8 * kQ});
  CHECK(r.view->selection().size() == 2);
  for (const uint32_t id : r.view->selection()) CHECK(r.note(doc::NoteId{id}).start >= 4 * kQ);
  CHECK(r.d.press("Ctrl+D") == KeyResult::Action);
  CHECK(starts() == std::vector<Ticks>{0, kQ, 4 * kQ, 5 * kQ, 8 * kQ, 9 * kQ});
  CHECK(*r.view->state().timeRange() == TickRange{8 * kQ, 12 * kQ});
  CHECK(r.history() == h0 + 2);

  // BR17.C: Ctrl+L loops the clip over the range (one step); again on the same range: loop off. The range stays.
  CHECK(r.d.press("Ctrl+L") == KeyResult::Action);
  CHECK(r.history() == h0 + 3);
  CHECK(r.clip().loop == doc::ClipLoop{true, 8 * kQ, 12 * kQ});
  CHECK(*r.view->state().timeRange() == TickRange{8 * kQ, 12 * kQ});
  CHECK(r.view->selection().size() == 2);
  CHECK(r.d.press("Ctrl+L") == KeyResult::Action);
  CHECK(r.history() == h0 + 4);
  CHECK(r.clip().loop == doc::ClipLoop{false, 8 * kQ, 12 * kQ});
  // Without a range: the selected notes' span on the grid.
  r.select({ids[0]});
  CHECK_FALSE(r.view->state().timeRange().has_value());  // another selection drops the range
  CHECK(r.d.press("Ctrl+L") == KeyResult::Action);
  CHECK(r.clip().loop == doc::ClipLoop{true, 0, kQ});
}
