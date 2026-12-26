// VS.45 (pq/document/item_strip.h): a strip of items on a panel and its fold.
//   itemStrip    the items by row from left to right, the group each is of, the strip's place
//   itemsPanel   whole items of the window only, what is on the strip's right up to it, what ends there shorter; ids and order stay
//   foldLayout   the width a panel shows (the circuit's block, a frame, an embed)
//   the EQ       open with few bands, folded with many; the user's choice is one undo step, saved, and outlives adding a band
//   foldItems    every EQ given in one step, one from a song saved before its bands could fold too
#include <doctest/doctest.h>

#include <algorithm>
#include <memory>
#include <string>
#include <vector>

#include "../support/blocks.h"
#include "pq/document/devices.h"
#include "pq/document/edit_devices.h"
#include "pq/document/edit_modules.h"
#include "pq/document/edit_panels.h"
#include "pq/document/edit_tracks.h"
#include "pq/document/item_strip.h"
#include "pq/document/modules_eq.h"
#include "pq/document/serialize.h"
#include "pq/document/store.h"

using namespace pq::doc;

namespace {

const DeviceLibrary& library() {
  static std::unique_ptr<DeviceLibrary> lib = [] {
    auto r = loadDeviceLibrary(std::string(PQ_TEST_DATA_DIR) + "/../stdlib");
    REQUIRE_MESSAGE(r.ok(), (r.ok() ? std::string() : r.error().message));
    return std::move(*r);
  }();
  return *lib;
}

struct Doc {
  DocumentStore store;
  TrackId track;
  DeviceId eq;
  Doc() {
    track = run(ops::createTrack(*store.current(), store.ids(), TrackKind::Audio, {}, "A")).tracks.at(0);
    eq = test_blocks::addModule(store, track, "eq");
  }
  ops::Edit run(const pq::Result<ops::Edit>& e) {
    REQUIRE_MESSAGE(e.ok(), (e.ok() ? std::string() : e.error().message));
    REQUIRE(store.dispatch(e->command).ok());
    return *e;
  }
  const Panel& panel() const { return *findDevice(*store.current(), eq).device->panel; }
  void bands(size_t n) {  // chain A has `n`
    for (size_t have = eqInfo(*store.current(), eq)->bands[0].size(); have < n; ++have)
      run(ops::addBand(*store.current(), store.ids(), eq, 0, 4, 100.0 + 200.0 * static_cast<double>(have), 0.0));
  }
  uint32_t fold() const { return panel().elements.at(static_cast<size_t>(itemStrip(panel()).fold)).id; }
  float shown() const {
    return foldLayout(panel(), [](const PanelElement& e) { return foldOpenByDefault(e); }).width;
  }
};

PanelElement el(uint32_t id, std::string_view kind, float x, float w, uint32_t section, uint32_t item, uint32_t row = 0) {
  PanelElement e;
  e.id = id;
  e.kind = std::string(kind);
  e.x = x, e.y = 10.0f, e.w = w, e.h = 20.0f;
  if (section != 0) e.setField(styleNumber(std::string(kFoldSectionField), section));
  if (item != 0) e.setField(styleNumber(std::string(kItemField), item));
  if (row != 0) e.setField(styleNumber(std::string(kItemRowField), row));
  return e;
}

// An EQ's panel as it was saved before its bands could fold: no button, no bar, nothing on the columns that says what they are.
Panel fromBefore(Panel p) {
  std::erase_if(p.elements, [](const PanelElement& e) { return e.kind == kItemsKind || e.kind == kItemBarKind; });
  for (PanelElement& e : p.elements)
    std::erase_if(e.style, [](const StyleField& f) { return f.name == kFoldSectionField || f.name == kItemField || f.name == kItemRowField; });
  return p;
}

std::vector<uint32_t> ids(const Panel& p) {
  std::vector<uint32_t> v;
  for (const PanelElement& e : p.elements) v.push_back(e.id);
  return v;
}

}  // namespace

TEST_CASE("VS.45: a strip's items by row, and the panel of a window of them") {
  // Two rows over each other from x = 50 on: 3 items of 40 (one 30 wide) and 2; a plate, the fold on the left, an end on the right.
  Panel p;
  p.width = 200.0f;
  p.height = 60.0f;
  p.elements = {el(1, "shape", 0, 200, 0, 0), el(2, kItemsKind, 5, 40, 0, 0), el(3, "shape", 50, 40, 2, 1),       el(4, "knob", 55, 30, 2, 1),
                el(5, "shape", 90, 30, 2, 2),  el(6, "shape", 130, 40, 2, 3),  el(7, "shape", 50, 40, 2, 11, 1), el(8, "shape", 90, 40, 2, 12, 1),
                el(9, kItemBarKind, 48, 122, 2, 0), el(10, "label", 175, 20, 0, 0), el(11, "slider", 60, 130, 0, 0)};
  p.elements[1].setField(styleNumber(std::string(kItemsWidestField), 84.0));
  const ItemStrip s = itemStrip(p);
  REQUIRE(s.any());
  CHECK(s.fold == 1);
  CHECK(s.x == 48.0f);
  CHECK(s.w == 122.0f);
  REQUIRE(s.rows() == 2);
  REQUIRE(s.row(0).size() == 3);
  REQUIRE(s.row(1).size() == 2);
  CHECK(s.row(2).empty());
  CHECK(s.row(0)[1].x == 90.0f);
  CHECK(s.row(0)[1].w == 30.0f);
  CHECK(s.lead == 2.0f);
  CHECK(s.shown(true) == 84.0f);
  CHECK(s.shown(false) == 44.0f);  // the widest item with the lead on both sides

  // The window from the second item of row 0 and the first of row 1: 84 units hold items 2 and 3, and both of row 1.
  const float from[] = {88.0f, 48.0f};
  const Panel q = itemsPanel(p, s, 84.0f, from);
  CHECK(ids(q) == std::vector<uint32_t>{1, 2, 5, 6, 7, 8, 9, 10, 11});
  CHECK(q.width == 162.0f);
  CHECK(q.find(1)->w == 162.0f);   // the plate
  CHECK(q.find(2)->x == 5.0f);
  CHECK(q.find(5)->x == 50.0f);    // the window's first where the first of all stands
  CHECK(q.find(6)->x == 90.0f);
  CHECK(q.find(7)->x == 50.0f);
  CHECK(q.find(9)->w == 84.0f);    // the bar
  CHECK(q.find(10)->x == 137.0f);  // it keeps its distance to the right edge
  CHECK(q.find(10)->w == 20.0f);
  CHECK(q.find(11)->x == 22.0f);   // (an element that starts in the strip's span and is not the strip's: moved with the right edge)
  CHECK(s.beside(150.0f, 16.0f, 84.0f).x == 112.0f);  // over the strip, near its right end: it keeps its distance to the right as well
  CHECK(s.beside(10.0f, 150.0f, 84.0f).w == 112.0f);  // … as the Mix bar does, which ends before the menu on its right
  CHECK(s.beside(80.0f, 60.0f, 84.0f).x == 72.0f);    // what would leave the window on its left ends where the window does
  CHECK(s.beside(60.0f, 20.0f, 84.0f).x == 60.0f);
  CHECK(s.aside(137.0f, 20.0f, 84.0f).x == 175.0f);   // the other way about
  CHECK(s.aside(0.0f, 162.0f, 84.0f).w == 200.0f);
  CHECK(shownWidth(p) == 122.0f);
  p.elements[1].setField(styleNumber("open", 1.0));  // EQ.7: what an EQ of few bands said of itself before
  CHECK(shownWidth(p) == 122.0f);
  p.elements[1].setField(styleNumber(std::string(kFoldChosenField), 1.0));  // only the user opens it
  CHECK(shownWidth(p) == 162.0f);
  CHECK(foldLayout(p, [](const PanelElement&) { return false; }).width == 122.0f);

  Panel none;
  none.width = 70.0f;
  none.elements = {el(1, "shape", 0, 70, 0, 0)};
  CHECK_FALSE(itemStrip(none).any());
  CHECK(shownWidth(none) == 70.0f);
}

TEST_CASE("EQ.7: an EQ shows one band until it is opened, however many it has; its panel never grows without end") {
  Doc d;
  {
    const ItemStrip s = itemStrip(d.panel());
    REQUIRE(s.any());
    CHECK(s.row(0).size() == 4);
    const EqInfo e = *eqInfo(*d.store.current(), d.eq);
    for (size_t k = 0; k < 4; ++k) CHECK(s.row(0)[k].group == e.bands[0][k].group);
  }
  const float folded = d.shown();
  CHECK(folded < 640.0f);
  d.bands(8);
  CHECK(d.shown() == folded);
  const float eight = d.panel().width;
  CHECK(eight > folded + 300.0f);
  d.bands(30);
  CHECK(itemStrip(d.panel()).row(0).size() == 30);
  CHECK(d.shown() == folded);
  d.run(ops::setPanelFold(*d.store.current(), d.eq, d.fold(), true));
  CHECK(d.shown() == eight);   // opened, thirty are no wider than eight
}

TEST_CASE("VS.45: however much of the strip shows, the Mix bar under it ends before its menu, and that at the right edge") {
  Doc d;
  const auto check = [&](const Panel& p, std::vector<float> widths) {
    const Panel whole = withStrip(p, d.eq, eqInfo(*d.store.current(), d.eq)->output);
    const ItemStrip s = itemStrip(whole);
    REQUIRE(s.any());
    for (const float width : widths) {
      CAPTURE(width);
      const Panel q = itemsPanel(whole, s, width, {});
      const PanelElement* mix = q.find(kStripMixId);
      const PanelElement* os = q.find(kStripOsId);
      REQUIRE(mix != nullptr);
      REQUIRE(os != nullptr);
      CHECK(os->x + os->w == q.width - 8.0f);
      CHECK(mix->x == 8.0f);
      CHECK(mix->x + mix->w == os->x - 6.0f);
    }
  };
  d.bands(9);
  check(d.panel(), {itemStrip(d.panel()).shown(true), itemStrip(d.panel()).shown(false)});  // (one column does not fit: the smallest cut)
  d.bands(30);
  check(d.panel(), {itemStrip(d.panel()).shown(true), itemStrip(d.panel()).shown(false), 20.0f});
  // A strip that begins at the panel's left edge, before the bar does.
  Panel p;
  p.width = 206.0f;
  p.height = 60.0f;
  p.elements = {el(1, kItemsKind, 2, 40, 0, 0)};
  for (uint32_t k = 0; k < 5; ++k) p.elements.push_back(el(2 + k, "shape", 2.0f + 40.0f * static_cast<float>(k), 40, 1, k + 1));
  check(p, {160.0f, 120.0f});
}

TEST_CASE("VS.45: whether the strip is folded is one undo step, saved, and stays when a band is added") {
  Doc d;
  d.bands(12);
  const float folded = d.shown();
  const Snapshot before = d.store.current();
  const size_t cursor = d.store.history().cursor();
  d.run(ops::setPanelFold(*d.store.current(), d.eq, d.fold(), true));
  CHECK(d.store.history().cursor() == cursor + 1);
  const float open = d.shown();
  CHECK(open > folded + 300.0f);
  REQUIRE(d.store.undo());
  CHECK(*d.store.current() == *before);
  CHECK(d.shown() == folded);
  REQUIRE(d.store.redo());
  CHECK(d.shown() == open);

  const pq::Result<std::string> text = serializeProject(*d.store.current());
  REQUIRE(text.ok());
  const pq::Result<LoadedProject> back = parseProject(*text);
  REQUIRE_MESSAGE(back.ok(), (back.ok() ? std::string() : back.error().message));
  CHECK(*back->project == *d.store.current());

  d.bands(13);
  CHECK(d.shown() == open);
  // A plain EQ folded by the user stays folded as well.
  Doc e;
  e.run(ops::setPanelFold(*e.store.current(), e.eq, e.fold(), false));
  CHECK(e.shown() == folded);
  e.bands(5);
  CHECK(e.shown() == folded);
}

TEST_CASE("VS.45: an EQ's panel broken apart on its parent's keeps a strip that folds there") {
  Doc d;
  d.bands(10);
  const DeviceId outer = d.run(ops::groupInCircuit(d.store.current(), d.store.ids(), library(), std::vector<DeviceId>{d.eq})).devices.at(0);
  auto p = std::make_shared<Panel>();
  p->width = 400.0f;
  p->height = 200.0f;
  PanelElement em;
  em.id = 3;
  em.kind = std::string(kEmbedKind);
  em.x = 10.0f, em.y = 10.0f, em.w = shownWidth(d.panel()) * 0.5f, em.h = d.panel().height * 0.5f;
  em.bindings.push_back(panelBinding(d.eq));
  p->elements = {el(5, "shape", 0, 400, 0, 0), em, el(4, "label", 340, 40, 0, 0)};  // (its own: a plate, a label right of the EQ)
  d.run(ops::setGroupPanel(*d.store.current(), outer, p));
  const uint32_t which[] = {3};
  d.run(ops::breakApartPanelElements(*d.store.current(), outer, which, nullptr));
  const Panel& q = *findDevice(*d.store.current(), outer).device->panel;
  const ItemStrip s = itemStrip(q);
  REQUIRE(s.any());
  CHECK(s.row(0).size() == 10);
  CHECK(s.row(0)[0].w == doctest::Approx(0.5f * itemStrip(d.panel()).row(0)[0].w));
  CHECK(q.elements[static_cast<size_t>(s.fold)].binding()->device == outer);
  // What is the panel's own stands where it stood: the columns that do not show have room, and a face takes it off again.
  CHECK(q.find(4)->x > 500.0f);
  const Panel face = itemsPanel(q, s, s.shown(false), {});
  CHECK(face.width == doctest::Approx(400.0f));
  CHECK(face.find(4)->x == doctest::Approx(340.0f));
  CHECK(face.find(5)->w == doctest::Approx(400.0f));
  const float folded = shownWidth(q);
  d.run(ops::setPanelFold(*d.store.current(), outer, q.elements[static_cast<size_t>(s.fold)].id, true));
  CHECK(shownWidth(*findDevice(*d.store.current(), outer).device->panel) > folded + 150.0f);
}

TEST_CASE("EQ.7: a saved song's EQ whose bands could not fold yet shows one band when it is read; the rest of its panel stays") {
  Doc d;
  d.bands(20);
  Panel old = fromBefore(d.panel());
  PanelElement mine = el(old.nextId(), "label", 8.0f, 60.0f, 0, 0);  // (the user's own)
  mine.y = 60.0f;
  old.elements.push_back(mine);
  d.run(ops::setGroupPanel(*d.store.current(), d.eq, std::make_shared<const Panel>(old)));
  CHECK(d.shown() > 1700.0f);
  const pq::Result<std::string> text = serializeProject(*d.store.current());
  REQUIRE(text.ok());
  const pq::Result<LoadedProject> back = parseProject(*text);
  REQUIRE_MESSAGE(back.ok(), (back.ok() ? std::string() : back.error().message));
  const Panel& now = *findDevice(*back->project, d.eq).device->panel;
  REQUIRE(itemStrip(now).any());
  CHECK(itemStrip(now).row(0).size() == 20);
  CHECK(shownWidth(now) < 640.0f);
  CHECK(now.find(mine.id) != nullptr);
  // It is laid out once: saved and read again it is the same.
  const pq::Result<std::string> again = serializeProject(*back->project);
  REQUIRE(again.ok());
  const pq::Result<LoadedProject> twice = parseProject(*again);
  REQUIRE(twice.ok());
  CHECK(*twice->project == *back->project);
}

TEST_CASE("VS.45: Fold Bands folds every EQ it is given in one step, and lays out one from an old song first") {
  Doc d;
  d.bands(15);
  const DeviceId second = test_blocks::addModule(d.store, d.track, "eq"), other = test_blocks::addModule(d.store, d.track, "utility");
  d.run(ops::setGroupPanel(*d.store.current(), d.eq, std::make_shared<const Panel>(fromBefore(d.panel()))));
  const auto width = [&](DeviceId g) { return shownWidth(*findDevice(*d.store.current(), g).device->panel); };
  CHECK_FALSE(itemStrip(d.panel()).any());
  const float wide = width(d.eq);
  CHECK(wide > 1400.0f);
  REQUIRE(ops::itemsFold(*d.store.current(), d.eq).has_value());
  CHECK(ops::itemsFold(*d.store.current(), d.eq)->open);
  CHECK(ops::itemsFold(*d.store.current(), d.eq)->title == "Bands");
  CHECK_FALSE(ops::itemsFold(*d.store.current(), other).has_value());

  const Snapshot old = d.store.current();
  const size_t cursor = d.store.history().cursor();
  const DeviceId all[] = {d.eq, other, second};
  const ops::Edit e = d.run(ops::foldItems(*old, all, false));
  CHECK(std::get<Batch>(e.command.v).label == "Fold Bands");
  CHECK(e.devices == std::vector<DeviceId>{d.eq, second});
  CHECK(d.store.history().cursor() == cursor + 1);
  CHECK(itemStrip(d.panel()).row(0).size() == 15);
  CHECK(width(d.eq) < 640.0f);
  CHECK(width(second) == width(d.eq));
  CHECK_FALSE(ops::itemsFold(*d.store.current(), d.eq)->open);
  CHECK(ops::foldItems(*d.store.current(), all, false)->empty());
  d.run(ops::foldItems(*d.store.current(), all, true));
  CHECK(width(d.eq) > 900.0f);
  CHECK(width(d.eq) < 1100.0f);
  REQUIRE(d.store.undo());
  REQUIRE(d.store.undo());
  CHECK(*d.store.current() == *old);
  CHECK(width(d.eq) == wide);
}
