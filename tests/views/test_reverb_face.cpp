// FD.6 (docs/plans/FD.md "FD.6"): the Reverb in the views.
//   - REAL DISPATCH in the shell's project patch view (window → overlay → widget): Tab on empty canvas, "reverb" typed,
//     Enter places it (one undo step, a closed group drawn as its panel: the Hall, 8 lanes); a click on a cell of the
//     preset chip runs ops::setReverb (one undo step: another inside, the knobs at the preset's values, Mix kept; the lit
//     cell does nothing); a click on a cell of the N chip runs ops::setLaneCount; a drag on each of the six knobs turns
//     it (one undo step a gesture); opened, the Reverb shows its modules (Lanes, Diffusion, Scatter, Phases, Matrix,
//     Merge) as closed blocks.
//   - GOLDEN: reverb-face (the Hall), 2×.
#include <doctest/doctest.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <memory>
#include <string>
#include <vector>

#include "../support/blocks.h"
#include "../ui/golden_check.h"
#include "pq/document/devices.h"
#include "pq/document/edit_devices.h"
#include "pq/document/edit_tracks.h"
#include "pq/document/modules_eq.h"
#include "pq/document/modules_lanes.h"
#include "pq/document/modules_reverb.h"
#include "pq/document/lanes.h"
#include "pq/document/main_path.h"
#include "pq/ui/image.h"
#include "pq/ui/test_driver.h"
#include "pq/views/circuit/node_catalog.h"
#include "pq/views/circuit/node_menu.h"
#include "pq/views/fake_transport.h"
#include "pq/views/panel/element.h"
#include "pq/views/panel/group_panel_face.h"
#include "pq/views/project_patch/project_patch_view.h"
#include "pq/views/shell/shell.h"
#include "views_test_util.h"

using namespace pq;
using namespace pq::ui;
using namespace pq::views;
using namespace pq::views::project_patch;

namespace {

const doc::DeviceLibrary& devLib() {
  static std::unique_ptr<doc::DeviceLibrary> lib = [] {
    auto r = doc::loadDeviceLibrary(std::string(PQ_TEST_DATA_DIR) + "/../stdlib");
    REQUIRE_MESSAGE(r.ok(), (r.ok() ? std::string() : r.error().message));
    return std::move(*r);
  }();
  return *lib;
}

void checkImage(const std::string& name, const Image& img) {
  auto ref = readPng(std::string(PQ_TEST_DATA_DIR) + "/views/golden/" + name + ".png");
  if (!ref) {
    (void)writePng(name + ".actual.png", img);
    FAIL_CHECK("no golden " << name << ": wrote " << name << ".actual.png");
    return;
  }
  ImageDiff d;
  CHECK(pq::ui::test::matchesGolden(name, img, *ref, true, &d));
  MESSAGE(name << ": " << pq::ui::test::describe(d));
}

// The face's geometry (modules.cpp reverbPanel): the centre of cell `k` of an `n`-cell chip at (x, y), `w` wide, 14 high.
Vec2 chipCell(float x, float y, float w, uint32_t n, uint32_t k) {
  const float cell = (w - 2.0f * static_cast<float>(n - 1)) / static_cast<float>(n);
  return {x + static_cast<float>(k) * (cell + 2.0f) + 0.5f * cell, y + 7.0f};
}
Vec2 presetCell(doc::ReverbPreset p) { return chipCell(70.0f, 5.0f, 138.0f, 3, static_cast<uint32_t>(p) - 1u); }
Vec2 lanesChip(int part) { return pq::views::test::laneStepperPart(224.0f, 5.0f, 98.0f, part); }
// Knob `i` (Size, Decay, Damp, Mod, Predelay, Mix).
Vec2 knob(uint32_t i) { return {36.0f + 52.0f * static_cast<float>(i), 50.0f}; }

// An audio track in the shell's project patch view.
struct Ui {
  FakeTransport port;
  ViewContext ctx{port};
  TestDriver d{1600, 900};
  std::unique_ptr<Shell> shell;
  doc::TrackId track;

  Ui() {
    circuit::clearRecentNodes();
    ctx.setDeviceLibrary(&devLib());
    doc::DocumentStore& st = ctx.store();
    auto e = doc::ops::createTrack(*st.current(), st.ids(), doc::TrackKind::Audio, {}, "Reverb");
    REQUIRE(e.ok());
    REQUIRE(st.dispatch(e->command).ok());
    track = e->tracks.at(0);
    auto s = Shell::create(d.tree(), ctx);
    REQUIRE_MESSAGE(s.ok(), (s.ok() ? "" : s.error().message));
    shell = std::move(*s);
    d.tree().layoutNow();
    view().setPushAnimated(false);
    view().setShown(true, false);
    d.tree().layoutNow();
    view().focusBand(track, false);
    d.tree().layoutNow();
    view().sync();
    const Band& b = view().patch().bands[view().patch().bandOf(track)];
    circuit::CircuitCanvas::View v;
    v.zoom = 1.0;
    v.x = b.x0 - 40.0f;
    v.y = b.y - 40.0f;
    view().canvas().setView(v);
    d.tree().layoutNow();
    d.step();
    d.tree().setFocus(&view().canvas());
  }
  ~Ui() { d.tree().setRoot(std::make_unique<Widget>()); }
  ProjectPatchView& view() const {
    ProjectPatchView* v = findProjectPatch(*shell);
    REQUIRE(v != nullptr);
    return *v;
  }
  const ProjectPatch& pp() const { return view().patch(); }
  size_t history() const { return ctx.store().history().cursor(); }
  const Node& node(doc::DeviceId g) const {
    const uint32_t n = pp().nodeOf(g);
    REQUIRE(n != kNone);
    return pp().nodes[n];
  }
  // A point of block `g`'s face (its panel's units) in device px.
  Vec2 at(doc::DeviceId g, Vec2 local) const {
    const Node& n = node(g);
    return view().canvas().toDevice({n.x + local.x * n.scale, n.y + local.y * n.scale});
  }
  circuit::NodeMenu* menu() const {
    for (size_t i = shell->overlay().childCount(); i-- > 0;)
      if (auto* m = dynamic_cast<circuit::NodeMenu*>(&shell->overlay().child(i))) return m;
    return nullptr;
  }
  doc::DeviceId newest() const {
    doc::DeviceId best;
    doc::forEachTrack(*ctx.doc(), [&](const doc::Track& t, const doc::Track*) {
      for (const doc::DevicePtr& x : t.devices)
        if (x->id.value > best.value) best = x->id;
    });
    if (const doc::DeviceLoc l = doc::findDevice(*ctx.doc(), best); l.device != nullptr && l.device->group.valid())
      best = doc::outermostGroup(l.track->devices, best);
    return best;
  }
  // Tab at world point `w`, `query` typed, Enter: the block placed (the highlighted entry must be `name`).
  doc::DeviceId place(graph::Point2 w, std::string_view query, std::string_view name) {
    const size_t h0 = history();
    d.move(view().canvas().toDevice(w));
    REQUIRE(d.press("Tab") == KeyResult::Widget);
    d.step();
    REQUIRE(menu() != nullptr);
    d.type(query);
    REQUIRE(menu()->highlightedEntry() != nullptr);
    CHECK(menu()->highlightedEntry()->name == name);
    d.press("Return");
    d.step();
    view().sync();
    CHECK(menu() == nullptr);
    CHECK(history() == h0 + 1);
    d.tree().layoutNow();
    d.step();
    return newest();
  }
  doc::ReverbInfo info(doc::DeviceId g) const {
    const std::optional<doc::ReverbInfo> m = doc::reverbInfo(*ctx.doc(), g);
    REQUIRE(m.has_value());
    return *m;
  }
  double units(doc::DeviceId valueBlock) const { return doc::valueBlockUnits(*doc::findDevice(*ctx.doc(), valueBlock).device); }
  doc::DeviceId inside(doc::DeviceId g, std::string_view name) const {
    for (const doc::Device* x : doc::groupMembers(doc::findDevice(*ctx.doc(), g).track->devices, g))
      if (x->group == g && x->name == name) return x->id;
    return {};
  }
  graph::Point2 spot(uint32_t col, uint32_t row) const {
    const Band& b = pp().bands[pp().bandOf(track)];
    return {b.x0 + 200.0f + 300.0f * static_cast<float>(col), b.y + 220.0f + 200.0f * static_cast<float>(row)};
  }
  void settle() {
    d.step();
    view().sync();
    d.tree().layoutNow();
    d.step();
  }
};

// The Reverb's face alone in a plain tree (as Standalone does a panel), 2×.
Image faceImage() {
  FakeTransport port;
  ViewContext ctx{port};
  ctx.setDeviceLibrary(&devLib());
  doc::DocumentStore& st = ctx.store();
  auto t = doc::ops::createTrack(*st.current(), st.ids(), doc::TrackKind::Audio, {}, "Face");
  REQUIRE(t.ok());
  REQUIRE(st.dispatch(t->command).ok());
  doc::IdSource local;
  auto e = doc::ops::pasteBlocks(*st.current(), st.ids(), t->tracks.at(0), doc::reverbBlocks(local));
  REQUIRE(e.ok());
  REQUIRE(st.dispatch(e->command).ok());
  const doc::DeviceId g = e->devices.at(0);
  const doc::Panel* p = doc::findDevice(*ctx.doc(), g).device->panel.get();
  REQUIRE(p != nullptr);
  constexpr float kScale = 2.0f;
  TestDriver d(static_cast<uint32_t>(p->width * kScale), static_cast<uint32_t>(p->height * kScale), kScale);
  panel::PanelHost* host = nullptr;
  auto f = std::make_unique<panel::GroupPanelFace>(panel::docPanelSource(ctx, g, false),
                                                   panel::makeDocPanelTarget(ctx, g, [&host]() -> Widget* { return host; }));
  host = &d.setRoot<panel::PanelHost>("panel", std::move(f));
  d.tree().layoutNow();
  REQUIRE(d.enableGpu().ok());
  d.advance(0.05);
  auto img = d.render();
  REQUIRE_MESSAGE(img.ok(), (img.ok() ? "" : img.error().message));
  Image out = std::move(*img);
  d.tree().setRoot(std::make_unique<Widget>());
  return out;
}

}  // namespace

TEST_CASE("reverb: Tab, the name, Enter places it; the preset chip, the N chip and the six knobs — real dispatch") {
  Ui u;
  const doc::DeviceId g = u.place(u.spot(0, 0), "reverb", "Reverb");
  CHECK(circuit::recentNodes().front() == "module:reverb");
  const doc::ReverbRoles r = u.info(g).roles;
  {
    const doc::ReverbInfo m = u.info(g);
    CHECK(m.preset == doc::ReverbPreset::Hall);
    CHECK(m.lanes == doc::kDefaultLaneCount);
    CHECK(m.complete);
    CHECK_FALSE(u.view().groupOpen(g));  // closed: drawn as its panel
    CHECK(u.node(g).groupPanel);
    CHECK(u.units(r.decay) == doctest::Approx(doc::reverbPreset(doc::ReverbPreset::Hall).decay));
  }

  // The six knobs: a drag up turns each up, one undo step a gesture.
  const doc::DeviceId knobs[] = {r.size, r.decay, r.damp, r.mod, r.predelay, r.mix};
  for (uint32_t i = 0; i < 6; ++i) {
    CAPTURE(i);
    const size_t h0 = u.history();
    const double before = u.units(knobs[i]);
    const Vec2 k = i < 5 ? u.at(g, knob(i)) : u.at(g, {u.node(g).w * 0.3f, u.node(g).h - 0.5f * doc::kStripH});  // (BR21.B: Mix is the strip's)
    u.d.drag(k, i < 5 ? Vec2{k.x, k.y - 30.0f} : Vec2{k.x + 30.0f, k.y}, 8);
    u.settle();
    CHECK(u.units(knobs[i]) > before);
    CHECK(u.history() == h0 + 1);
  }
  const double mix = u.units(r.mix);

  // The preset chip: "Plate" — one undo step, the Plate inside, the five room knobs at its values, Mix kept, the same
  // knob blocks; the lit cell does nothing; undo restores the Hall with the dragged knobs.
  size_t h0 = u.history();
  const double hallSize = u.units(r.size);
  u.d.click(u.at(g, presetCell(doc::ReverbPreset::Plate)));
  u.settle();
  {
    const doc::ReverbInfo m = u.info(g);
    const doc::ReverbPresetValues& pv = doc::reverbPreset(doc::ReverbPreset::Plate);
    CHECK(m.preset == doc::ReverbPreset::Plate);
    CHECK(m.complete);
    CHECK(m.roles.size == r.size);
    CHECK(m.roles.mix == r.mix);
    CHECK(u.units(r.size) == doctest::Approx(pv.size));
    CHECK(u.units(r.decay) == doctest::Approx(pv.decay));
    CHECK(u.units(r.damp) == doctest::Approx(pv.damp));
    CHECK(u.units(r.mix) == doctest::Approx(mix));
    CHECK(u.history() == h0 + 1);
    const doc::DeviceId diffusion = u.inside(g, "Diffusion");
    REQUIRE(diffusion.valid());
    const std::optional<doc::MatrixInfo> dm = doc::matrixInfo(*u.ctx.doc(), diffusion);
    REQUIRE(dm.has_value());
    CHECK(u.units(dm->roles.smear) == doctest::Approx(doc::reverbMatrixSmear(pv.diffusionSmear, m.lanes)));
  }
  u.d.click(u.at(g, presetCell(doc::ReverbPreset::Plate)));
  u.settle();
  CHECK(u.history() == h0 + 1);
  REQUIRE(u.ctx.undo());
  u.settle();
  CHECK(u.info(g).preset == doc::ReverbPreset::Hall);
  CHECK(u.units(r.size) == doctest::Approx(hallSize));
  u.d.click(u.at(g, presetCell(doc::ReverbPreset::Room)));
  u.settle();
  CHECK(u.info(g).preset == doc::ReverbPreset::Room);
  CHECK(u.units(r.decay) == doctest::Approx(doc::reverbPreset(doc::ReverbPreset::Room).decay));
  CHECK(u.history() == h0 + 1);

  // The N chip: "16" — one undo step, every module inside at 16 lanes, no knob moved. A knob still turns afterwards.
  h0 = u.history();
  const double decay = u.units(r.decay);
  u.d.click(u.at(g, lanesChip(1)));
  pq::views::test::clickMenuItem(u.d, u.shell->overlay(), "16 lanes");
  u.settle();
  CHECK(u.info(g).lanes == 16);
  CHECK(u.info(g).preset == doc::ReverbPreset::Room);
  CHECK(u.units(r.decay) == doctest::Approx(decay));
  CHECK(u.history() == h0 + 1);
  for (const char* name : {"Lanes", "Diffusion", "Scatter", "Phases", "Matrix", "Merge"}) {
    CAPTURE(name);
    const doc::DeviceId m = u.inside(g, name);
    REQUIRE(m.valid());
    CHECK(doc::findDevice(*u.ctx.doc(), m).device->setting(doc::kLaneCountSetting)->value == 16.0);
  }
  const Vec2 dk = u.at(g, knob(1));
  u.d.drag(dk, {dk.x, dk.y - 20.0f}, 8);
  u.settle();
  CHECK(u.units(r.decay) > decay);
  CHECK(u.history() == h0 + 2);

  // Opened, the Reverb shows its modules as closed blocks of the patch.
  u.view().setGroupOpen(g, true);
  u.settle();
  CHECK(u.view().groupOpen(g));
  for (const char* name : {"Lanes", "Diffusion", "Scatter", "Phases", "Matrix", "Merge"}) {
    CAPTURE(name);
    const doc::DeviceId m = u.inside(g, name);
    REQUIRE(u.pp().nodeOf(m) != kNone);
    CHECK_FALSE(u.view().groupOpen(m));
  }
}

// FD.8 (perf tier: wall-clock). A click on a chip is the edit op, its dispatch and the views' rebuild, all on the UI
// thread: at 16 lanes the preset chip took 7 s and the N chip 12 s (release) — every block of the new inside was added
// by a step that re-checked the track's whole list. Now the inside goes in runs (document apply.cpp "runs").
TEST_CASE("reverb: a click on the preset chip or the N chip at 16 lanes returns within a few frames — real dispatch" *
          doctest::test_suite("perf")) {
  Ui u;
  const doc::DeviceId g = u.place(u.spot(0, 0), "reverb", "Reverb");
  auto click = [&](Vec2 cell, const char* item = nullptr) {
    const size_t h0 = u.history();
    const auto t0 = std::chrono::steady_clock::now();
    u.d.click(u.at(g, cell));
    if (item != nullptr) pq::views::test::clickMenuItem(u.d, u.shell->overlay(), item);
    u.settle();
    const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    CHECK(u.history() == h0 + 1);
    CHECK(u.info(g).complete);
    return ms;
  };
  const double to16 = click(lanesChip(1), "16 lanes");
  CHECK(u.info(g).lanes == 16);
  const double plate = click(presetCell(doc::ReverbPreset::Plate));
  CHECK(u.info(g).preset == doc::ReverbPreset::Plate);
  const double room = click(presetCell(doc::ReverbPreset::Room));
  const double to8 = click(lanesChip(1), "8 lanes");
  MESSAGE("click to settled view: N 8 -> 16 " << to16 << " ms, Hall -> Plate at 16 " << plate << " ms, Plate -> Room " << room
                                             << " ms, N 16 -> 8 " << to8 << " ms");
  for (const double ms : {to16, plate, room, to8}) CHECK(ms < 250.0);
}

TEST_CASE("render: the Reverb's face matches its golden") { checkImage("reverb-face", faceImage()); }
