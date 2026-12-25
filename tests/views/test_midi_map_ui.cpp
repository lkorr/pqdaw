// MM.1 (ticket 2026-12-16_17-10-24; docs/plans/BR16.md "MM.1"): MIDI Map mode made visible, by real dispatch on the
// shell (the sketch project; a FakeTransport — the controller side is tests/app/test_midi_map.cpp):
//   list      Ctrl+M opens the mapping list with the mode, closes it with the mode
//   canvas    in the mode a click on a block's control in the project patch picks it (the control does not move); SV.1b:
//             Delete removes its mapping (no block), its menu too; a press elsewhere lets go of it
//   mixer     a right-click on a mixer strip's volume: MIDI Learn (learns once, outside the mode)
//   list      a mapping's row: its source and target; Takeover cycles; ✕ removes it — one undo step each

#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "pq/ui/controls.h"
#include "pq/ui/overlay.h"
#include "pq/ui/test_driver.h"
#include "pq/views/fake_transport.h"
#include "pq/views/mixer/mixer.h"
#include "pq/views/mos_wheel/mos_circle.h"
#include "pq/views/mos_wheel/mos_wheel.h"
#include "pq/views/project_patch/project_patch_view.h"
#include "pq/views/shell/shell.h"
#include "pq/views/view_scenes.h"
#include "../../src/views/src/project_patch/internal.h"
#include "views_test_util.h"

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

struct Ui {
  FakeTransport port;
  ViewContext ctx{port};
  TestDriver d{1600, 900};
  std::unique_ptr<Shell> shell;
  Ui() {
    ctx.setDeviceLibrary(&library());
    const pq::Status built = buildSketchProject(ctx.store());
    REQUIRE_MESSAGE(built.ok(), (built.ok() ? std::string() : built.error().message));
    ctx.setShelved(kNothingShelved);  // SV.1: the mixer view's strips are used here
    auto s = Shell::create(d.tree(), ctx);
    REQUIRE_MESSAGE(s.ok(), (s.ok() ? "" : s.error().message));
    shell = std::move(*s);
    REQUIRE(d.enableGpu().ok());
    d.tree().layoutNow();
    d.step();
  }
  ~Ui() { d.tree().setRoot(std::make_unique<Widget>()); }
  doc::TrackId track(std::string_view name) const {
    doc::TrackId id;
    doc::forEachTrack(*ctx.doc(), [&](const doc::Track& t, const doc::Track*) {
      if (!id.valid() && t.name == name) id = t.id;
    });
    REQUIRE(id.valid());
    return id;
  }
  Vec2 mid(const Widget& w) const {
    const IRect r = w.rect();
    return {static_cast<float>(r.x) + 0.5f * static_cast<float>(r.w), static_cast<float>(r.y) + 0.5f * static_cast<float>(r.h)};
  }
  size_t history() const { return ctx.store().history().cursor(); }
  ProjectPatchView& patch() const {
    ProjectPatchView* v = findProjectPatch(*shell);
    REQUIRE(v != nullptr);
    return *v;
  }
  // The circuit shown, and a leaf block's control drawn on it: its binding and where it is.
  std::pair<doc::Binding, Vec2> blockControl() {
    patch().setShown(true, false);
    d.tree().layoutNow();
    d.step();
    ProjectPatchView& v = patch();
    for (const Node& n : v.patch().nodes) {
      if (n.kind != NodeKind::Device) continue;
      std::vector<doc::Binding> cands = v.controlsOf(n.device);
      if (const doc::Device* dev = doc::findDevice(*ctx.doc(), n.device).device; dev != nullptr && dev->hasPanel())
        for (const doc::PanelElement& e : dev->panel->elements)
          for (const doc::Binding& b : e.bindings)
            if (b.kind == doc::BindingKind::Control && b.meta.empty()) cands.push_back(b);
      for (const doc::Binding& b : cands) {
        const std::optional<graph::Point2> w = v.controlWorld(b);
        if (!w) continue;
        const Vec2 p = v.canvas().toDevice(*w);
        if (v.canvas().rect().contains(p) && v.controlAt(p) == b) return {b, p};
      }
    }
    FAIL("no block control on the canvas");
    return {};
  }
};

}  // namespace

TEST_CASE("MM.1 MIDI Map: Ctrl+M turns the mode on and opens the mapping list; again closes it") {
  Ui u;
  CHECK(midiMapList(*u.shell) == nullptr);
  u.d.press("Ctrl+M");
  u.d.step();
  CHECK(u.ctx.midiMapMode());
  CHECK(midiMapList(*u.shell) != nullptr);
  u.d.press("Ctrl+M");
  u.d.step();
  CHECK_FALSE(u.ctx.midiMapMode());
  CHECK(midiMapList(*u.shell) == nullptr);
}

// MM.2: the control bar's MIDI switch (beside MACRO) and Esc.
TEST_CASE("MM.2 the control bar's MIDI switch: a click turns MIDI Map mode on (lit), Ctrl+M off; Esc ends the mode and "
          "cancels a pending MIDI Learn, and otherwise is not taken") {
  Ui u;
  auto* midi = dynamic_cast<Toggle*>(u.d.find("main/control-bar/midi-map"));
  REQUIRE(midi != nullptr);
  CHECK_FALSE(midi->on());
  u.d.click(u.d.center("main/control-bar/midi-map"));
  u.d.step();
  CHECK(u.ctx.midiMapMode());
  CHECK(midi->on());
  CHECK(midiMapList(*u.shell) != nullptr);
  u.d.press("Ctrl+M");
  u.d.step();
  CHECK_FALSE(u.ctx.midiMapMode());
  CHECK_FALSE(midi->on());
  // Esc ends the mode (no learn pending).
  u.d.click(u.d.center("main/control-bar/midi-map"));
  u.d.step();
  REQUIRE(u.ctx.midiMapMode());
  CHECK(u.d.press("Escape") != KeyResult::Unhandled);
  u.d.step();
  CHECK_FALSE(u.ctx.midiMapMode());
  CHECK_FALSE(midi->on());
  CHECK(midiMapList(*u.shell) == nullptr);
  // Esc cancels a one-shot learn (the mode stays off; the transport stops listening).
  const doc::ParamRef pan = doc::ParamRef::track(doc::ParamKind::TrackPan, u.track("Keys"));
  u.ctx.learnOnce(ViewContext::MidiMapTarget{pan, {}});
  REQUIRE(u.ctx.learningOnce());
  CHECK(u.port.midiLearn);
  CHECK(u.d.press("Escape") != KeyResult::Unhandled);
  CHECK_FALSE(u.ctx.learningOnce());
  CHECK_FALSE(u.ctx.midiMapTarget().has_value());
  CHECK_FALSE(u.port.midiLearn);
  CHECK_FALSE(u.ctx.midiMapMode());
  // Neither: Esc is not the mapping's (it goes on as before).
  CHECK(u.d.tree().keyListener() == &u.ctx.computerKeyboard());  // (the mapping keys stood down)
  (void)u.d.press("Escape");
  CHECK_FALSE(u.ctx.midiMapMode());
}

TEST_CASE("MM.1 MIDI Map on the canvas: a click on a block's control picks it (the control does not move)") {
  Ui u;
  const auto [pick, at] = u.blockControl();
  const doc::Snapshot before = u.ctx.doc();
  u.ctx.setMidiMapMode(true);
  u.d.step();
  u.d.click(at);
  u.d.step();
  REQUIRE(u.ctx.midiMapTarget().has_value());
  CHECK(u.ctx.midiMapTarget()->ref == doc::ParamRef::device(pick.device, pick.name));
  CHECK(u.ctx.doc() == before);  // picked, not moved
}

TEST_CASE("SV.1b MIDI Map on the canvas: Delete removes the picked control's mapping and no block; so does the control's menu") {
  Ui u;
  const auto [pick, at] = u.blockControl();
  const doc::ParamRef ref = doc::ParamRef::device(pick.device, pick.name);
  u.patch().canvas().select({}, {});
  u.d.tree().setFocus(&u.patch().canvas());
  u.d.press("Ctrl+M");
  u.d.step();
  REQUIRE(u.ctx.midiMapMode());
  ViewContext::LearnedControl lc;
  lc.port = "Ctl";
  lc.channel = 1;
  lc.source = doc::ControlSourceKind::Cc;
  lc.number = 21;
  lc.value = 64;
  const auto map = [&] {
    u.d.click(at);
    u.d.step();
    REQUIRE(u.ctx.midiMapTarget().has_value());
    REQUIRE(u.ctx.midiLearned(lc));
    REQUIRE(doc::findControlMapping(*u.ctx.doc(), ref) != nullptr);
  };
  const auto blocks = [&] {
    size_t n = 0;
    doc::forEachTrack(*u.ctx.doc(), [&](const doc::Track& t, const doc::Track*) { n += t.devices.size(); });
    return n;
  };
  const size_t all = blocks();
  map();
  size_t h = u.history();
  u.d.press("Delete");
  u.d.step();
  CHECK(doc::findControlMapping(*u.ctx.doc(), ref) == nullptr);
  CHECK(u.history() == h + 1);
  CHECK(blocks() == all);
  // Again: nothing is mapped, and nothing else goes.
  u.d.press("Delete");
  u.d.step();
  CHECK(u.history() == h + 1);
  CHECK(blocks() == all);
  // The control's menu.
  map();
  h = u.history();
  u.d.click(at, mod::kNone, PointerButton::Right);
  u.d.step();
  views::test::clickMenuItem(u.d, u.shell->overlay(), "Remove MIDI Mapping");
  CHECK(doc::findControlMapping(*u.ctx.doc(), ref) == nullptr);
  CHECK(u.history() == h + 1);
  CHECK(blocks() == all);
  // A press beside the blocks lets go of the control.
  u.d.click(at);
  u.d.step();
  REQUIRE(u.ctx.midiMapTarget().has_value());
  const IRect r = u.patch().canvas().rect();
  u.d.click({static_cast<float>(r.x + 30), static_cast<float>(r.bottom() - 20)});
  u.d.step();
  CHECK_FALSE(u.ctx.midiMapTarget().has_value());
}

TEST_CASE("MM.1 MIDI Learn from a mixer strip's volume (right-click), outside MIDI Map mode") {
  Ui u;
  MixerView* mx = findMixer(*u.shell);
  REQUIRE(mx != nullptr);
  mx->setShown(true);
  u.d.tree().layoutNow();
  u.d.step();
  const doc::TrackId keys = u.track("Keys");
  MixerStrip* s = mx->strip(keys);
  REQUIRE(s != nullptr);
  REQUIRE(s->fader() != nullptr);
  u.d.click(u.mid(*s->fader()), mod::kNone, PointerButton::Right);
  u.d.step();
  views::test::clickMenuItem(u.d, u.shell->overlay(), "MIDI Learn");
  CHECK(u.ctx.learningOnce());
  CHECK_FALSE(u.ctx.midiMapMode());
  REQUIRE(u.ctx.midiMapTarget().has_value());
  CHECK(u.ctx.midiMapTarget()->ref == doc::ParamRef::track(doc::ParamKind::TrackVolume, keys));
  CHECK(u.port.midiLearn);
  // The controller answers (the app's feed calls midiLearned): mapped, and the learn ends.
  ViewContext::LearnedControl lc;
  lc.port = "Ctl";
  lc.source = doc::ControlSourceKind::PitchBend;
  REQUIRE(u.ctx.midiLearned(lc));
  CHECK(doc::findControlMapping(*u.ctx.doc(), doc::ParamRef::track(doc::ParamKind::TrackVolume, keys)) != nullptr);
  CHECK_FALSE(u.ctx.learningOnce());
  CHECK_FALSE(u.port.midiLearn);
}

TEST_CASE("MM.1 the mapping list: a row per mapping; Takeover cycles and ✕ removes, one undo step each") {
  Ui u;
  const doc::TrackId keys = u.track("Keys");
  const doc::ParamRef pan = doc::ParamRef::track(doc::ParamKind::TrackPan, keys);
  REQUIRE(u.ctx.store().dispatch(doc::SetControlMapping{doc::controlMappingFor(pan, "", "Ctl", 0, doc::ControlSourceKind::Cc, 21)}).ok());
  u.ctx.setMidiMapMode(true);
  u.d.tree().layoutNow();
  u.d.step();
  u.d.step();
  Widget* list = midiMapList(*u.shell);
  REQUIRE(list != nullptr);
  auto* title = dynamic_cast<Label*>(&list->child(0));
  REQUIRE(title != nullptr);
  CHECK(title->text() == "MIDI Mappings (1)");
  Widget& row = list->child(1);
  auto* src = dynamic_cast<Label*>(&row.child(0));
  auto* target = dynamic_cast<Label*>(&row.child(1));
  REQUIRE(src != nullptr);
  REQUIRE(target != nullptr);
  CHECK(src->text() == "CC 21 \xC2\xB7 Ctl");
  CHECK(target->text().find("Pan") != std::string::npos);
  const size_t h0 = u.history();
  auto* takeover = dynamic_cast<Button*>(&row.child(4));
  REQUIRE(takeover != nullptr);
  CHECK(takeover->text() == "Pickup");
  u.d.click(u.mid(*takeover));
  u.d.step();
  CHECK(u.history() == h0 + 1);
  CHECK(doc::findControlMapping(*u.ctx.doc(), pan)->takeover == doc::ControlTakeover::Scale);
  u.d.step();  // the list rebuilt from the document
  Widget& row2 = list->child(1);
  auto* x = dynamic_cast<Button*>(&row2.child(6));
  REQUIRE(x != nullptr);
  u.d.click(u.mid(*x));
  u.d.step();
  CHECK(u.history() == h0 + 2);
  CHECK(doc::findControlMapping(*u.ctx.doc(), pan) == nullptr);
  u.d.step();
  CHECK(dynamic_cast<Label*>(&list->child(0))->text().rfind("MIDI Mappings \xE2\x80\x94", 0) == 0);
}
