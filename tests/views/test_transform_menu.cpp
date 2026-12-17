// TF.1: the note transform menu through the real shell and real dispatch (piano_roll_fix.h): Ctrl+Q opens the radial at
// the pointer, a click on a transform opens its popover beside the notes with the transform already previewed (one
// store gesture, no history yet), dragging a knob re-previews, Enter applies one undo step, Esc / Cancel / a press outside
// puts the notes and the selection back, Ctrl+Shift+Q repeats the last one with its remembered settings, the clip box's
// Transform button opens the same menu, and the arrangement's Ctrl+Q acts on the selected MIDI clips. The ops themselves:
// tests/document/test_edit_transform.cpp.

#include <doctest/doctest.h>

#include <algorithm>
#include <string>
#include <vector>

#include "piano_roll_fix.h"
#include "pq/ui/radial_menu.h"
#include "pq/views/arrangement/arrangement.h"
#include "pq/views/transform_menu.h"

using namespace roll_fix;

namespace {

constexpr const char* kButton = "main/body/bottom/detail/clip/clip-view/clip-box/note-ops/transform-ops/transform";
constexpr const char* kArr = "main/body/top/track-area/arrangement";

RadialMenu* topRadial(Roll& r) {
  return r.shell->overlay().openCount() ? dynamic_cast<RadialMenu*>(r.shell->overlay().top()) : nullptr;
}
RadialMenu& radial(Roll& r) {
  RadialMenu* m = topRadial(r);
  REQUIRE(m != nullptr);
  return *m;
}
void settle(Roll& r) {
  r.d.advance(0.3);  // the open animation
  r.d.tree().layoutNow();
  r.d.step();
}
Vec2 itemAt(Roll& r, std::string_view key) {
  RadialMenu& m = radial(r);
  const int32_t i = m.find(key);
  REQUIRE_MESSAGE(i >= 0, "no item " << key);
  REQUIRE_MESSAGE(m.shown(i), key << " not shown");
  return m.centreOf(i);
}
void clickItem(Roll& r, std::string_view key) {
  const Vec2 p = itemAt(r, key);
  r.d.move(p);
  r.d.click(p);
  r.d.step();
  r.d.tree().layoutNow();
}
// Ctrl+Q over the notes, then a pick: the popover of `key` is open and settled.
void openPopover(Roll& r, Vec2 over, std::string_view key) {
  r.d.move(over);
  CHECK(r.d.press("Ctrl+Q") == KeyResult::Action);
  settle(r);
  REQUIRE(radial(r).find("arpeggiate") >= 0);
  clickItem(r, key);
  settle(r);
  REQUIRE(radial(r).bands());
}

std::vector<Ticks> starts(const Roll& r) {
  std::vector<Ticks> v;
  for (const doc::Note& n : r.clip().notes) v.push_back(n.start);
  return v;
}
std::vector<Ticks> lengths(const Roll& r) {
  std::vector<Ticks> v;
  for (const doc::Note& n : r.clip().notes) v.push_back(n.length);
  return v;
}

}  // namespace

TEST_CASE("transform menu (real dispatch): Ctrl+Q at the pointer, a pick previews, a knob drag re-previews, Enter applies one step") {
  Roll r;
  r.focusNotes();
  const std::vector<doc::NoteId> chord = r.chord({7, 0, 4}, kQ, kQ);
  r.select(chord);
  const size_t h0 = r.history();
  const Vec2 over = r.at(static_cast<double>(kQ) * 1.5, 4);

  r.d.move(over);
  CHECK(r.d.press("Ctrl+Q") == KeyResult::Action);
  settle(r);
  RadialMenu& ring = radial(r);
  CHECK_FALSE(ring.bands());
  CHECK(ring.centreText() == "Transform\n3 notes");
  CHECK(ring.centre().x == doctest::Approx(over.x).epsilon(0.02));  // at the pointer (it may shift to stay on screen)
  for (const doc::ops::TransformKind k : {doc::ops::TransformKind::Arpeggiate, doc::ops::TransformKind::Invert,
                                          doc::ops::TransformKind::Humanize, doc::ops::TransformKind::Time})
    CHECK(ring.find(transformKey(k)) >= 0);
  REQUIRE(ring.find("Generate") >= 0);  // TF.2: the generators' category (its ring opens on hover)
  CHECK(ring.find("rhythm") >= 0);
  CHECK_FALSE(ring.shown(ring.find("rhythm")));

  clickItem(r, "arpeggiate");
  settle(r);
  RadialMenu& pop = radial(r);
  REQUIRE(pop.bands());
  // Shown at once, inside one store gesture: the chord is a 1/16 run already, nothing in the history yet.
  CHECK(r.ctx.store().inGesture());
  CHECK(r.history() == h0);
  CHECK(starts(r) == std::vector<Ticks>{kQ, kQ + kQ / 4, kQ + kQ / 2, kQ + 3 * kQ / 4});
  CHECK(r.view->selection().size() == 4);  // the run is selected while it previews
  // The popover hugs the notes: its bands clear of them.
  {
    IRect notes{};
    for (const doc::Note& n : r.clip().notes) {
      const IRect nr = r.view->noteRect(n.id);
      notes = notes.empty() ? nr : IRect{std::min(notes.x, nr.x), std::min(notes.y, nr.y),
                                         std::max(notes.right(), nr.right()) - std::min(notes.x, nr.x),
                                         std::max(notes.bottom(), nr.bottom()) - std::min(notes.y, nr.y)};
    }
    for (int32_t b = 0; b < 2; ++b) {
      const IRect band = pop.bandRect(b);
      if (band.empty()) continue;
      CHECK((band.bottom() <= notes.y || band.y >= notes.bottom() || band.right() <= notes.x || band.x >= notes.right()));
    }
  }

  // Up-Down at 1/32: a click on each chip re-previews.
  clickItem(r, "style/Up-Down");
  clickItem(r, "rate/1/32");
  CHECK(r.noteCount() == 8);
  CHECK(r.history() == h0);
  // Drag the Gate knob down: shorter notes, previewed while dragging.
  const Vec2 g = itemAt(r, "gate");
  r.d.drag(g, {g.x, g.y + 60.0f}, 6);
  r.d.step();
  const int32_t gate = transformMemory(r.ctx).params.arpeggiate.gate;
  CHECK(gate < 100);
  for (const Ticks l : lengths(r)) CHECK(l == std::max<Ticks>(kQ / 8 * gate / 100, 1));
  CHECK(r.ctx.store().inGesture());

  // Enter applies: one undo step named after the transform; the popover closes.
  CHECK(r.d.press("Enter") != KeyResult::Unhandled);
  r.d.step();
  CHECK(topRadial(r) == nullptr);
  CHECK_FALSE(r.ctx.store().inGesture());
  CHECK(r.history() == h0 + 1);
  CHECK(r.noteCount() == 8);
  CHECK(r.view->selection().size() == 8);
  REQUIRE(r.ctx.store().undo());
  r.d.step();
  CHECK(r.noteCount() == 3);

  // Ctrl+Shift+Q: the same arpeggio again with the remembered settings (one step).
  r.select(chord);
  r.d.move(over);
  CHECK(r.d.press("Ctrl+Shift+Q") == KeyResult::Action);
  r.d.step();
  CHECK(r.history() == h0 + 1);
  CHECK(r.noteCount() == 8);
  for (const Ticks l : lengths(r)) CHECK(l == std::max<Ticks>(kQ / 8 * gate / 100, 1));
  REQUIRE(r.ctx.store().undo());
  r.d.step();

  // The settings are remembered: the next popover shows Up-Down, 1/32 and the gate.
  r.select(chord);
  openPopover(r, over, "arpeggiate");
  RadialMenu& again = radial(r);
  CHECK(again.litOf(again.find("style/Up-Down")));
  CHECK(again.valueOf(again.find("gate")) == doctest::Approx(gate));
  CHECK(r.d.press("Escape") != KeyResult::Unhandled);
  r.d.step();
}

TEST_CASE("transform menu (real dispatch): Esc, Cancel and a press outside put the notes and the selection back") {
  Roll r;
  r.focusNotes();
  const std::vector<doc::NoteId> chord = r.chord({7, 0, 4}, kQ, kQ);
  r.select(chord);
  const size_t h0 = r.history();
  const doc::Snapshot before = r.ctx.store().current();
  const Vec2 over = r.at(static_cast<double>(kQ) * 1.5, 4);
  auto unchanged = [&] {
    CHECK(topRadial(r) == nullptr);
    CHECK_FALSE(r.ctx.store().inGesture());
    CHECK(r.history() == h0);
    CHECK(r.ctx.store().current() == before);  // exactly the document before
    CHECK(r.view->selection().size() == 3);
  };

  openPopover(r, over, "strum");
  CHECK(starts(r) != std::vector<Ticks>{kQ, kQ, kQ});  // strummed
  CHECK(r.d.press("Escape") != KeyResult::Unhandled);
  r.d.step();
  unchanged();

  openPopover(r, over, "reverse");
  clickItem(r, "cancel");
  unchanged();

  openPopover(r, over, "invert");
  {
    std::vector<int32_t> d;
    for (const doc::Note& n : r.clip().notes) d.push_back(n.pitch.degree());
    std::sort(d.begin(), d.end());
    CHECK(d == std::vector<int32_t>{0, 3, 7});  // a minor triad, previewed
  }
  // A press far from the popover (the window's corner) closes it.
  r.d.click({4.0f, 4.0f});
  r.d.step();
  unchanged();

  // Apply by its button, with nothing selected: the whole clip, the selection stays empty.
  r.select({});
  openPopover(r, over, "time");
  CHECK(radial(r).centreText().empty());  // (bands have no centre)
  clickItem(r, "apply");
  CHECK(r.history() == h0 + 1);
  CHECK(starts(r) == std::vector<Ticks>{2 * kQ, 2 * kQ, 2 * kQ});  // ×2 from the loop / content start 0
  CHECK(r.view->selection().empty());
}

TEST_CASE("transform menu (real dispatch): the clip box's Transform button opens the menu; the arrangement's Ctrl+Q acts on MIDI clips") {
  Roll r;
  r.focusNotes();
  r.chord({0, 4, 7}, 0, kQ);
  r.addNotes({Roll::plain(2 * kQ, kQ, 9)});
  const IRect b = r.d.rect(kButton);
  REQUIRE_FALSE(b.empty());
  r.d.click(mid(b));
  r.d.step();
  settle(r);
  RadialMenu& ring = radial(r);
  CHECK(ring.centreText() == "Transform\nwhole clip");
  CHECK(ring.itemCount() == doc::ops::kTransformCount + 1);  // + the Generate category
  clickItem(r, "velocity");
  settle(r);
  for (const doc::Note& n : r.clip().notes) CHECK(n.velocity == doctest::Approx(n.start == 0 ? 40.0f : 120.0f));  // the ramp
  CHECK(r.d.press("Enter") != KeyResult::Unhandled);
  r.d.step();
  CHECK_FALSE(r.ctx.store().inGesture());
  REQUIRE(r.ctx.store().undo());
  r.d.step();

  // The arrangement: the clip selected there, Ctrl+Q with the focus in the lanes.
  auto* arr = dynamic_cast<ArrangementView*>(r.d.find(kArr));
  REQUIRE(arr != nullptr);
  arr->selectClips(std::vector<doc::ClipRef>{r.ref}, false);
  r.d.tree().setFocus(arr);
  const IRect box = arr->clipRect(r.ref);
  REQUIRE_FALSE(box.empty());
  r.d.move(mid(box));
  const size_t h0 = r.history();
  CHECK(r.d.press("Ctrl+Q") == KeyResult::Action);
  settle(r);
  CHECK(radial(r).centreText() == "Transform\n1 clip");
  clickItem(r, "reverse");
  settle(r);
  CHECK(r.ctx.store().inGesture());
  CHECK(r.d.press("Enter") != KeyResult::Unhandled);
  r.d.step();
  CHECK(r.history() == h0 + 1);
  CHECK(starts(r) == std::vector<Ticks>{0, 2 * kQ, 2 * kQ, 2 * kQ});  // reversed in [0, 3 beats)
  CHECK(transformMemory(r.ctx).last == doc::ops::TransformKind::Reverse);
}

TEST_CASE("generate (TF.2, real dispatch): Generate > Rhythm previews a pattern over the selection's span, Replace off adds, "
          "Enter one step; Stacks then Esc puts everything back") {
  Roll r;
  r.focusNotes();
  const std::vector<doc::NoteId> one = r.addNotes({Roll::plain(0, 2 * kQ, 4)});
  r.select(one);
  const size_t h0 = r.history();
  const doc::Snapshot before = r.ctx.store().current();
  const Vec2 over = r.at(static_cast<double>(kQ), 4);

  r.d.move(over);
  CHECK(r.d.press("Ctrl+Q") == KeyResult::Action);
  settle(r);
  clickItem(r, "Generate");  // opens its ring
  settle(r);
  clickItem(r, "rhythm");
  settle(r);
  REQUIRE(radial(r).bands());
  CHECK(r.ctx.store().inGesture());
  // 5 of 16 at 1/16 over two beats (8 steps): x . . . x . . x — on the selected note's degree, which it replaces.
  CHECK(starts(r) == std::vector<Ticks>{0, kQ, 7 * kQ / 4});
  for (const doc::Note& n : r.clip().notes) CHECK(n.pitch == PitchId::fromDegree(4, 0));
  CHECK(r.view->selection().size() == 3);
  clickItem(r, "replace");  // off: added to the note
  CHECK(r.noteCount() == 4);
  CHECK(r.d.press("Enter") != KeyResult::Unhandled);
  r.d.step();
  CHECK_FALSE(r.ctx.store().inGesture());
  CHECK(r.history() == h0 + 1);
  CHECK(r.noteCount() == 4);
  REQUIRE(r.ctx.store().undo());
  r.d.step();
  REQUIRE(r.ctx.store().current() == before);

  r.select(one);
  r.d.move(over);
  CHECK(r.d.press("Ctrl+Q") == KeyResult::Action);
  settle(r);
  clickItem(r, "Generate");
  settle(r);
  clickItem(r, "stacks");
  settle(r);
  CHECK(r.noteCount() == 2 * 3 + 1);  // a triad per beat, added (Replace is remembered off), the note kept
  CHECK(r.d.press("Escape") != KeyResult::Unhandled);
  r.d.step();
  CHECK(topRadial(r) == nullptr);
  CHECK(r.history() == h0);
  CHECK(r.ctx.store().current() == before);
  CHECK(r.view->selection().size() == 1);
}
