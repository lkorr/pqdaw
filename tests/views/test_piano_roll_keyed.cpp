// VP.2: the keyed 128-key piano roll of a MIDI clip (docs/plans/VP.md D1, VP.2). Every gesture goes through the real
// shell and pointer / key dispatch (piano_roll_fix.h): the clip box's Hz | MIDI switch converts the clip (one undo step
// each way), the rows are the 128 keys (C3 = key 60, white / black keys), a note drawn on a row is that key, a vertical
// drag moves it by keys, Shift detunes it (it keeps its key), Ctrl+Z walks it all back, and the JI tools stay out of a
// MIDI clip. Golden: pianoroll-midi.

#include <doctest/doctest.h>

#include <cmath>
#include <string>
#include <vector>

#include "piano_roll_fix.h"
#include "pq/tuning/scala.h"

using namespace roll_fix;

namespace {

constexpr const char* kBox = "main/body/bottom/detail/clip/clip-view/clip-box";

const doc::Note* onlyNote(const Roll& r) {
  REQUIRE(r.noteCount() == 1);
  return &*r.clip().notes.begin();
}

void clickMode(Roll& r, const char* which) {
  const IRect b = r.d.rect(std::string(kBox) + "/mode-row/" + which);
  REQUIRE_FALSE(b.empty());
  r.d.click(mid(b));
  r.d.step();
  r.d.tree().layoutNow();
}

}  // namespace

TEST_CASE("BR22.L piano roll (real dispatch): = and - hold the selected notes in place, else the play start; never empty bars") {
  Roll r;
  const auto ids = r.chord({0, 4}, 2 * kQ, kQ);
  r.focusNotes();
  r.select(ids);
  const IRect a = r.d.rect("main/body/bottom/detail/clip/clip-view/notes");
  const double middle = 2.5 * static_cast<double>(kQ);
  const float x0 = r.view->xOfTick(middle);
  const float w0 = r.view->xOfTick(3.0 * static_cast<double>(kQ)) - r.view->xOfTick(2.0 * static_cast<double>(kQ));
  for (int i = 0; i < 3; ++i) CHECK(r.d.press("=") == KeyResult::Action);
  r.d.step();
  CHECK(r.view->xOfTick(3.0 * static_cast<double>(kQ)) - r.view->xOfTick(2.0 * static_cast<double>(kQ)) == doctest::Approx(8.0f * w0).epsilon(0.01));
  CHECK(r.view->xOfTick(middle) == doctest::Approx(x0).epsilon(0.01));
  for (int i = 0; i < 6; ++i) r.d.press("-");
  for (int i = 0; i < 6; ++i) r.d.press("=");
  r.d.step();
  CHECK(r.view->xOfTick(middle) >= static_cast<float>(a.x));
  CHECK(r.view->xOfTick(middle) <= static_cast<float>(a.right()));
  // Nothing selected: the play start.
  r.view->setZoom(static_cast<double>(kBeat) / static_cast<double>(kQ), 0.0);
  r.view->scrollToTick(-1.0 * static_cast<double>(kQ));
  r.d.press("Escape");
  r.focusNotes();
  r.ctx.setStartMarker(3 * kQ);
  r.d.step();
  const float s0 = r.view->xOfTick(3.0 * static_cast<double>(kQ));
  for (int i = 0; i < 3; ++i) r.d.press("=");
  r.d.step();
  CHECK(r.view->xOfTick(3.0 * static_cast<double>(kQ)) == doctest::Approx(s0).epsilon(0.01));
}

TEST_CASE("BR22.L piano roll (real dispatch): Shift+Up / Shift+Down and the step keys scroll the moved notes into view") {
  Roll r;
  const auto ids = r.chord({0, 4, 7}, 0, kQ);
  r.focusNotes();
  r.select(ids);
  const IRect a = r.d.rect("main/body/bottom/detail/clip/clip-view/notes");
  const auto shown = [&] {
    for (const doc::NoteId id : ids) {
      const int64_t deg = std::llround(r.cents(id, 0.0) / 100.0);
      const float y = r.view->yOfDegree(deg);
      CHECK_MESSAGE(y > static_cast<float>(a.y), deg);
      CHECK_MESSAGE(y < static_cast<float>(a.bottom()), deg);
    }
  };
  shown();
  for (int i = 0; i < 3; ++i) {
    r.d.press("Shift+Up");
    r.d.step();
    shown();
  }
  for (int i = 0; i < 6; ++i) {
    r.d.press("Shift+Down");
    r.d.step();
    shown();
  }
  for (int i = 0; i < 40; ++i) r.d.press("Up");
  r.d.step();
  shown();
}

TEST_CASE("keyed roll: Hz -> MIDI shows 128 key rows (C3 = 60, white / black keys); draw on key 61, drag to 64, Hz and back, Ctrl+Z walks it back") {
  Roll r;
  REQUIRE(r.clip().mode == doc::NoteClipMode::Hz);
  REQUIRE_FALSE(r.view->keyed());
  const size_t h0 = r.history();

  // The clip box's MIDI switch: one undo step, a keyed roll of exactly the 128 keys.
  clickMode(r, "mode-midi");
  REQUIRE(r.clip().mode == doc::NoteClipMode::Midi);
  CHECK(r.history() == h0 + 1);
  REQUIRE(r.view->keyed());
  const roll::RowModel& rows = r.view->rows();
  REQUIRE(rows.size() == roll::kKeyCount);
  CHECK(rows.row(0).degree == 127 - roll::kKeyedRootKey);              // key 127 at the top
  CHECK(rows.row(rows.size() - 1).degree == -roll::kKeyedRootKey);     // key 0 at the bottom
  const auto rowOfKey = [&](int key) -> size_t { return static_cast<size_t>(rows.indexOfDegree(key - roll::kKeyedRootKey)); };
  CHECK(rows.label(rowOfKey(60)) == "C3");
  CHECK(rows.label(rowOfKey(61)) == "C#3");
  CHECK(rows.label(rowOfKey(0)) == "C-2");
  CHECK((rows.row(rowOfKey(60)).flags & roll::kRowNatural) != 0);  // white
  CHECK((rows.row(rowOfKey(61)).flags & roll::kRowNatural) == 0);  // black
  CHECK((rows.row(rowOfKey(64)).flags & roll::kRowNatural) != 0);
  CHECK((rows.row(rowOfKey(66)).flags & roll::kRowNatural) == 0);
  CHECK(rows.layout() == roll::RowLayout::Uniform);
  CHECK(rows.row(rowOfKey(61)).height() == rows.row(rowOfKey(60)).height());  // uniform rows

  // Draw mode: a click on key 61's row adds key 61 (no detune), auditioned at what the key plays.
  r.view->centreOnDegree(61 - roll::kKeyedRootKey);
  r.d.step();
  REQUIRE(r.d.press("B") == KeyResult::Action);
  const float y61 = r.view->yOfKey(61);
  REQUIRE(y61 > 0.0f);
  r.d.click({r.view->xOfTick(static_cast<double>(kQ) + 10.0), y61});
  r.d.step();
  CHECK(r.history() == h0 + 2);
  const doc::Note* n = onlyNote(r);
  REQUIRE(n->pitch.kind() == tuning::PitchKind::Key);
  CHECK(n->pitch.key() == 61);
  CHECK(n->pitch.keyOffsetCents() == 0.0f);
  CHECK(n->start == kQ);
  REQUIRE(r.port.count(FakeTransport::Call::Audition) >= 1);
  CHECK(r.port.last(FakeTransport::Call::Audition)->hz == doctest::Approx(440.0 * std::exp2((61 - 69) / 12.0)).epsilon(1e-4));
  const doc::NoteId id = n->id;
  REQUIRE(r.d.press("B") == KeyResult::Action);  // draw mode off
  // The note is drawn on key 61's row.
  const IRect nr = r.view->noteRect(id);
  REQUIRE_FALSE(nr.empty());
  CHECK(std::fabs(static_cast<float>(nr.y) + 0.5f * static_cast<float>(nr.h) - y61) <= 1.5f);

  // Typed: a key with a detune, which has one sign.
  CHECK(r.view->parsePitch("61 +12.5c") == tuning::PitchId::fromKey(61, 12.5f));
  CHECK_FALSE(r.view->parsePitch("61 +-12.5c").has_value());
  // A vertical drag moves it by keys: 61 → 64 (three rows up), one undo step.
  const Vec2 from = mid(nr);
  r.d.drag(from, {from.x, r.view->yOfKey(64)}, 6);
  CHECK(r.history() == h0 + 3);
  CHECK(r.note(id).pitch == PitchId::fromKey(64));
  CHECK(r.note(id).start == kQ);

  // Shift-drag detunes it: it keeps its key, the detune is its offset.
  const Vec2 at = mid(r.view->noteRect(id));
  r.d.drag(at, {at.x, at.y - 0.4f * kRow - 6.0f}, 6, mod::kShift);
  CHECK(r.history() == h0 + 4);
  REQUIRE(r.note(id).pitch.kind() == tuning::PitchKind::Key);
  CHECK(r.note(id).pitch.key() == 64);
  CHECK(r.note(id).pitch.keyOffsetCents() > 10.0f);
  CHECK(r.note(id).pitch.keyOffsetCents() < 60.0f);
  const float detune = r.note(id).pitch.keyOffsetCents();

  // The JI tools stay out of a MIDI clip: the note's menu has no identity conversions or Tune to JI, Set Pitch takes a key.
  r.select({id});
  Menu* m = r.rightClick(mid(r.view->noteRect(id)));
  REQUIRE(m != nullptr);
  CHECK(Roll::itemOf(m, "Tune to JI") < 0);
  CHECK(Roll::itemOf(m, "Degree") < 0);
  CHECK(Roll::itemOf(m, "Insert Proportion") < 0);
  r.choose(m, "Set Pitch");
  r.typeEnter("62 -10c");
  CHECK(r.history() == h0 + 5);
  CHECK(r.note(id).pitch == PitchId::fromKey(62, -10.0f));
  REQUIRE(r.d.press("Ctrl+Z") == KeyResult::Action);
  CHECK(r.note(id).pitch == PitchId::fromKey(64, detune));

  // MIDI → Hz: an edited key becomes its pitch in the tuning (Q320: a detuned key with no original is frozen cents).
  clickMode(r, "mode-hz");
  REQUIRE(r.clip().mode == doc::NoteClipMode::Hz);
  CHECK_FALSE(r.view->keyed());
  CHECK(r.history() == h0 + 5);
  CHECK(r.note(id).pitch.kind() != tuning::PitchKind::Key);
  CHECK(r.hzOf(id) == doctest::Approx(440.0 * std::exp2((64 - 69) / 12.0 + detune / 1200.0)).epsilon(1e-5));
  // Hz → MIDI again: back on key 64 with its detune.
  clickMode(r, "mode-midi");
  REQUIRE(r.view->keyed());
  CHECK(r.history() == h0 + 6);
  CHECK(r.note(id).pitch.kind() == tuning::PitchKind::Key);
  CHECK(r.note(id).pitch.key() == 64);
  CHECK(r.note(id).pitch.keyOffsetCents() == doctest::Approx(detune).epsilon(1e-4));

  // Ctrl+Z walks it all back, one gesture at a time.
  REQUIRE(r.d.press("Ctrl+Z") == KeyResult::Action);  // Hz → MIDI
  CHECK(r.clip().mode == doc::NoteClipMode::Hz);
  CHECK_FALSE(r.view->keyed());
  REQUIRE(r.d.press("Ctrl+Z") == KeyResult::Action);  // MIDI → Hz
  CHECK(r.clip().mode == doc::NoteClipMode::Midi);
  CHECK(r.view->keyed());
  CHECK(r.note(id).pitch == PitchId::fromKey(64, detune));
  REQUIRE(r.d.press("Ctrl+Z") == KeyResult::Action);  // detune
  CHECK(r.note(id).pitch == PitchId::fromKey(64));
  REQUIRE(r.d.press("Ctrl+Z") == KeyResult::Action);  // move
  CHECK(r.note(id).pitch == PitchId::fromKey(61));
  REQUIRE(r.d.press("Ctrl+Z") == KeyResult::Action);  // draw
  CHECK(r.noteCount() == 0);
  REQUIRE(r.d.press("Ctrl+Z") == KeyResult::Action);  // Hz → MIDI
  CHECK(r.clip().mode == doc::NoteClipMode::Hz);
  CHECK_FALSE(r.view->keyed());
  CHECK(r.history() == h0);
  CHECK(r.view->rows().size() != roll::kKeyCount);  // the tuning's rows again
}

TEST_CASE("keyed roll: a ratio and a degree survive Hz -> MIDI -> Hz exactly; a detuned key sits on its key's row; fold shows the used keys") {
  Roll r;
  doc::Note ratio = Roll::plain(0, 2 * kQ, 0);
  ratio.pitch = PitchId::fromRatio(tuning::Rational(5, 4));
  const std::vector<doc::NoteId> ids = r.addNotes({ratio, Roll::plain(2 * kQ, 2 * kQ, 7)});
  const doc::Note before0 = r.note(ids[0]), before1 = r.note(ids[1]);

  clickMode(r, "mode-midi");
  REQUIRE(r.view->keyed());
  // 5/4 = 386.3 ¢ over C3: key 64 (E3) −13.7 ¢; degree 7 = G3 = key 67.
  CHECK(r.note(ids[0]).pitch.key() == 64);
  CHECK(r.note(ids[0]).pitch.keyOffsetCents() == doctest::Approx(386.3137 - 400.0).epsilon(1e-3));
  CHECK(r.note(ids[1]).pitch == PitchId::fromKey(67));
  // Placed on the key's row (the detune is a tick, not a shift of the note).
  const IRect a = r.view->noteRect(ids[0]);
  REQUIRE_FALSE(a.empty());
  CHECK(std::fabs(static_cast<float>(a.y) + 0.5f * static_cast<float>(a.h) - r.view->yOfKey(64)) <= 1.5f);

  // Fold: only the used keys, in order.
  const IRect fold = r.d.rect("main/body/bottom/detail/clip/clip-view/corner/fold");
  REQUIRE_FALSE(fold.empty());
  r.d.click(mid(fold));
  r.d.step();
  REQUIRE(r.view->fold());
  REQUIRE(r.view->rows().size() == 2);
  CHECK(r.view->rows().row(0).degree == 67 - roll::kKeyedRootKey);
  CHECK(r.view->rows().row(1).degree == 64 - roll::kKeyedRootKey);
  CHECK(r.view->rows().label(0) == "G3");
  r.d.click(mid(fold));
  r.d.step();
  CHECK(r.view->rows().size() == roll::kKeyCount);

  clickMode(r, "mode-hz");
  REQUIRE(r.clip().mode == doc::NoteClipMode::Hz);
  CHECK(r.note(ids[0]) == before0);  // the exact ratio back
  CHECK(r.note(ids[1]) == before1);
}

TEST_CASE("keyed roll (VP.13b, VP review L19): keys a .kbm leaves unmapped are marked; mapped ones are not") {
  Roll r;
  doc::DocumentStore& st = r.ctx.store();
  auto scl = tuning::parseScl("! just.scl\nJust major\n 7\n 9/8\n 5/4\n 4/3\n 3/2\n 5/3\n 15/8\n 2/1\n");
  auto kbm = tuning::parseKbm("12\n0\n127\n60\n69\n440.0\n7\n0\nx\n1\nx\n2\n3\nx\n4\nx\n5\nx\n6\n");
  REQUIRE(scl.ok());
  REQUIRE(kbm.ok());
  auto def = doc::makeScaleDef(std::move(scl).value(), std::move(kbm).value());
  REQUIRE(def.ok());
  const doc::TuningId tid = st.ids().tuning();
  REQUIRE(st.dispatch(doc::AddTuning{doc::TuningSlot{tid, "Just", doc::Colour{0x22AA44}, std::move(def).value()}}).ok());
  REQUIRE(st.dispatch(doc::SetTrackTuning{r.ref.track, doc::TuningAssignment::mainTuning(tid)}).ok());
  r.addNotes({Roll::plain(0, 2 * kQ, 0)});
  clickMode(r, "mode-midi");
  REQUIRE(r.view->keyed());
  r.d.step();
  CHECK_FALSE(r.view->keyUnmapped(60));  // C: degree 0
  CHECK(r.view->keyUnmapped(61));        // C#: "x"
  CHECK_FALSE(r.view->keyUnmapped(62));
  CHECK(r.view->keyUnmapped(63));
  CHECK_FALSE(r.view->keyUnmapped(64));
}

TEST_CASE("render: pianoroll-midi (the keyed 128-key roll, detune ticks) matches the golden image") { checkGolden("pianoroll-midi"); }
