// VS.45 (pq/views/panel/item_strip.h): the EQ's bands as a strip of columns that folds, through the widgets' own event dispatch:
//   a node pressed on the display brings its band's column, and the same press goes on as the node's drag
//   the fold's click is an edit of the panel (undone as one); open, no more columns than fit "widest"; the bar and its wheel go on
//   a column that is not shown has no element, and a cable into one of its controls ends at the band's node
//   a column that goes ends what its controls have under way (a wheel run, a type-in)
//   the circuit's block, the Device view's frame and an embed are as wide as what they show
//   Fold Bands in the menu of a block, in both: every selected EQ, one from an old song too
#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <memory>
#include <optional>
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
#include "pq/ui/controls.h"
#include "pq/ui/overlay.h"
#include "pq/ui/test_driver.h"
#include "pq/views/device_chain/device_chain.h"
#include "pq/views/fake_transport.h"
#include "pq/views/panel/group_panel_face.h"
#include "pq/views/project_patch/project_patch_view.h"
#include "pq/views/shell/shell.h"
#include "pq/views/view_context.h"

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

doc::ops::Edit run(doc::DocumentStore& st, const doc::ops::EditResult& e) {
  REQUIRE_MESSAGE(e.ok(), (e.ok() ? std::string() : e.error().message));
  REQUIRE(st.dispatch(e->command).ok());
  return *e;
}

// Chain A of `eq` with `n` bands, all Bells beyond the plain EQ's four, from left to right.
void addBands(doc::DocumentStore& st, doc::DeviceId eq, size_t n) {
  for (size_t have = doc::eqInfo(*st.current(), eq)->bands[0].size(); have < n; ++have)
    run(st, doc::ops::addBand(*st.current(), st.ids(), eq, 0, 4, 60.0 * std::pow(1.2, static_cast<double>(have)), have % 2 == 0 ? 9.0 : -9.0));
}

// The EQ's panel as it was saved before its bands could fold.
void makeOld(doc::DocumentStore& st, doc::DeviceId eq) {
  doc::Panel p = *doc::findDevice(*st.current(), eq).device->panel;
  std::erase_if(p.elements, [](const doc::PanelElement& e) { return e.kind == doc::kItemsKind || e.kind == doc::kItemBarKind; });
  for (doc::PanelElement& e : p.elements)
    std::erase_if(e.style, [](const doc::StyleField& f) { return f.name == doc::kFoldSectionField || f.name == doc::kItemField || f.name == doc::kItemRowField; });
  run(st, doc::ops::setGroupPanel(*st.current(), eq, std::make_shared<const doc::Panel>(std::move(p))));
}

// An EQ of `n` bands as its panel, alone in a window.
struct Alone {
  FakeTransport port;
  ViewContext ctx{port};
  TestDriver d{1400, 520};
  doc::TrackId track;
  doc::DeviceId eq;
  panel::PanelHost* host = nullptr;

  explicit Alone(size_t n) {
    ctx.setDeviceLibrary(&devLib());
    doc::DocumentStore& st = ctx.store();
    track = run(st, doc::ops::createTrack(*st.current(), st.ids(), doc::TrackKind::Audio, {}, "Audio")).tracks.at(0);
    eq = test_blocks::addModule(st, track, "eq");
    addBands(st, eq, n);
    show(eq);
    REQUIRE(d.enableGpu().ok());
    d.step();
  }
  void show(doc::DeviceId group) {
    auto face = std::make_unique<panel::GroupPanelFace>(panel::docPanelSource(ctx, group, false),
                                                        panel::makeDocPanelTarget(ctx, group, [this]() -> Widget* { return host; }));
    host = &d.setRoot<panel::PanelHost>("panel", std::move(face));
    d.tree().layoutNow();
  }
  // The EQ in a group of its own with panel `p`, shown instead of it.
  doc::DeviceId wrap(doc::Panel p) {
    doc::DocumentStore& st = ctx.store();
    const doc::DeviceId outer = run(st, doc::ops::groupInCircuit(st.current(), st.ids(), devLib(), std::vector<doc::DeviceId>{eq})).devices.at(0);
    run(st, doc::ops::setGroupPanel(*st.current(), outer, std::make_shared<const doc::Panel>(std::move(p))));
    show(outer);
    d.step();
    return outer;
  }
  // Its embed at `x`, `y`, `k` times the size it shows.
  doc::PanelElement embed(uint32_t id, float x, float y, float k) {
    const doc::Panel& p = *doc::findDevice(*ctx.doc(), eq).device->panel;
    doc::PanelElement e;
    e.id = id;
    e.kind = std::string(doc::kEmbedKind);
    e.x = x, e.y = y, e.w = doc::shownWidth(p) * k, e.h = p.height * k;
    e.bindings.push_back(doc::panelBinding(eq));
    return e;
  }
  // The `k`-th band that addBands made (a Bell: it has a Gain).
  size_t bell(size_t k) {
    const size_t n = doc::eqInfo(*ctx.doc(), eq)->bands[0].size();
    for (size_t i = 0; i < n; ++i)
      if (std::fabs(std::fabs(units(band(i).gain)) - 9.0) < 0.01 && k-- == 0) return i;
    FAIL("no such band");
    return 0;
  }
  // The middle of the control of value `v` (device px).
  Vec2 control(doc::DeviceId v) {
    const doc::Binding want = doc::controlBinding(v, std::string(doc::kValueParam));
    panel::GroupPanelFace& f = face();
    for (size_t i = 0; i < f.elementCount(); ++i)
      if (const doc::Binding* b = f.element(i).desc().binding(); b != nullptr && *b == want) {
        const Rect r = f.element(i).rect();
        return at({(r.x0 + r.x1) * 0.5f, (r.y0 + r.y1) * 0.5f});
      }
    FAIL("no control");
    return {};
  }
  ~Alone() { d.tree().setRoot(std::make_unique<Widget>()); }
  panel::GroupPanelFace& face() {
    panel::GroupPanelFace& f = *host->panelFace();
    (void)f.sync();
    return f;
  }
  doc::BandInfo band(size_t i) { return doc::eqInfo(*ctx.doc(), eq)->bands[0].at(i); }
  double units(doc::DeviceId v) { return doc::valueBlockUnits(*doc::findDevice(*ctx.doc(), v).device); }
  Vec2 at(Vec2 local) { return host->transform().map(local); }
  Rect rectOf(std::string_view kind) {
    panel::GroupPanelFace& f = face();
    for (size_t i = 0; i < f.elementCount(); ++i)
      if (f.element(i).desc().kind == kind) return f.element(i).rect();
    FAIL("no element " << kind);
    return {};
  }
  void edited() {  // (the app's frames hear of an edit from the store)
    host->notifyChanged();
    d.step();
  }
  void clickFold() {
    const Rect r = rectOf(doc::kItemsKind);
    d.click(at({(r.x0 + r.x1) * 0.5f, (r.y0 + r.y1) * 0.5f}));
    edited();
  }
  // The bands whose Frequency has a control on the face now (its element is there).
  std::vector<size_t> columns() {
    std::vector<size_t> out;
    panel::GroupPanelFace& f = face();
    for (size_t b = 0; b < doc::eqInfo(*ctx.doc(), eq)->bands[0].size(); ++b) {
      const doc::Binding want = doc::controlBinding(band(b).q, std::string(doc::kValueParam));
      bool has = false;
      for (size_t i = 0; i < f.elementCount(); ++i) {
        const std::vector<doc::Binding>& v = f.element(i).desc().bindings;
        has = has || std::find(v.begin(), v.end(), want) != v.end();
      }
      if (has) out.push_back(b);
    }
    return out;
  }
  // Where band `i`'s node is (its Q has no control on the display: while its column is left out, a cable ends there).
  Vec2 node(size_t i) {
    const std::optional<ControlAnchor> a = face().bindingAnchor(doc::controlBinding(band(i).q, std::string(doc::kValueParam)), true);
    REQUIRE(a.has_value());
    return a->at;
  }
};
using V = std::vector<size_t>;

}  // namespace

TEST_CASE("VS.45: with many bands the EQ shows the selected one's controls: a node pressed brings its column, and drags on") {
  Alone a(15);
  const float folded = a.face().worldSize().x;
  CHECK(folded < 640.0f);  // (15 columns: 1458)
  CHECK(a.columns() == V{0});
  const size_t few = a.face().elementCount();
  CHECK(few < 40);  // (not 15 columns of eight and more)

  const Vec2 from = a.node(9);
  const Rect plot = a.rectOf("response");
  CHECK(from.x > plot.x0);
  CHECK(from.x < plot.x1);
  CHECK(from.y > plot.y0);
  CHECK(from.y < plot.y1);
  const double hz = a.units(a.band(9).frequency), db = a.units(a.band(9).gain);
  const size_t cursor = a.ctx.store().history().cursor();
  a.d.move(a.at(from));
  a.d.down(a.at(from));
  a.d.step();
  CHECK(a.columns() == V{9});  // at the press
  CHECK(a.face().dragging());  // … which goes on
  for (int k = 1; k <= 6; ++k) {
    a.d.move(a.at({from.x + 6.0f * static_cast<float>(k), from.y + 2.0f * static_cast<float>(k)}));
    a.d.step();
  }
  a.d.up(a.at({from.x + 36.0f, from.y + 12.0f}));
  a.d.step();
  CHECK(a.units(a.band(9).frequency) > hz * 1.2);
  CHECK(a.units(a.band(9).gain) < db - 1.0);
  CHECK(a.ctx.store().history().cursor() == cursor + 1);
  CHECK(a.columns() == V{9});
  CHECK(a.face().worldSize().x == folded);  // always the same width
  CHECK(a.face().elementCount() == few);
  // The band goes: the one that takes its place shows.
  const doc::DeviceId next = a.band(10).group;
  run(a.ctx.store(), doc::ops::removeBand(*a.ctx.doc(), a.ctx.store().ids(), a.band(9).group));
  a.edited();
  CHECK(a.columns() == V{9});
  CHECK(a.band(9).group == next);
}

TEST_CASE("VS.45: the fold's click shows the columns, as many as fit; it is one undo step; the bar and the wheel move them") {
  Alone a(15);
  const float folded = a.face().worldSize().x;
  const size_t cursor = a.ctx.store().history().cursor();
  a.clickFold();
  CHECK(a.ctx.store().history().cursor() == cursor + 1);
  CHECK(a.columns() == V{0, 1, 2, 3, 4, 5, 6, 7});
  const float open = a.face().worldSize().x;
  CHECK(open > folded + 300.0f);
  CHECK(open < 1100.0f);

  const Rect bar = a.rectOf(doc::kItemBarKind);
  a.d.wheel(a.at({bar.x0 + 20.0f, (bar.y0 + bar.y1) * 0.5f}), -1.0f);
  a.d.step();
  CHECK(a.columns() == V{1, 2, 3, 4, 5, 6, 7, 8});
  a.d.drag(a.at({bar.x0 + 40.0f, (bar.y0 + bar.y1) * 0.5f}), a.at({bar.x1 - 1.0f, (bar.y0 + bar.y1) * 0.5f}));
  a.d.step();
  CHECK(a.columns() == V{7, 8, 9, 10, 11, 12, 13, 14});
  CHECK(a.ctx.store().history().cursor() == cursor + 1);  // looking around is no edit
  // Selecting a band outside the window brings it in.
  a.d.click(a.at(a.node(3)));
  a.d.step();
  CHECK(a.columns() == V{3, 4, 5, 6, 7, 8, 9, 10});

  REQUIRE(a.ctx.store().undo());
  a.edited();
  CHECK(a.columns() == V{3});
  CHECK(a.face().worldSize().x == folded);
  // Folded: a press on the bar takes the band there.
  const Rect small = a.rectOf(doc::kItemBarKind);
  a.d.click(a.at({small.x0 + (small.x1 - small.x0) * 12.5f / 15.0f, (small.y0 + small.y1) * 0.5f}));
  a.d.step();
  CHECK(a.columns() == V{12});
}

TEST_CASE("VS.45: a column that goes ends what its controls have under way: a wheel run is its undo step, what was typed is entered") {
  Alone a(15);
  a.clickFold();
  const auto onBar = [&] {
    const Rect b = a.rectOf(doc::kItemBarKind);
    return a.at({b.x0 + 20.0f, (b.y0 + b.y1) * 0.5f});
  };
  const size_t i = a.bell(0);
  REQUIRE(i < 6);  // (15 bands, 8 columns: the window can start there, and one and two further)
  for (size_t k = 0; k < i; ++k) {
    a.d.wheel(onBar(), -1.0f);
    a.d.step();
  }
  a.d.advance(0.6);
  REQUIRE(a.columns().front() == i);
  doc::DocumentStore& st = a.ctx.store();
  const doc::DeviceId gain = a.band(i).gain, hz = a.band(i + 1).frequency;
  const double db = a.units(gain);
  const size_t cursor = st.history().cursor();
  a.d.wheel(a.control(gain), db > 0.0 ? -1.0f : 1.0f);
  REQUIRE(st.inGesture());  // (a run goes on until 0.4 s after its last notch)
  a.d.wheel(onBar(), -1.0f);
  a.d.step();
  CHECK(a.columns().front() == i + 1);
  CHECK_FALSE(st.inGesture());
  a.d.advance(0.6);
  CHECK_FALSE(st.inGesture());
  CHECK(std::fabs(a.units(gain)) < std::fabs(db));
  CHECK(st.history().cursor() == cursor + 1);
  REQUIRE(st.undo());
  a.edited();
  CHECK(a.units(gain) == doctest::Approx(db));

  a.d.click(a.control(hz));
  a.d.press("5");
  a.d.type("00");
  a.d.wheel(onBar(), -1.0f);
  a.d.step();
  CHECK(a.columns().front() == i + 2);
  CHECK(a.units(hz) == doctest::Approx(500.0).epsilon(0.001));
  CHECK_FALSE(st.inGesture());
}

TEST_CASE("VS.45: embedded, the EQ is as wide as what it shows") {
  Alone a(15);
  const doc::Binding output = doc::controlBinding(doc::eqInfo(*a.ctx.doc(), a.eq)->output, std::string(doc::kValueParam));
  const std::optional<ControlAnchor> own = a.face().bindingAnchor(output, true);
  REQUIRE(own.has_value());
  doc::Panel p;
  p.elements = {a.embed(1, 10.0f, 20.0f, 0.5f)};
  p.width = p.elements[0].w + 20.0f;
  p.height = p.elements[0].h + 40.0f;
  (void)a.wrap(p);
  const std::optional<ControlAnchor> in = a.face().bindingAnchor(output, true);
  REQUIRE(in.has_value());
  CHECK(in->at.x == doctest::Approx(10.0f + 0.5f * own->at.x).epsilon(0.01));  // (at half its size: nothing left empty for the other columns)
  CHECK(in->at.y == doctest::Approx(20.0f + 0.5f * own->at.y).epsilon(0.01));
}

TEST_CASE("VS.45: broken apart onto a panel with a section of its own, the face is as wide as the block that is laid out for it") {
  Alone a(10);
  const size_t two = a.bell(1);
  REQUIRE(two > 0);
  run(a.ctx.store(), doc::ops::setBandDynamic(*a.ctx.doc(), a.ctx.store().ids(), a.band(two).group, true));  // two columns; the one in hand has one
  doc::Panel p;
  p.elements = {a.embed(1, 0.0f, 0.0f, 1.0f)};
  doc::PanelElement f;
  f.id = 2;
  f.kind = std::string(doc::kFoldKind);
  f.x = 4.0f, f.y = p.elements[0].h + 4.0f, f.w = 100.0f, f.h = 16.0f;
  p.elements.push_back(f);
  p.width = p.elements[0].w;
  p.height = f.y + f.h + 20.0f;
  const doc::DeviceId outer = a.wrap(p);
  const uint32_t which[] = {1};
  run(a.ctx.store(), doc::ops::breakApartPanelElements(*a.ctx.doc(), outer, which, nullptr));
  a.edited();
  const doc::Panel& whole = *doc::findDevice(*a.ctx.doc(), outer).device->panel;
  REQUIRE(doc::itemStrip(whole).any());
  const doc::FoldLayout block = panel::viewFoldLayout(whole, nullptr, nullptr);
  REQUIRE(block.folds);
  CHECK(block.width < whole.width - 300.0f);
  CHECK(a.face().worldSize().x == doctest::Approx(block.width));
}

TEST_CASE("EQ.7: a new EQ shows one band beside its display, the one that was clicked, and all of them when the user opens it") {
  Alone a(4);
  CHECK(a.columns() == V{0});
  const float one = a.face().worldSize().x;
  a.d.click(a.at(a.node(2)));
  a.d.step();
  CHECK(a.columns() == V{2});
  CHECK(a.face().worldSize().x == one);
  a.clickFold();
  CHECK(a.columns() == V{0, 1, 2, 3});
  CHECK(a.face().panel() == doc::findDevice(*a.ctx.doc(), a.eq).device->panel);  // no copy: the document's
  CHECK(a.face().worldSize().x > one + 200.0f);
  a.clickFold();
  CHECK(a.columns() == V{2});
  // The panel's editor works on every column.
  a.face().showWhole(true);
  CHECK(a.columns() == V{0, 1, 2, 3});
  CHECK(a.face().panel() == doc::findDevice(*a.ctx.doc(), a.eq).device->panel);
  a.face().showWhole(false);
  CHECK(a.columns() == V{2});
}

TEST_CASE("VS.45: a control of a column that is not shown: a cable ends at its band's node, one of the other chain's at the fold") {
  Alone a(12);
  run(a.ctx.store(), doc::ops::setEqMode(*a.ctx.doc(), a.ctx.store().ids(), a.eq, doc::EqMode::LeftRight));
  a.edited();
  const std::string vp(doc::kValueParam);
  const doc::EqInfo e = *doc::eqInfo(*a.ctx.doc(), a.eq);
  REQUIRE_FALSE(e.bands[1].empty());
  const Rect plot = a.rectOf("response"), fold = a.rectOf(doc::kItemsKind);
  const auto in = [](const Rect& r, Vec2 p) { return p.x >= r.x0 && p.x <= r.x1 && p.y >= r.y0 && p.y <= r.y1; };
  const std::optional<ControlAnchor> hidden = a.face().bindingAnchor(doc::controlBinding(e.bands[0][5].q, vp), true);
  REQUIRE(hidden.has_value());
  CHECK(in(plot, hidden->at));
  const std::optional<ControlAnchor> shown = a.face().bindingAnchor(doc::controlBinding(e.bands[0][0].q, vp), true);
  REQUIRE(shown.has_value());
  CHECK(shown->at.x > plot.x1);  // its knob
  CHECK_FALSE(a.face().bindingAnchor(doc::controlBinding(e.bands[1].back().q, vp), true).has_value());
  const std::optional<ControlAnchor> other = a.face().bindingAnchor(doc::controlBinding(e.bands[1].back().q, vp), false);
  REQUIRE(other.has_value());
  CHECK(in(fold, other->at));
}

TEST_CASE("VS.45: in the Device view the frame follows the fold, and the column a press brings has its modulation ring") {
  FakeTransport port;
  ViewContext ctx{port};
  TestDriver d{2200, 900};
  ctx.setDeviceLibrary(&devLib());
  doc::DocumentStore& st = ctx.store();
  const std::string vp(doc::kValueParam);
  const doc::TrackId track = run(st, doc::ops::createTrack(*st.current(), st.ids(), doc::TrackKind::Audio, {}, "Audio")).tracks.at(0);
  const doc::DeviceId eq = test_blocks::addModule(st, track, "eq");
  addBands(st, eq, 12);
  const doc::BandInfo b = doc::eqInfo(*st.current(), eq)->bands[0].at(9);
  const doc::DeviceId lfo = test_blocks::addModule(st, track, "lfo", doc::ops::kOffPath);
  run(st, doc::ops::connectDepthWire(*st.current(), st.ids(), lfo, std::string(doc::kMainPort), b.q, vp, 0.25));
  ctx.setShelved(kNothingShelved);  // SV.1: the shared code is reached through the Device view
  auto s = Shell::create(d.tree(), ctx);
  REQUIRE_MESSAGE(s.ok(), (s.ok() ? "" : s.error().message));
  const std::unique_ptr<Shell> shell = std::move(*s);
  dynamic_cast<Splitter&>(*d.find("main/body")).setPosition(300.0f);
  ctx.setSelectedTrack(track);
  ctx.setDetailVisible(true);
  ctx.setDetailMode(DetailMode::Device);
  d.tree().layoutNow();
  REQUIRE(d.enableGpu().ok());
  d.advance(0.1);
  DeviceChainView* v = findDeviceChain(*shell);
  REQUIRE(v != nullptr);
  const auto host = [&]() -> panel::PanelHost& {
    d.tree().layoutNow();
    panel::PanelHost* h = v->controlHost(doc::eqInfo(*ctx.doc(), eq)->output, vp);
    REQUIRE(h != nullptr);
    return *h;
  };
  const doc::Binding q = doc::controlBinding(b.q, vp);
  const auto shown = [&] { return host().controlRect(q).has_value(); };
  CHECK_FALSE(shown());
  const std::optional<Vec2> node = host().controlPoint(q);  // (where its cable ends)
  REQUIRE(node.has_value());
  d.click(*node);
  d.advance(0.1);
  REQUIRE(shown());
  const ui::ModulationRing* ring = host().panelFace()->target().modulation(q);
  REQUIRE(ring != nullptr);
  CHECK(ring->active);
  CHECK(ring->hi > ring->lo);

  const int32_t folded = host().rect().w;
  const doc::Panel& p = *doc::findDevice(*st.current(), eq).device->panel;
  run(st, doc::ops::setPanelFold(*st.current(), eq, p.elements[static_cast<size_t>(doc::itemStrip(p).fold)].id, true));
  d.advance(0.1);
  CHECK(host().rect().w > folded + 300);
  REQUIRE(st.undo());
  d.advance(0.1);
  CHECK(host().rect().w == folded);
  d.tree().setRoot(std::make_unique<Widget>());
}

TEST_CASE("VS.45: a block in the circuit is as wide as the face it shows") {
  FakeTransport port;
  ViewContext ctx{port};
  TestDriver d{1600, 900};
  ctx.setDeviceLibrary(&devLib());
  doc::DocumentStore& st = ctx.store();
  const doc::TrackId track = run(st, doc::ops::createTrack(*st.current(), st.ids(), doc::TrackKind::Audio, {}, "Audio")).tracks.at(0);
  const doc::DeviceId eq = test_blocks::addModule(st, track, "eq");
  auto s = Shell::create(d.tree(), ctx);
  REQUIRE_MESSAGE(s.ok(), (s.ok() ? "" : s.error().message));
  const std::unique_ptr<Shell> shell = std::move(*s);
  d.tree().layoutNow();
  ProjectPatchView* v = findProjectPatch(*shell);
  REQUIRE(v != nullptr);
  v->setPushAnimated(false);
  v->setShown(true, false);
  d.tree().layoutNow();
  const auto width = [&] {
    d.tree().layoutNow();
    d.step();
    const uint32_t n = v->patch().nodeOf(eq);
    REQUIRE(n != kNone);
    Face* f = v->canvas().panelOn(v->scene().sceneNode[n]);
    REQUIRE(f != nullptr);
    auto* g = dynamic_cast<panel::GroupPanelFace*>(f);
    REQUIRE(g != nullptr);
    (void)g->sync();
    CHECK(std::fabs(g->worldSize().x - v->patch().nodes[n].w) < 4.5f);  // (the model rounds up to its grid)
    return v->patch().nodes[n].w;
  };
  const float plain = width();
  addBands(st, eq, 30);
  const float many = width();
  CHECK(many == plain);  // EQ.7
  // A jack the user put right of the columns: its pin is on it, not where it would be with all of them.
  doc::PanelElement jack;
  jack.kind = "jack";
  jack.x = doc::findDevice(*st.current(), eq).device->panel->width + 2.0f, jack.y = 30.0f, jack.w = 14.0f, jack.h = 14.0f;
  jack.bindings.push_back(doc::inputBinding(eq));
  run(st, doc::ops::addPanelElements(*st.current(), eq, {jack}));
  const float with = width();
  CHECK(with > plain);
  CHECK(with < plain + 40.0f);
  const Node& node = v->patch().nodes[v->patch().nodeOf(eq)];
  const auto pin = std::find_if(node.inputs.begin(), node.inputs.end(), [](const Port& q) { return q.jack; });
  REQUIRE(pin != node.inputs.end());
  CHECK(pin->jx < with);
  CHECK(pin->jx > with - 30.0f);
  const doc::Panel& p = *doc::findDevice(*st.current(), eq).device->panel;
  run(st, doc::ops::setPanelFold(*st.current(), eq, p.elements[static_cast<size_t>(doc::itemStrip(p).fold)].id, true));
  const float open = width();
  CHECK(open > with + 300.0f);
  CHECK(open < 1100.0f);
  d.tree().setRoot(std::make_unique<Widget>());
}

TEST_CASE("VS.45: Fold Bands in a block's menu folds every selected EQ, of an old song too, in one step; the circuit's block has it as well") {
  FakeTransport port;
  ViewContext ctx{port};
  TestDriver d{2200, 900};
  ctx.setDeviceLibrary(&devLib());
  doc::DocumentStore& st = ctx.store();
  const doc::TrackId track = run(st, doc::ops::createTrack(*st.current(), st.ids(), doc::TrackKind::Audio, {}, "Audio")).tracks.at(0);
  const doc::DeviceId eqs[] = {test_blocks::addModule(st, track, "eq"), test_blocks::addModule(st, track, "eq")};
  for (const doc::DeviceId e : eqs) {
    addBands(st, e, 12);
    makeOld(st, e);
  }
  ctx.setShelved(kNothingShelved);  // SV.1: the shared code is reached through the Device view
  auto s = Shell::create(d.tree(), ctx);
  REQUIRE_MESSAGE(s.ok(), (s.ok() ? "" : s.error().message));
  const std::unique_ptr<Shell> shell = std::move(*s);
  dynamic_cast<Splitter&>(*d.find("main/body")).setPosition(300.0f);
  ctx.setSelectedTrack(track);
  ctx.setDetailVisible(true);
  ctx.setDetailMode(DetailMode::Device);
  d.tree().layoutNow();
  REQUIRE(d.enableGpu().ok());
  d.advance(0.1);
  const auto menu = [&]() -> Menu* {
    for (size_t i = shell->overlay().childCount(); i-- > 0;)
      if (auto* m = dynamic_cast<Menu*>(&shell->overlay().child(i))) return m;
    return nullptr;
  };
  const auto itemOf = [](const Menu& m, std::string_view label) {
    for (size_t i = 0; i < m.items().size(); ++i)
      if (m.items()[i].label == label) return static_cast<int32_t>(i);
    return -1;
  };
  const auto choose = [&](std::string_view label) {
    Menu* m = menu();
    REQUIRE(m != nullptr);
    const int32_t i = itemOf(*m, label);
    REQUIRE(i >= 0);
    CHECK_FALSE(m->helpFor(i).empty());
    const IRect r = m->itemRect(i);
    d.click({static_cast<float>(r.x) + 0.5f * static_cast<float>(r.w), static_cast<float>(r.y) + 0.5f * static_cast<float>(r.h)});
    d.advance(0.1);
  };
  const auto width = [&](doc::DeviceId e) { return doc::shownWidth(*doc::findDevice(*ctx.doc(), e).device->panel); };

  DeviceChainView* chain = findDeviceChain(*shell);
  REQUIRE(chain != nullptr);
  const float wide = width(eqs[0]);
  CHECK(wide > 1200.0f);
  chain->select(eqs);
  Widget* f = chain->frameOf(eqs[0]);
  REQUIRE(f != nullptr);
  const IRect before = f->rect();
  const size_t cursor = st.history().cursor();
  d.click({static_cast<float>(before.x) + 0.5f * static_cast<float>(before.w), static_cast<float>(before.y + 8)}, mod::kNone, PointerButton::Right);
  choose("Fold Bands");
  CHECK(st.history().cursor() == cursor + 1);
  for (const doc::DeviceId e : eqs) CHECK(width(e) < 640.0f);
  d.tree().layoutNow();
  f = chain->frameOf(eqs[0]);
  REQUIRE(f != nullptr);
  CHECK(f->rect().w < before.w - 300);
  REQUIRE(st.undo());
  d.advance(0.1);
  for (const doc::DeviceId e : eqs) CHECK(width(e) == wide);

  // The circuit: on a block that is not selected, for it alone.
  ProjectPatchView* v = findProjectPatch(*shell);
  REQUIRE(v != nullptr);
  v->setPushAnimated(false);
  v->setShown(true, false);
  d.tree().layoutNow();
  const auto node = [&]() -> const Node& { return v->patch().nodes[v->patch().nodeOf(eqs[1])]; };
  REQUIRE(v->patch().nodeOf(eqs[1]) != kNone);
  circuit::CircuitCanvas::View at;
  at.zoom = 1.0;
  at.x = node().x - 40.0;
  at.y = node().y - 40.0;
  v->canvas().setView(at);
  d.tree().layoutNow();
  d.step();
  for (float y = 2.0f; y < node().h && (menu() == nullptr || itemOf(*menu(), "Fold Bands") < 0); y += 3.0f) {  // (a control there has a menu of its own)
    if (OverlayLayer::of(v->canvas())->top() != nullptr) d.press("Escape");
    d.click(v->canvas().toDevice({node().x + node().w * 0.5f, node().y + y}), mod::kNone, PointerButton::Right);
    d.step();
  }
  choose("Fold Bands");
  CHECK(width(eqs[1]) < 640.0f);
  CHECK(width(eqs[0]) == wide);
  d.tree().layoutNow();
  CHECK(node().w < wide - 300.0f);
  d.tree().setRoot(std::make_unique<Widget>());
}
