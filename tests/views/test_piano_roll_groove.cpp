// GR.7: the piano roll's Groove lane (docs/plans/GR.md "GR.7"), driven through the real window dispatch: the lane
// header's V / C / G selector, a node drag (the pattern, one undo step, snapping, Shift, clamping, Esc, any cycle), the
// swing fader, Commit (the notes written where they play), a note drag on a grooved clip (lands on the written grid;
// untouched notes keep their stored ticks), the grid drawn as played; the golden.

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
  const doc::Groove& groove() const { return clip().groove; }
  void setGroove(const doc::Groove& g) {
    auto e = doc::ops::setClipGroove(*ctx.doc(), ref, g);
    REQUIRE(e.ok());
    REQUIRE(ctx.store().dispatch(e->command).ok());
    d.step();
    d.tree().layoutNow();
  }
  // Swung eighths: the off-beat on the triplet (2/3 of the beat).
  void swungEighths() {
    setGroove(doc::grooveSwing(doc::grooveDivide(kQ, 2), 1.0 / 3.0));
    REQUIRE(groove().nodes.size() == 1);
    REQUIRE(groove().nodes[0].dst == 2 * kQ / 3);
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
  CHECK(r.clip().groove.period == 0);  // switching edits nothing
}

TEST_CASE("groove lane: a node drag edits the pattern in one undo step (snap, Shift, clamp, any cycle, Esc)") {
  GrooveRoll r;
  r.showGroove();
  REQUIRE(r.groove().period == 0);  // a draft until something warps it
  const size_t h0 = r.history();
  // The draft's node (beat, two divisions: src = dst = half a beat) in the first cycle, dragged near 2/3 of the beat:
  // it snaps there.
  const Vec2 n0 = r.view->grooveNodePos(0, 0);
  REQUIRE(n0.x > 0.0f);
  CHECK(n0.x == doctest::Approx(r.view->xOfTick(0.5 * kQ)).epsilon(1e-4));
  r.d.drag(n0, {r.view->xOfTick(2.0 * kQ / 3.0) + 2.0f, n0.y + 3.0f}, 6);
  r.d.step();
  REQUIRE(r.groove().period == kQ);
  REQUIRE(r.groove().nodes.size() == 1);
  CHECK(r.groove().nodes[0].src == kQ / 2);
  CHECK(r.groove().nodes[0].dst == 2 * kQ / 3);
  CHECK(r.history() == h0 + 1);
  // The notes above are drawn as played now: the written off-beat at 2/3 of the beat.
  CHECK(r.view->xOfTick(0.5 * kQ) == doctest::Approx(r.view->xOfTick(0.0) + 2.0f / 3.0f * kBeat).epsilon(1e-4));

  // Any cycle edits the pattern: the node in the fourth beat, dragged back with Shift (free: no snap).
  const Vec2 n3 = r.view->grooveNodePos(3 * kQ, 0);
  CHECK(n3.x == doctest::Approx(r.view->xOfTick(3.0 * kQ + 0.5 * kQ)).epsilon(1e-4));
  const float target = r.view->xOfTick(3.0 * kQ) + 0.58f * kBeat;
  r.d.drag(n3, {target, n3.y}, 6, mod::kShift);
  r.d.step();
  REQUIRE(r.groove().nodes.size() == 1);
  const Ticks free = r.groove().nodes[0].dst;
  CHECK(std::abs(static_cast<double>(free) - 0.58 * static_cast<double>(kQ)) < 0.01 * static_cast<double>(kQ));
  for (const double f : {0.5, 2.0 / 3.0, 0.6, 5.0 / 8.0, 7.0 / 12.0}) CHECK(free != static_cast<Ticks>(std::llround(f * static_cast<double>(kQ))));
  CHECK(r.history() == h0 + 2);

  // Clamped before the cycle's end (≥ 1 tick).
  const Vec2 n1 = r.view->grooveNodePos(kQ, 0);
  r.d.drag(n1, {r.view->xOfTick(2.6 * kQ), n1.y}, 6, mod::kShift);
  r.d.step();
  CHECK(r.groove().nodes[0].dst == kQ - 1);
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

  // Undo takes the drags back one at a time; the first undo of the three restores the draft (no groove).
  REQUIRE(r.ctx.store().undo());
  REQUIRE(r.ctx.store().undo());
  REQUIRE(r.ctx.store().undo());
  r.d.step();
  CHECK(r.groove().period == 0);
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
  REQUIRE(r.groove().nodes.size() == 1);
  CHECK(r.groove().nodes[0].src == kQ / 2);
  CHECK(r.groove().nodes[0].dst > kQ / 2);  // later: swung
  CHECK(swing->value() > 0.0);
  // The node sits where grooveSwing puts it from straight.
  const doc::Groove want = doc::grooveSwing(doc::grooveDivide(kQ, 2), swing->value() / 100.0);
  CHECK(r.groove().nodes[0].dst == want.nodes[0].dst);
  CHECK(r.history() == h0 + 1);
  CHECK(r.view->xOfTick(0.5 * kQ) > r.view->xOfTick(0.0) + 0.5f * kBeat + 1.0f);
}

TEST_CASE("groove lane: Commit writes the notes where they play and removes the groove") {
  GrooveRoll r;
  const std::vector<doc::NoteId> ids = r.addNotes({Roll::plain(0, kQ / 2, 0), Roll::plain(kQ / 2, kQ / 2, 4), Roll::plain(kQ, kQ / 2, 7)});
  r.swungEighths();
  r.showGroove();
  auto* commit = dynamic_cast<Button*>(r.d.find(path("lane-header/groove/commit")));
  REQUIRE(commit != nullptr);
  REQUIRE(commit->enabled());
  const size_t h0 = r.history();
  r.d.click(mid(r.d.rect(path("lane-header/groove/commit"))));
  r.d.step();
  CHECK(r.groove().period == 0);
  CHECK(r.history() == h0 + 1);
  CHECK(r.note(ids[0]).start == 0);
  CHECK(r.note(ids[0]).length == 2 * kQ / 3);
  CHECK(r.note(ids[1]).start == 2 * kQ / 3);
  CHECK(r.note(ids[1]).length == kQ / 3);
  CHECK(r.note(ids[2]).start == kQ);
  CHECK(r.note(ids[2]).length == 2 * kQ / 3);
  r.d.tree().layoutNow();
  CHECK_FALSE(commit->enabled());  // nothing left to commit
}

TEST_CASE("groove lane: a note dragged on a grooved clip lands on the written grid; untouched notes keep their ticks") {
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
  CHECK(r.groove().nodes.size() == 1);  // the groove untouched
}

TEST_CASE("groove lane: a groove region on the clip's track draws the clip as played through it (badge; nearest target)") {
  GrooveRoll r;
  CHECK_FALSE(r.view->regionGrooved());
  CHECK(r.view->regionBadgeRect().empty());
  const doc::TrackId track = r.ref.track;
  auto add = [&](doc::TrackId target, Ticks a, Ticks b, const doc::Groove& g) {
    doc::GrooveRegion reg;
    reg.range = {a, b};
    reg.groove = g;
    reg.target = target;
    auto e = doc::ops::addGrooveRegion(*r.ctx.doc(), reg);
    REQUIRE(e.ok());
    REQUIRE(r.ctx.store().dispatch(e->command).ok());
    r.d.step();
    r.d.tree().layoutNow();
  };
  const doc::Groove swung = doc::grooveSwing(doc::grooveDivide(kQ, 2), 1.0 / 3.0);   // off-beat at 2/3
  const doc::Groove dragged = doc::grooveSwing(doc::grooveDivide(kQ, 2), -0.5);      // off-beat at 1/4
  // A song region over the clip's second bar: the off-beats there play at 2/3 of their beats; the first bar is straight.
  add({}, kTicksPerWhole, 2 * kTicksPerWhole, swung);
  CHECK(r.view->regionGrooved());
  CHECK_FALSE(r.view->regionBadgeRect().empty());
  CHECK(r.view->playedOf(0.5 * kQ) == doctest::Approx(0.5 * kQ));
  CHECK(r.view->playedOf(static_cast<double>(kTicksPerWhole) + 0.5 * kQ) == doctest::Approx(static_cast<double>(kTicksPerWhole) + 2.0 * kQ / 3.0));
  CHECK(r.view->xOfTick(static_cast<double>(kTicksPerWhole) + 0.5 * kQ) ==
        doctest::Approx(r.view->xOfTick(static_cast<double>(kTicksPerWhole)) + 2.0f / 3.0f * kBeat).epsilon(1e-3));
  // The clip moved a beat later: its content meets the region a beat earlier (the first pass's shift).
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
  // A region on the track itself over the same bar wins over the song's (nearest target).
  add(track, kTicksPerWhole, 2 * kTicksPerWhole, dragged);
  CHECK(r.view->playedOf(static_cast<double>(kTicksPerWhole) + 0.5 * kQ) == doctest::Approx(static_cast<double>(kTicksPerWhole) + 0.25 * kQ));
  // Composed after the clip's own groove: the clip swings its off-beats to 2/3, the track region maps 2/3 of a beat on.
  r.swungEighths();
  const double inBar2 = static_cast<double>(kTicksPerWhole) + 0.5 * kQ;
  const double viaClip = static_cast<double>(kTicksPerWhole) + 2.0 * kQ / 3.0;  // G
  // R on (1/2 → 1/4): 2/3 of a beat lies on the piece from (1/2, 1/4) to (1, 1): 1/4 + (2/3 − 1/2) · (3/4) / (1/2).
  const double want = static_cast<double>(kTicksPerWhole) + (0.25 + (2.0 / 3.0 - 0.5) * 1.5) * kQ;
  CHECK(r.view->playedOf(inBar2) == doctest::Approx(want).epsilon(1e-6));
  (void)viaClip;
  // Deleting the regions: straight again (the clip's groove only), no badge.
  for (doc::TrackId t : {track, doc::TrackId{}}) {
    auto e = doc::ops::deleteGrooveRegion(*r.ctx.doc(), t, kTicksPerWhole);
    REQUIRE(e.ok());
    REQUIRE(r.ctx.store().dispatch(e->command).ok());
  }
  r.d.step();
  r.d.tree().layoutNow();
  CHECK_FALSE(r.view->regionGrooved());
  CHECK(r.view->playedOf(inBar2) == doctest::Approx(viaClip));
}

TEST_CASE("render: piano roll Groove lane (pianoroll-groove) matches the golden image") { checkGolden("pianoroll-groove"); }
