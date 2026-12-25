// The Visualizer: what is edited in it is taken away while a button is held. Whatever does that (the track is frozen or deleted, the edit
// undone, the EQ deleted elsewhere, another project opened) ends the gesture and takes it back: nothing of it is left, the rest of the press
// does nothing, and the next one works as ever. One table: every hand there is on the EQ, in every view it can be had in, against all of these.
// (What was done elsewhere goes back with the gesture where the store has one open: it is one step with it. VS.49: so with a stroke that is heard
// while it is painted; one that is drawn, moved or erased has none.)
#include <doctest/doctest.h>

#include <cmath>
#include <limits>
#include <optional>
#include <string>
#include <vector>

#include "../../src/views/src/visualizer/edge_filter.h"
#include "../../src/views/src/visualizer/tool_strip.h"
#include "pq/document/commands.h"
#include "pq/document/paint_eq.h"
#include "pq/dsp/svf_design.h"
#include "pq/ui/controls.h"
#include "visualizer_turned.h"

using namespace pq;
using namespace pq::ui;
using namespace pq::views;
using namespace pq::views::visualizer;
using namespace pq::views::vtest;

namespace {

constexpr double kBarTicks = static_cast<double>(kBar);

enum class Hand : uint8_t { NewFilter, Filter, Line, Node, Strength, StrokeStrength, Paint, Draw, Move, Erase };
constexpr const char* kHands[] = {"a filter pulled in", "a filter that was there", "a line", "a node", "a line's strength in the strip",
                                  "a stroke's strength in the strip", "a stroke that is painted", "a High Pass that is drawn",
                                  "a stroke that is moved", "a stroke that is erased"};
enum class Then : uint8_t { Frozen, Deleted, EqDeleted, Undone, Project };
constexpr const char* kThen[] = {"frozen", "deleted", "its EQ deleted", "undone", "another project"};

struct Held : Turned {
  Hand hand;
  std::string view;
  doc::TrackId pad;
  Vec2 press, way;  // where the button goes down; from there on every move
  doc::Snapshot before;

  Held(Hand h, const char* v) : hand(h), view(v) {
    two();
    show(4, 12);
    ctx.setStartMarker((v == std::string("flat") ? 12 : 9) * kBar);
    alone("Pad");
    pad = w->target().track;
    REQUIRE(pad.valid());
    if (h == Hand::Line || h == Hand::Strength) hold(PlotMode::EqLine);
    if (h == Hand::Paint || h == Hand::Draw || h == Hand::Move || h == Hand::StrokeStrength || h == Hand::Erase) {
      hold(PlotMode::EqBrush);
      brush().turnMs = brush().finishMs = std::numeric_limits<double>::infinity();  // (found at the release)
      brushOf(8.0, 34.0, 0.6);
    }
    if (h == Hand::Move || h == Hand::StrokeStrength || h == Hand::Erase) d.drag(flatAt(6.0 * kBarTicks, 500.0), flatAt(8.0 * kBarTicks, 500.0), 8), landed();
    if (h == Hand::Erase || h == Hand::Draw) {
      PaintSettings p = w->tools().settings();
      if (h == Hand::Erase) p.erase = true, p.rub = 1.0;
      else p.shape = static_cast<uint32_t>(dsp::SvfMode::Highpass);
      w->tools().setSettings(p);
    }
    if (view != "flat") to(v);
    // The one that is held is the last thing that was done.
    if (h == Hand::Filter) {
      doc::ops::PaintBandEdit e;
      e.type = static_cast<uint32_t>(dsp::SvfMode::Highpass), e.hz = 90.0;
      const auto r = doc::ops::paintBands(*ctx.doc(), ctx.store().ids(), pad, std::span(&e, 1), "High-pass");
      REQUIRE(r.ok());
      REQUIRE(ctx.store().dispatch(r->command).ok());
    }
    if (h == Hand::Line || h == Hand::Node || h == Hand::Strength) (void)bell("Pad", 500.0, -9.0);
    settle();
    if (h == Hand::Node || h == Hand::Strength) w->lines().select(bandsOf("Pad")[0].id), settle(0.1);
    if (h == Hand::StrokeStrength) {
      const Vec2 on = onStroke(7.0);
      d.down(on, PointerButton::Left, mod::kCtrl), d.up(on, PointerButton::Left, mod::kCtrl);
      settle(0.1);
      REQUIRE(brush().selected() != nullptr);
    }
    before = ctx.doc();
    const bool flat = view == "flat";
    if (h == Hand::Line && !flat) REQUIRE(!turn().grips().empty());
    const IRect plot = w->print().plotRect();
    const float mid = centre(plot).x;
    switch (h) {
      case Hand::NewFilter:
      case Hand::Filter: press = flat ? Vec2{mid, static_cast<float>(plot.bottom()) - 3.0f} : turn().endPlace(EqLines::End::Low), way = flat ? flatAt(8.0 * kBarTicks, 300.0) : turn().place(300.0, 0.0); break;
      case Hand::Line:
        press = flat ? flatAt(7.0 * kBarTicks, 500.0) : turn().grips()[turn().grips().size() / 2].px;  // (on the land where it is drawn)
        way = flat ? flatAt(7.0 * kBarTicks, 1500.0) : turn().onLand(7.0 * kBarTicks, 1500.0);
        break;
      case Hand::Node: press = turn().nodeOf(bandsOf("Pad")[0].id).value(), way = turn().place(1500.0, -4.0); break;
      case Hand::StrokeStrength:
      case Hand::Strength: press = centre(dynamic_cast<Fader*>(w->tools().find("strength"))->thumbRect()), way = {press.x + 14.0f, press.y}; break;
      case Hand::Paint:
      case Hand::Draw:
        press = flat ? flatAt(6.0 * kBarTicks, 900.0) : turn().onLand(6.0 * kBarTicks, 900.0);
        way = flat ? flatAt(8.0 * kBarTicks, 900.0) : turn().onLand(8.0 * kBarTicks, 900.0);
        break;
      case Hand::Erase:
        press = onStroke(6.0);
        way = flat ? flatAt(8.0 * kBarTicks, 500.0) : turn().onLand(8.0 * kBarTicks, 500.0);
        break;
      case Hand::Move:
        press = onStroke(7.0);
        way = flat ? flatAt(7.0 * kBarTicks, 1200.0) : turn().onLand(7.0 * kBarTicks, 1200.0);
        break;
    }
  }
  // On the stroke at that bar, or a little after it: turned where it is in sight (what the land has before it may hide it).
  Vec2 onStroke(double bar) {
    if (view == "flat") return flatAt(bar * kBarTicks, 500.0);
    for (double at = bar + 0.05; at < bar + 0.95; at += 0.05)
      for (const double hz : {500.0, 480.0, 520.0, 460.0, 540.0})
        if (inSight(*this, at * kBarTicks, hz)) return turn().onLand(at * kBarTicks, hz);
    FAIL("nothing of the stroke is in sight from bar " << bar << " on");
    return {};
  }
  Mods mods() const { return hand == Hand::Move ? mod::kCtrl : mod::kNone; }
  bool holding() const { return w->lines().holding() || w->brush().holding(); }
  void down() { d.move(press), d.down(press, PointerButton::Left, mods()); }
  // Some of the way on, 0 … 1.
  void go(float to) {
    d.move({press.x + to * (way.x - press.x), press.y + to * (way.y - press.y)}, mods());
    d.advance(0.03);
  }
  void up() {
    d.up(way, PointerButton::Left, mods());
    landed();
    settle(0.1);
  }
  static std::optional<doc::PaintEq> eqIn(const doc::Snapshot& p, doc::TrackId t) { return doc::paintEq(*p, t); }
};

// Whether it can be: an edit in the store's gesture cannot be undone, only a press that has not moved yet; and a stroke that is painted is on nothing
// that was in the document before.
bool can(Hand h, Then t) {
  if (t == Then::Undone) return h != Hand::NewFilter && h != Hand::Strength && h != Hand::StrokeStrength && h != Hand::Paint && h != Hand::Draw;
  if (t == Then::EqDeleted) return h != Hand::NewFilter && h != Hand::Paint && h != Hand::Draw;
  return true;
}

void takenAway(Hand h, const char* view, Then t) {
  const bool late = h == Hand::Draw || h == Hand::Erase || h == Hand::Move;  // in the document at the release only
  CAPTURE(std::string(kHands[static_cast<size_t>(h)]));
  CAPTURE(std::string(view));
  CAPTURE(std::string(kThen[static_cast<size_t>(t)]));
  Held s(h, view);
  s.down();
  CHECK(s.bandsOf("Pad").size() == (doc::paintEq(*s.before, s.pad) ? doc::paintEq(*s.before, s.pad)->bands.size() : 0));  // (it has it, and nothing new)
  if (t != Then::Undone) {
    for (const float to : {0.3f, 0.6f}) s.go(to);
    REQUIRE(s.holding());
    if (!late) REQUIRE(s.ctx.doc() != s.before);
  }
  doc::DocumentStore& store = s.ctx.store();
  const PlotMode tool = s.w->tools().mode();
  switch (t) {
    case Then::Frozen: REQUIRE(store.dispatch(doc::SetTrackFrozen{s.pad, true}).ok()); break;
    case Then::Deleted: REQUIRE(store.dispatch(doc::RemoveTrack{s.pad}).ok()); break;
    case Then::EqDeleted: REQUIRE(store.dispatch(doc::RemoveDevice{doc::paintEq(*s.ctx.doc(), s.pad)->id}).ok()); break;
    case Then::Undone: REQUIRE(s.ctx.undoEdit()); break;
    case Then::Project: store.reset(s.before); break;  // (with the same numbers, as two projects have them)
  }
  CHECK_FALSE(s.holding());
  CHECK_FALSE(store.inGesture());
  if (t == Then::Frozen) CHECK(s.w->tools().mode() == (late ? PlotMode::Find : tool));  // (put away where it stays frozen only)
  // What there is now stays, however the press goes on.
  const doc::Snapshot now = s.ctx.doc();
  const size_t steps = s.steps();
  if (!late && t != Then::Undone) CHECK(now == s.before);
  for (const float to : {0.8f, 1.0f}) s.go(to);
  CHECK(s.ctx.doc() == now);
  CHECK_FALSE(s.holding());
  s.up();
  CHECK(s.ctx.doc() == now);
  CHECK(s.steps() == steps);
  CHECK_FALSE(store.inGesture());
  CHECK(s.ctx.status().find("gesture") == std::string::npos);
  // … and the next one is as ever. (In another project on what is shown there.)
  if (h != Hand::Filter && h != Hand::NewFilter) return;
  s.down();
  for (const float to : {0.5f, 1.0f}) s.go(to);
  s.up();
  CHECK(s.steps() == steps + 1);
  const auto eq = doc::paintEq(*s.ctx.doc(), s.w->target());
  REQUIRE(eq.has_value());
  REQUIRE(eq->bands.size() == 1);
  CHECK(eq->bands[0].frequency.at(0.0) == doctest::Approx(300.0).epsilon(0.05));
}

void all(Hand h, std::initializer_list<const char*> views) {
  for (const char* view : views)
    for (const Then t : {Then::Frozen, Then::Deleted, Then::EqDeleted, Then::Undone, Then::Project})
      if (can(h, t)) takenAway(h, view, t);
}

}  // namespace

// Every hand once, and every event at least once; the whole table is below.
TEST_CASE("visualizer takeback: what is held goes back when what it edits is taken away") {
  takenAway(Hand::NewFilter, "turned", Then::Frozen);
  takenAway(Hand::Filter, "flat", Then::Undone);
  takenAway(Hand::Filter, "front", Then::Project);
  takenAway(Hand::Line, "turned", Then::Frozen);
  takenAway(Hand::Node, "turned", Then::Deleted);
  takenAway(Hand::Strength, "flat", Then::EqDeleted);
  takenAway(Hand::StrokeStrength, "turned", Then::Frozen);
  takenAway(Hand::Paint, "flat", Then::Frozen);
  takenAway(Hand::Draw, "turned", Then::Deleted);
  takenAway(Hand::Move, "flat", Then::Deleted);
  takenAway(Hand::Erase, "turned", Then::Undone);
}

TEST_CASE("visualizer takeback: a High Pass that is pulled in" * doctest::test_suite("slow")) { all(Hand::NewFilter, {"flat", "turned", "front"}); }
TEST_CASE("visualizer takeback: a High Pass that was there, by its end" * doctest::test_suite("slow")) { all(Hand::Filter, {"flat", "turned", "front"}); }
TEST_CASE("visualizer takeback: an EQ line" * doctest::test_suite("slow")) { all(Hand::Line, {"flat", "turned"}); }
TEST_CASE("visualizer takeback: a node of the front edge" * doctest::test_suite("slow")) { all(Hand::Node, {"turned", "front"}); }
TEST_CASE("visualizer takeback: the strip's strength, of a line and of a stroke" * doctest::test_suite("slow")) {
  all(Hand::Strength, {"flat", "turned"});
  all(Hand::StrokeStrength, {"flat", "turned"});
}
TEST_CASE("visualizer takeback: a stroke of the brush" * doctest::test_suite("slow")) { all(Hand::Paint, {"flat", "turned"}); }
TEST_CASE("visualizer takeback: a High Pass that is drawn" * doctest::test_suite("slow")) { all(Hand::Draw, {"flat", "turned"}); }
TEST_CASE("visualizer takeback: a stroke that is moved" * doctest::test_suite("slow")) { all(Hand::Move, {"flat", "turned"}); }
TEST_CASE("visualizer takeback: the eraser" * doctest::test_suite("slow")) { all(Hand::Erase, {"flat", "turned"}); }
