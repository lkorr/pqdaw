// GR.7 / GR.12: the piano roll's Groove lane (docs/plans/GR.md "GR.7", "Round 3"), driven through the real window
// dispatch. The lane edits the clip TRACK's groove under the clip (one section of the track's groove lane): the lane
// header's V / C / G selector, the straight draft stored by the first warp (a section over the clip's extent), a node
// drag (the pattern, one undo step, snapping, Shift, clamping, Esc, any cycle), the swing fader, Reset (the section
// deleted), a note drag under a groove (lands on the written grid; untouched notes keep their stored ticks), a section
// that starts elsewhere edited in place, the grid drawn as played; the golden.
// GM.2: the shared groove controls (Divisions store a straight section whose divisions are the roll's grid: lines,
// snap, the grid chip; the MOS list moves the nodes; the hardness slider with its snaps; Rotation; a hand-moved node
// keeps its offset through a hardness change; Reset clears the offsets; Remove deletes the section).

#include <doctest/doctest.h>

#include "../../src/views/src/common/groove_controls.h"
#include "piano_roll_fix.h"
#include "views_test_util.h"
#include "../document/groove_util.h"
#include "pq/document/edit_clips.h"
#include "pq/document/edit_notes.h"
#include "pq/document/edit_tracks.h"
#include "pq/document/region_groove.h"

using namespace roll_fix;

namespace {

constexpr const char* kView = "main/body/bottom/detail/clip/clip-view";

std::string path(std::string_view rest) { return std::string(kView) + "/" + std::string(rest); }

// The roll on an eighth grid (the draft groove: a beat of two divisions, one node at the off-beat).
struct GrooveRoll : Roll {
  GrooveRoll() {
    GridSpec g;
    g.mode = GridMode::Fixed;
    g.fixedExp = 3;  // 1/8
    ctx.setGrid(g);
    (void)groove_test::ownGroove(ctx.store(), ref.track);  // GL.5: the clip track's own groove (enabled; the Master is off)
    d.tree().layoutNow();
  }
  doc::GrooveId grooveOf(doc::TrackId t) const { return doc::trackGroove(*ctx.doc(), t)->id; }
  void showGroove() {
    view->setLaneMode(roll::LaneMode::Groove);  // GU2.1: no button for it (grooves are shaped in the groove window)
    d.step();
    d.tree().layoutNow();
    REQUIRE(view->laneMode() == roll::LaneMode::Groove);
  }
  // GL.5: the sections of the clip track's groove.
  const std::vector<doc::GrooveSection>& sections() const { return doc::trackGroove(*ctx.doc(), ref.track)->sections; }
  // The clip track's section under the clip (the fixture's clip: [0, 4 bars)); null: the track is straight there.
  const doc::GrooveSection* section() const {
    for (const doc::GrooveSection& s : sections())
      if (s.range.start < 4 * kTicksPerWhole) return &s;
    return nullptr;
  }
  // Its groove (period 0: none stored). GL.1: the layer that is on (the beat layer when both are).
  doc::Groove groove() const {
    if (!section()) return doc::Groove{};
    const doc::GrooveLayers& l = section()->groove;
    return l.beat.period >= 2 ? l.beat : l.bar;
  }
  void addSection(doc::TrackId target, Ticks a, Ticks b, const doc::Groove& g) {
    doc::GrooveSection reg;
    reg.range = {a, b};
    (g.period >= kTicksPerWhole ? reg.groove.bar : reg.groove.beat) = g;  // GL.1: a bar-long groove is the bar layer
    auto e = doc::ops::addGrooveSection(*ctx.doc(), groove_test::ownGroove(ctx.store(), target), reg);
    REQUIRE(e.ok());
    REQUIRE(ctx.store().dispatch(e->command).ok());
    d.step();
    d.tree().layoutNow();
  }
  void setGroove(const doc::Groove& g) { addSection(ref.track, 0, 4 * kTicksPerWhole, g); }
  // Swung eighths: the off-beat on the triplet (2/3 of the beat).
  void swungEighths() {
    setGroove(doc::grooveSwing(doc::grooveDivide(kQ, 2), 1.0 / 3.0));
    REQUIRE(doc::grooveNodes(groove()).size() == 1);
    REQUIRE(doc::grooveNodes(groove())[0].dst == 2 * kQ / 3);
  }
};

}  // namespace

TEST_CASE("groove lane: the header's V / C / G selector switches the lane; Groove is its own, taller widget") {
  GrooveRoll r;
  Widget* vel = r.d.find(path("velocity"));
  Widget* grv = r.d.find(path("groove"));
  REQUIRE(vel != nullptr);
  REQUIRE(grv != nullptr);
  CHECK(vel->visible());
  CHECK_FALSE(grv->visible());
  const int32_t velH = r.d.rect(path("velocity")).h;
  r.showGroove();
  CHECK_FALSE(vel->visible());
  CHECK(grv->visible());
  CHECK(r.d.rect(path("groove")).h > velH);
  CHECK(r.d.find(path("lane-header/groove/swing"))->visible());
  // Chance, then Velocity again (a click on the lit one keeps it).
  r.d.click(mid(r.d.rect(path("lane-header/modes/mode-chance"))));
  r.d.step();
  r.d.tree().layoutNow();
  CHECK(r.view->laneMode() == roll::LaneMode::Chance);
  CHECK(vel->visible());
  CHECK_FALSE(r.d.find(path("lane-header/groove"))->visible());
  r.d.click(mid(r.d.rect(path("lane-header/modes/mode-velocity"))));
  r.d.step();
  r.d.click(mid(r.d.rect(path("lane-header/modes/mode-velocity"))));
  r.d.step();
  CHECK(r.view->laneMode() == roll::LaneMode::Velocity);
  CHECK(dynamic_cast<Toggle*>(r.d.find(path("lane-header/modes/mode-velocity")))->on());
  CHECK(r.sections().empty());  // switching edits nothing
}

TEST_CASE("groove lane: a node drag edits the pattern in one undo step (snap, Shift, clamp, any cycle, Esc)") {
  GrooveRoll r;
  r.showGroove();
  REQUIRE(r.section() == nullptr);  // a draft until something warps it
  const size_t h0 = r.history();
  // The draft's node (beat, two divisions: src = dst = half a beat) in the first cycle.
  const Vec2 n0 = r.view->grooveNodePos(0, 0);
  REQUIRE(n0.x > 0.0f);
  CHECK(n0.x == doctest::Approx(r.view->xOfTick(0.5 * kQ)).epsilon(1e-4));
  // Esc during the draft's first drag: the section the preview stored goes again (no history).
  REQUIRE(r.d.down(n0));
  REQUIRE(r.d.move({n0.x + 6.0f, n0.y}));
  REQUIRE(r.d.move({n0.x + 9.0f, n0.y}));
  r.d.step();  // a frame: the live preview reaches the document
  CHECK(r.section() != nullptr);
  (void)r.d.press("Escape");
  (void)r.d.up({n0.x + 9.0f, n0.y});
  r.d.step();
  CHECK(r.section() == nullptr);
  CHECK(r.history() == h0);
  // Dragged near 2/3 of the beat: it snaps there, and the draft is stored as ONE section of the clip's track over the
  // clip's extent (whole periods from the clip's start).
  r.d.drag(n0, {r.view->xOfTick(2.0 * kQ / 3.0) + 2.0f, n0.y + 3.0f}, 6);
  r.d.step();
  REQUIRE(r.sections().size() == 1);
  REQUIRE(r.section() != nullptr);
  CHECK(doc::trackGroove(*r.ctx.doc(), r.ref.track)->id != r.ctx.doc()->masterGroove);  // GL.5: in the track's own groove
  CHECK(r.section()->range == TickRange{0, 4 * kTicksPerWhole});
  CHECK_FALSE(r.section()->warpsAutomation);  // GR.15: only when asked for
  REQUIRE(r.groove().period == kQ);
  REQUIRE(doc::grooveNodes(r.groove()).size() == 1);
  CHECK(doc::grooveNodes(r.groove())[0].src == kQ / 2);
  CHECK(doc::grooveNodes(r.groove())[0].dst == 2 * kQ / 3);
  CHECK(r.history() == h0 + 1);
  // The notes above are drawn as played now: the written off-beat at 2/3 of the beat.
  CHECK(r.view->xOfTick(0.5 * kQ) == doctest::Approx(r.view->xOfTick(0.0) + 2.0f / 3.0f * kBeat).epsilon(1e-4));

  // Any cycle edits the pattern: the node in the fourth beat, dragged back with Shift (free: no snap).
  const Vec2 n3 = r.view->grooveNodePos(3 * kQ, 0);
  CHECK(n3.x == doctest::Approx(r.view->xOfTick(3.0 * kQ + 0.5 * kQ)).epsilon(1e-4));
  const float target = r.view->xOfTick(3.0 * kQ) + 0.58f * kBeat;
  r.d.drag(n3, {target, n3.y}, 6, mod::kShift);
  r.d.step();
  REQUIRE(doc::grooveNodes(r.groove()).size() == 1);
  const Ticks free = doc::grooveNodes(r.groove())[0].dst;
  CHECK(std::abs(static_cast<double>(free) - 0.58 * static_cast<double>(kQ)) < 0.01 * static_cast<double>(kQ));
  for (const double f : {0.5, 2.0 / 3.0, 0.6, 5.0 / 8.0, 7.0 / 12.0}) CHECK(free != static_cast<Ticks>(std::llround(f * static_cast<double>(kQ))));
  CHECK(r.history() == h0 + 2);

  // Clamped before the cycle's end (≥ 1 tick).
  const Vec2 n1 = r.view->grooveNodePos(kQ, 0);
  r.d.drag(n1, {r.view->xOfTick(2.6 * kQ), n1.y}, 6, mod::kShift);
  r.d.step();
  CHECK(doc::grooveNodes(r.groove())[0].dst == kQ - 1);
  CHECK(r.history() == h0 + 3);

  // Esc during a drag: the document as at the press, no history.
  const doc::Groove before = r.groove();
  const Vec2 p = r.view->grooveNodePos(0, 0);
  REQUIRE(r.d.down(p));
  REQUIRE(r.d.move({p.x - 15.0f, p.y}));
  REQUIRE(r.d.move({p.x - 20.0f, p.y}));
  r.d.step();  // a frame: the live preview reaches the document
  CHECK_FALSE(r.groove() == before);
  (void)r.d.press("Escape");
  (void)r.d.up({p.x - 20.0f, p.y});
  r.d.step();
  CHECK(r.groove() == before);
  CHECK(r.history() == h0 + 3);

  CHECK(r.sections().size() == 1);  // every drag edited the one section in place

  // Undo takes the drags back one at a time; the last of the three restores the draft (no section).
  REQUIRE(r.ctx.store().undo());
  REQUIRE(r.ctx.store().undo());
  CHECK(r.section() != nullptr);
  REQUIRE(r.ctx.store().undo());
  r.d.step();
  CHECK(r.sections().empty());
}

TEST_CASE("groove lane: the swing fader swings the off-beats (one undo step)") {
  GrooveRoll r;
  r.showGroove();
  auto* swing = dynamic_cast<Fader*>(r.d.find(path("lane-header/groove/swing")));
  REQUIRE(swing != nullptr);
  const size_t h0 = r.history();
  const IRect th = swing->thumbRect();
  const Vec2 from = mid(th);
  const IRect track = r.d.rect(path("lane-header/groove/swing"));
  r.d.drag(from, {from.x + 0.3f * static_cast<float>(track.w), from.y}, 6);
  r.d.step();
  REQUIRE(r.groove().period == kQ);
  REQUIRE(doc::grooveNodes(r.groove()).size() == 1);
  CHECK(doc::grooveNodes(r.groove())[0].src == kQ / 2);
  CHECK(doc::grooveNodes(r.groove())[0].dst > kQ / 2);  // later: swung
  CHECK(swing->value() > 0.0);
  // GR.14: the label beside the fader reads the swing as a number.
  auto* number = dynamic_cast<Label*>(r.d.find(path("lane-header/groove/swing-label")));
  REQUIRE(number != nullptr);
  CHECK(number->text() == std::to_string(std::lround(swing->value())) + "%");
  // The node sits where grooveSwing puts it from straight.
  const doc::Groove want = doc::grooveSwing(doc::grooveDivide(kQ, 2), doc::grooveSwingOfPercent(swing->value()));
  CHECK(doc::grooveNodes(r.groove())[0].dst == doc::grooveNodes(want)[0].dst);
  CHECK(r.history() == h0 + 1);
  CHECK(r.view->xOfTick(0.5 * kQ) > r.view->xOfTick(0.0) + 0.5f * kBeat + 1.0f);
}

TEST_CASE("groove lane: Remove deletes the track's section (straight again, the notes untouched); there is no Commit") {
  GrooveRoll r;
  const std::vector<doc::NoteId> ids = r.addNotes({Roll::plain(0, kQ / 2, 0), Roll::plain(kQ / 2, kQ / 2, 4), Roll::plain(kQ, kQ / 2, 7)});
  r.showGroove();
  CHECK(r.d.find(path("lane-header/groove/commit")) == nullptr);  // GR.12: no clip groove to bake
  // GM.2: Reset clears hand offsets now; the section is deleted by Remove (the × beside the period).
  auto* reset = dynamic_cast<Button*>(r.d.find(path("lane-header/groove/remove")));
  REQUIRE(reset != nullptr);
  CHECK_FALSE(reset->enabled());  // a draft: nothing stored
  r.swungEighths();
  r.d.tree().layoutNow();
  REQUIRE(reset->enabled());
  CHECK(r.view->grooved());
  CHECK(r.view->playedOf(0.5 * kQ) == doctest::Approx(2.0 * kQ / 3.0));
  const size_t h0 = r.history();
  r.d.click(mid(r.d.rect(path("lane-header/groove/remove"))));
  r.d.step();
  r.d.tree().layoutNow();
  CHECK(r.sections().empty());
  CHECK(r.history() == h0 + 1);
  CHECK_FALSE(r.view->grooved());
  CHECK(r.view->playedOf(0.5 * kQ) == doctest::Approx(0.5 * kQ));
  CHECK_FALSE(reset->enabled());
  // The notes were never touched (the groove moved where they play, not what is written).
  CHECK(r.note(ids[0]).start == 0);
  CHECK(r.note(ids[1]).start == kQ / 2);
  CHECK(r.note(ids[1]).length == kQ / 2);
  CHECK(r.note(ids[2]).start == kQ);
  // The lane is a draft again with the section's period and divisions: its node on the straight off-beat.
  const Vec2 n0 = r.view->grooveNodePos(0, 0);
  CHECK(n0.x == doctest::Approx(r.view->xOfTick(0.5 * kQ)).epsilon(1e-4));
  // One undo brings the section back.
  REQUIRE(r.ctx.store().undo());
  r.d.step();
  REQUIRE(r.section() != nullptr);
  CHECK(doc::grooveNodes(r.groove())[0].dst == 2 * kQ / 3);
}

TEST_CASE("groove lane: a note dragged under the track's groove lands on the written grid; untouched notes keep their ticks") {
  GrooveRoll r;
  const std::vector<doc::NoteId> ids = r.addNotes({Roll::plain(0, kQ / 2, 0), Roll::plain(3 * kQ / 2, kQ / 2, 4)});
  r.swungEighths();
  r.focusNotes();
  // The written off-beat is drawn where it plays: 2/3 of the beat (the grid line there too).
  const float x0 = r.view->xOfTick(0.0), xOff = r.view->xOfTick(0.5 * kQ);
  CHECK(xOff - x0 == doctest::Approx(2.0f / 3.0f * kBeat).epsilon(1e-3));
  CHECK(r.view->playedOf(0.5 * kQ) == doctest::Approx(2.0 * kQ / 3.0));
  // Drag the first note by the off-beat's played distance: it lands on the written off-beat (half a beat).
  const IRect nr = r.view->noteRect(ids[0]);
  REQUIRE_FALSE(nr.empty());
  const Vec2 from{static_cast<float>(nr.x) + 6.0f, mid(nr).y};
  r.d.drag(from, {from.x + (xOff - x0), from.y}, 6);
  r.d.step();
  CHECK(r.note(ids[0]).start == kQ / 2);
  CHECK(r.note(ids[0]).length == kQ / 2);
  CHECK(r.note(ids[1]).start == 3 * kQ / 2);  // never recomputed from the display
  CHECK(r.note(ids[1]).length == kQ / 2);
  // A drag to just short of the next played off-beat (beat 2's, at 1 2/3 beats) lands on that written off-beat too.
  const IRect nr2 = r.view->noteRect(ids[0]);
  const Vec2 from2{static_cast<float>(nr2.x) + 6.0f, mid(nr2).y};
  r.d.drag(from2, {from2.x + (r.view->xOfTick(1.5 * kQ) - r.view->xOfTick(0.5 * kQ)) - 3.0f, from2.y}, 6);
  r.d.step();
  CHECK(r.note(ids[0]).start == 3 * kQ / 2);
  CHECK(doc::grooveNodes(r.groove()).size() == 1);  // the groove untouched
}

TEST_CASE("groove lane: a section that starts elsewhere on the clip's track is drawn as played and edited in place") {
  GrooveRoll r;
  CHECK_FALSE(r.view->grooved());
  const doc::TrackId track = r.ref.track;
  const double W = static_cast<double>(kTicksPerWhole);
  const doc::Groove swung = doc::grooveSwing(doc::grooveDivide(kQ, 2), 1.0 / 3.0);  // off-beat at 2/3
  // A section over the clip's second bar: the off-beats there play at 2/3 of their beats; the first bar is straight.
  r.addSection(track, kTicksPerWhole, 2 * kTicksPerWhole, swung);
  CHECK(r.view->grooved());
  CHECK(r.view->playedOf(0.5 * kQ) == doctest::Approx(0.5 * kQ));
  CHECK(r.view->playedOf(W + 0.5 * kQ) == doctest::Approx(W + 2.0 * kQ / 3.0));
  CHECK(r.view->xOfTick(W + 0.5 * kQ) == doctest::Approx(r.view->xOfTick(W) + 2.0f / 3.0f * kBeat).epsilon(1e-3));
  // The clip moved a beat later: its content meets the section a beat earlier (the first pass's shift).
  {
    const std::vector<doc::ClipRef> clips{r.ref};
    auto e = doc::ops::moveClipsBy(*r.ctx.doc(), r.ctx.store().ids(), clips, kQ);
    REQUIRE(e.ok());
    REQUIRE(r.ctx.store().dispatch(e->command).ok());
    r.d.step();
    REQUIRE(r.view->hasClip());
    const double c = static_cast<double>(kTicksPerWhole - kQ) + 0.5 * kQ;  // plays at song bar 2 + half a beat
    CHECK(r.view->playedOf(c) == doctest::Approx(static_cast<double>(kTicksPerWhole - kQ) + 2.0 * kQ / 3.0));
    CHECK(r.view->playedOf(0.5 * kQ) == doctest::Approx(0.5 * kQ));
    REQUIRE(r.ctx.store().undo());
    r.d.step();
  }
  // The Groove lane shows THAT section (its cycles over the second bar only) and edits it in place: a node dragged in
  // its first cycle (Shift: free) to a quarter of the beat; the section keeps its range, no second one appears.
  r.showGroove();
  const Vec2 n = r.view->grooveNodePos(kTicksPerWhole, 0);
  REQUIRE(n.x > 0.0f);
  CHECK(n.x == doctest::Approx(r.view->xOfTick(W + 0.5 * kQ)).epsilon(1e-4));
  const size_t h0 = r.history();
  r.d.drag(n, {r.view->xOfTick(W) + 0.25f * kBeat, n.y}, 6, mod::kShift);
  r.d.step();
  REQUIRE(r.sections().size() == 1);
  CHECK(r.section()->range == TickRange{kTicksPerWhole, 2 * kTicksPerWhole});
  CHECK(std::abs(static_cast<double>(doc::grooveNodes(r.groove()).at(0).dst) - 0.25 * static_cast<double>(kQ)) < 0.02 * static_cast<double>(kQ));
  CHECK(r.history() == h0 + 1);
  CHECK(r.view->playedOf(0.5 * kQ) == doctest::Approx(0.5 * kQ));  // the first bar still straight
  // Bar (GL.1): the lane edits the bar layer — off in this section, so nothing is stored (its default shows) and the
  // beat layer is untouched.
  auto* period = dynamic_cast<Dropdown*>(r.d.find(path("lane-header/groove/period")));
  REQUIRE(period != nullptr);
  REQUIRE(period->onChange);
  const size_t h1 = r.history();
  period->onChange(1);  // Bar
  r.d.step();
  REQUIRE(r.sections().size() == 1);
  CHECK(r.history() == h1);
  CHECK(r.section()->range == TickRange{kTicksPerWhole, 2 * kTicksPerWhole});
  CHECK(r.section()->groove.bar.period == 0);
  CHECK(r.groove().period == kQ);
  // A section of ANOTHER track's groove does not reach this clip (each its own groove here).
  auto other = doc::ops::createTrack(*r.ctx.doc(), r.ctx.store().ids(), doc::TrackKind::Midi, {}, "Other", doc::Colour{0x5FA8D8});
  REQUIRE(other.ok());
  REQUIRE(r.ctx.store().dispatch(other->command).ok());
  r.addSection(other->tracks.at(0), 0, kTicksPerWhole, swung);
  CHECK(r.view->playedOf(0.5 * kQ) == doctest::Approx(0.5 * kQ));
  // Deleting the track's section: straight again.
  auto e = doc::ops::deleteGrooveSection(*r.ctx.doc(), r.grooveOf(track), kTicksPerWhole);
  REQUIRE(e.ok());
  REQUIRE(r.ctx.store().dispatch(e->command).ok());
  r.d.step();
  r.d.tree().layoutNow();
  CHECK_FALSE(r.view->grooved());
  CHECK(r.view->playedOf(W + 0.5 * kQ) == doctest::Approx(W + 0.5 * kQ));
}

TEST_CASE("GM.2 groove lane: Divisions store a straight section whose divisions are the roll's grid (lines, snap, the chip)") {
  GrooveRoll r;  // the global grid: 1/8
  const std::vector<doc::NoteId> ids = r.addNotes({Roll::plain(0, kQ / 2, 0)});
  r.showGroove();
  r.focusNotes();
  CHECK(r.view->grid().sectionAt(0) == nullptr);
  CHECK(r.view->grid().lineAfter(0) == kQ / 2);
  CHECK(r.ctx.gridLabel() == "1/8");
  auto* div = dynamic_cast<DragBox*>(r.d.find(path("lane-header/groove/divisions")));
  REQUIRE(div != nullptr);
  CHECK(div->value() == 2.0);  // the draft follows the grid: a beat of two eighths
  // Divisions dragged to 3 (one unit = dragPixels / range px, upward): the draft is stored as a STRAIGHT section.
  const size_t h0 = r.history();
  const float perUnit = static_cast<float>(div->spec().dragPixels / (div->spec().max - div->spec().min));
  const Vec2 c = mid(r.d.rect(path("lane-header/groove/divisions")));
  r.d.drag(c, {c.x, c.y - 1.2f * perUnit}, 6);
  r.d.step();
  r.d.tree().layoutNow();
  REQUIRE(r.section() != nullptr);
  CHECK(r.groove().divisions == 3);
  CHECK(doc::grooveIsStraight(r.groove()));
  CHECK_FALSE(r.view->grooved());  // nothing is warped …
  CHECK(r.history() == h0 + 1);
  // … but the section's divisions are the roll's grid now: triplets of the beat, not eighths.
  r.focusNotes();
  const Grid g = r.view->grid();
  REQUIRE(g.sectionAt(0) != nullptr);
  CHECK(g.lineAfter(0) == kQ / 3);
  CHECK(g.lineAfter(kQ / 3) == 2 * kQ / 3);
  CHECK(g.snap(kQ / 2 + 100) == 2 * kQ / 3);
  CHECK(r.ctx.gridLabel() == "3 per beat");  // (GL.6: a lone beat layer)
  // A note dragged a third of a beat lands on the section's division (the 1/8 grid would give half a beat or none).
  const IRect nr = r.view->noteRect(ids[0]);
  REQUIRE_FALSE(nr.empty());
  const Vec2 from{static_cast<float>(nr.x) + 6.0f, mid(nr).y};
  r.d.drag(from, {from.x + kBeat / 3.0f + 2.0f, from.y}, 6);
  r.d.step();
  CHECK(r.note(ids[0]).start == kQ / 3);
  // Past the section (the clip is 4 bars, the section covers it; a second clip-less range: after Remove) the global
  // grid is back, and so is the chip.
  r.d.click(mid(r.d.rect(path("lane-header/groove/remove"))));
  r.d.step();
  r.d.tree().layoutNow();
  r.focusNotes();
  CHECK(r.section() == nullptr);
  CHECK(r.view->grid().sectionAt(0) == nullptr);
  CHECK(r.view->grid().lineAfter(0) == kQ / 2);
  CHECK(r.ctx.gridLabel() == "1/8");
}

TEST_CASE("GM.2 groove lane: the MOS list moves the nodes; hardness (snaps, Shift), rotation; a hand-moved node keeps its offset; Reset") {
  GrooveRoll r;
  r.showGroove();
  // A bar of eight (GL.6: an off bar layer is the signature's 4 beats; Divisions dragged to 8 store it, straight).
  auto* period = dynamic_cast<Dropdown*>(r.d.find(path("lane-header/groove/period")));
  REQUIRE(period != nullptr);
  period->onChange(1);  // Bar
  r.d.step();
  r.d.tree().layoutNow();
  REQUIRE(r.section() == nullptr);  // still a draft
  {
    auto* div = dynamic_cast<DragBox*>(r.d.find(path("lane-header/groove/divisions")));
    REQUIRE(div != nullptr);
    CHECK(div->value() == 4.0);
    const float perUnit = static_cast<float>(div->spec().dragPixels / (div->spec().max - div->spec().min));
    const Vec2 c = mid(r.d.rect(path("lane-header/groove/divisions")));
    r.d.drag(c, {c.x, c.y - 4.2f * perUnit}, 8);
    r.d.step();
    r.d.tree().layoutNow();
    REQUIRE(r.section() != nullptr);
    REQUIRE(r.groove().divisions == 8);
  }
  auto* mos = dynamic_cast<Dropdown*>(r.d.find(path("lane-header/groove/mos")));
  auto* hard = dynamic_cast<groove::HardnessSlider*>(r.d.find(path("lane-header/groove/hardness")));
  auto* rot = dynamic_cast<DragBox*>(r.d.find(path("lane-header/groove/rotation")));
  auto* reset = dynamic_cast<Button*>(r.d.find(path("lane-header/groove/reset")));
  REQUIRE(mos != nullptr);
  REQUIRE(hard != nullptr);
  REQUIRE(rot != nullptr);
  REQUIRE(reset != nullptr);
  // The list: "—" then one entry per family of 8 (GC.1: 5L 3s is 3L 5s left of centre).
  REQUIRE(mos->items().size() == 5);
  CHECK(mos->items()[1] == "1L 7s");
  CHECK(mos->items()[3] == "3L 5s");
  CHECK(mos->items()[4] == "4L 4s");
  CHECK(mos->index() == 4);  // GU3.1: a new count starts on its half-and-half MOS, at 1:1
  CHECK(hard->enabled());
  CHECK(hard->ratioText() == "1:1");
  CHECK(rot->enabled());
  CHECK(doc::grooveIsStraight(r.groove()));
  CHECK_FALSE(reset->enabled());

  // Pick 3L 5s through its menu: the section is stored, at 2:1 — the nodes on the bar's /11 grid.
  const Ticks W = kTicksPerWhole;
  size_t h = r.history();
  r.d.click(mid(mos->rect()));
  r.d.step();
  views::test::clickMenuItem(r.d, r.shell->overlay(), "3L 5s");
  r.d.tree().layoutNow();
  REQUIRE(r.section() != nullptr);
  CHECK(r.history() == ++h);
  CHECK(r.groove().mos == doc::GrooveMos{3, 5, 0});
  CHECK(r.groove().hardness == doc::grooveHardnessOfRatio(2, 1));
  {
    const std::vector<doc::GrooveNode> n = doc::grooveNodes(r.groove());
    REQUIRE(n.size() == 7);
    CHECK(n[0] == doc::GrooveNode{W / 8, 2 * W / 11});
    CHECK(n[1] == doc::GrooveNode{W / 4, 3 * W / 11});
    CHECK(n[3] == doc::GrooveNode{W / 2, 6 * W / 11});
  }
  CHECK(mos->index() == 3);
  CHECK(hard->enabled());
  CHECK(hard->ratioText() == "2:1");
  // The lane's first node sits where it plays; the written eighth is drawn there (the grid as played).
  const Vec2 n0 = r.view->grooveNodePos(0, 0);
  CHECK(n0.x == doctest::Approx(r.view->xOfTick(0.0) + 2.0f / 11.0f * 4.0f * kBeat).epsilon(1e-3));
  CHECK(r.view->xOfTick(static_cast<double>(W / 8)) == doctest::Approx(n0.x).epsilon(1e-4));
  r.focusNotes();
  CHECK(r.ctx.gridLabel() == "8 \xC2\xB7 3L 5s");
  // The chip follows the section while the notes keep the focus: another MOS through the model, and its undo.
  r.setGroove(doc::grooveSetMos(r.groove(), 5, 3));
  CHECK(r.ctx.gridLabel() == "8 \xC2\xB7 5L 3s");
  REQUIRE(r.ctx.store().undo());
  r.d.step();
  CHECK(r.ctx.gridLabel() == "8 \xC2\xB7 3L 5s");

  // Hardness dragged onto 3:1: it snaps there exactly; one undo step.
  const float hy = mid(hard->rect()).y;
  r.d.drag({hard->xOf(static_cast<double>(r.groove().hardness)), hy}, {hard->xOf(0.5), hy}, 6);
  r.d.step();
  CHECK(r.groove().hardness == 0.5f);
  CHECK(hard->ratioText() == "3:1");
  CHECK(r.history() == ++h);
  CHECK(doc::grooveNodes(r.groove())[0].dst == 3 * W / 14);
  // Shift: free (between the snaps).
  r.d.drag({hard->xOf(0.5), hy}, {hard->xOf(0.42), hy}, 6, mod::kShift);
  r.d.step();
  CHECK(r.groove().hardness != 0.5f);
  CHECK(std::abs(static_cast<double>(r.groove().hardness) - 0.42) < 0.06);
  CHECK(r.history() == ++h);
  // Across the centre: the mirrored family (3L 5s at −1/3 is 5L 3s's pattern); the centre itself is 8 equal.
  r.d.drag({hard->xOf(static_cast<double>(r.groove().hardness)), hy}, {hard->xOf(0.0), hy}, 6);
  r.d.step();
  CHECK(r.groove().hardness == 0.0f);
  CHECK(hard->ratioText() == "1:1");
  CHECK(doc::grooveIsStraight(r.groove()));
  r.d.drag({hard->xOf(0.0), hy}, {hard->xOf(-1.0 / 3.0), hy}, 6);
  r.d.step();
  CHECK(r.groove().hardness == doc::grooveHardnessOfRatio(1, 2));
  CHECK(hard->ratioText() == "1:2");
  CHECK(doc::grooveNodes(r.groove())[0].dst == std::llround(static_cast<double>(W) / 13.0));  // the L step is the short one now: 3 · 1 + 5 · 2 = 13
  h += 2;
  CHECK(r.history() == h);
  // Back to 2:1.
  r.d.drag({hard->xOf(-1.0 / 3.0), hy}, {hard->xOf(1.0 / 3.0), hy}, 6);
  r.d.step();
  REQUIRE(r.groove().hardness == doc::grooveHardnessOfRatio(2, 1));
  ++h;

  // A node dragged by hand (Shift: free) is an offset on top of the generated position …
  REQUIRE(r.groove().offsets.empty());
  const Vec2 n1 = r.view->grooveNodePos(0, 1);
  r.d.drag(n1, {n1.x + 5.0f, n1.y}, 6, mod::kShift);
  r.d.step();
  const std::vector<Ticks> off = r.groove().offsets;
  REQUIRE(off.size() == 7);
  CHECK(off[1] > 0);
  CHECK(off[0] == 0);
  CHECK(doc::grooveNodes(r.groove())[1].dst == 3 * W / 11 + off[1]);
  CHECK(reset->enabled());
  CHECK(r.history() == ++h);
  // … and a hardness change keeps it: the node stays that far after wherever 3:1 puts it.
  r.d.drag({hard->xOf(1.0 / 3.0), hy}, {hard->xOf(0.5), hy}, 6);
  r.d.step();
  REQUIRE(r.groove().hardness == 0.5f);
  CHECK(r.groove().offsets == off);
  CHECK(doc::grooveNodes(r.groove())[1].dst == 4 * W / 14 + off[1]);
  CHECK(r.history() == ++h);
  // Rotation (GL.2: the mode): M2, one generator step darker (LsLssLss → LssLsLss); the offsets stay.
  const float perStep = static_cast<float>(rot->spec().dragPixels / (rot->spec().max - rot->spec().min));
  const Vec2 rc = mid(rot->rect());
  r.d.drag(rc, {rc.x, rc.y - 1.2f * perStep}, 6);
  r.d.step();
  CHECK(r.groove().mos.rotation == 1);
  CHECK(r.groove().offsets == off);
  CHECK(doc::grooveWord(r.groove()) == "LssLsLss");
  CHECK(doc::grooveNodes(r.groove())[2].dst == 5 * W / 14 + off[2]);  // L s s: 3 + 1 + 1 (the hand offset on top)
  CHECK(r.history() == ++h);
  // Reset: the hand offsets go, the MOS, hardness and rotation stay. One undo step; undo brings them back.
  r.d.click(mid(reset->rect()));
  r.d.step();
  CHECK(r.groove().offsets.empty());
  CHECK(r.groove().mos == doc::GrooveMos{3, 5, 1});
  CHECK(r.groove().hardness == 0.5f);
  CHECK_FALSE(reset->enabled());
  CHECK(r.history() == ++h);
  REQUIRE(r.ctx.store().undo());
  r.d.step();
  CHECK(r.groove().offsets == off);
  // "—" again: a plain division (the offsets go with the MOS).
  r.d.click(mid(mos->rect()));
  r.d.step();
  views::test::clickMenuItem(r.d, r.shell->overlay(), "\xE2\x80\x94");
  r.d.tree().layoutNow();
  CHECK_FALSE(r.groove().mos.on());
  CHECK(r.groove().offsets.empty());
  CHECK(doc::grooveIsStraight(r.groove()));
  CHECK(r.section() != nullptr);  // still the track's grid there: 8 in the bar
  CHECK_FALSE(hard->enabled());
}

TEST_CASE("GL.6 groove lane: a ÷7 bar over ÷3 beats is the roll's grid — major lines at the bar's sevenths, minor ones inside") {
  GrooveRoll r;  // the global grid: 1/8
  doc::GrooveSection reg;
  reg.range = {0, 4 * kTicksPerWhole};
  reg.groove.bar = doc::grooveDivide(kTicksPerWhole, 7);
  reg.groove.beat = doc::grooveDivide(kQ, 3);  // (normalised to a seventh of the bar)
  auto e = doc::ops::addGrooveSection(*r.ctx.doc(), groove_test::ownGroove(r.ctx.store(), r.ref.track), reg);
  REQUIRE(e.ok());
  REQUIRE(r.ctx.store().dispatch(e->command).ok());
  r.d.step();
  r.d.tree().layoutNow();
  r.focusNotes();
  const Grid g = r.view->grid();
  REQUIRE(g.sectionAt(0) != nullptr);
  constexpr Ticks W = kTicksPerWhole;
  std::vector<GridLine> lines;
  for (const GridLine& l : g.lines(0, W)) lines.push_back(l);
  REQUIRE(lines.size() == 21);
  for (int32_t k = 0; k < 7; ++k) {
    CAPTURE(k);
    CHECK(lines[static_cast<size_t>(3 * k)].tick == k * W / 7);
    CHECK(lines[static_cast<size_t>(3 * k)].strength == (k == 0 ? GridStrength::Bar : GridStrength::Beat));
    CHECK(lines[static_cast<size_t>(3 * k + 1)].tick == k * W / 7 + W / 21);
    CHECK(lines[static_cast<size_t>(3 * k + 1)].strength == GridStrength::Subdivision);
  }
  CHECK(g.snap(W / 7 + 100) == W / 7);
  CHECK(r.ctx.gridLabel() == "7 \xC3\x97 3 \xC2\xB7 2+2+3");
}

TEST_CASE("render: piano roll Groove lane (pianoroll-groove) matches the golden image") { checkGolden("pianoroll-groove"); }

TEST_CASE("groove lane (real dispatch): the Swing is heard as set where a lane of the groove says another value; a curve moves along; one undo step") {
  GrooveRoll r;
  r.swungEighths();
  constexpr Ticks W = kTicksPerWhole;
  const auto automate = [&](std::vector<doc::Breakpoint> pts) {
    auto lane = std::make_shared<doc::AutomationLane>();
    lane->id = r.ctx.store().ids().lane();
    lane->param = doc::ParamRef::groove(doc::ParamKind::GrooveSwing, r.grooveOf(r.ref.track), doc::GrooveLayer::Beat);
    for (doc::Breakpoint& b : pts) b.id = r.ctx.store().ids().breakpoint();
    lane->points = std::move(pts);
    REQUIRE(r.ctx.store().dispatch(doc::AddAutomationLane{r.ref.track, lane}).ok());
    r.d.step();
  };
  const auto heard = [&](Ticks at) {
    return static_cast<double>(doc::grooveLayersAt(r.section()->groove, doc::grooveLanes(*r.ctx.doc(), r.grooveOf(r.ref.track)), at).beat.swing);
  };
  // The swing fader dragged to the left, a frame per move; the swing the section has then.
  const auto drag = [&] {
    r.showGroove();
    auto* swing = dynamic_cast<Fader*>(r.d.find(path("lane-header/groove/swing")));
    REQUIRE(swing != nullptr);
    const Vec2 from = mid(swing->thumbRect());
    const size_t h0 = r.history();
    (void)r.d.down(from);
    for (int i = 1; i <= 4; ++i) {
      (void)r.d.move({from.x - 2.0f * static_cast<float>(i), from.y});
      r.d.step();
    }
    (void)r.d.up({from.x - 8.0f, from.y});
    r.d.step();
    CHECK(r.history() == h0 + 1);
    const double now = static_cast<double>(r.groove().swing);
    REQUIRE(now < 1.0 / 3.0 - 0.01);
    return now;
  };
  SUBCASE("a point left where no section is") {
    automate({{20 * W, -0.5f, 0.0f, {}}});
    REQUIRE(heard(W) == doctest::Approx(-0.5));
    const double now = drag();
    for (const Ticks t : {Ticks{0}, W, 4 * W - 1}) CHECK(heard(t) == doctest::Approx(now));
    REQUIRE(r.ctx.store().undo());
    CHECK(heard(W) == doctest::Approx(-0.5));
  }
  SUBCASE("a curve") {
    automate({{0, 0.1f, 0.0f, {}}, {2 * W, 0.2f, 0.0f, {}}});
    const double by = drag() - 1.0 / 3.0;
    CHECK(heard(0) == doctest::Approx(0.1 + by));
    CHECK(heard(2 * W) == doctest::Approx(0.2 + by));
  }
}
