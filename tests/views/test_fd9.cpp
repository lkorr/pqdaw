// FD.9 (three reports from the release app, 2026-11-28), by real window events (the test driver's pointer and key
// events through the tree to the project patch canvas):
//   - the LANE TABS are a comfortable target at every zoom they are drawn at: a cell of at least 22 px (FD.11), never smaller
//     as the zoom grows, attached to the block's top-left corner; the first, a middle and the last tab clicked by their
//     on-screen centres toggle their lanes (FD.10: a double-click) and select their tabs (a click), at three zoom levels
//   - N is the CABLE's: a click on the N chip of Lanes, of the Matrix or of Merge sets all three (one undo step)
//   - a Matrix of 8 lanes on a plain stereo cable: its cut cable marks the Matrix's input (Port::refused), the block
//     says why on hover, and its menu's "Wrap in Lanes / Merge" puts a Lanes before it and a Merge after it (one step)
//   - a module opens ONLY from its menu's Open Group: a click, a double-click, a drag, keys, zooming in, a double-click
//     on its band, Open in Circuit View leave every module closed; Open Group opens exactly that one
#include <doctest/doctest.h>

#include <algorithm>

#include "lanes_face_fixture.h"
#include "pq/document/commands.h"
#include "pq/ui/overlay.h"
#include "pq/document/edit_devices.h"
#include "pq/document/modules_lanes.h"

using namespace lanes_face_fixture;

namespace {

uint32_t offOf(const Ui& u, doc::DeviceId g) { return doc::laneMaskOff(*doc::findDevice(*u.ctx.doc(), g).device); }
uint32_t countOf(const Ui& u, doc::DeviceId g) {
  const doc::DeviceValue* v = doc::findDevice(*u.ctx.doc(), g).device->setting(doc::kLaneCountSetting);
  return v != nullptr ? static_cast<uint32_t>(v->value) : 0u;
}
void settle(Ui& u) {
  u.d.step();
  u.view().sync();
  u.d.tree().layoutNow();
  u.d.step();
}
doc::WireId cable(Ui& u, doc::DeviceId from, doc::DeviceId to) {
  doc::Wire w;
  w.id = u.ctx.store().ids().wire();
  w.from = from;
  w.to = to;
  REQUIRE(u.ctx.store().dispatch(doc::AddWire{w}).ok());
  return w.id;
}
Rect cellOf(const Ui& u, doc::DeviceId g, uint32_t lane) {
  Rect r{};
  REQUIRE(u.view().canvas().laneTabRect(u.pp().nodeOf(g), lane, r));
  return r;
}
Vec2 centre(const Rect& r) { return {(r.x0 + r.x1) * 0.5f, (r.y0 + r.y1) * 0.5f}; }
Menu* openMenu(const Ui& u) {
  for (size_t i = u.shell->overlay().childCount(); i-- > 0;)
    if (auto* m = dynamic_cast<Menu*>(&u.shell->overlay().child(i))) return m;
  return nullptr;
}
bool hasItem(const Menu& m, std::string_view label) {
  for (const MenuItem& it : m.items())
    if (it.label == label) return true;
  return false;
}
void choose(Ui& u, Menu& m, std::string_view label) {
  for (int32_t i = 0; i < static_cast<int32_t>(m.items().size()); ++i)
    if (m.items()[static_cast<size_t>(i)].label == label) {
      m.choose(i);
      u.d.step();
      return;
    }
  FAIL("no menu item " << std::string(label));
}
// The N chips' cells (modules.cpp laneModulePanel, matrixPanel).
Vec2 smallChip(int part) { return pq::views::test::laneStepperPart(10.0f, 25.0f, 100.0f, part); }   // Lanes, Merge
Vec2 matrixChip(int part) { return pq::views::test::laneStepperPart(46.0f, 5.0f, 58.0f, part); }  // (SL.1: narrower, beside Stereo | Mono)

}  // namespace

TEST_CASE("lane dots: scale with the module (FD.13) — the first, a middle and the last dot by their on-screen centres at three zooms; real dispatch") {
  Ui u;
  const doc::DeviceId fan = u.place(u.spot(0, 0), "lanes", "Lanes");
  const doc::DeviceId tap = u.place(u.spot(1, 0), "delay tap", "Delay Tap");
  const doc::DeviceId merge = u.place(u.spot(2, 0), "merge", "Merge");
  cable(u, fan, tap);
  cable(u, tap, merge);
  settle(u);
  REQUIRE(u.node(tap).maskLanes == 8);
  float lastSide = 0.0f;
  for (const double zoom : {0.75, 1.0, 3.0}) {  // the near level's lowest zoom, the default, zoomed in
    CAPTURE(zoom);
    {
      const Node& n = u.node(tap);
      circuit::CircuitCanvas::View v;
      v.zoom = zoom;
      v.x = n.x - 80.0 / zoom;
      v.y = n.y - 200.0 / zoom;
      u.view().canvas().setView(v);
      settle(u);
    }
    const Node& n = u.node(tap);
    const Vec2 topLeft = u.view().canvas().toDevice({n.x, n.y});
    const Rect c0 = cellOf(u, tap, 0);
    const Rect all = cellOf(u, tap, ProjectCanvas::kAllTab);
    const float side = c0.x1 - c0.x0;
    // FD.13 (replaces FD.9 / FD.11's "never below 22 px"): 22 node units times the zoom tall, as the module's face
    // scales; BR.N: as wide as the module's page shares out (12 … 44 units), larger as the zoom grows.
    const float tall = c0.y1 - c0.y0;
    CHECK(tall == doctest::Approx(std::round(22.0 * zoom)));
    CHECK(side >= std::round(12.0 * zoom));
    CHECK(side <= 2.0 * std::round(22.0 * zoom));
    CHECK(tall >= lastSide);
    lastSide = tall;
    // Attached to the block's top-left corner, above it (on its page's top edge): All first, then the lanes side by
    // side without overlap.
    CHECK(std::fabs(all.x0 - topLeft.x) <= 8.0f * static_cast<float>(zoom));
    CHECK(c0.x0 == all.x1);
    CHECK(c0.y1 == all.y1);
    CHECK(c0.y1 <= topLeft.y);
    CHECK(topLeft.y - c0.y1 <= 8.0f * static_cast<float>(zoom));
    for (uint32_t i = 1; i < 8; ++i) CHECK(cellOf(u, tap, i).x0 == cellOf(u, tap, i - 1).x1);
    // The first, a middle and the last tab, each by its centre (FD.10): a double-click switches that lane off, again
    // on; a click selects its lane tab, a click on All the master page.
    for (const uint32_t lane : {0u, 3u, 7u}) {
      CAPTURE(lane);
      const size_t h0 = u.history();
      u.d.doubleClick(centre(cellOf(u, tap, lane)));
      settle(u);
      CHECK(offOf(u, tap) == (1u << lane));
      CHECK(u.history() == h0 + 1);
      u.d.doubleClick(centre(cellOf(u, tap, lane)));
      settle(u);
      CHECK(offOf(u, tap) == 0);
      u.d.click(centre(cellOf(u, tap, lane)));
      settle(u);
      REQUIRE(u.ctx.laneTab().has_value());
      CHECK(u.ctx.laneTab()->module == tap);
      CHECK(u.ctx.laneTab()->lane == lane);
      u.d.click(centre(all));
      settle(u);
      CHECK_FALSE(u.ctx.laneTab().has_value());
      CHECK(u.history() == h0 + 2);
    }
  }
  CHECK(lastSide >= 60.0f);  // zoomed in it has grown with the module
}

namespace {
// BR22.E: the N chip's list (a click on its count) → `n` lanes.
void pickLanes(Ui& u, doc::DeviceId g, Vec2 chip, uint32_t n) {
  u.d.click(u.at(g, chip));
  pq::views::test::clickMenuItem(u.d, u.shell->overlay(), std::to_string(n) + (n == 1 ? " lane" : " lanes"));
  settle(u);
}
}  // namespace

TEST_CASE("lane count: a click on any N chip of a lane cable sets every module on it — Lanes, Matrix, Merge; one undo step; real dispatch") {
  Ui u;
  const doc::DeviceId fan = u.place(u.spot(0, 0), "lanes", "Lanes");
  const doc::DeviceId tap = u.place(u.spot(1, 0), "delay tap", "Delay Tap");
  const doc::DeviceId matrix = u.place(u.spot(2, 0), "matrix", "Matrix");
  const doc::DeviceId merge = u.place(u.spot(3, 0), "merge", "Merge");
  cable(u, fan, tap);
  cable(u, tap, matrix);
  cable(u, matrix, merge);
  settle(u);
  auto all = [&](uint32_t n) { return countOf(u, fan) == n && countOf(u, matrix) == n && countOf(u, merge) == n; };
  REQUIRE(all(8));
  size_t h0 = u.history();
  pickLanes(u, fan, smallChip(1), 4);  // Lanes' chip
  CHECK(all(4));
  CHECK(u.history() == h0 + 1);
  CHECK(u.node(tap).maskLanes == 4);  // the Tap between them runs 4 lanes: nothing is refused by a count
  pickLanes(u, matrix, matrixChip(1), 16);  // the Matrix's chip
  CHECK(all(16));
  CHECK(u.history() == h0 + 2);
  u.d.click(u.at(merge, smallChip(0)));  // Merge's chip: −
  settle(u);
  CHECK(all(15));
  CHECK(u.history() == h0 + 3);
  CHECK(u.node(tap).maskLanes == 15);
  REQUIRE(u.ctx.undo());
  settle(u);
  CHECK(all(16));
  REQUIRE(u.ctx.undo());
  REQUIRE(u.ctx.undo());
  settle(u);
  CHECK(all(8));
}

// BR.Z2 (user 2026-12-07): this case asserted FD.9's decision — the stereo cable into the Matrix REFUSED ("A stereo signal
// into a module set to 8 lanes …"). The requirement changed: that cable is fanned out to the Matrix's lanes (asserted
// below on the document; tests/app/test_matrix_loop.cpp renders it). What the case still covers: how a refused input
// shows on a closed module (with a refusal that still exists: another lane count), and the block menu's Wrap in Lanes /
// Merge (the Merge is what the Matrix's lanes need before the mixer).
TEST_CASE("matrix on a stereo cable: fanned out (BR.Z2); a refused input shows on the module and says why; Wrap in Lanes / Merge; real dispatch") {
  Ui u;
  const doc::DeviceId tap = u.place(u.spot(0, 0), "delay tap", "Delay Tap");
  const doc::DeviceId matrix = u.place(u.spot(1, 0), "matrix", "Matrix");
  // The track's audio → Delay Tap → Matrix → the mixer: no Lanes, no Merge.
  {
    auto a = doc::ops::insertOnPath(*u.ctx.doc(), u.ctx.store().ids(), tap, 0);
    REQUIRE(a.ok());
    REQUIRE(u.ctx.store().dispatch(a->command).ok());
    auto b = doc::ops::insertOnPath(*u.ctx.doc(), u.ctx.store().ids(), matrix, 1);
    REQUIRE(b.ok());
    REQUIRE(u.ctx.store().dispatch(b->command).ok());
  }
  settle(u);
  const doc::Wire* in = u.wireFromTo(tap, matrix);
  REQUIRE(in != nullptr);
  // The document: the stereo cable is fanned out to the Matrix's 8 lanes — a plain cable, nothing bound.
  {
    const doc::LaneWidths lw = doc::laneWidths(*u.ctx.doc());
    CHECK(lw.fanOf(in->id) == 8);
    CHECK(lw.of(in->id) == 0);
    CHECK(lw.bound.empty());
  }
  // A refusal as the playback link reports one for a module's input (here: as if 4 lanes reached the Matrix of 8).
  const std::string why = "4 lanes into a module set to 8 lanes: set its lane count to 4";
  u.ctx.setWireErrors({{in->id, why}});
  settle(u);
  // On the closed module: its input is marked, and the block says why.
  REQUIRE_FALSE(u.node(matrix).groupOpen);
  REQUIRE_FALSE(u.node(matrix).inputs.empty());
  CHECK(u.node(matrix).inputs[0].refused);
  CHECK_FALSE(u.node(tap).inputs[0].refused);
  u.d.move(u.at(matrix, {4.0f, 4.0f}));
  u.d.step();
  CHECK(std::string(u.view().canvas().info().title) == "Matrix: input not played");
  CHECK(std::string(u.view().canvas().info().body) == why);
  {  // BR21.D: the "!" on its input, hovered through the window, pops the reason up above it
    ProjectCanvas& cv = u.view().canvas();
    std::vector<ProjectCanvas::WarnMark> list;
    cv.warnMarks(list, u.d.tree().scale());
    const ProjectCanvas::WarnMark* mark = nullptr;
    for (const ProjectCanvas::WarnMark& m : list)
      if (m.kind == ProjectCanvas::WarnMark::Kind::Refused) mark = &m;
    REQUIRE(mark != nullptr);
    const ui::IRect box = mark->box;
    const Vec2 c{static_cast<float>(box.x) + 0.5f * static_cast<float>(box.w), static_cast<float>(box.y) + 0.5f * static_cast<float>(box.h)};
    REQUIRE(cv.rect().contains(c));
    u.d.move(c);
    u.d.step();
    ui::OverlayLayer* layer = ui::OverlayLayer::of(cv);
    REQUIRE(layer != nullptr);
    REQUIRE(layer->tooltipVisible());
    std::string flat(layer->tooltipText());
    std::replace(flat.begin(), flat.end(), '\n', ' ');
    CHECK(flat.rfind("Matrix: input not played", 0) == 0);
    CHECK(flat.find(why) != std::string::npos);
    const ui::Widget* tip = layer->find("tooltip");
    REQUIRE(tip != nullptr);
    CHECK(tip->rect().bottom() <= box.y);
    u.d.move(u.at(tap, {4.0f, 4.0f}));
    u.d.step();
    CHECK_FALSE(layer->tooltipVisible());
  }
  // Its menu offers the wrap; the Delay Tap's (no N) does not.
  u.d.click(u.at(tap, {4.0f, 4.0f}), mod::kNone, PointerButton::Right);
  u.d.step();
  REQUIRE(openMenu(u) != nullptr);
  CHECK_FALSE(hasItem(*openMenu(u), "Wrap in Lanes / Merge"));
  u.d.press("Escape");
  u.d.step();
  const size_t h0 = u.history();
  u.d.click(u.at(matrix, {4.0f, 4.0f}), mod::kNone, PointerButton::Right);
  u.d.step();
  Menu* m = openMenu(u);
  REQUIRE(m != nullptr);
  choose(u, *m, "Wrap in Lanes / Merge");
  settle(u);
  CHECK(u.history() == h0 + 1);
  // Delay Tap → Lanes 8 → Matrix → Merge 8 → the mixer.
  doc::DeviceId fan, merge;
  doc::forEachDevice(*u.ctx.doc(), [&](const doc::Device& d, const doc::Track&) {
    if (const auto li = doc::laneModuleInfo(*u.ctx.doc(), d.id)) (li->kind == doc::LaneModule::Lanes ? fan : merge) = d.id;
  });
  REQUIRE(fan.valid());
  REQUIRE(merge.valid());
  CHECK(countOf(u, fan) == 8);
  CHECK(countOf(u, merge) == 8);
  CHECK(u.wireFromTo(tap, fan) != nullptr);
  CHECK(u.wireFromTo(fan, matrix) != nullptr);
  CHECK(u.wireFromTo(matrix, merge) != nullptr);
  CHECK(u.wireFromTo(tap, matrix) == nullptr);
  bool toMixer = false;
  for (const doc::Wire& w : doc::wiresOf(*u.ctx.doc())) toMixer = toMixer || (w.toMixer() && w.from == merge);
  CHECK(toMixer);
  CHECK(doc::laneWidths(*u.ctx.doc()).bound.empty());  // nothing is bound to another width any more
  // Nothing left to wrap: the item is gone.
  u.d.click(u.at(matrix, {4.0f, 4.0f}), mod::kNone, PointerButton::Right);
  u.d.step();
  REQUIRE(openMenu(u) != nullptr);
  CHECK_FALSE(hasItem(*openMenu(u), "Wrap in Lanes / Merge"));
  u.d.press("Escape");
  u.d.step();
  REQUIRE(u.ctx.undo());
  settle(u);
  CHECK(u.wireFromTo(tap, matrix) != nullptr);
}

TEST_CASE("groups open only from their menu: no click, double-click, drag, key, zoom, band double-click or Open in Circuit View opens a module; real dispatch") {
  Ui u;
  const doc::DeviceId a = u.place(u.spot(0, 0), "delay tap", "Delay Tap");
  const doc::DeviceId b = u.place(u.spot(1, 0), "matrix", "Matrix");
  const doc::DeviceId c = u.place(u.spot(2, 0), "lanes", "Lanes");
  settle(u);
  auto opened = [&] { return (u.node(a).groupOpen ? 1 : 0) + (u.node(b).groupOpen ? 1 : 0) + (u.node(c).groupOpen ? 1 : 0); };
  REQUIRE(opened() == 0);
  const circuit::CircuitCanvas::View home = u.view().canvas().view();
  auto back = [&] {
    u.d.advance(0.6);
    u.view().canvas().setView(home);
    settle(u);
  };
  const Vec2 body{4.0f, 4.0f};  // a point of a face that is no control
  // A click, a double-click, a click-drag on the closed module.
  u.d.click(u.at(a, body));
  settle(u);
  CHECK(opened() == 0);
  u.d.doubleClick(u.at(a, body));
  settle(u);
  CHECK(opened() == 0);
  u.d.drag(u.at(a, body), u.at(a, {40.0f, 60.0f}), 8);
  settle(u);
  CHECK(opened() == 0);
  // Keys with the module selected.
  u.d.click(u.at(b, body));
  settle(u);
  for (const char* key : {"Return", "Ctrl+Return", "E", "O", "Right", "Down", "Space", "F"}) {
    CAPTURE(key);
    (void)u.d.press(key);
    settle(u);
    CHECK(opened() == 0);
  }
  back();
  // Zooming all the way in over the module.
  for (int i = 0; i < 40; ++i) (void)u.d.wheel(u.at(b, body), 1.0f, 0.0f, mod::kCtrl);
  settle(u);
  CHECK(opened() == 0);
  back();
  // A double-click on the band's empty space (what used to open EVERY module of the band at once): it frames the band.
  {
    const Band& band = u.pp().bands[u.pp().bandOf(u.track)];
    const Vec2 empty = u.view().canvas().toDevice({band.x1 - 6.0f, band.y + band.h - 4.0f});
    REQUIRE(u.view().canvas().nodeAt(empty) == kNone);
    u.d.doubleClick(empty);
    settle(u);
    CHECK(opened() == 0);
  }
  back();
  // Open in Circuit View: from another view's command, and from the module's own menu.
  REQUIRE(u.ctx.openProjectCircuit(u.track, a));
  settle(u);
  CHECK(opened() == 0);
  REQUIRE(u.ctx.openProjectCircuit(u.track));
  settle(u);
  CHECK(opened() == 0);
  back();
  u.d.click(u.at(c, body), mod::kNone, PointerButton::Right);
  u.d.step();
  REQUIRE(openMenu(u) != nullptr);
  if (hasItem(*openMenu(u), "Open in Circuit View")) choose(u, *openMenu(u), "Open in Circuit View");
  else u.d.press("Escape");
  settle(u);
  CHECK(opened() == 0);
  back();
  // The menu's Open Group: exactly that module.
  u.d.click(u.at(b, body), mod::kNone, PointerButton::Right);
  u.d.step();
  Menu* m = openMenu(u);
  REQUIRE(m != nullptr);
  REQUIRE(hasItem(*m, "Open Group"));
  choose(u, *m, "Open Group");
  settle(u);
  CHECK(u.node(b).groupOpen);
  CHECK(opened() == 1);
  // Framing and fitting leave it open, and the others closed.
  u.view().fitAll(false);
  settle(u);
  u.view().focusBand(u.track, false);
  settle(u);
  CHECK(u.node(b).groupOpen);
  CHECK(opened() == 1);
  // Close Group closes it again.
  {
    const Node& n = u.node(b);
    u.d.click(u.view().canvas().toDevice({n.x + 30.0f, n.y + 6.0f}), mod::kNone, PointerButton::Right);
    u.d.step();
    Menu* cm = openMenu(u);
    REQUIRE(cm != nullptr);
    REQUIRE(hasItem(*cm, "Close Group"));
    choose(u, *cm, "Close Group");
    settle(u);
    CHECK(opened() == 0);
  }
}
