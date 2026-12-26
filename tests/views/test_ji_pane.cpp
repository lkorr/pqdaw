// TW.2b: the just intonation pane and the tuning ring in the MOS wheel's window, through the window's events.
//   The switch MOS | JI changes nothing by itself. A number box: every step in the document, one undo step a drag, Esc
//   restores; numbers that limit each other come back with the drag. Overtones: a click sounds and pins, a double-click is one
//   change of the denominator. The line of ratios: applied by Enter, a mistake says so and changes nothing. The settings of a
//   kind stay. The ring: where the notes stand, their labels (none touches another), the glow of playing notes (and no
//   painting afterwards), pointing at a note lights it in both, Play scale. Import, EDO, undo, the folded window.
//   Goldens: ji-pane-harmonics, ji-pane-primodal (also at 1.5), tuning-ring-cents.

#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <memory>
#include <numbers>
#include <string>
#include <vector>

#include "../../src/views/src/mos_wheel/ji_pane.h"
#include "../../src/views/src/mos_wheel/tuning_ring.h"
#include "../ui/golden_check.h"
#include "pq/document/edit_clips.h"
#include "pq/document/edit_notes.h"
#include "pq/document/edit_tracks.h"
#include "pq/tuning/ji_generate.h"
#include "pq/tuning/scala.h"
#include "pq/ui/gpu.h"
#include "pq/ui/image.h"
#include "pq/ui/test_driver.h"
#include "pq/views/fake_transport.h"
#include "pq/views/mos_wheel/mos_wheel.h"
#include "pq/views/shell/shell.h"
#include "pq/views/view_scenes.h"
#include "views_test_util.h"

using namespace pq;
using namespace pq::ui;
using namespace pq::views;
namespace tu = pq::tuning;

namespace {

const std::string kPane = "overlay/mos-wheel/body/ji/";

// The shell over a project with one MIDI track and a clip on its own tuning (12-EDO), its notes the steps 0, 2 and 4.
struct Window {
  FakeTransport port;
  ViewContext ctx{port};
  TestDriver d;
  std::unique_ptr<Shell> shell;
  views::test::ScriptedDialogs dialogs;
  doc::TrackId track;
  doc::ClipRef clip;
  MosWheelPopover* p = nullptr;

  explicit Window(float scale = 1.0f)
      : d(static_cast<uint32_t>(std::lround(1600.0f * scale)), static_cast<uint32_t>(std::lround(900.0f * scale)), scale) {
    doc::DocumentStore& st = ctx.store();
    const auto run = [&](const doc::ops::EditResult& e) {
      REQUIRE(e.ok());
      REQUIRE(st.dispatch(e->command).ok());
      return *e;
    };
    track = run(doc::ops::createTrack(*st.current(), st.ids(), doc::TrackKind::Midi, {}, "A")).tracks[0];
    clip = run(doc::ops::insertEmptyClip(*st.current(), st.ids(), track, 0, kTicksPerWhole, "A1")).clips[0];
    std::vector<doc::Note> notes(3);
    for (int i = 0; i < 3; ++i) {
      doc::Note& n = notes[static_cast<size_t>(i)];
      n.start = i * kPpq;
      n.length = kPpq;
      n.pitch = tu::PitchId::fromDegree(i * 2, 0);
    }
    run(doc::ops::addNotes(*st.current(), st.ids(), clip, notes));
    const doc::TuningId own = views::test::addTuning(st, doc::TuningDef{}, "Tuning B");
    REQUIRE(st.dispatch(doc::SetClipTuning{clip, doc::TuningAssignment::mainTuning(own)}).ok());
    ctx.setFileDialogs(&dialogs);
    auto s = Shell::create(d.tree(), ctx);
    REQUIRE_MESSAGE(s.ok(), (s.ok() ? "" : s.error().message));
    shell = std::move(*s);
    ctx.setDetailClip(clip);
    d.tree().layoutNow();
    MosWheelPopover::forgetPosition();
    open();
  }
  ~Window() {
    d.tree().setRoot(std::make_unique<Widget>());
    MosWheelPopover::forgetPosition();
  }

  void open() {
    p = openMosWheel(shell->overlay(), ctx, TuningTarget::forClip(clip));
    REQUIRE(p != nullptr);
    d.step();
  }
  JiPane& pane() const { return p->jiPane(); }
  JiField& field() const { return p->jiPane().field(); }
  TuningRing& ring() const { return p->ring(); }
  size_t history() const { return ctx.store().history().cursor(); }
  const doc::TuningDef& tuning() const {
    const doc::TuningDef* t = targetTuning(*ctx.doc(), TuningTarget::forClip(clip));
    REQUIRE(t != nullptr);
    return *t;
  }
  const doc::ScaleDef& scale() const {
    REQUIRE(tuning().scale() != nullptr);
    return *tuning().scale();
  }
  const tu::JiRecipe& recipe() const {
    REQUIRE(scale().recipe.has_value());
    return *scale().recipe;
  }
  std::string description() const { return scale().scale.description; }

  void press(const std::string& path) {
    REQUIRE_MESSAGE(d.find(path) != nullptr, path);
    d.click(d.center(path));
    d.step();
  }
  void ji() { press("overlay/mos-wheel/header/ways/ji"); }
  void kind(tu::JiKind k) { press(kPane + "kind/kinds/" + std::to_string(static_cast<int>(k))); }
  // `steps` of a number box (4 logical px each; up: more), one move per step.
  void drag(const std::string& path, int steps, bool release = true) {
    REQUIRE_MESSAGE(d.find(path) != nullptr, path);
    Vec2 at = d.center(path);
    d.move(at);
    d.down(at);
    const float px = 4.0f * d.tree().scale();
    for (int i = 0; i < std::abs(steps); ++i) {
      at.y += steps > 0 ? -px : px;
      d.move(at);
      d.step();
    }
    if (release) d.up(at);
    d.step();
  }
  void typeInto(const std::string& path, std::string_view text) {
    d.click(d.center(path));
    d.press("Ctrl+A");
    d.type(text);
    d.press("Return");
    d.step();
  }
  // Into a number box: Enter opens its field with the text selected.
  void typeNumber(const std::string& path, std::string_view text) {
    d.click(d.center(path));
    d.press("Return");
    REQUIRE(dynamic_cast<DragBox&>(*d.find(path)).editing());
    d.type(text);
    d.press("Return");
    d.step();
  }
  std::vector<double> auditions() const {
    std::vector<double> hz;
    for (const FakeTransport::Record& c : port.calls)
      if (c.call == FakeTransport::Call::Audition) hz.push_back(static_cast<double>(c.hz));
    return hz;
  }
  Vec2 leaf(int32_t h) const {
    const int32_t i = field().itemOfOvertone(h);
    REQUIRE(i >= 0);
    return field().dotPos(i);
  }
};

bool touch(const Rect& a, const Rect& b) { return a.x0 < b.x1 && b.x0 < a.x1 && a.y0 < b.y1 && b.y0 < a.y1; }

// How many of these rects touch another or leave `in`.
int badRects(const std::vector<Rect>& all, const IRect& in) {
  int bad = 0;
  for (size_t i = 0; i < all.size(); ++i) {
    if (!(all[i].x1 > all[i].x0)) continue;
    const Rect o = in.toRect();
    if (all[i].x0 < o.x0 || all[i].x1 > o.x1 || all[i].y0 < o.y0 || all[i].y1 > o.y1) ++bad;
    for (size_t k = i + 1; k < all.size(); ++k)
      if (all[k].x1 > all[k].x0 && touch(all[i], all[k])) ++bad;
  }
  return bad;
}

}  // namespace

TEST_CASE("ji pane: the switch MOS | JI changes no tuning; a kind does, as one undo step, with the ring in the circle's place") {
  Window w;
  const doc::Snapshot before = w.ctx.doc();
  const size_t h0 = w.history();
  CHECK_FALSE(w.p->jiShown());
  CHECK(w.p->circle().visible());
  CHECK_FALSE(w.ring().visible());
  w.ji();
  CHECK(w.p->jiShown());
  CHECK(w.pane().visible());
  CHECK_FALSE(w.p->chart().visible());
  CHECK(w.p->circle().visible());  // 12-EDO is still shown on the circle
  CHECK_FALSE(w.pane().kind().has_value());
  CHECK(w.ctx.doc() == before);

  w.kind(tu::JiKind::Harmonics);
  CHECK(w.history() == h0 + 1);
  CHECK(w.description() == "Harmonics 8 to 16");
  CHECK(w.recipe().kind == tu::JiKind::Harmonics);
  CHECK(w.ring().visible());
  CHECK_FALSE(w.p->circle().visible());
  CHECK(w.ring().degreeCount() == 8);
  CHECK(w.field().items().size() == 8);
  // The lit one again: nothing, and it stays lit.
  w.kind(tu::JiKind::Harmonics);
  CHECK(w.history() == h0 + 1);
  auto* chip = dynamic_cast<Toggle*>(w.d.find(kPane + "kind/kinds/0"));
  REQUIRE(chip != nullptr);
  CHECK(chip->on());
  // Back to the chart: the tuning stays.
  w.press("overlay/mos-wheel/header/ways/mos");
  CHECK(w.p->chart().visible());
  CHECK_FALSE(w.pane().visible());
  CHECK(w.history() == h0 + 1);
  REQUIRE(w.ctx.undo());
  w.d.step();
  CHECK(w.ctx.doc() == before);
  CHECK(w.p->circle().visible());
}

TEST_CASE("ji pane: a drag of a number is in the document at every step, one undo step at the end; Esc takes it back") {
  Window w;
  w.ji();
  w.kind(tu::JiKind::Primodal);
  CHECK(w.description() == "Primodal /17, 12 notes");
  const size_t h0 = w.history();
  const doc::Snapshot before = w.ctx.doc();

  const std::string box = kPane + "over/denominator";
  Vec2 at = w.d.center(box);
  w.d.move(at);
  w.d.down(at);
  for (int32_t i = 1; i <= 3; ++i) {
    at.y -= 4.0f;
    w.d.move(at);
    w.d.step();
    CHECK(w.recipe().primodal.denominator == 17 + i);
    CHECK(w.ctx.store().inGesture());
    CHECK(w.history() == h0);
    CHECK(w.field().items().size() == static_cast<size_t>(17 + i));
  }
  w.d.up(at);
  w.d.step();
  CHECK_FALSE(w.ctx.store().inGesture());
  CHECK(w.history() == h0 + 1);
  CHECK(w.description() == "Primodal /20, 12 notes");
  REQUIRE(w.ctx.undo());
  w.d.step();
  CHECK(w.ctx.doc() == before);
  CHECK(w.pane().recipe().primodal.denominator == 17);
  CHECK(w.field().items().size() == 17);

  w.drag(box, 5, false);
  CHECK(w.recipe().primodal.denominator == 22);
  w.d.press("Escape");
  w.d.step();
  w.d.up(w.d.center(box));
  w.d.step();
  CHECK(w.ctx.doc() == before);
  CHECK(w.history() == h0);
  CHECK(w.pane().recipe().primodal.denominator == 17);
  CHECK(dynamic_cast<DragBox&>(*w.d.find(box)).value() == 17.0);
  CHECK(openMosWheelPopover(w.shell->overlay()) == w.p);  // Esc ended the drag, not the window
}

TEST_CASE("ji pane: numbers that limit each other come back with the drag") {
  Window w;
  w.ji();
  w.kind(tu::JiKind::Harmonics);
  const std::string from = kPane + "harmonics/from";
  Vec2 at = w.d.center(from);
  const float y = at.y;
  w.d.move(at);
  w.d.down(at);
  at.y = y - 4.0f * 12.0f;
  w.d.move(at);
  CHECK(w.recipe().harmonics.from == 20);
  CHECK(w.recipe().harmonics.to == 20);  // not below the first
  at.y = y - 4.0f * 2.0f;
  w.d.move(at);
  CHECK(w.recipe().harmonics.from == 10);
  CHECK(w.recipe().harmonics.to == 16);
  w.d.up(at);
  w.d.step();
  CHECK(w.description() == "Harmonics 10 to 16");
  // Repeating at the span needs one harmonic above the first.
  w.typeNumber(kPane + "harmonics/to", "10");
  CHECK(w.recipe().harmonics.to == 10);
  w.press(kPane + "harmonics/repeat/1");
  CHECK(w.recipe().harmonics.repeatAtSpan);
  CHECK(w.recipe().harmonics.to == 11);
  CHECK(w.pane().error().empty());

  w.kind(tu::JiKind::Fifths);
  CHECK(w.description() == "Pythagorean, 7 notes, 1 below 1/1");
  w.typeNumber(kPane + "fifths/count", "53");  // 39 fifths to one side are the most
  CHECK(w.recipe().fifths.notes == 53);
  CHECK(w.recipe().fifths.below == 13);
  CHECK(w.pane().error().empty());
  CHECK(w.scale().scale.pitches.size() == 53);
}

TEST_CASE("ji pane: a click on an overtone sounds and pins it; a double-click makes it the denominator in one step") {
  Window w;
  w.ji();
  w.kind(tu::JiKind::Primodal);
  const size_t h0 = w.history();
  const double hz = w.tuning().referenceHz;
  w.port.calls.clear();

  w.d.click(w.leaf(22));  // not in the scale: 21 stands for that step
  REQUIRE(w.auditions().size() == 1);
  CHECK(w.auditions()[0] == doctest::Approx(hz * 22.0 / 17.0).epsilon(1e-5));
  CHECK(w.history() == h0);  // it may become a double-click
  w.d.advance(0.4);
  CHECK(w.history() == h0 + 1);
  CHECK(w.recipe().primodal.pins == std::vector<int32_t>{22});
  w.d.advance(0.5);
  w.d.click(w.leaf(22));
  w.d.advance(0.4);
  CHECK(w.recipe().primodal.pins.empty());
  CHECK(w.history() == h0 + 2);

  w.d.advance(0.5);
  w.d.doubleClick(w.leaf(23));
  w.d.advance(0.5);
  CHECK(w.history() == h0 + 3);
  CHECK(w.recipe().primodal.denominator == 23);
  CHECK(w.recipe().primodal.pins.empty());

  // 1/1 only sounds; and with All there are no steps to pin to.
  w.d.click(w.leaf(23));
  w.d.advance(0.5);
  CHECK(w.history() == h0 + 3);
  w.press(kPane + "notes/all");
  CHECK(w.recipe().primodal.notes == tu::JiPrimodal::kAllNotes);
  w.d.click(w.leaf(25));
  w.d.advance(0.5);
  CHECK(w.history() == h0 + 4);
  w.press(kPane + "notes/all");
  CHECK(w.recipe().primodal.notes == 12);

  // A pin that waits when the window closes counts.
  w.d.click(w.leaf(25));
  w.press("overlay/mos-wheel/footer/done");
  CHECK(openMosWheelPopover(w.shell->overlay()) == nullptr);
  CHECK(w.recipe().primodal.pins == std::vector<int32_t>{25});
}

TEST_CASE("ji pane: typed ratios; a mistake says what is wrong and changes nothing") {
  Window w;
  w.ji();
  w.kind(tu::JiKind::FiveLimit);
  auto* line = dynamic_cast<TextEdit*>(w.d.find(kPane + "text"));
  REQUIRE(line != nullptr);
  CHECK(line->text().rfind("1/1 9/8 5/4", 0) == 0);  // every kind shows its ratios
  const size_t h0 = w.history();
  // Enter without an edit is none.
  w.d.click(w.d.center(kPane + "text"));
  w.d.press("Return");
  w.d.step();
  CHECK(w.history() == h0);
  CHECK(w.recipe().kind == tu::JiKind::FiveLimit);

  w.typeInto(kPane + "text", "4:5:6:7");
  CHECK(w.history() == h0 + 1);
  CHECK(w.recipe().kind == tu::JiKind::Ratios);
  CHECK(w.ring().degreeCount() == 4);
  CHECK(w.ring().labelOf(3) == "7/4");
  CHECK(line->text() == "4:5:6:7");  // as typed

  const doc::Snapshot good = w.ctx.doc();
  w.typeInto(kPane + "text", "1/1 5/x");
  CHECK_FALSE(w.pane().error().empty());
  CHECK(w.ctx.doc() == good);
  CHECK(line->text() == "1/1 5/x");
  CHECK(w.ring().degreeCount() == 4);
  w.typeInto(kPane + "text", "1/1 5/4 5/3");
  CHECK(w.pane().error().empty());
  CHECK(w.ring().degreeCount() == 3);

  w.typeInto(kPane + "ratios/equave", "3/1");
  CHECK(w.recipe().ratios.equave == tu::Rational{3});
  CHECK(w.scale().scale.pitches.back().ratio == tu::Rational{3});
  const doc::Snapshot tritave = w.ctx.doc();
  w.typeInto(kPane + "ratios/equave", "1/2");
  CHECK_FALSE(w.pane().error().empty());
  CHECK(w.ctx.doc() == tritave);
}

TEST_CASE("ji pane: every kind keeps its settings, also in a wheel opened later") {
  Window w;
  w.ji();
  w.kind(tu::JiKind::Primodal);
  w.press(kPane + "over/primes/23");
  CHECK(w.description() == "Primodal /23, 12 notes");
  w.kind(tu::JiKind::Diamond);
  w.press(kPane + "diamond/limit/9");
  CHECK(w.description() == "Tonality diamond, odd limit 9");
  w.kind(tu::JiKind::Primodal);
  CHECK(w.description() == "Primodal /23, 12 notes");
  w.press("overlay/mos-wheel/footer/done");
  w.open();
  CHECK(w.p->jiShown());  // it opens where the tuning was made
  CHECK(w.pane().kind() == tu::JiKind::Primodal);
  w.kind(tu::JiKind::Diamond);
  CHECK(w.description() == "Tonality diamond, odd limit 9");
}

TEST_CASE("ji pane: a scale file is on the ring and changes nothing in the pane until used; EDO and undo") {
  Window w;
  w.ji();
  w.dialogs.scalaPath = std::string(PQ_TEST_DATA_DIR) + "/tuning/fixtures/scl/bp_just.scl";
  w.press("overlay/mos-wheel/header/scala");
  CHECK(w.ring().visible());
  CHECK(w.ring().degreeCount() == 13);
  CHECK(w.ring().centsOf(13) == doctest::Approx(1901.955).epsilon(1e-6));
  CHECK_FALSE(w.scale().recipe.has_value());
  CHECK(w.pane().kind() == tu::JiKind::Ratios);
  CHECK(w.pane().recipe().ratios.equave == tu::Rational{3});
  const size_t h0 = w.history();
  CHECK(w.p->chooseEdo(19));
  w.d.step();
  CHECK(w.p->circle().visible());
  CHECK_FALSE(w.ring().visible());
  CHECK_FALSE(w.pane().kind().has_value());
  REQUIRE(w.ctx.undo());
  w.d.step();
  CHECK(w.history() == h0);
  CHECK(w.ring().visible());
  CHECK(w.ring().degreeCount() == 13);
  // Folded: the ring alone.
  w.press("overlay/mos-wheel/collapse");
  CHECK(w.p->collapsed());
  CHECK(w.ring().visible());
  CHECK(w.ring().rect().w > 300);
  CHECK_FALSE(w.pane().visible());
  w.press("overlay/mos-wheel/collapse");
  CHECK(w.pane().visible());
}

TEST_CASE("tuning ring: 1/1 at the top, clockwise by pitch; Play scale goes up to the equave and stops") {
  Window w;
  w.ji();
  w.kind(tu::JiKind::Harmonics);
  TuningRing& r = w.ring();
  const Vec2 one = r.dotPos(0), third = r.dotPos(2), fifth = r.dotPos(4);  // 1/1, 5/4, 3/2
  CHECK(one.y < third.y);
  CHECK(third.x > one.x);
  CHECK(fifth.y > one.y);
  CHECK(fifth.x < one.x);
  CHECK(r.labelOf(2) == "5/4");
  CHECK(r.noteAt(third) == 2);
  const double hz = w.tuning().referenceHz;
  w.port.calls.clear();
  w.d.click(third);
  REQUIRE(w.auditions().size() == 1);
  CHECK(w.auditions()[0] == doctest::Approx(hz * 1.25).epsilon(1e-5));

  w.port.calls.clear();
  w.press("overlay/mos-wheel/body/ring/play");
  CHECK(r.scalePlaying());
  w.d.advance(0.25 * 9.5);
  CHECK_FALSE(r.scalePlaying());
  const std::vector<double> heard = w.auditions();
  REQUIRE(heard.size() == 9);
  for (int h = 8; h <= 16; ++h) CHECK(heard[static_cast<size_t>(h - 8)] == doctest::Approx(hz * h / 8.0).epsilon(1e-5));
  // Stopped half way.
  w.port.calls.clear();
  w.press("overlay/mos-wheel/body/ring/play");
  w.d.advance(0.3);
  w.press("overlay/mos-wheel/body/ring/play");
  CHECK_FALSE(r.scalePlaying());
  w.d.advance(1.0);
  CHECK(w.auditions().size() == 2);
}

TEST_CASE("tuning ring: the notes that play light up; nothing is painted while nothing changes") {
  Window w;
  REQUIRE(w.d.enableGpu().ok());  // (nothing is painted without a theme)
  w.ctx.setTuningNotesRule(doc::NotesRule::KeepNumber);
  w.ji();
  w.kind(tu::JiKind::Harmonics);
  TuningRing& r = w.ring();
  REQUIRE(r.degreeCount() == 8);
  w.d.leave();
  w.ctx.play();
  w.port.setPlayheadTick(kPpq + kPpq / 2);  // the clip's second note: number 2
  w.d.advance(0.3);
  CHECK(r.glowOf(2) == doctest::Approx(1.0f));
  CHECK(r.glowOf(0) == 0.0f);
  const uint64_t held = r.paints();
  CHECK(held > 0);
  w.d.advance(0.5);
  CHECK(r.paints() == held);  // a held note is steady
  w.port.setPlayheadTick(2 * kPpq + kPpq / 4);
  w.d.advance(0.3);
  CHECK(r.glowOf(4) == doctest::Approx(1.0f));
  CHECK(r.glowOf(2) > 0.0f);
  CHECK(r.glowOf(2) < 1.0f);
  w.ctx.stopButton();
  w.d.advance(2.0);
  CHECK(r.glowOf(4) == 0.0f);
  const uint64_t ring = r.paints(), field = w.field().paints();
  w.d.advance(1.0);
  CHECK(r.paints() == ring);
  CHECK(w.field().paints() == field);
}

TEST_CASE("tuning ring and pane: pointing at a note lights it in both") {
  Window w;
  REQUIRE(w.d.enableGpu().ok());
  w.ji();
  w.kind(tu::JiKind::Primodal);
  const int32_t item = w.field().itemOfOvertone(25);
  REQUIRE(item >= 0);
  const int32_t degree = w.field().items()[static_cast<size_t>(item)].degree;
  REQUIRE(degree > 0);
  w.d.move(w.leaf(25));
  CHECK(w.ring().highlight() == degree);
  w.d.move(w.leaf(22));  // not in the scale: only itself
  CHECK(w.ring().highlight() == -1);
  w.d.move(w.ring().dotPos(degree));
  CHECK(w.ring().hoveredNote() == degree);
  w.d.step();
  const uint64_t painted = w.ring().paints();
  w.d.step();
  CHECK(w.ring().paints() == painted);
  CHECK(painted > 0);
  w.d.leave();
  CHECK(w.ring().hoveredNote() == -1);
}

TEST_CASE("tuning ring and pane: no label touches another or is cut off, at 1 and at 1.5") {
  for (const float scale : {1.0f, 1.5f}) {
    CAPTURE(scale);
    Window w(scale);
    REQUIRE(w.d.enableGpu().ok());
    w.ji();
    w.kind(tu::JiKind::Fifths);
    w.typeNumber(kPane + "fifths/count", "24");
    (void)w.d.render();
    CHECK(badRects(w.ring().labelRects(), w.ring().rect()) == 0);
    w.kind(tu::JiKind::Primodal);
    for (const char* prime : {"5", "17", "31"}) {
      CAPTURE(prime);
      w.press(kPane + "over/primes/" + prime);
      (void)w.d.render();
      CHECK(badRects(w.ring().labelRects(), w.ring().rect()) == 0);
      CHECK(badRects(w.field().labelRects(), w.field().rect()) == 0);
    }
    w.typeNumber(kPane + "over/denominator", "128");
    w.press(kPane + "notes/all");
    (void)w.d.render();
    CHECK(badRects(w.field().labelRects(), w.field().rect()) == 0);
  }
}

TEST_CASE("ji pane: texts") {
  doc::TuningDef def;
  doc::ScaleDef s;
  tu::JiRecipe r;
  r.kind = tu::JiKind::Primodal;
  s.scale = tu::generateJi(r).value();
  def.system = s;
  CHECK(tuningSummary(def) == "Scala: Primodal /17, 12 notes");  // a file of that name
  CHECK(compactTuningLabel(def) == "Scala");
  s.recipe = r;
  def.system = s;
  CHECK(tuningSummary(def) == "Primodal /17, 12 notes");
  CHECK(compactTuningLabel(def) == "JI");
  CHECK(equalDistanceText(r.primodal).rfind("at most ", 0) == 0);
  tu::setNotes(r.primodal, tu::JiPrimodal::kAllNotes);
  CHECK(equalDistanceText(r.primodal).empty());
  CHECK(shortRatio(tu::Rational(3, 2)) == "3/2");
  CHECK(shortRatio(tu::Rational(531441, 524288)) == "3^12/2^19");
  CHECK(shortRatio(tu::Rational(1048576, 531441)) == "2^20/3^12");
  CHECK(centsText(386.3137) == "386.3 \xC2\xA2");
  CHECK(justIntervalName(tu::Rational(3, 2)).find("fifth") != std::string::npos);
}

// ---- goldens ----------------------------------------------------------------------------------------------------------

namespace {

void checkGolden(const char* scene, float scale = 1.0f, const char* suffix = "") {
  uint32_t w = 0, h = 0;
  viewSceneDefaultSize(scene, w, h);
  GpuOptions o;
  o.validation = true;
  auto img = renderViewScene(scene, {}, w, h, UiScale(scale), o);
  REQUIRE_MESSAGE(img.ok(), (img.ok() ? "" : img.error().message));
  const std::string name = std::string(scene) + suffix;
  const std::string path = std::string(PQ_TEST_DATA_DIR) + "/views/golden/" + name + ".png";
  auto ref = readPng(path);
  if (!ref) (void)writePng(name + ".actual.png", *img);
  REQUIRE_MESSAGE(ref.ok(), (ref.ok() ? "" : ref.error().message));
  ImageDiff d;
  CHECK(pq::ui::test::matchesGolden(name, *img, *ref, true, &d));
  MESSAGE(name << ": " << pq::ui::test::describe(d));
}

}  // namespace

TEST_CASE("render: ji-pane-harmonics matches the golden image") { checkGolden("ji-pane-harmonics"); }
TEST_CASE("render: ji-pane-primodal (/17, two pins) matches the golden image") { checkGolden("ji-pane-primodal"); }
TEST_CASE("render: ji-pane-primodal at 150 % UI scale matches the golden image") { checkGolden("ji-pane-primodal", 1.5f, "-1.5x"); }
TEST_CASE("render: tuning-ring-cents (a scale in cents, folded) matches the golden image") { checkGolden("tuning-ring-cents"); }
