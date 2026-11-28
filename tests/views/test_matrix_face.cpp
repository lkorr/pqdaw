// FD.4 (docs/plans/FD.md "FD.4"): the Matrix in the views.
//   - REAL DISPATCH in the shell's project patch view (window → overlay → widget): Tab on empty canvas, "matrix" typed,
//     Enter places it (one undo step, a closed group drawn as its panel: 8 lanes, one stage); a click on a cell of the N
//     chip runs ops::setLaneCount, on a cell of the Stages chip ops::setMatrixStages (one undo step each; Smear's knob
//     shows while there is a Delays stage); a click on Guard switches it off; a drag on the Mix knob turns it (one undo
//     step); opened, the Matrix shows its stage groups (Mix 1, Delays 1, Mix 2, Guard) as blocks; a cable dragged from
//     Lanes' output onto its input is a lane cable.
//   - GOLDENS: matrix-face (one stage) and matrix-face-stages3 (Smear shown), 2×.
#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <memory>
#include <string>
#include <vector>

#include "../support/blocks.h"
#include "../ui/golden_check.h"
#include "pq/document/devices.h"
#include "pq/document/edit_ops.h"
#include "pq/document/lanes.h"
#include "pq/document/main_path.h"
#include "pq/document/modules.h"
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

// The face's geometry (modules.cpp matrixPanel): the centre of cell `k` of a four-cell chip at (x, y), `w` wide, 14 high.
Vec2 chipCell(float x, float y, float w, uint32_t k) {
  const float cell = (w - 6.0f) / 4.0f;
  return {x + static_cast<float>(k) * (cell + 2.0f) + 0.5f * cell, y + 7.0f};
}
Vec2 lanesCell(uint32_t lanes) { return chipCell(68.0f, 5.0f, 100.0f, lanes == 2 ? 0u : lanes == 4 ? 1u : lanes == 8 ? 2u : 3u); }
Vec2 stagesCell(uint32_t stages) { return chipCell(120.0f, 38.0f, 48.0f, stages - 1); }
constexpr Vec2 kMixKnob{34.0f, 50.0f}, kSmearKnob{88.0f, 50.0f}, kGuard{144.0f, 70.0f};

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
    auto e = doc::ops::createTrack(*st.current(), st.ids(), doc::TrackKind::Audio, {}, "Matrix");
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
  doc::MatrixInfo info(doc::DeviceId g) const {
    const std::optional<doc::MatrixInfo> m = doc::matrixInfo(*ctx.doc(), g);
    REQUIRE(m.has_value());
    return *m;
  }
  double units(doc::DeviceId valueBlock) const { return doc::valueBlockUnits(*doc::findDevice(*ctx.doc(), valueBlock).device); }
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

// The Matrix's face alone in a plain tree (as Standalone does a panel), 2×.
Image faceImage(uint32_t stages) {
  FakeTransport port;
  ViewContext ctx{port};
  ctx.setDeviceLibrary(&devLib());
  doc::DocumentStore& st = ctx.store();
  auto t = doc::ops::createTrack(*st.current(), st.ids(), doc::TrackKind::Audio, {}, "Face");
  REQUIRE(t.ok());
  REQUIRE(st.dispatch(t->command).ok());
  doc::IdSource local;
  doc::MatrixOptions o;
  o.stages = stages;
  o.mix = 0.7;
  auto e = doc::ops::pasteBlocks(*st.current(), st.ids(), t->tracks.at(0), doc::matrixBlocks(local, o));
  REQUIRE(e.ok());
  REQUIRE(st.dispatch(e->command).ok());
  const doc::DeviceId g = e->devices.at(0);
  const doc::Panel* p = doc::findDevice(*ctx.doc(), g).device->panel.get();
  REQUIRE(p != nullptr);
  constexpr float kScale = 2.0f;
  TestDriver d(static_cast<uint32_t>(p->width * kScale), static_cast<uint32_t>(p->height * kScale), kScale);
  panel::PanelHost* host = nullptr;
  auto f = std::make_unique<panel::GroupPanelFace>(panel::docPanelSource(ctx, g),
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

TEST_CASE("matrix: Tab, the name, Enter places it; the N chip, the Stages chip, Guard and the Mix knob — real dispatch") {
  Ui u;
  const doc::DeviceId fan = u.place(u.spot(0, 0), "lanes", "Lanes");
  const doc::DeviceId g = u.place(u.spot(1, 0), "matrix", "Matrix");
  CHECK(circuit::recentNodes().front() == "module:matrix");
  {
    const doc::MatrixInfo m = u.info(g);
    CHECK(m.lanes == doc::kDefaultLaneCount);
    CHECK(m.stages == 1);
    CHECK(m.complete);
    CHECK_FALSE(u.view().groupOpen(g));  // closed: drawn as its panel
    CHECK(u.node(g).groupPanel);
    CHECK(u.units(m.roles.mix) == doctest::Approx(1.0));
    CHECK(u.units(m.roles.guard) == 1.0);
  }

  // The N chip: "4" — one undo step, the Mix stage rebuilt for 4 lanes; the lit cell does nothing; undo restores 8.
  size_t h0 = u.history();
  u.d.click(u.at(g, lanesCell(4)));
  u.settle();
  CHECK(u.info(g).lanes == 4);
  CHECK(u.history() == h0 + 1);
  u.d.click(u.at(g, lanesCell(4)));
  u.settle();
  CHECK(u.history() == h0 + 1);
  REQUIRE(u.ctx.undo());
  u.settle();
  CHECK(u.info(g).lanes == 8);

  // The Stages chip: "3" — one undo step, Delays 1 / Mix 2 / Delays 2 / Mix 3 spliced in; undo restores 1.
  h0 = u.history();
  u.d.click(u.at(g, stagesCell(3)));
  u.settle();
  CHECK(u.info(g).stages == 3);
  CHECK(u.info(g).complete);
  CHECK(u.history() == h0 + 1);
  REQUIRE(u.ctx.undo());
  u.settle();
  CHECK(u.info(g).stages == 1);
  u.d.click(u.at(g, stagesCell(2)));
  u.settle();
  CHECK(u.info(g).stages == 2);
  CHECK(u.history() == h0 + 1);

  // Guard: a click switches it off (a structural switch: one undo step).
  const doc::MatrixInfo m = u.info(g);
  h0 = u.history();
  u.d.click(u.at(g, kGuard));
  u.settle();
  CHECK(u.units(m.roles.guard) == 0.0);
  CHECK(u.history() == h0 + 1);

  // The Mix knob: dragged down it turns down, one undo step for the gesture. Smear's (shown now: two stages) too.
  h0 = u.history();
  const Vec2 mk = u.at(g, kMixKnob);
  u.d.drag(mk, {mk.x, mk.y + 60.0f}, 8);
  u.settle();
  const double mixed = u.units(m.roles.mix);
  CHECK(mixed < 0.95);
  CHECK(mixed >= 0.0);
  CHECK(u.history() == h0 + 1);
  const double smear0 = u.units(m.roles.smear);
  const Vec2 sk = u.at(g, kSmearKnob);
  u.d.drag(sk, {sk.x, sk.y - 40.0f}, 8);
  u.settle();
  CHECK(u.units(m.roles.smear) > smear0);
  CHECK(u.history() == h0 + 2);

  // A cable from Lanes' output onto the Matrix's input: a lane cable of 8.
  bool docked = false;
  const std::optional<Vec2> from = u.view().outputPoint(fan, "y", &docked);
  REQUIRE(from);
  const Node& mn = u.node(g);
  REQUIRE(mn.mainIn >= 0);
  const Vec2 to = u.view().canvas().toDevice(u.view().canvas().portWorld(u.pp().nodeOf(g), static_cast<uint32_t>(mn.mainIn), true));
  h0 = u.history();
  u.d.drag(*from, to, 8);
  u.settle();
  const doc::Wire* cable = nullptr;
  for (const doc::Wire& w : doc::wiresOf(*u.ctx.doc()))
    if (!w.fromNoteSource() && !w.toMixer() && w.from == fan && w.to == g) cable = &w;
  REQUIRE(cable != nullptr);
  CHECK(u.history() == h0 + 1);
  CHECK(doc::laneWidths(*u.ctx.doc()).of(cable->id) == 8);
  CHECK(doc::laneWidths(*u.ctx.doc()).boundOf(g) == 0);

  // Opened, the Matrix shows its chain: the stage groups are blocks of the patch (closed groups themselves).
  u.view().setGroupOpen(g, true);
  u.settle();
  CHECK(u.view().groupOpen(g));
  for (const doc::DeviceId stage : {m.roles.mixStage[0], m.roles.delayStage[0], m.roles.mixStage[1], m.roles.guardGroup}) {
    REQUIRE(u.pp().nodeOf(stage) != kNone);
    CHECK_FALSE(u.view().groupOpen(stage));
  }
}

TEST_CASE("render: the Matrix's face matches its goldens") {
  checkImage("matrix-face", faceImage(1));
  checkImage("matrix-face-stages3", faceImage(3));
}
