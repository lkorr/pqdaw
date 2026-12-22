// FD.4 (docs/plans/FD.md "FD.4"): the Matrix in the views.
//   - REAL DISPATCH in the shell's project patch view (window → overlay → widget): Tab on empty canvas, "matrix" typed,
//     Enter places it (one undo step, a closed group drawn as its panel: 8 lanes, one stage); a click on a cell of the N
//     chip runs ops::setLaneCount, on a cell of the Stages chip ops::setMatrixStages (one undo step each; Smear's knob
//     shows while there is a Delays stage); a click on Guard switches it off; a drag on the Mix knob turns it (one undo
//     step); opened, the Matrix shows its stage groups (Mix 1, Delays 1, Mix 2, Guard) as blocks; a cable dragged from
//     Lanes' output onto its input is a lane cable.
//   - GOLDENS: matrix-face (one stage) and matrix-face-stages3 (Smear shown), 2×.
//   - LV.2: the ROUTING chevron through real dispatch (the block grows by kMatrixRouteH, never an undo step); the view's
//     weights (MatrixRouteWeights) against doc::matrixMixReference — the reference tests/app/test_matrix.cpp checks
//     against the RENDERED matrix (measureMatrix, N = 2 … 16) — plus identity at Mix 0, a ±1/√N fan at Mix 1, rows
//     orthonormal, and the cache (recomputed only when N or Mix moves); the paint time at 16 lanes × 4 stages; goldens
//     matrix-route-n4 (Mix 0.5, one stage) and matrix-route-n8-stages2 (Mix 1), 2×.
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
#include "pq/document/lanes.h"
#include "pq/document/main_path.h"
#include "pq/ui/draw_list.h"
#include "pq/ui/face_painter.h"
#include "pq/ui/image.h"
#include "pq/ui/theme.h"
#include "pq/ui/test_driver.h"
#include "pq/views/circuit/node_catalog.h"
#include "pq/views/circuit/node_menu.h"
#include "pq/views/fake_transport.h"
#include "pq/views/panel/element.h"
#include "pq/views/panel/group_panel_face.h"
#include "pq/views/panel/matrix_route.h"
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
// (SL.1: the N chip is 58 wide from x = 46, the Stereo | Mono cells 60 wide from x = 108.)
Vec2 lanesCell(uint32_t lanes) { return chipCell(46.0f, 5.0f, 58.0f, lanes == 2 ? 0u : lanes == 4 ? 1u : lanes == 8 ? 2u : 3u); }
Vec2 kindCell(bool stereo) { return {108.0f + (stereo ? 14.5f : 45.5f), 12.0f}; }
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

// The Matrix's face alone (as Standalone does a panel); `route`: its routing view unfolded (the fold's view state).
struct FaceRig {
  FakeTransport port;
  ViewContext ctx{port};
  doc::DeviceId g;
  std::unique_ptr<panel::GroupPanelFace> face;
  panel::PanelHost* host = nullptr;
  FaceRig(const doc::MatrixOptions& o, bool route) {
    ctx.setDeviceLibrary(&devLib());
    doc::DocumentStore& st = ctx.store();
    auto t = doc::ops::createTrack(*st.current(), st.ids(), doc::TrackKind::Audio, {}, "Face");
    REQUIRE(t.ok());
    REQUIRE(st.dispatch(t->command).ok());
    doc::IdSource local;
    auto e = doc::ops::pasteBlocks(*st.current(), st.ids(), t->tracks.at(0), doc::matrixBlocks(local, o));
    REQUIRE(e.ok());
    REQUIRE(st.dispatch(e->command).ok());
    g = e->devices.at(0);
    REQUIRE(doc::findDevice(*ctx.doc(), g).device->panel != nullptr);
    if (route) st.view().panelWindows[g.value].setFoldOpen(doc::kMatrixRouteFoldElement, true);
    face = std::make_unique<panel::GroupPanelFace>(panel::docPanelSource(ctx, g, false),
                                                   panel::makeDocPanelTarget(ctx, g, [this]() -> Widget* { return host; }));
    (void)face->sync();
  }
};

// The face in a plain tree, 2×.
Image faceImage(const doc::MatrixOptions& o, bool route = false) {
  FaceRig r(o, route);
  const Vec2 size = r.face->worldSize();
  CHECK(size.x == doctest::Approx(176.0f));
  CHECK(size.y == doctest::Approx(route ? doc::kMatrixFaceH + doc::kMatrixRouteH : doc::kMatrixFaceH));
  constexpr float kScale = 2.0f;
  TestDriver d(static_cast<uint32_t>(size.x * kScale), static_cast<uint32_t>(size.y * kScale), kScale);
  r.host = &d.setRoot<panel::PanelHost>("panel", std::move(r.face));
  d.tree().layoutNow();
  REQUIRE(d.enableGpu().ok());
  d.advance(0.05);
  auto img = d.render();
  REQUIRE_MESSAGE(img.ok(), (img.ok() ? "" : img.error().message));
  Image out = std::move(*img);
  d.tree().setRoot(std::make_unique<Widget>());
  return out;
}
Image faceImage(uint32_t stages) {
  doc::MatrixOptions o;
  o.stages = stages;
  o.mix = 0.7;
  return faceImage(o);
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

  // SL.1: the Stereo | Mono cells — "Stereo": one undo step for the whole cable (the Lanes before it too), N stays 8,
  // the cable is 16 channels of 8 stereo lanes; the lit cell does nothing; "Mono" brings 8 mono lanes back.
  CHECK_FALSE(u.info(g).stereo);
  h0 = u.history();
  u.d.click(u.at(g, kindCell(true)));
  u.settle();
  CHECK(u.info(g).stereo);
  CHECK(u.info(g).lanes == 8);
  CHECK(u.info(g).complete);
  CHECK(u.history() == h0 + 1);
  {
    const doc::Device* f = doc::findDevice(*u.ctx.doc(), fan).device;
    REQUIRE(f != nullptr);
    CHECK(doc::laneStereoOf(*f));
    const doc::LaneWidths w = doc::laneWidths(*u.ctx.doc());
    CHECK(w.of(cable->id) == 16);
    CHECK(w.shapeOf(cable->id) == doc::LaneShape{8, true});
    CHECK(w.conflicts.empty());
    CHECK(w.boundOf(g) == 0);
  }
  u.d.click(u.at(g, kindCell(true)));
  u.settle();
  CHECK(u.history() == h0 + 1);
  u.d.click(u.at(g, kindCell(false)));
  u.settle();
  CHECK_FALSE(u.info(g).stereo);
  CHECK(u.info(g).lanes == 8);
  CHECK(u.history() == h0 + 2);
  CHECK(doc::laneWidths(*u.ctx.doc()).shapeOf(cable->id) == doc::LaneShape{8, false});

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

// ---- LV.2: the routing view -----------------------------------------------------------------------------------------

TEST_CASE("matrix routing (LV.2, real dispatch): the chevron under Guard unfolds the routing view (the block grows in "
          "place) and folds it again; never an undo step") {
  Ui u;
  const doc::DeviceId g = u.place(u.spot(1, 0), "matrix", "Matrix");
  const Node n0 = u.node(g);  // (the block's height: the face's and the frame's)
  const size_t h0 = u.history();
  const Vec2 chevron{144.0f, doc::kMatrixFaceH - 5.0f};
  u.d.click(u.at(g, chevron));
  u.settle();
  const auto& windows = u.ctx.store().view().panelWindows;
  REQUIRE(windows.count(g.value) == 1);
  CHECK(windows.at(g.value).foldOpen(doc::kMatrixRouteFoldElement) == std::optional<bool>(true));
  CHECK(u.history() == h0);
  const Node n1 = u.node(g);
  CHECK((n1.h - n0.h) / n1.scale == doctest::Approx(doc::kMatrixRouteH));
  CHECK(n1.x == doctest::Approx(n0.x));
  CHECK(n1.y == doctest::Approx(n0.y));
  // The controls above did not move: the Guard toggle still switches Guard.
  const doc::MatrixInfo m = u.info(g);
  u.d.click(u.at(g, kGuard));
  u.settle();
  CHECK(u.units(m.roles.guard) == 0.0);
  CHECK(u.history() == h0 + 1);
  // Folded again: the face as it was.
  u.d.click(u.at(g, chevron));
  u.settle();
  CHECK(windows.at(g.value).foldOpen(doc::kMatrixRouteFoldElement) == std::optional<bool>(false));
  CHECK(u.node(g).h == doctest::Approx(n0.h));
  CHECK(u.history() == h0 + 1);
}

TEST_CASE("matrix routing (LV.2): the drawn weights are the engine's Mix matrix; Mix 0 the identity, Mix 1 the full fan; "
          "computed only when N or Mix changes") {
  // doc::matrixMixReference is what tests/app/test_matrix.cpp compares the RENDERED matrix with (an impulse per lane
  // through the compiled Matrix, N = 2 … 16); the view's weights must be it.
  for (const uint32_t n : {2u, 4u, 8u, 16u}) {
    CAPTURE(n);
    panel::MatrixRouteWeights w;
    for (const double mix : {0.0, 0.3, 0.5, 0.77, 1.0}) {
      CAPTURE(mix);
      CHECK(w.update(n, mix));
      CHECK_FALSE(w.update(n, mix));  // cached
      const std::vector<double> ref = doc::matrixMixReference(n, mix);
      double worst = 0.0;
      for (uint32_t i = 0; i < n; ++i)
        for (uint32_t j = 0; j < n; ++j) worst = std::max(worst, std::abs(w.weight(i, j) - ref[static_cast<size_t>(i) * n + j]));
      CHECK(worst == 0.0);
      // Rows orthonormal (the matrix is a rotation at every Mix).
      for (uint32_t a = 0; a < n; ++a)
        for (uint32_t b = 0; b < n; ++b) {
          double dot = 0.0;
          for (uint32_t j = 0; j < n; ++j) dot += w.weight(a, j) * w.weight(b, j);
          CHECK(dot == doctest::Approx(a == b ? 1.0 : 0.0).epsilon(1e-12));
        }
    }
    CHECK(w.computations() == 5);
    CHECK(w.update(n, 0.0));
    for (uint32_t i = 0; i < n; ++i)
      for (uint32_t j = 0; j < n; ++j) CHECK(w.weight(i, j) == (i == j ? 1.0 : 0.0));  // exactly the identity
    CHECK(w.shownCount() == n);  // straight lines only
    CHECK(w.update(n, 1.0));
    for (uint32_t i = 0; i < n; ++i)
      for (uint32_t j = 0; j < n; ++j) CHECK(std::abs(w.weight(i, j)) == doctest::Approx(1.0 / std::sqrt(static_cast<double>(n))));
    CHECK(w.shownCount() == n * n);  // the full Hadamard fan
  }
  panel::MatrixRouteWeights w;
  CHECK(w.update(4, 0.2));
  CHECK(w.update(8, 0.2));  // N changed: recomputed
  CHECK_FALSE(w.update(8, 0.2));
  CHECK(w.update(8, 7.0));  // clamped to 1
  CHECK(w.mix() == 1.0);
  CHECK_FALSE(w.update(8, 1.0));
}

TEST_CASE("matrix routing (LV.2): paint time of the open face at 16 lanes x 4 stages, Mix 1 (1024 cables)") {
  doc::MatrixOptions o;
  o.lanes = 16;
  o.stages = 4;
  o.mix = 1.0;
  auto th = loadTheme(defaultThemePath());
  REQUIRE(th.ok());
  DrawList dl;
  const auto timed = [&](bool route) {
    FaceRig r(o, route);
    FaceEnv env;
    env.theme = &*th;
    double best = 1e9;
    size_t vertices = 0;
    for (int k = 0; k < 200; ++k) {
      dl.reset(800, 800);
      FacePainter p(dl, {{0.0f, 0.0f}, 2.0f});
      const auto t0 = std::chrono::steady_clock::now();
      r.face->paintLive(p, env);
      best = std::min(best, std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - t0).count());
      vertices = dl.vertices().size();
    }
    return std::pair<double, size_t>{best, vertices};
  };
  const auto [closedUs, closedV] = timed(false);
  const auto [openUs, openV] = timed(true);
  MESSAGE("matrix face paint (best of 200): folded " << closedUs << " us, " << closedV << " vertices; routing open (16 x 4) "
                                                     << openUs << " us, " << openV << " vertices");
  CHECK(openV > closedV);
}

TEST_CASE("render: the Matrix's routing view matches its goldens") {
  {
    doc::MatrixOptions o;
    o.lanes = 4;
    o.stages = 1;
    o.mix = 0.5;
    checkImage("matrix-route-n4", faceImage(o, true));
  }
  {
    doc::MatrixOptions o;
    o.lanes = 8;
    o.stages = 2;
    o.mix = 1.0;
    checkImage("matrix-route-n8-stages2", faceImage(o, true));
  }
}
