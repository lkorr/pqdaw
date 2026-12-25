#pragma once

// FD.2 / FD.3: what the lane modules' and the Spread's view tests share (tests/views/test_lanes_face.cpp,
// test_spread_face.cpp): an audio track in the shell's project patch view driven by real window events (Ui: Tab, a
// name, Enter places a block; points of a block's face in device px), a golden check, and a module's face alone.
#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <memory>
#include <string>
#include <vector>

#include "../support/blocks.h"
#include "../ui/golden_check.h"
#include "pq/document/devices.h"
#include "pq/document/edit_devices.h"
#include "pq/document/edit_tracks.h"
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


namespace lanes_face_fixture {

using namespace pq;
using namespace pq::ui;
using namespace pq::views;
using namespace pq::views::project_patch;

inline const doc::DeviceLibrary& devLib() {
  static std::unique_ptr<doc::DeviceLibrary> lib = [] {
    auto r = doc::loadDeviceLibrary(std::string(PQ_TEST_DATA_DIR) + "/../stdlib");
    REQUIRE_MESSAGE(r.ok(), (r.ok() ? std::string() : r.error().message));
    return std::move(*r);
  }();
  return *lib;
}

inline void checkImage(const std::string& name, const Image& img) {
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

// An audio track in the shell's project patch view.
struct Ui {
  FakeTransport port;
  ViewContext ctx{port};
  TestDriver d{1600, 900};
  std::unique_ptr<Shell> shell;
  doc::TrackId track;

  // (MD.3: a MIDI track gets the default instrument, Basic Synth, as the app's new tracks do)
  explicit Ui(doc::TrackKind kind = doc::TrackKind::Audio) {
    circuit::clearRecentNodes();
    ctx.setDeviceLibrary(&devLib());
    doc::DocumentStore& st = ctx.store();
    auto e = doc::ops::createTrack(*st.current(), st.ids(), kind, {}, "Lanes");
    REQUIRE(e.ok());
    REQUIRE(st.dispatch(e->command).ok());
    track = e->tracks.at(0);
    ctx.setShelved(kNothingShelved);  // SV.1: the pictures have the status bar's Device button
    auto s = Shell::create(d.tree(), ctx);
    REQUIRE_MESSAGE(s.ok(), (s.ok() ? "" : s.error().message));
    shell = std::move(*s);
    d.tree().layoutNow();
    view().setPushAnimated(false);
    view().setShown(true, false);
    d.tree().layoutNow();
    view().focusBand(track, false);
    d.tree().layoutNow();
    frame();
    d.tree().setFocus(&view().canvas());
  }
  ~Ui() { d.tree().setRoot(std::make_unique<Widget>()); }
  // Zoom 1 on the track's band, room below and right of it for the blocks placed.
  void frame() {
    view().sync();
    const Band& b = view().patch().bands[view().patch().bandOf(track)];
    circuit::CircuitCanvas::View v;
    v.zoom = 1.0;
    v.x = b.x0 - 40.0f;
    v.y = b.y - 40.0f;
    view().canvas().setView(v);
    d.tree().layoutNow();
    d.step();
  }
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
  // The band's empty canvas: column `col`, row `row` of a grid right of / under its lane.
  graph::Point2 spot(uint32_t col, uint32_t row) const {
    const Band& b = pp().bands[pp().bandOf(track)];
    return {b.x0 + 200.0f + 260.0f * static_cast<float>(col), b.y + 220.0f + 180.0f * static_cast<float>(row)};
  }
  const doc::Wire* wireFromTo(doc::DeviceId from, doc::DeviceId to) const {
    for (const doc::Wire& w : doc::wiresOf(*ctx.doc()))
      if (!w.fromNoteSource() && !w.toMixer() && w.from == from && w.to == to) return &w;
    return nullptr;
  }
  uint8_t edgeLanes(doc::WireId w) const {
    for (const Edge& e : pp().edges)
      if (e.wire == w) return e.lanes;
    FAIL("no edge for the wire");
    return 0;
  }
  // The lane count on the scene wire(s) of document wire `w` (what the canvas draws from).
  uint8_t sceneLanes(doc::WireId w) const {
    const ProjectScene& ps = view().scene();
    for (uint32_t k = 0; k < ps.modelEdge.size(); ++k)
      if (ps.modelEdge[k] != kNone && ps.modelEdge[k] < pp().edges.size() && pp().edges[ps.modelEdge[k]].wire == w)
        return ps.scene->wires[k].style.lanes;
    FAIL("no scene wire for the wire");
    return 0;
  }
};

// The face of block set `set`'s group alone in a plain tree (as Standalone does a panel), at 2×.
inline Image panelImage(const doc::BlockSet& set) {
  FakeTransport port;
  ViewContext ctx{port};
  ctx.setDeviceLibrary(&devLib());
  doc::DocumentStore& st = ctx.store();
  auto t = doc::ops::createTrack(*st.current(), st.ids(), doc::TrackKind::Audio, {}, "Face");
  REQUIRE(t.ok());
  REQUIRE(st.dispatch(t->command).ok());
  auto e = doc::ops::pasteBlocks(*st.current(), st.ids(), t->tracks.at(0), set);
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

}  // namespace lanes_face_fixture
