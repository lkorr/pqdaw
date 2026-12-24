// GL.2 (docs/plans/BR13.md "GL.2"): every MIDI and audio band's GROOVE BLOCK in the project patch view — hitched outside
// its band left of the tuning block, level with it; opened in place by a double-click (saved with the project) growing
// leftward; a track without a section creates one over the song (or the loop) with its button; the mode slider under
// the circle and a ring drag step the MOS through its modes in generator order (the document's GrooveMos::rotation, one
// undo step each); GC.1: the MOS family tiles, the divisions stepper;
// the Bar | Beat switch picks the layer the circle and the controls edit — the same document groove the arrangement's
// strip edits; the hand sweeps clockwise from 12 o'clock as the transport plays and the passed onsets glow. Real
// dispatch through the window. Goldens: project-patch-groove-closed, -one, -two, -playing.

#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <limits>
#include <memory>
#include <numbers>
#include <optional>
#include <string>

#include "pq/document/edit_clips.h"
#include "pq/document/edit_notes.h"
#include "pq/document/region_groove.h"
#include "pq/document/serialize.h"
#include "pq/ui/controls.h"
#include "pq/ui/gpu.h"
#include "pq/ui/image.h"
#include "pq/ui/test_driver.h"
#include "pq/views/arrangement/arrangement.h"
#include "pq/views/arrangement/automation.h"
#include "pq/ui/overlay.h"
#include "pq/views/fake_transport.h"
#include "pq/views/piano_roll/clip_view.h"
#include "pq/views/project_patch/project_patch_view.h"
#include "pq/views/shell/shell.h"
#include "pq/views/view_scenes.h"
#include "../../src/views/src/arrangement/groove_strip.h"
#include "../../src/views/src/common/groove_circle.h"
#include "../../src/views/src/common/groove_controls.h"
#include "../../src/views/src/piano_roll/roll_widgets.h"
#include "../../src/views/src/project_patch/internal.h"
#include "../ui/golden_check.h"
#include "views_test_util.h"
#include "../document/groove_util.h"

using namespace pq;
using namespace pq::ui;
using namespace pq::views;
using namespace pq::views::project_patch;

namespace {

const doc::DeviceLibrary& library() {
  static std::unique_ptr<doc::DeviceLibrary> lib = [] {
    auto r = doc::loadDeviceLibrary(std::string(PQ_TEST_DATA_DIR) + "/../stdlib");
    REQUIRE_MESSAGE(r.ok(), (r.ok() ? std::string() : r.error().message));
    return std::move(*r);
  }();
  return *lib;
}

const doc::Track* named(const doc::Project& p, std::string_view name) {
  const doc::Track* found = nullptr;
  doc::forEachTrack(p, [&](const doc::Track& t, const doc::Track*) {
    if (!found && t.name == name) found = &t;
  });
  REQUIRE_MESSAGE(found != nullptr, "no track " << std::string(name));
  return found;
}

// The shell over the sketch project (Keys, Pad, Mod: MIDI; Space: a return), the patch view shown without the morph.
struct Ui {
  FakeTransport port;
  ViewContext ctx{port};
  TestDriver d{1280, 800};
  std::unique_ptr<Shell> shell;

  Ui() {
    ctx.setDeviceLibrary(&library());
    const pq::Status built = buildSketchProject(ctx.store());
    REQUIRE_MESSAGE(built.ok(), (built.ok() ? std::string() : built.error().message));
    auto s = Shell::create(d.tree(), ctx);
    REQUIRE_MESSAGE(s.ok(), (s.ok() ? "" : s.error().message));
    shell = std::move(*s);
    REQUIRE(d.enableGpu().ok());
    d.tree().layoutNow();
    view().setShown(true, false);
    d.tree().layoutNow();
  }
  ~Ui() { d.tree().setRoot(std::make_unique<Widget>()); }

  ProjectPatchView& view() const {
    ProjectPatchView* v = findProjectPatch(*shell);
    REQUIRE(v != nullptr);
    return *v;
  }
  const ProjectPatch& pp() const { return view().patch(); }
  doc::TrackId track(std::string_view name) const { return named(*ctx.doc(), name)->id; }
  const Band& band(std::string_view name) const {
    const uint32_t b = pp().bandOf(track(name));
    REQUIRE(b != kNone);
    return pp().bands[b];
  }
  const Node& block(std::string_view name) const {
    REQUIRE(band(name).groove != kNone);
    return pp().nodes[band(name).groove];
  }
  size_t history() const { return ctx.store().history().cursor(); }
  Vec2 dev(float x, float y) const { return view().canvas().toDevice({x, y}); }
  // The band's groove block framed at zoom 1 (its panel px are device px from its top-left).
  void frame(std::string_view name) {
    const Node& g = block(name);
    circuit::CircuitCanvas::View cv;
    cv.zoom = 1.0;
    cv.x = static_cast<double>(g.x) - 20.0;
    cv.y = static_cast<double>(g.y) - 20.0;
    view().canvas().setView(cv);
    d.tree().layoutNow();
    d.step();
  }
  Face* face(std::string_view name) const {
    const uint32_t gn = band(name).groove;
    const uint32_t sn = gn < view().scene().sceneNode.size() ? view().scene().sceneNode[gn] : kNone;
    REQUIRE(sn != kNone);
    return view().canvas().panelOn(sn);
  }
  // Device point of panel px `p` of `name`'s opened block.
  Vec2 onBlock(std::string_view name, Vec2 p) const {
    const Node& g = block(name);
    const Vec2 o = dev(g.x, g.y);
    return {std::round(o.x) + p.x, std::round(o.y) + p.y};
  }
  Vec2 centreOf(std::string_view name, const Widget& w) const {
    const IRect r = w.rect();
    return onBlock(name, {static_cast<float>(r.x) + static_cast<float>(r.w) * 0.5f, static_cast<float>(r.y) + static_cast<float>(r.h) * 0.5f});
  }
  // GL.5: the first section of the groove `name` uses (null: none), and that groove's id.
  const doc::GrooveSection* section(std::string_view name) const {
    const doc::GrooveSlot* g = doc::trackGroove(*ctx.doc(), track(name));
    return g != nullptr && !g->sections.empty() ? &g->sections.front() : nullptr;
  }
  doc::GrooveId grooveOf(std::string_view name) const { return doc::trackGroove(*ctx.doc(), track(name))->id; }
  // A section in `name`'s OWN groove (made, enabled and assigned on first use: GL.5).
  void addSection(std::string_view name, const doc::GrooveLayers& l) {
    doc::GrooveSection r;
    r.range = {0, 8 * kTicksPerWhole};
    r.groove = l;
    auto e = doc::ops::addGrooveSection(*ctx.doc(), groove_test::ownGroove(ctx.store(), track(name)), r);
    REQUIRE(e.ok());
    REQUIRE(ctx.store().dispatch(e->command).ok());
    d.step();
  }
  // A widget of `name`'s opened panel.
  template <class W>
  W& widget(std::string_view name, std::string_view w) {
    Face* f = face(name);
    REQUIRE(f != nullptr);
    W* x = dynamic_cast<W*>(grooveFaceWidget(*f, w));
    REQUIRE_MESSAGE(x != nullptr, std::string(w));
    return *x;
  }
  // GC.1: the mode slider's notch `m` (block-relative device px).
  Vec2 notch(std::string_view name, const groove::ModeSlider& s, int32_t m) const {
    return onBlock(name, {s.xOfMode(m), s.trackY()});
  }
  // Keys's block opened, framed and laid out: its circle.
  groove::GrooveCircle& open(std::string_view name) {
    view().setGrooveOpen(track(name), true);
    frame(name);
    d.step();
    Face* f = face(name);
    REQUIRE(f != nullptr);
    groove::GrooveCircle* c = grooveFaceCircle(*f);
    REQUIRE(c != nullptr);
    return *c;
  }
};

doc::Groove mos35() { return doc::grooveSetMos(doc::grooveDivide(kTicksPerWhole, 8), 3, 5); }  // 3L 5s at 2:1

constexpr const char* kArr = "main/body/top/track-area/arrangement";

// GL.4: the arrangement shown (the patch view off), and its view.
ArrangementView& showArrangement(Ui& u) {
  u.view().setShown(false, false);
  u.d.tree().layoutNow();
  u.d.step();
  auto* a = dynamic_cast<ArrangementView*>(u.d.find(kArr));
  REQUIRE(a != nullptr);
  return *a;
}
void showPatch(Ui& u) {
  u.view().setShown(true, false);
  u.d.tree().layoutNow();
  u.d.step();
}
Vec2 midOf(const IRect& r) { return {static_cast<float>(r.x) + 0.5f * static_cast<float>(r.w), static_cast<float>(r.y) + 0.5f * static_cast<float>(r.h)}; }

}  // namespace

TEST_CASE("groove block (GL.2): one per MIDI and audio band, left of the tuning block and level with it; none on a return") {
  Ui u;
  for (const char* name : {"Keys", "Pad", "Mod"}) {
    CAPTURE(name);
    const Band& b = u.band(name);
    REQUIRE(b.groove != kNone);
    REQUIRE(b.tuning != kNone);
    const Node& g = u.pp().nodes[b.groove];
    const Node& t = u.pp().nodes[b.tuning];
    CHECK(g.kind == NodeKind::Groove);
    CHECK_FALSE(g.expanded);
    CHECK(g.w == metrics::kGrooveW);
    CHECK(g.h == metrics::kGrooveH);
    CHECK(g.x + g.w == doctest::Approx(t.x - metrics::kGrooveGap));
    CHECK(g.y == doctest::Approx(t.y));
    CHECK(g.inputs.empty());
    CHECK(g.outputs.empty());
  }
  CHECK(u.band("Space").groove == kNone);
  CHECK(checkAgainstGraph(u.pp(), *u.ctx.doc(), *u.view().lowered()) == "");
}

TEST_CASE("groove block (AQ.21): a band moved by its title takes its groove block along") {
  Ui u;
  const doc::TrackId keys = u.track("Keys");
  const float y0 = u.block("Keys").y;
  u.view().nudge(keys.value, 0.0f, 24.0f);
  const Node& g = u.block("Keys");
  const Node& t = u.pp().nodes[u.band("Keys").tuning];
  CHECK(g.y == doctest::Approx(y0 + 24.0f));
  CHECK(g.y == doctest::Approx(t.y));
  CHECK(g.x + g.w == doctest::Approx(t.x - metrics::kGrooveGap));
}

TEST_CASE("groove block: a double-click opens it in place (saved), growing leftward; another on its header closes it") {
  Ui u;
  const doc::TrackId keys = u.track("Keys");
  const float right = u.block("Keys").x + u.block("Keys").w;
  u.frame("Keys");
  {
    const Node& g = u.block("Keys");
    u.d.doubleClick(u.dev(g.x + g.w * 0.5f, g.y + g.h * 0.5f));
  }
  u.d.step();
  CHECK(u.view().grooveOpen(keys));
  const Node& g = u.block("Keys");
  CHECK(g.expanded);
  CHECK(g.w == metrics::kGrooveOpenW);
  CHECK(g.x + g.w == doctest::Approx(right));
  CHECK(g.y + g.h < u.band("Keys").laneY);
  {
    auto text = doc::serializeProject(*u.ctx.doc(), u.ctx.store().view());
    REQUIRE(text.ok());
    CHECK(text->find("\"grooveOpen\"") != std::string::npos);
    auto back = doc::parseProject(*text);
    REQUIRE_MESSAGE(back.ok(), (back.ok() ? std::string() : back.error().message));
    const auto it = back->view.patchNudges.find(keys.value);
    REQUIRE(it != back->view.patchNudges.end());
    CHECK(it->second.grooveOpen);
  }
  u.frame("Keys");
  {
    const Node& o = u.block("Keys");
    u.d.doubleClick(u.dev(o.x + 60.0f, o.y + metrics::kGrooveHeaderH * 0.5f));  // the header's GROOVE label
  }
  u.d.step();
  CHECK_FALSE(u.view().grooveOpen(keys));
  CHECK(u.block("Keys").w == metrics::kGrooveW);
  CHECK(u.ctx.store().view().patchNudges.count(keys.value) == 0);
}

TEST_CASE("groove block: a track without a section offers Create (over the song, or the loop while it is on): one undo step") {
  Ui u;
  REQUIRE(u.section("Keys") == nullptr);
  groove::GrooveCircle& c = u.open("Keys");
  Face* f = u.face("Keys");
  auto* create = dynamic_cast<Button*>(grooveFaceWidget(*f, "create"));
  REQUIRE(create != nullptr);
  CHECK(create->visible());
  CHECK(create->text() == "Create Groove over the Song");
  const size_t h0 = u.history();
  u.d.click(u.centreOf("Keys", *create));
  u.d.step();
  const doc::GrooveSection* r = u.section("Keys");
  REQUIRE(r != nullptr);
  CHECK(u.history() == h0 + 1);
  CHECK(r->range.start == 0);
  CHECK(r->range.end % kTicksPerWhole == 0);
  CHECK(r->range.end >= 4 * kTicksPerWhole);
  CHECK(r->groove.beat.period == kPpq);  // the edited layer (the beat layer) at its default: straight 16ths
  CHECK(r->groove.beat.divisions == 4);
  CHECK(r->groove.bar.period == 0);
  CHECK_FALSE(create->visible());
  CHECK(c.ring(doc::GrooveLayer::Beat).onset.size() == 4);
  // Undo: none again; with the loop on, the button offers the loop.
  REQUIRE(u.ctx.undo());
  u.d.step();
  CHECK(u.section("Keys") == nullptr);
  doc::LoopRegion loop{2 * kTicksPerWhole, 4 * kTicksPerWhole, true};
  REQUIRE(u.ctx.store().dispatch(doc::SetLoop{loop}).ok());
  u.d.step();
  CHECK(create->text() == "Create Groove over the Loop");
  u.d.click(u.centreOf("Keys", *create));
  u.d.step();
  REQUIRE(u.section("Keys") != nullptr);
  CHECK(u.section("Keys")->range == TickRange{2 * kTicksPerWhole, 4 * kTicksPerWhole});
}

TEST_CASE("groove block: the mode slider and a ring drag step the MOS through its modes (generator order), one undo step each") {
  Ui u;
  u.addSection("Keys", doc::GrooveLayers{mos35(), doc::Groove{}});
  groove::GrooveCircle& c = u.open("Keys");
  // A section with only a bar layer opens on it.
  CHECK(c.ring(doc::GrooveLayer::Bar).on);
  CHECK(c.word() == "LsLssLss");
  CHECK(c.titleText() == "8  3L 5s  2:1  over 1 bar");  // GL.6: the meter first
  CHECK(c.modeCount() == 8);
  auto& ms = u.widget<groove::ModeSlider>("Keys", "mode");
  CHECK(ms.count() == 8);
  CHECK(ms.value() == 0.0);
  CHECK(ms.word() == "LsLssLss");
  // A click on the second notch: mode 2, one undo step.
  const size_t h0 = u.history();
  u.d.click(u.notch("Keys", ms, 1));
  u.d.step();
  CHECK(u.history() == h0 + 1);
  CHECK(u.section("Keys")->groove.bar.mos.rotation == 1);
  CHECK(doc::grooveWord(u.section("Keys")->groove.bar) == "LssLsLss");
  CHECK(c.word() == "LssLsLss");
  CHECK(ms.word() == "LssLsLss");
  // A drag along the notches: live per notch, one undo step on release.
  u.d.down(u.notch("Keys", ms, 1));
  for (int32_t m = 2; m <= 7; ++m) u.d.move(u.notch("Keys", ms, m));
  CHECK(u.section("Keys")->groove.bar.mos.rotation == 7);  // live
  CHECK(u.history() == h0 + 1);
  u.d.up(u.notch("Keys", ms, 7));
  u.d.step();
  CHECK(u.section("Keys")->groove.bar.mos.rotation == 7);
  CHECK(u.history() == h0 + 2);
  // Esc mid-drag: back where it started, nothing stored.
  u.d.down(u.notch("Keys", ms, 7));
  u.d.move(u.notch("Keys", ms, 3));
  CHECK(u.section("Keys")->groove.bar.mos.rotation == 3);
  (void)u.d.press("Escape");
  u.d.step();
  u.d.up(u.notch("Keys", ms, 3));
  u.d.step();
  CHECK(u.section("Keys")->groove.bar.mos.rotation == 7);
  CHECK(ms.value() == 7.0);
  CHECK(u.history() == h0 + 2);
  // The wheel over the slider steps it (one undo step per wheel run), not the canvas.
  const circuit::CircuitCanvas::View before = u.view().canvas().view();
  u.d.wheel(u.notch("Keys", ms, 4), -1.0f);
  u.d.advance(0.6);
  CHECK(u.view().canvas().view().zoom == before.zoom);
  CHECK(u.section("Keys")->groove.bar.mos.rotation != 7);
  CHECK(u.history() == h0 + 3);
  REQUIRE(u.ctx.undo());
  u.d.step();
  REQUIRE(u.section("Keys")->groove.bar.mos.rotation == 7);
  // A drag clockwise round the ring, a quarter turn: two modes on (8 modes: one per eighth of a turn), live; one step.
  constexpr double kPi = std::numbers::pi;
  const size_t h1 = u.history();
  const Vec2 a = u.onBlock("Keys", c.ringPoint(doc::GrooveLayer::Bar, 0.0));
  u.d.down(a);
  for (int k = 1; k <= 8; ++k) u.d.move(u.onBlock("Keys", c.ringPoint(doc::GrooveLayer::Bar, kPi / 2.0 * k / 8.0)));
  CHECK(u.section("Keys")->groove.bar.mos.rotation == 1);  // live: 7 → 0 → 1
  u.d.up(u.onBlock("Keys", c.ringPoint(doc::GrooveLayer::Bar, kPi / 2.0)));
  u.d.step();
  CHECK(u.section("Keys")->groove.bar.mos.rotation == 1);
  CHECK(ms.value() == 1.0);  // the slider follows the ring
  CHECK(u.history() == h1 + 1);
  REQUIRE(u.ctx.undo());
  u.d.step();
  CHECK(u.section("Keys")->groove.bar.mos.rotation == 7);
}

TEST_CASE("groove block: a mode drag on the slider or the ring edits the song once per frame; the release keeps the last mode, Esc restores") {
  Ui u;
  u.addSection("Keys", doc::GrooveLayers{mos35(), doc::Groove{}});
  groove::GrooveCircle& c = u.open("Keys");
  auto& ms = u.widget<groove::ModeSlider>("Keys", "mode");
  auto rotation = [&] { return u.section("Keys")->groove.bar.mos.rotation; };
  size_t events = 0;
  const doc::ListenerId sub = u.ctx.store().subscribe([&](const doc::StoreEvent&) { ++events; });
  u.d.setHoldMoves(true);
  const size_t h0 = u.history();
  // The slider: the block's panel is a tree inside the canvas's widget, so the window's tree holds the move.
  u.d.move(u.notch("Keys", ms, 0));
  u.d.down(u.notch("Keys", ms, 0));
  u.d.step();
  events = 0;
  for (int32_t m = 1; m <= 3; ++m) u.d.move(u.notch("Keys", ms, m));
  CHECK(events == 0);
  u.d.step();
  CHECK(events == 1);
  CHECK(rotation() == 3);
  u.d.move(u.notch("Keys", ms, 5));
  u.d.up(u.notch("Keys", ms, 5));  // no frame between
  CHECK(rotation() == 5);
  CHECK(u.history() == h0 + 1);
  u.d.step();
  // The ring: an eighth of a turn per mode.
  constexpr double kPi = std::numbers::pi;
  const auto at = [&](int k) { return u.onBlock("Keys", c.ringPoint(doc::GrooveLayer::Bar, kPi / 4.0 * k)); };
  u.d.move(at(0));
  u.d.down(at(0));
  u.d.step();
  events = 0;
  for (int k = 1; k <= 2; ++k) u.d.move(at(k));
  CHECK(events == 0);
  u.d.step();
  CHECK(events == 1);
  CHECK(rotation() == 7);
  u.d.move(at(1));
  (void)u.d.press("Escape");
  u.d.step();
  u.d.up(at(1));
  u.d.step();
  CHECK(rotation() == 5);
  CHECK(u.history() == h0 + 1);
  u.ctx.store().unsubscribe(sub);
}

TEST_CASE("GC.1 groove block: the MOS tiles — one per family, labelled as it sounds; a click is one undo step") {
  Ui u;
  u.addSection("Keys", doc::GrooveLayers{mos35(), doc::Groove{}});
  u.open("Keys");
  auto& mp = u.widget<groove::MosPicker>("Keys", "mos-picker");
  auto& ms = u.widget<groove::ModeSlider>("Keys", "mode");
  REQUIRE(mp.slotCount() == 5);
  CHECK(mp.slotLabel(0) == "Even");
  CHECK(mp.slotLabel(1) == "1L 7s");
  CHECK(mp.slotLabel(3) == "3L 5s");
  CHECK(mp.slotLabel(4) == "4L 4s");
  CHECK(mp.selectedSlot() == 3);
  CHECK_FALSE(mp.overflow());
  // The panel has no MOS dropdown and no mode box (the tiles and the slider are them).
  CHECK(grooveFaceWidget(*u.face("Keys"), "mos") == nullptr);
  CHECK(grooveFaceWidget(*u.face("Keys"), "rotation") == nullptr);
  // Every tile inside the picker, none overlapping (the panel's width).
  for (size_t i = 0; i < mp.slotCount(); ++i) {
    const IRect r = mp.slotRect(i);
    CHECK(r.x >= mp.rect().x);
    CHECK(r.right() <= mp.rect().right());
    if (i > 0) CHECK(r.x >= mp.slotRect(i - 1).right());
  }
  const size_t h0 = u.history();
  // 2L 6s: one undo step, the mode kept (mod its count), the hardness kept.
  u.d.click(u.onBlock("Keys", midOf(mp.slotRect(2))));
  u.d.step();
  CHECK(u.history() == h0 + 1);
  CHECK(u.section("Keys")->groove.bar.mos == doc::GrooveMos{2, 6, 0});
  CHECK(u.section("Keys")->groove.bar.hardness == doc::grooveHardnessOfRatio(2, 1));
  CHECK(mp.selectedSlot() == 2);
  CHECK(ms.count() == 4);  // 2L 6s: 8 / gcd(2, 8) modes
  // Its own tile again: nothing.
  u.d.click(u.onBlock("Keys", midOf(mp.slotRect(2))));
  u.d.step();
  CHECK(u.history() == h0 + 1);
  // Left of centre the family sounds mirrored: the tiles read so, and a pick keeps that side.
  const doc::GrooveId self[1] = {u.grooveOf("Keys")};
  auto e = doc::ops::setGrooveLayer(*u.ctx.doc(), self, *u.section("Keys"), doc::GrooveLayer::Bar,
                                    doc::grooveSetHardness(u.section("Keys")->groove.bar, -1.0 / 3.0), "Groove Hardness");
  REQUIRE(e.ok());
  REQUIRE(u.ctx.store().dispatch(e->command).ok());
  u.d.step();
  CHECK(mp.slotLabel(1) == "7L 1s");
  CHECK(mp.slotLabel(2) == "6L 2s");
  CHECK(mp.slotLabel(3) == "5L 3s");
  CHECK(mp.slotLabel(4) == "4L 4s");
  CHECK(mp.selectedSlot() == 2);
  const size_t h1 = u.history();
  u.d.click(u.onBlock("Keys", midOf(mp.slotRect(3))));
  u.d.step();
  CHECK(u.history() == h1 + 1);
  CHECK(u.section("Keys")->groove.bar.mos == doc::GrooveMos{3, 5, 0});
  CHECK(doc::grooveMosLabel(doc::grooveSoundingMos(u.section("Keys")->groove.bar)) == "5L 3s");
  // Even: the plain division; the mode slider goes inert.
  u.d.click(u.onBlock("Keys", midOf(mp.slotRect(0))));
  u.d.step();
  CHECK(u.history() == h1 + 2);
  CHECK_FALSE(u.section("Keys")->groove.bar.mos.on());
  CHECK(mp.selectedSlot() == 0);
  CHECK(ms.count() == 0);
  const size_t h2 = u.history();
  u.d.click(u.notch("Keys", ms, 0));
  u.d.step();
  CHECK(u.history() == h2);
  REQUIRE(u.ctx.undo());
  u.d.step();
  CHECK(u.section("Keys")->groove.bar.mos == doc::GrooveMos{3, 5, 0});
  CHECK(mp.selectedSlot() == 3);
}

TEST_CASE("GC.1 groove block: two rows of tiles past five, a More tile past ten (its menu holds the rest)") {
  Ui u;
  u.addSection("Keys", doc::GrooveLayers{doc::grooveSetMos(doc::grooveDivide(kTicksPerWhole, 13), 5, 8), doc::Groove{}});
  u.open("Keys");
  auto& mp = u.widget<groove::MosPicker>("Keys", "mos-picker");
  REQUIRE(mp.slotCount() == 7);  // Even + 6 families
  CHECK_FALSE(mp.overflow());
  CHECK(mp.slotRect(4).y > mp.slotRect(0).y);  // two rows
  for (size_t i = 0; i < mp.slotCount(); ++i) {
    CHECK(mp.slotRect(i).x >= mp.rect().x);
    CHECK(mp.slotRect(i).right() <= mp.rect().right());
    CHECK(mp.slotRect(i).bottom() <= mp.rect().bottom());
  }
  CHECK(mp.selectedSlot() == 5);
  CHECK(mp.slotLabel(5) == "5L 8s");
  // ÷24: Even + 12 families — nine tiles and More.
  const doc::GrooveId self[1] = {u.grooveOf("Keys")};
  auto e = doc::ops::setGrooveLayer(*u.ctx.doc(), self, *u.section("Keys"), doc::GrooveLayer::Bar,
                                    doc::grooveSetMos(doc::grooveDivide(kTicksPerWhole, 24), 11, 13), "Groove");
  REQUIRE(e.ok());
  REQUIRE(u.ctx.store().dispatch(e->command).ok());
  u.d.step();
  REQUIRE(mp.overflow());
  REQUIRE(mp.slotCount() == 10);
  CHECK(mp.selectedSlot() == 9);
  CHECK(mp.slotLabel(9) == "11L 13s \xE2\x96\xBE");  // the selected one of the rest names the More tile
  const size_t h0 = u.history();
  u.d.click(u.onBlock("Keys", midOf(mp.slotRect(9))));
  u.d.step();
  views::test::clickMenuItem(u.d, u.shell->overlay(), "9L 15s");
  u.d.step();
  CHECK(u.history() == h0 + 1);
  CHECK(u.section("Keys")->groove.bar.mos == doc::GrooveMos{9, 15, 0});
  CHECK(mp.slotLabel(9) == "9L 15s \xE2\x96\xBE");
}

TEST_CASE("GC.1 groove block: the divisions stepper — [+] / [−] one undo step each, a sideways drag one, the wheel steps") {
  Ui u;
  u.addSection("Keys", doc::GrooveLayers{mos35(), doc::Groove{}});
  u.open("Keys");
  auto& div = u.widget<DragBox>("Keys", "divisions");
  auto& up = u.widget<Button>("Keys", "divisions-up");
  auto& down = u.widget<Button>("Keys", "divisions-down");
  CHECK(div.value() == 8.0);
  const size_t h0 = u.history();
  u.d.click(u.centreOf("Keys", up));
  u.d.step();
  CHECK(u.history() == h0 + 1);
  CHECK(u.section("Keys")->groove.bar.divisions == 9);
  CHECK(u.section("Keys")->groove.bar.mos == doc::GrooveMos{5, 4, 0});  // GU3.1: a new count starts on its half-and-half MOS
  CHECK(u.section("Keys")->groove.bar.hardness == doc::grooveHardnessOfRatio(2, 1));  // the hardness as it was
  CHECK(div.value() == 9.0);
  u.d.click(u.centreOf("Keys", down));
  u.d.step();
  u.d.click(u.centreOf("Keys", down));
  u.d.step();
  CHECK(u.history() == h0 + 3);
  CHECK(u.section("Keys")->groove.bar.divisions == 7);
  CHECK(u.widget<groove::MosPicker>("Keys", "mos-picker").slotLabel(3) == "4L 3s");  // the tiles follow the count
  CHECK(u.widget<groove::MosPicker>("Keys", "mos-picker").selectedSlot() == 3);
  // A drag sideways: right = more; one undo step for the whole drag.
  const float perUnit = static_cast<float>(div.spec().dragPixels / (div.spec().max - div.spec().min));
  const Vec2 c = u.centreOf("Keys", div);
  u.d.drag(c, {c.x + 3.4f * perUnit, c.y}, 8);
  u.d.step();
  CHECK(u.section("Keys")->groove.bar.divisions == 10);
  CHECK(u.history() == h0 + 4);
  // The wheel over it steps the count (not the canvas).
  const double zoom = u.view().canvas().view().zoom;
  u.d.wheel(c, 1.0f);
  u.d.advance(0.6);
  CHECK(u.view().canvas().view().zoom == zoom);
  CHECK(u.section("Keys")->groove.bar.divisions == 11);
  CHECK(u.history() == h0 + 5);
  // A double-click types a count.
  u.d.doubleClick(c);
  u.d.step();
  CHECK(dynamic_cast<DragBox&>(div).editing());
}

TEST_CASE("groove block: the Bar | Beat switch picks the layer the circle and the controls edit (the arrangement's groove)") {
  Ui u;
  u.addSection("Keys", doc::GrooveLayers{mos35(), doc::grooveSwing(doc::grooveDivide(kPpq, 2), 1.0 / 3.0)});
  groove::GrooveCircle& c = u.open("Keys");
  Face* f = u.face("Keys");
  // Both layers: two rings, the bar layer outside; the beat layer edited first (the section has both).
  CHECK(c.ring(doc::GrooveLayer::Bar).on);
  CHECK(c.ring(doc::GrooveLayer::Beat).on);
  CHECK(c.word() == "Ls");  // swung 8ths: a long and a short step
  CHECK(c.modeCount() == 0);
  auto* bar = dynamic_cast<Toggle*>(grooveFaceWidget(*f, "layer-bar"));
  REQUIRE(bar != nullptr);
  u.d.click(u.centreOf("Keys", *bar));
  u.d.step();
  CHECK(bar->on());
  CHECK(c.word() == "LsLssLss");
  CHECK(c.modeCount() == 8);
  // The shared controls now edit the bar layer: its divisions read 8.
  auto* div = dynamic_cast<DragBox*>(grooveFaceWidget(*f, "divisions"));
  REQUIRE(div != nullptr);
  CHECK(div->value() == 8.0);
  // The mode slider edits the bar layer; the beat layer stays.
  const doc::Groove beat = u.section("Keys")->groove.beat;
  u.d.click(u.notch("Keys", u.widget<groove::ModeSlider>("Keys", "mode"), 1));
  u.d.step();
  CHECK(u.section("Keys")->groove.bar.mos.rotation == 1);
  CHECK(u.section("Keys")->groove.beat == beat);
  // An edit elsewhere (the arrangement strip's op, here the document) shows at once.
  doc::GrooveSection r = *u.section("Keys");
  r.groove.bar = doc::grooveSetRotation(r.groove.bar, 4);
  const doc::GrooveId self[1] = {u.grooveOf("Keys")};
  auto e = doc::ops::setGrooveSections(*u.ctx.doc(), self, r.range.start, r, "Groove");
  REQUIRE(e.ok());
  REQUIRE(u.ctx.store().dispatch(e->command).ok());
  u.d.step();
  CHECK(c.mode() == 4);
  CHECK(c.word() == "sLssLsLs");
}

TEST_CASE("GL.4: one edited layer per track: the strip's Bar | Beat switch switches the circle, the circle's the strip") {
  Ui u;
  u.addSection("Keys", doc::GrooveLayers{mos35(), doc::grooveDivide(kPpq, 4)});  // both layers on: Beat until switched
  const doc::TrackId keys = u.track("Keys");
  ArrangementView& arr = showArrangement(u);
  arrangement::GrooveStrip& gs = arr.grooveStrip();
  REQUIRE(gs.openOn(u.grooveOf("Keys"), 0));
  u.d.tree().layoutNow();
  u.d.step();
  CHECK(gs.layer() == doc::GrooveLayer::Beat);
  const std::string win = "overlay/groove-window/spans/";
  u.d.click(midOf(u.d.rect(win + "span-1")));  // the window's Bar (real dispatch)
  u.d.step();
  CHECK(gs.layer() == doc::GrooveLayer::Bar);
  CHECK(u.ctx.grooveLayer(u.grooveOf("Keys")) == doc::GrooveLayer::Bar);
  // The circle opens on the bar layer: its word, its switch, its controls.
  showPatch(u);
  groove::GrooveCircle& c = u.open("Keys");
  Face* f = u.face("Keys");
  CHECK(c.word() == "LsLssLss");
  auto* bar = dynamic_cast<Toggle*>(grooveFaceWidget(*f, "layer-bar"));
  auto* beat = dynamic_cast<Toggle*>(grooveFaceWidget(*f, "layer-beat"));
  REQUIRE(bar != nullptr);
  REQUIRE(beat != nullptr);
  CHECK(bar->on());
  CHECK_FALSE(beat->on());
  CHECK(dynamic_cast<DragBox*>(grooveFaceWidget(*f, "divisions"))->value() == 8.0);
  // The circle's Beat switch: the strip (and its header) follow.
  u.d.click(u.centreOf("Keys", *beat));
  u.d.step();
  CHECK(u.ctx.grooveLayer(u.grooveOf("Keys")) == doc::GrooveLayer::Beat);
  CHECK(beat->on());
  CHECK(c.word() == "4 steps");
  CHECK(gs.layer() == doc::GrooveLayer::Beat);
  auto* stripBeat = dynamic_cast<Toggle*>(u.d.find(win + "span-0"));
  REQUIRE(stripBeat != nullptr);
  CHECK(stripBeat->on());
  CHECK(gs.spanLabel() == "8 \xC3\x97 4 over 1 bar");  // GL.6: the section's meter with the beat layer's default
}

TEST_CASE("GL.4: a circle edit on the bar layer moves the arrangement row's main curve (what plays) and the roll; the grid chip follows") {
  Ui u;
  // Ticket 2026-12-14_08-43-50: the bar layer 3L 5s over a bar, the beat layer straight 16ths — the beat layer edited.
  u.addSection("Keys", doc::GrooveLayers{mos35(), doc::grooveDivide(kPpq, 4)});
  const doc::TrackId keys = u.track("Keys");
  // A clip on Keys in the roll.
  doc::DocumentStore& st = u.ctx.store();
  auto clip = doc::ops::insertEmptyClip(*u.ctx.doc(), st.ids(), keys, 0, 4 * kTicksPerWhole, "Clip");
  REQUIRE(clip.ok());
  REQUIRE(st.dispatch(clip->command).ok());
  u.ctx.setDetailClip(clip->clips.at(0));
  u.d.tree().layoutNow();
  u.d.step();
  auto* cv = dynamic_cast<ClipView*>(u.d.find("main/body/bottom/detail/clip/clip-view"));
  REQUIRE(cv != nullptr);
  REQUIRE(cv->hasClip());
  roll::RollState& rs = cv->state();
  // The roll reports the grid (its chip names the section's lead layer: the bar layer's MOS).
  REQUIRE(rs.noteArea != nullptr);
  u.d.tree().setFocus(rs.noteArea);
  u.d.step();
  CHECK(u.ctx.gridLabel() == "8 \xC3\x97 4 \xC2\xB7 3L 5s");
  ArrangementView& arr = showArrangement(u);
  arrangement::GrooveOverlay& ov = arr.grooveOverlay();
  auto composed = [&] {
    Ticks per = 0;
    std::vector<WarpNode> nodes;
    doc::grooveComposed(u.section("Keys")->groove, doc::GrooveFollow::Both, per, nodes);
    return nodes;
  };
  // The row's main curve is what plays — the bar layer's MOS — though the beat layer (straight) is the one edited; its
  // nodes are not drawn there (they are not on that curve).
  const arrangement::GrooveStrip::Composed* c0 = ov.curveAt(keys, 0);
  REQUIRE(c0 != nullptr);
  CHECK(c0->period == kTicksPerWhole);
  REQUIRE_FALSE(c0->nodes.empty());
  CHECK(c0->nodes == composed());
  const std::vector<WarpNode> before = c0->nodes;
  CHECK_FALSE(ov.nodesShown(keys, 0));
  const Ticks eighth3 = 3 * kTicksPerWhole / 8;
  const double x0 = rs.displayFwd(static_cast<double>(eighth3));
  // The circle: its Bar switch and the mode slider (real dispatch).
  showPatch(u);
  groove::GrooveCircle& c = u.open("Keys");
  Face* f = u.face("Keys");
  auto* bar = dynamic_cast<Toggle*>(grooveFaceWidget(*f, "layer-bar"));
  REQUIRE(bar != nullptr);
  u.d.click(u.centreOf("Keys", *bar));
  u.d.step();
  REQUIRE(c.modeCount() == 8);
  u.d.click(u.notch("Keys", u.widget<groove::ModeSlider>("Keys", "mode"), 1));
  u.d.step();
  REQUIRE(u.section("Keys")->groove.bar.mos.rotation == 1);
  // The row's main curve moved with it, and is the new composed warp.
  showArrangement(u);
  const arrangement::GrooveStrip::Composed* c1 = ov.curveAt(keys, 0);
  REQUIRE(c1 != nullptr);
  CHECK(c1->nodes != before);
  CHECK(c1->nodes == composed());
  CHECK(ov.nodesShown(keys, 0));  // the bar layer is edited now and the beat layer warps nothing: its nodes are on it
  // The roll: the third eighth plays where the new warp puts it.
  const double x1 = rs.displayFwd(static_cast<double>(eighth3));
  CHECK(x1 != doctest::Approx(x0));
  const doc::RegionWarps w(*u.ctx.doc());
  CHECK(std::abs(x1 - static_cast<double>(w.noteWarp(keys).fwd(eighth3))) <= 1.0);
  // The chip follows a groove edit made elsewhere while the roll has no focus (2026-12-14_09-05-40's stale "8 · 3L 5s"):
  // the bar layer's hardness left of centre plays as 5L 3s.
  showPatch(u);
  u.d.tree().setFocus(rs.noteArea);  // the roll reports the chip once more, then the circuit takes the focus
  u.d.step();
  CHECK(u.ctx.gridLabel() == "8 \xC3\x97 4 \xC2\xB7 3L 5s");
  u.d.click(u.onBlock("Keys", {60.0f, metrics::kGrooveHeaderH * 0.5f}));  // the block's header
  u.d.step();
  REQUIRE_FALSE(rs.noteArea->focused());
  const doc::GrooveId self[1] = {u.grooveOf("Keys")};
  auto e = doc::ops::setGrooveLayer(*u.ctx.doc(), self, *u.section("Keys"), doc::GrooveLayer::Bar,
                                    doc::grooveSetHardness(u.section("Keys")->groove.bar, -1.0 / 3.0), "Groove Hardness");
  REQUIRE(e.ok());
  REQUIRE(st.dispatch(e->command).ok());
  u.d.step();
  CHECK(u.ctx.gridLabel() == "8 \xC3\x97 4 \xC2\xB7 5L 3s");
}

TEST_CASE("groove block: the hand sweeps clockwise from 12 o'clock as the transport plays; passed onsets glow; no frames when stopped") {
  Ui u;
  u.addSection("Keys", doc::GrooveLayers{mos35(), doc::Groove{}});
  groove::GrooveCircle& c = u.open("Keys");
  constexpr double kTwoPi = 2.0 * std::numbers::pi;
  // Stopped at bar 1: the (dim) hand at 12 o'clock.
  REQUIRE(c.handAngle(doc::GrooveLayer::Bar).has_value());
  CHECK(*c.handAngle(doc::GrooveLayer::Bar) == doctest::Approx(0.0));
  // SW.P5: stopped, the circle keeps no timer (no poll): the tree sleeps until an event.
  u.d.advance(0.5);
  CHECK_FALSE(c.animating());
  CHECK(u.d.tree().nextWakeTime() == std::numeric_limits<double>::infinity());
  // A locate while stopped (view_change::kTransport) moves the dim hand: half a bar on, half a turn.
  u.ctx.jumpTo(kTicksPerWhole / 2);
  u.d.advance(0.1);
  CHECK(*c.handAngle(doc::GrooveLayer::Bar) == doctest::Approx(kTwoPi / 2.0).epsilon(1e-6));
  // Playing from a quarter of bar 2 (Play through the context, as the app does: view_change::kTransport starts the
  // circle's frames): a quarter turn clockwise; the onset just passed glows, the next ones do not.
  u.ctx.playFrom(kTicksPerWhole + kTicksPerWhole / 4);
  u.d.advance(0.3);
  REQUIRE(c.handAngle(doc::GrooveLayer::Bar).has_value());
  CHECK(*c.handAngle(doc::GrooveLayer::Bar) == doctest::Approx(kTwoPi / 4.0).epsilon(1e-6));
  CHECK(c.animating());
  // SW.P5: a moving hand repaints the circle on the canvas, not the whole block (TreeFace::movedRects: the inner tree's
  // damage in world units, inside the block and well under its area).
  {
    Face* f = u.face("Keys");
    REQUIRE(f != nullptr);
    c.samplePlayhead();
    std::vector<Rect> moved;
    REQUIRE(f->movedRects(moved));
    REQUIRE_FALSE(moved.empty());
    const Vec2 ws = f->worldSize();
    float area = 0.0f;
    for (const Rect& r : moved) {
      CHECK(r.x0 >= -0.5f);
      CHECK(r.y0 >= -0.5f);
      CHECK(r.x1 <= ws.x + 0.5f);
      CHECK(r.y1 <= ws.y + 0.5f);
      area += (r.x1 - r.x0) * (r.y1 - r.y0);
    }
    CHECK(area < 0.7f * ws.x * ws.y);
  }
  // 3L 5s at 2:1: onsets at 0, 2, 3, 5, 6, 7, 9, 10 elevenths; a quarter (2.75 / 11) has just passed the one at 2 / 11.
  CHECK(c.glowOf(doc::GrooveLayer::Bar, 1) > 0.3f);
  CHECK(c.glowOf(doc::GrooveLayer::Bar, 3) == doctest::Approx(0.0f));
  // Later in the bar the hand has gone on round (clockwise: the angle grows).
  u.port.setPlayheadTick(kTicksPerWhole + 3 * kTicksPerWhole / 4);
  u.d.advance(0.1);
  CHECK(*c.handAngle(doc::GrooveLayer::Bar) == doctest::Approx(3.0 * kTwoPi / 4.0).epsilon(1e-6));
  // Stopped: the glows go and the frames stop.
  u.port.stop();
  u.d.advance(0.5);
  CHECK_FALSE(c.animating());
  CHECK(c.glowOf(doc::GrooveLayer::Bar, 1) == doctest::Approx(0.0f));
  CHECK(u.d.tree().nextWakeTime() == std::numeric_limits<double>::infinity());
}

namespace {
void golden(const char* name) {
  uint32_t w = 0, h = 0;
  viewSceneDefaultSize(name, w, h);
  GpuOptions o;
  o.validation = true;
  auto img = renderViewScene(name, {}, w, h, {}, o, &library());
  REQUIRE_MESSAGE(img.ok(), (img.ok() ? "" : img.error().message));
  const std::string path = std::string(PQ_TEST_DATA_DIR) + "/views/golden/" + name + ".png";
  auto ref = readPng(path);
  if (!ref) (void)writePng(std::string(name) + ".actual.png", *img);
  REQUIRE_MESSAGE(ref.ok(), (ref.ok() ? "" : ref.error().message));
  ImageDiff d;
  CHECK(pq::ui::test::matchesGolden(name, *img, *ref, true, &d));
}
}  // namespace

// Keys's groove and tuning blocks closed, close up (G-R-O-O-V-E, the bar layer's 8 steps).
TEST_CASE("render: project-patch-groove-closed matches the golden image") { golden("project-patch-groove-closed"); }
// Opened on one layer: 3L 5s over a bar at 2:1.
TEST_CASE("render: project-patch-groove-one matches the golden image") { golden("project-patch-groove-one"); }
// Two layers: that bar layer outside (edited), swung 8ths inside.
TEST_CASE("render: project-patch-groove-two matches the golden image") { golden("project-patch-groove-two"); }
// Mid-play: the hands at beat 3 + an 8th of bar 2, the passed onsets glowing.
TEST_CASE("render: project-patch-groove-playing matches the golden image") { golden("project-patch-groove-playing"); }

TEST_CASE("GL.5 groove block: Ctrl+C on a block copies its track's groove; Ctrl+V on another links it, Ctrl+Shift+V pastes an independent copy (real dispatch)") {
  Ui u;
  u.addSection("Keys", doc::GrooveLayers{mos35(), doc::Groove{}});  // Keys: its own groove (GL.5)
  const doc::GrooveId keysGroove = u.grooveOf("Keys");
  REQUIRE(keysGroove != u.ctx.doc()->masterGroove);
  REQUIRE(u.grooveOf("Pad") == u.ctx.doc()->masterGroove);  // Pad and Mod inherit the Master
  auto over = [&](std::string_view name) {
    u.frame(name);
    const Node& g = u.block(name);
    const Vec2 at = u.dev(g.x + g.w * 0.5f, g.y + g.h * 0.5f);
    u.d.click(at);  // (the canvas takes the keys)
    u.d.move(at);
    u.d.step();
  };
  over("Keys");
  (void)u.d.press("Ctrl+C");
  u.d.step();
  REQUIRE(u.ctx.grooveClipboard() != nullptr);
  CHECK(u.ctx.grooveClipboard()->id == keysGroove);
  // Linked: Pad plays the same groove (one undo step); an edit of it reaches both.
  over("Pad");
  const size_t h0 = u.history();
  (void)u.d.press("Ctrl+V");
  u.d.step();
  CHECK(u.history() == h0 + 1);
  CHECK(u.grooveOf("Pad") == keysGroove);
  CHECK(doc::findTrackPtr(*u.ctx.doc(), u.track("Pad"))->groove == doc::GrooveAssignment::mainGroove(keysGroove));
  CHECK(doc::grooveUsers(*u.ctx.doc(), keysGroove).size() == 2);
  // An independent copy: a new named groove with the same sections, assigned to Mod; editing it leaves Keys'.
  over("Mod");
  const size_t h1 = u.history();
  (void)u.d.press("Ctrl+Shift+V");
  u.d.step();
  CHECK(u.history() == h1 + 1);
  const doc::GrooveId modGroove = u.grooveOf("Mod");
  CHECK(modGroove != keysGroove);
  CHECK(modGroove != u.ctx.doc()->masterGroove);
  CHECK(doc::findGroove(*u.ctx.doc(), modGroove)->sections == doc::findGroove(*u.ctx.doc(), keysGroove)->sections);
  auto e = doc::ops::deleteGrooveSection(*u.ctx.doc(), modGroove, 0);
  REQUIRE(e.ok());
  REQUIRE(u.ctx.store().dispatch(e->command).ok());
  CHECK(u.section("Mod") == nullptr);
  CHECK(u.section("Keys") != nullptr);
  CHECK(u.section("Pad") != nullptr);
}

TEST_CASE("GL.5 groove block: its chip row names the groove and its users; its On switch is the groove's (the Master starts off)") {
  Ui u;
  groove::GrooveCircle& c = u.open("Keys");
  (void)c;
  Face* f = u.face("Keys");
  auto* on = dynamic_cast<Toggle*>(grooveFaceWidget(*f, "groove-on"));
  auto* users = dynamic_cast<Label*>(grooveFaceWidget(*f, "users"));
  REQUIRE(on != nullptr);
  REQUIRE(users != nullptr);
  const size_t n = doc::grooveUsers(*u.ctx.doc(), u.ctx.doc()->masterGroove).size();
  CHECK(users->text() == std::to_string(n) + " tracks");
  CHECK_FALSE(on->on());
  CHECK(on->shownText() == "Off");
  const size_t h0 = u.history();
  u.d.click(u.centreOf("Keys", *on));
  u.d.step();
  CHECK(u.history() == h0 + 1);
  CHECK(doc::masterGrooveOf(*u.ctx.doc())->enabled);
  CHECK(on->on());
  CHECK(on->shownText() == "On");
}

TEST_CASE("groove automation (GL.7): right-click Hardness on the circle's controls → Show Automation; a click on the lane creates it") {
  Ui u;
  u.addSection("Keys", doc::GrooveLayers{mos35(), doc::Groove{}});
  const doc::TrackId keys = u.track("Keys");
  const doc::GrooveId g = u.grooveOf("Keys");
  u.ctx.setGrooveLayer(g, doc::GrooveLayer::Bar);
  u.open("Keys");
  Face* f = u.face("Keys");
  REQUIRE(f != nullptr);
  Widget* hardness = grooveFaceWidget(*f, "hardness");
  REQUIRE(hardness != nullptr);
  const size_t h0 = u.history();
  u.d.click(u.centreOf("Keys", *hardness), mod::kNone, PointerButton::Right);
  u.d.step();
  Menu* m = nullptr;
  for (size_t i = u.shell->overlay().childCount(); i-- > 0 && m == nullptr;) m = dynamic_cast<Menu*>(&u.shell->overlay().child(i));
  REQUIRE(m != nullptr);
  int32_t show = -1;
  for (size_t i = 0; i < m->items().size(); ++i)
    if (m->items()[i].label == "Show Automation") show = static_cast<int32_t>(i);
  REQUIRE(show >= 0);
  m->choose(show);
  u.d.step();
  CHECK(u.history() == h0);  // showing a lane is view state
  CHECK(doc::trackGroove(*u.ctx.doc(), keys)->sections.front().groove.bar.hardness == doctest::Approx(1.0 / 3.0));
  const doc::ParamRef ref = doc::ParamRef::groove(doc::ParamKind::GrooveHardness, g, doc::GrooveLayer::Bar);
  ArrangementView& a = showArrangement(u);
  const std::vector<doc::ParamRef> shown = a.automation().shownLanes(keys);
  REQUIRE(std::find(shown.begin(), shown.end(), ref) != shown.end());
  CHECK(paramName(*u.ctx.doc(), ref, &library()).find("Bar Hardness") != std::string::npos);
  // The follow lane's dashed line sits at the groove's hardness (2:1); a click on it at bar 2 makes the lane and a point.
  u.d.tree().layoutNow();
  const std::optional<AutomationBand> b = a.automation().band(keys, ref, false);
  REQUIRE(b.has_value());
  CHECK(b->lane == nullptr);
  u.d.click({a.xOfTick(static_cast<double>(kTicksPerWhole)), a.automation().yOfValue(*b, 1.0 / 3.0)});
  u.d.step();
  CHECK(u.history() == h0 + 1);
  const doc::AutomationLane* lane = findAutomationLane(*u.ctx.doc(), ref).lane;
  REQUIRE(lane != nullptr);
  REQUIRE(lane->points.size() == 1);
  CHECK(lane->points[0].value == doctest::Approx(1.0 / 3.0).epsilon(0.05));
  // The groove compile now samples it: the key carries the lane.
  CHECK(doc::RegionWarps::keyOf(*u.ctx.doc()).lanes.size() == 1);
}

TEST_CASE("groove block (real dispatch): the Mode, the Swing and a new groove are heard as set where a lane of the groove says another value; a curve moves along; one undo step") {
  Ui u;
  const doc::TrackId keys = u.track("Keys");
  const auto automate = [&](doc::ParamKind k, doc::GrooveLayer l, std::vector<doc::Breakpoint> pts) {
    auto lane = std::make_shared<doc::AutomationLane>();
    lane->id = u.ctx.store().ids().lane();
    lane->param = doc::ParamRef::groove(k, u.grooveOf("Keys"), l);
    for (doc::Breakpoint& b : pts) b.id = u.ctx.store().ids().breakpoint();
    lane->points = std::move(pts);
    REQUIRE(u.ctx.store().dispatch(doc::AddAutomationLane{keys, lane}).ok());
    u.d.step();
  };
  const auto heard = [&](Ticks at) { return doc::grooveLayersAt(u.section("Keys")->groove, doc::grooveLanes(*u.ctx.doc(), u.grooveOf("Keys")), at); };
  constexpr Ticks W = kTicksPerWhole;

  SUBCASE("a point left where no section is") {
    u.addSection("Keys", doc::GrooveLayers{mos35(), doc::Groove{}});  // bars 1 to 8
    automate(doc::ParamKind::GrooveMode, doc::GrooveLayer::Bar, {{20 * W, 5.0f, 0.0f, {}}});
    u.open("Keys");
    auto& ms = u.widget<groove::ModeSlider>("Keys", "mode");
    REQUIRE(heard(2 * W).bar.mos.rotation == 5);
    const size_t h0 = u.history();
    u.d.click(u.notch("Keys", ms, 1));
    u.d.step();
    CHECK(u.history() == h0 + 1);
    CHECK(u.section("Keys")->groove.bar.mos.rotation == 1);
    for (const Ticks t : {Ticks{0}, 2 * W, 8 * W - 1}) CHECK(heard(t).bar.mos.rotation == 1);
    // A drag: heard at every step, one undo step; back where it started: none.
    u.d.down(u.notch("Keys", ms, 1));
    for (int32_t m = 2; m <= 4; ++m) {
      u.d.move(u.notch("Keys", ms, m));
      u.d.step();
      CHECK(heard(2 * W).bar.mos.rotation == m);
    }
    u.d.up(u.notch("Keys", ms, 4));
    u.d.step();
    CHECK(u.history() == h0 + 2);
    CHECK(heard(2 * W).bar.mos.rotation == 4);
    u.d.down(u.notch("Keys", ms, 4));
    for (const int32_t m : {5, 6, 4}) {
      u.d.move(u.notch("Keys", ms, m));
      u.d.step();
    }
    u.d.up(u.notch("Keys", ms, 4));
    u.d.step();
    CHECK(u.history() == h0 + 2);
    CHECK(u.section("Keys")->groove.bar.mos.rotation == 4);
    CHECK(heard(2 * W).bar.mos.rotation == 4);
    // Esc: the lane is as it was, too.
    const auto points = [&] { return doc::grooveLanes(*u.ctx.doc(), u.grooveOf("Keys")).at(0)->points; };
    const std::vector<doc::Breakpoint> before = points();
    u.d.down(u.notch("Keys", ms, 4));
    for (const int32_t m : {5, 6}) {
      u.d.move(u.notch("Keys", ms, m));
      u.d.step();
    }
    CHECK(heard(2 * W).bar.mos.rotation == 6);
    (void)u.d.press("Escape");
    u.d.step();
    u.d.up(u.notch("Keys", ms, 6));
    u.d.step();
    CHECK(points() == before);
    CHECK(heard(2 * W).bar.mos.rotation == 4);
    CHECK(u.history() == h0 + 2);
    REQUIRE(u.ctx.undo());
    REQUIRE(u.ctx.undo());
    CHECK(heard(2 * W).bar.mos.rotation == 5);
  }
  SUBCASE("a curve") {
    u.addSection("Keys", doc::GrooveLayers{mos35(), doc::Groove{}});
    automate(doc::ParamKind::GrooveSwing, doc::GrooveLayer::Bar, {{0, 0.1f, 0.0f, {}}, {4 * W, 0.2f, 0.0f, {}}});
    automate(doc::ParamKind::GrooveHardness, doc::GrooveLayer::Bar, {{0, 0.2f, 0.0f, {}}, {20 * W, 0.6f, 0.0f, {}}});  // (not touched below)
    const auto hardness = [&] {
      for (const doc::AutomationLane* l : doc::grooveLanes(*u.ctx.doc(), u.grooveOf("Keys")))
        if (l->param.kind == doc::ParamKind::GrooveHardness) return l->points;
      return std::vector<doc::Breakpoint>{};
    };
    const std::vector<doc::Breakpoint> kept = hardness();
    REQUIRE(kept.size() == 2);
    u.open("Keys");
    auto& swing = u.widget<Fader>("Keys", "swing");
    const size_t h0 = u.history();
    const Vec2 a = u.onBlock("Keys", midOf(swing.thumbRect()));
    u.d.down(a);
    for (int i = 1; i <= 4; ++i) {
      u.d.move({a.x + 4.0f * static_cast<float>(i), a.y});
      u.d.step();
    }
    u.d.up({a.x + 16.0f, a.y});
    u.d.step();
    const double by = static_cast<double>(u.section("Keys")->groove.bar.swing);
    REQUIRE(by > 0.01);
    REQUIRE(by < 0.75);
    CHECK(u.history() == h0 + 1);
    CHECK(static_cast<double>(heard(0).bar.swing) == doctest::Approx(0.1 + by));
    CHECK(static_cast<double>(heard(4 * W).bar.swing) == doctest::Approx(0.2 + by));
    CHECK(hardness() == kept);
  }
  SUBCASE("a groove created there") {
    (void)groove_test::ownGroove(u.ctx.store(), keys);
    REQUIRE(u.section("Keys") == nullptr);
    automate(doc::ParamKind::GrooveSwing, doc::GrooveLayer::Beat, {{200 * W, 0.5f, 0.0f, {}}});
    u.open("Keys");
    const size_t h0 = u.history();
    u.d.click(u.centreOf("Keys", u.widget<Button>("Keys", "create")));
    u.d.step();
    REQUIRE(u.section("Keys") != nullptr);
    CHECK(u.history() == h0 + 1);
    CHECK(static_cast<double>(heard(W).beat.swing) == doctest::Approx(0.0));
  }
}
