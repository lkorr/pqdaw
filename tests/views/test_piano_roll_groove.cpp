// GR.7 / GR.12: the piano roll's Groove lane (docs/plans/GR.md "GR.7", "Round 3"), driven through the real window
// dispatch. The lane edits the clip TRACK's groove under the clip (one section of the track's groove lane): the lane
// header's V / C / G selector, the straight draft stored by the first warp (a section over the clip's extent), a node
// drag (the pattern, one undo step, snapping, Shift, clamping, Esc, any cycle), the swing fader, Reset (the section
// deleted), a note drag under a groove (lands on the written grid; untouched notes keep their stored ticks), a section
// that starts elsewhere edited in place, the grid drawn as played; the golden.

#include <doctest/doctest.h>

#include "piano_roll_fix.h"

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
    d.tree().layoutNow();
  }
  void showGroove() {
    d.click(mid(d.rect(path("lane-header/modes/mode-groove"))));
    d.step();
    d.tree().layoutNow();
    REQUIRE(view->laneMode() == roll::LaneMode::Groove);
  }
  const std::vector<doc::GrooveRegion>& sections() const { return ctx.doc()->timeline->grooveRegions; }
  // The clip track's section under the clip (the fixture's clip: [0, 4 bars)); null: the track is straight there.
  const doc::GrooveRegion* section() const {
    for (const doc::GrooveRegion& s : sections())
      if (s.target == ref.track && s.range.start < 4 * kTicksPerWhole) return &s;
    return nullptr;
  }
  // Its groove (period 0: none stored).
  doc::Groove groove() const { return section() ? section()->groove : doc::Groove{}; }
  void addSection(doc::TrackId target, Ticks a, Ticks b, const doc::Groove& g) {
    doc::GrooveRegion reg;
    reg.range = {a, b};
    reg.groove = g;
    reg.target = target;
    auto e = doc::ops::addGrooveRegion(*ctx.doc(), reg);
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
  CHECK(r.section()->target == r.ref.track);
  CHECK(r.section()->range == TickRange{0, 4 * kTicksPerWhole});
  CHECK(r.section()->warpsAutomation);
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

TEST_CASE("groove lane: Reset deletes the track's section (straight again, the notes untouched); there is no Commit") {
  GrooveRoll r;
  const std::vector<doc::NoteId> ids = r.addNotes({Roll::plain(0, kQ / 2, 0), Roll::plain(kQ / 2, kQ / 2, 4), Roll::plain(kQ, kQ / 2, 7)});
  r.showGroove();
  CHECK(r.d.find(path("lane-header/groove/commit")) == nullptr);  // GR.12: no clip groove to bake
  auto* reset = dynamic_cast<Button*>(r.d.find(path("lane-header/groove/reset")));
  REQUIRE(reset != nullptr);
  CHECK_FALSE(reset->enabled());  // a draft: nothing stored
  r.swungEighths();
  r.d.tree().layoutNow();
  REQUIRE(reset->enabled());
  CHECK(r.view->grooved());
  CHECK(r.view->playedOf(0.5 * kQ) == doctest::Approx(2.0 * kQ / 3.0));
  const size_t h0 = r.history();
  r.d.click(mid(r.d.rect(path("lane-header/groove/reset"))));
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
  // A bar-long period: the same start, one whole bar (the same length in whole periods).
  auto* period = dynamic_cast<Dropdown*>(r.d.find(path("lane-header/groove/period")));
  REQUIRE(period != nullptr);
  REQUIRE(period->onChange);
  period->onChange(1);  // Bar
  r.d.step();
  REQUIRE(r.sections().size() == 1);
  CHECK(r.section()->range == TickRange{kTicksPerWhole, 2 * kTicksPerWhole});
  CHECK(r.groove().period == 4 * kQ);
  // A section on ANOTHER track does not reach this clip (every track has its own groove).
  auto other = doc::ops::createTrack(*r.ctx.doc(), r.ctx.store().ids(), doc::TrackKind::Midi, {}, "Other", doc::Colour{0x5FA8D8});
  REQUIRE(other.ok());
  REQUIRE(r.ctx.store().dispatch(other->command).ok());
  r.addSection(other->tracks.at(0), 0, kTicksPerWhole, swung);
  CHECK(r.view->playedOf(0.5 * kQ) == doctest::Approx(0.5 * kQ));
  // Deleting the track's section: straight again.
  auto e = doc::ops::deleteGrooveRegion(*r.ctx.doc(), track, kTicksPerWhole);
  REQUIRE(e.ok());
  REQUIRE(r.ctx.store().dispatch(e->command).ok());
  r.d.step();
  r.d.tree().layoutNow();
  CHECK_FALSE(r.view->grooved());
  CHECK(r.view->playedOf(W + 0.5 * kQ) == doctest::Approx(W + 0.5 * kQ));
}

TEST_CASE("render: piano roll Groove lane (pianoroll-groove) matches the golden image") { checkGolden("pianoroll-groove"); }
