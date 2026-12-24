// TF.1: the note transform menu through the real shell and real dispatch (piano_roll_fix.h): Ctrl+Q opens the radial at
// the pointer, a click on a transform opens its popover beside the notes with the transform already previewed (one
// store gesture, no history yet), dragging a knob re-previews, Enter applies one undo step, Esc / Cancel / a press outside
// puts the notes and the selection back, Ctrl+Shift+Q repeats the last one with its remembered settings, the clip box's
// Transform button opens the same menu, and the arrangement's Ctrl+Q acts on the selected MIDI clips. The ops themselves:
// tests/document/test_edit_transform.cpp.

#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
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
  // BR17.A2: not on the pointer any more — the ring keeps clear of the notes (it was centred at the pointer, over them).
  {
    IRect notes{};
    for (const doc::Note& n : r.clip().notes) {
      const IRect nr = r.view->noteRect(n.id);
      notes = notes.empty() ? nr : IRect{std::min(notes.x, nr.x), std::min(notes.y, nr.y),
                                         std::max(notes.right(), nr.right()) - std::min(notes.x, nr.x),
                                         std::max(notes.bottom(), nr.bottom()) - std::min(notes.y, nr.y)};
    }
    for (int32_t i = 0; i < ring.itemCount(); ++i) {
      if (!ring.shown(i)) continue;
      const Vec2 c = ring.centreOf(i);
      const float rr = ring.radiusOf(i);
      CHECK_MESSAGE((c.x + rr <= notes.x || c.x - rr >= notes.right() || c.y + rr <= notes.y || c.y - rr >= notes.bottom()),
                    ring.keyOf(i));
    }
  }
  for (const doc::ops::TransformKind k : {doc::ops::TransformKind::Arpeggiate, doc::ops::TransformKind::Strum,
                                          doc::ops::TransformKind::Humanize, doc::ops::TransformKind::Velocity})
    CHECK(ring.find(transformKey(k)) >= 0);
  // BR17.A: the one-shots sit on the inner ring, nearer the centre than the outer ring's transforms.
  for (const char* q : {"time-double", "time-half", "legato", "reverse", "invert-once"}) {
    const int32_t i = ring.find(q);
    REQUIRE_MESSAGE(i >= 0, q);
    CHECK(ring.innerOf(i));
    CHECK(ring.shown(i));
    const Vec2 c = ring.centreOf(i), o = ring.centreOf(ring.find("arpeggiate"));
    CHECK(std::hypot(c.x - ring.centre().x, c.y - ring.centre().y) + ring.radiusOf(i) <
          std::hypot(o.x - ring.centre().x, o.y - ring.centre().y) - ring.radiusOf(ring.find("arpeggiate")));
  }
  // Time and Invert keep their popovers on the outer ring (×3/2, ×2/3; the lowest / highest note as the axis).
  for (const char* k : {"time", "invert"}) {
    REQUIRE(ring.find(k) >= 0);
    CHECK_FALSE(ring.innerOf(ring.find(k)));
  }
  CHECK(ring.find("reverse") >= 0);
  CHECK(ring.innerOf(ring.find("reverse")));  // (Reverse has no settings: the inner ring only)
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
  clickItem(r, "style/UpDown");  // BR17.A: the Arpeggiator module's style names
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
  CHECK(again.litOf(again.find("style/UpDown")));
  CHECK(again.find("style/Thumb UpDown") >= 0);
  CHECK(again.find("style/Random Once") >= 0);
  CHECK(again.valueOf(again.find("gate")) == doctest::Approx(gate));
  CHECK(r.d.press("Escape") != KeyResult::Unhandled);
  r.d.step();
}

TEST_CASE("transform menu (real dispatch): a knob drag edits the notes once per frame; its release and Enter keep the last value, Esc restores") {
  Roll r;
  r.focusNotes();
  const std::vector<doc::NoteId> chord = r.chord({7, 0, 4}, kQ, kQ);
  r.select(chord);
  const size_t h0 = r.history();
  const doc::Snapshot before = r.ctx.store().current();
  const Vec2 over = r.at(static_cast<double>(kQ) * 1.5, 4);
  openPopover(r, over, "arpeggiate");
  size_t events = 0;
  const doc::ListenerId sub = r.ctx.store().subscribe([&](const doc::StoreEvent&) { ++events; });
  auto gate = [&] { return transformMemory(r.ctx).params.arpeggiate.gate; };
  const int32_t g0 = gate();
  const Vec2 g = itemAt(r, "gate");
  r.d.setHoldMoves(true);
  r.d.move(g);
  r.d.down(g);
  r.d.step();
  events = 0;
  for (const float dy : {20.0f, 40.0f, 60.0f}) r.d.move({g.x, g.y + dy});
  CHECK(events == 0);
  r.d.step();
  CHECK(events == 1);
  const int32_t g1 = gate();
  CHECK(g1 < g0);
  // Released without a frame: the last position counts.
  r.d.move({g.x, g.y + 80.0f});
  r.d.up({g.x, g.y + 80.0f});
  CHECK(events == 2);
  CHECK(gate() < g1);
  for (const Ticks l : lengths(r)) CHECK(l == std::max<Ticks>(kQ / 4 * gate() / 100, 1));
  // Enter right after a move, the button still down: the applied notes have it.
  const Vec2 again = itemAt(r, "gate");
  r.d.down(again);
  r.d.move({again.x, again.y - 20.0f});
  const int32_t g2 = gate();
  CHECK(r.d.press("Enter") != KeyResult::Unhandled);
  CHECK(gate() > g2);
  r.d.up({again.x, again.y - 20.0f});
  r.d.step();
  CHECK(r.history() == h0 + 1);
  for (const Ticks l : lengths(r)) CHECK(l == std::max<Ticks>(kQ / 4 * gate() / 100, 1));
  REQUIRE(r.ctx.store().undo());
  r.d.step();
  CHECK(r.ctx.store().current() == before);

  // Esc with a move waiting: the notes as they were, and nothing comes after it.
  r.select(chord);
  openPopover(r, over, "arpeggiate");
  const Vec2 e = itemAt(r, "gate");
  r.d.down(e);
  r.d.move({e.x, e.y + 30.0f});
  CHECK(r.d.press("Escape") != KeyResult::Unhandled);
  r.d.step();
  r.d.up({e.x, e.y + 30.0f});
  r.d.step();
  CHECK(topRadial(r) == nullptr);
  CHECK_FALSE(r.ctx.store().inGesture());
  CHECK(r.ctx.store().current() == before);
  r.ctx.store().unsubscribe(sub);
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

  openPopover(r, over, "ornament");
  CHECK(r.noteCount() == 6);  // a flam before each note, previewed
  clickItem(r, "cancel");
  unchanged();

  openPopover(r, over, "humanize");
  CHECK(r.ctx.store().inGesture());
  // A press far from the popover (the window's corner) closes it.
  r.d.click({4.0f, 4.0f});
  r.d.step();
  unchanged();

  // Apply by its button, with nothing selected: the whole clip, the selection stays empty.
  r.select({});
  openPopover(r, over, "velocity");
  CHECK(radial(r).centreText().empty());  // (bands have no centre)
  clickItem(r, "apply");
  CHECK(r.history() == h0 + 1);
  for (const doc::Note& n : r.clip().notes) CHECK(n.velocity == doctest::Approx(40.0f));  // the ramp's start (one chord)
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
  CHECK(ring.itemCount() == 11 + 1 + 3 + 5);  // the outer ring, Generate and its three, the inner ring's actions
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
  // BR17.A: Reverse is an action of the inner ring: applied at once (one step), the menu stays open.
  clickItem(r, "reverse");
  CHECK_FALSE(r.ctx.store().inGesture());
  CHECK(r.history() == h0 + 1);
  CHECK(starts(r) == std::vector<Ticks>{0, 2 * kQ, 2 * kQ, 2 * kQ});  // reversed in [0, 3 beats)
  CHECK(transformMemory(r.ctx).last == doc::ops::TransformKind::Reverse);
  REQUIRE(topRadial(r) != nullptr);
  clickItem(r, "reverse");  // again: back
  CHECK(r.history() == h0 + 2);
  CHECK(starts(r) == std::vector<Ticks>{0, 0, 0, 2 * kQ});
  CHECK(r.d.press("Escape") != KeyResult::Unhandled);
  r.d.step();
  CHECK(topRadial(r) == nullptr);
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

// BR17.A (ticket 2026-12-17_18-17-11).
TEST_CASE("transform menu (BR17.A, real dispatch): the inner ring's actions apply at once and again and again (one undo "
          "step each, the menu stays open); every entry describes itself in the Info view; Q applies a popover") {
  Roll r;
  r.focusNotes();
  // Staccato 16ths on the 8ths.
  const std::vector<doc::NoteId> ids = r.addNotes({Roll::plain(0, kQ / 4, 0), Roll::plain(kQ / 2, kQ / 4, 4), Roll::plain(kQ, kQ / 4, 7)});
  r.select(ids);
  const size_t h0 = r.history();
  const Vec2 over = r.at(static_cast<double>(kQ) * 2.0, 12);
  r.d.move(over);
  CHECK(r.d.press("Ctrl+Q") == KeyResult::Action);
  settle(r);

  // x2, twice: each click one step, the notes stay selected, the menu stays.
  clickItem(r, "time-double");
  CHECK(r.history() == h0 + 1);
  CHECK(starts(r) == std::vector<Ticks>{0, kQ, 2 * kQ});
  CHECK(lengths(r) == std::vector<Ticks>(3, kQ / 2));
  REQUIRE(topRadial(r) != nullptr);
  CHECK_FALSE(radial(r).bands());
  clickItem(r, "time-double");
  CHECK(r.history() == h0 + 2);
  CHECK(starts(r) == std::vector<Ticks>{0, 2 * kQ, 4 * kQ});
  CHECK(r.view->selection().size() == 3);
  clickItem(r, "time-half");
  clickItem(r, "time-half");
  CHECK(r.history() == h0 + 4);
  CHECK(starts(r) == std::vector<Ticks>{0, kQ / 2, kQ});
  // Reverse and Invert: no popover, no confirm.
  clickItem(r, "invert-once");
  CHECK(r.history() == h0 + 5);
  {
    std::vector<int32_t> d;
    for (const doc::Note& n : r.clip().notes) d.push_back(n.pitch.degree());
    CHECK(d == std::vector<int32_t>{7, 3, 0});  // 0 4 7 mirrored around its middle
  }
  REQUIRE(topRadial(r) != nullptr);
  // Legato: each note to the next start.
  clickItem(r, "legato");
  CHECK(r.history() == h0 + 6);
  CHECK(lengths(r) == std::vector<Ticks>{kQ / 2, kQ / 2, kQ / 4});
  const size_t h1 = r.history();

  // Descriptions: the highlighted entry's text is the menu's info (what the Info view shows), on both rings and in
  // the Generate sub-ring.
  RadialMenu& ring = radial(r);
  for (const char* key : {"arpeggiate", "strum", "ornament", "connect", "recombine", "invert", "time", "quantize", "span", "humanize",
                          "velocity", "time-double", "time-half", "legato", "reverse", "invert-once"}) {
    r.d.move(itemAt(r, key));
    r.d.step();
    CHECK_MESSAGE(!ring.info().body.empty(), key);
    CHECK(ring.info().title == ring.labelOf(ring.find(key)));
    CHECK(infoFor(r.d.tree().hovered()).body == ring.info().body);
  }
  r.d.move(itemAt(r, "Generate"));
  r.d.step();
  CHECK_FALSE(ring.info().body.empty());
  for (const char* key : {"rhythm", "seed", "stacks"}) {
    r.d.move(itemAt(r, key));
    r.d.step();
    CHECK_MESSAGE(!ring.info().body.empty(), key);
  }
  CHECK(r.history() == h1);
  for (int k = 0; k < 4 && topRadial(r) != nullptr; ++k) {  // Esc leaves the sub-ring, then closes
    CHECK(r.d.press("Escape") != KeyResult::Unhandled);
    r.d.step();
  }
  CHECK(topRadial(r) == nullptr);
  CHECK(transformMemory(r.ctx).last == doc::ops::TransformKind::Span);  // (what Ctrl+Shift+Q repeats: Legato)

  // Q in a popover = Apply.
  r.select(ids);
  openPopover(r, over, "humanize");
  CHECK(r.ctx.store().inGesture());
  CHECK(r.d.press("Q") != KeyResult::Unhandled);
  r.d.step();
  CHECK(topRadial(r) == nullptr);
  CHECK_FALSE(r.ctx.store().inGesture());
  CHECK(r.history() == h1 + 1);
  CHECK(transformMemory(r.ctx).last == doc::ops::TransformKind::Humanize);

  // The outer ring's Time and Invert popovers: x3/2, and the lowest note as the axis.
  REQUIRE(r.ctx.store().undo());  // the humanize
  r.d.step();
  const std::vector<Ticks> s0 = starts(r);
  r.select(ids);
  openPopover(r, over, "time");
  clickItem(r, "factor/\xC3\x97" "3/2");
  CHECK(r.d.press("Q") != KeyResult::Unhandled);
  r.d.step();
  CHECK(starts(r) == std::vector<Ticks>{s0[0], s0[0] + (s0[1] - s0[0]) * 3 / 2, s0[0] + (s0[2] - s0[0]) * 3 / 2});
  r.select(ids);
  int32_t low = 1 << 20;
  for (const doc::Note& n : r.clip().notes) low = std::min(low, n.pitch.equave() * 12 + n.pitch.degree());
  openPopover(r, over, "invert");
  clickItem(r, "axis/Lowest");
  CHECK(r.d.press("Enter") != KeyResult::Unhandled);
  r.d.step();
  int32_t high = -(1 << 20);
  for (const doc::Note& n : r.clip().notes) high = std::max(high, n.pitch.equave() * 12 + n.pitch.degree());
  CHECK(high == low);  // mirrored below the lowest note: it is the highest now
}

TEST_CASE("transform menu (BR17.A, real dispatch): a staggered chord (shot 3) is arpeggiated and strummed from the popover; "
          "a melody's popover says why nothing happens; Strum moves notes (Keep end: shortens them)") {
  Roll r;
  r.focusNotes();
  // Overlapping, staggered: C at 0, E a 16th later, G another 16th later, all ending at beat 2.
  const std::vector<doc::NoteId> ids =
      r.addNotes({Roll::plain(0, 2 * kQ, 0), Roll::plain(kQ / 4, 2 * kQ - kQ / 4, 4), Roll::plain(kQ / 2, 2 * kQ - kQ / 2, 7)});
  r.select(ids);
  const Vec2 over = r.at(static_cast<double>(kQ), 12);
  openPopover(r, over, "arpeggiate");
  CHECK(radial(r).note().empty());
  CHECK(r.noteCount() == 8);  // 16ths over the chord's two beats
  CHECK(starts(r)[1] == kQ / 4);
  clickItem(r, "style/Pinky Up");
  CHECK(transformMemory(r.ctx).params.arpeggiate.style == doc::ops::ArpeggiateParams::Style::PinkyUp);
  CHECK(r.d.press("Escape") != KeyResult::Unhandled);
  r.d.step();
  REQUIRE(r.noteCount() == 3);

  r.select(ids);
  openPopover(r, over, "strum");
  CHECK(radial(r).note().empty());
  // Half a 16th between neighbours, from where each starts; the lengths stay (the notes move).
  CHECK(starts(r) == std::vector<Ticks>{0, kQ / 4 + kQ / 8, kQ / 2 + kQ / 4});
  CHECK(lengths(r) == std::vector<Ticks>{2 * kQ, 2 * kQ - kQ / 4, 2 * kQ - kQ / 2});
  clickItem(r, "keepEnd");  // Live's: the ends stay
  CHECK(starts(r) == std::vector<Ticks>{0, kQ / 4 + kQ / 8, kQ / 2 + kQ / 4});
  for (const doc::Note& n : r.clip().notes) CHECK(n.start + n.length == 2 * kQ);
  clickItem(r, "keepEnd");
  CHECK(r.d.press("Escape") != KeyResult::Unhandled);
  r.d.step();

  // A melody: nothing overlaps. The popover opens, changes nothing and says why.
  Roll m;
  m.focusNotes();
  const std::vector<doc::NoteId> line = m.addNotes({Roll::plain(0, kQ, 0), Roll::plain(kQ, kQ, 4), Roll::plain(2 * kQ, kQ, 7)});
  m.select(line);
  const doc::Snapshot before = m.ctx.store().current();
  openPopover(m, m.at(static_cast<double>(kQ), 12), "arpeggiate");
  CHECK(radial(m).note().find("overlap") != std::string::npos);
  CHECK(m.noteCount() == 3);
  CHECK(m.d.press("Escape") != KeyResult::Unhandled);
  m.d.step();
  CHECK(m.ctx.store().current() == before);
}

TEST_CASE("render: pianoroll-transform-ring (BR17.A: the Ctrl+Q menu — the transforms and Generate around the inner ring "
          "of one-shot actions) matches the golden image") {
  checkGolden("pianoroll-transform-ring");
}
TEST_CASE("render: pianoroll-transform-arpeggiate (BR17.A: the Arpeggiate popover — the module's styles, Steps, Distance — "
          "previewing on a staggered chord) matches the golden image") {
  checkGolden("pianoroll-transform-arpeggiate");
}

// BR17.A2 (tickets 2026-12-17_22-03-02, 22-04-50).
TEST_CASE("transform menu (BR17.A2, real dispatch): Space plays and stops while the ring or a popover is open (the ring's "
          "filter does not get it); a tall selection: the popover's bands do not cover the notes") {
  Roll r;
  r.focusNotes();
  // A tall chord: two octaves and more, most of the visible rows.
  const std::vector<doc::NoteId> chord = r.chord({-12, -5, 0, 4, 7, 12, 16, 19}, kQ, 2 * kQ);
  r.select(chord);
  const Vec2 over = r.at(static_cast<double>(kQ) * 1.5, 4);
  r.d.move(over);
  CHECK(r.d.press("Ctrl+Q") == KeyResult::Action);
  settle(r);
  RadialMenu& ring = radial(r);
  CHECK_FALSE(r.ctx.playing());
  CHECK(r.d.press("Space") != KeyResult::Unhandled);
  r.d.type(" ");
  r.d.step();
  CHECK(r.ctx.playing());
  CHECK(ring.filter().empty());  // the space typed nothing
  CHECK(topRadial(r) == &ring);
  CHECK(r.d.press("Space") != KeyResult::Unhandled);
  r.d.step();
  CHECK_FALSE(r.ctx.playing());

  clickItem(r, "arpeggiate");
  settle(r);
  RadialMenu& pop = radial(r);
  REQUIRE(pop.bands());
  CHECK(r.ctx.store().inGesture());
  CHECK(r.d.press("Space") != KeyResult::Unhandled);
  r.d.step();
  CHECK(r.ctx.playing());  // the previewed arpeggio is what plays
  CHECK(topRadial(r) == &pop);
  CHECK(r.ctx.store().inGesture());
  CHECK(r.d.press("Space") != KeyResult::Unhandled);
  r.d.step();
  CHECK_FALSE(r.ctx.playing());
  // The bands clear of the notes (beside them when neither above nor below has room).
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
  CHECK(r.d.press("Escape") != KeyResult::Unhandled);
  r.d.step();
}
