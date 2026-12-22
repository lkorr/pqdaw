// MX.19 (docs/plans/MX.md "MX.19"): the Math face's Reset button and the block menu's Reset State, through real
// dispatch — each sends TransportPort::resetDeviceState for the module (the FakeTransport records it), changes no
// document and makes no undo step; the compact face has no button. Golden: math-face-reset (the full face with the
// button in its foot).
#include <doctest/doctest.h>

#include <memory>
#include <string>
#include <vector>

#include "../ui/golden_check.h"
#include "pq/document/devices.h"
#include "pq/document/edit_devices.h"
#include "pq/document/edit_modules.h"
#include "pq/document/edit_tracks.h"
#include "pq/document/modules_math.h"
#include "pq/document/panel.h"
#include "pq/ui/image.h"
#include "pq/ui/overlay.h"
#include "pq/ui/test_driver.h"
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

constexpr std::string_view kFresh = "A * B";
// A MIDI track with a Math module pasted (as the node menu does), its equation `equation`.
doc::DeviceId buildMath(doc::DocumentStore& st, std::string_view equation) {
  auto run = [&](const doc::ops::EditResult& e) {
    REQUIRE_MESSAGE(e.ok(), (e.ok() ? std::string() : e.error().message));
    REQUIRE(st.dispatch(e->command).ok());
    return *e;
  };
  const doc::TrackId track = run(doc::ops::createTrack(*st.current(), st.ids(), doc::TrackKind::Midi, {}, "Math")).tracks.at(0);
  doc::IdSource local;
  doc::MathRoles l;
  // (the module these tests were written on: `A * B` with B typed 1 — MX.24's fresh module is `A`)
  doc::MathOptions o;
  o.equation = kFresh;
  o.values = {{'B', 1.0}};
  const doc::ops::Edit e = run(doc::ops::pasteBlocks(*st.current(), st.ids(), track, doc::mathBlocks(local, o, &l)));
  const doc::DeviceId g = e.devices.at(l.group.value - 1);
  if (equation != kFresh) (void)run(doc::ops::setMathEquation(*st.current(), st.ids(), g, equation));
  return g;
}

const doc::PanelElement* elementOf(const doc::Project& p, doc::DeviceId g, uint32_t id) {
  const doc::Device* d = doc::findDevice(p, g).device;
  REQUIRE(d != nullptr);
  REQUIRE(d->hasPanel());
  for (const doc::PanelElement& e : d->panel->elements)
    if (e.id == id) return &e;
  return nullptr;
}

size_t resets(const FakeTransport& port, doc::DeviceId g) {
  size_t n = 0;
  for (const FakeTransport::Record& r : port.calls)
    n += r.call == FakeTransport::Call::ResetState && r.tick == static_cast<Ticks>(g.value) ? 1u : 0u;
  return n;
}

// The Math module in the shell's project patch view, at zoom 1 on it.
struct MathUi {
  FakeTransport port;
  ViewContext ctx{port};
  TestDriver d{1600, 900};
  std::unique_ptr<Shell> shell;
  doc::DeviceId g;
  explicit MathUi(std::string_view equation = kFresh) {
    ctx.setDeviceLibrary(&devLib());
    g = buildMath(ctx.store(), equation);
    auto s = Shell::create(d.tree(), ctx);
    REQUIRE_MESSAGE(s.ok(), (s.ok() ? "" : s.error().message));
    shell = std::move(*s);
    d.tree().layoutNow();
    view().setPushAnimated(false);
    view().setShown(true, false);
    d.tree().layoutNow();
    const Node& n = node();
    circuit::CircuitCanvas::View v;
    v.zoom = 1.0;
    v.x = n.x - 40.0;
    v.y = n.y - 40.0;
    view().canvas().setView(v);
    d.tree().layoutNow();
    d.step();
    d.tree().setFocus(&view().canvas());
  }
  ~MathUi() { d.tree().setRoot(std::make_unique<Widget>()); }
  ProjectPatchView& view() const {
    ProjectPatchView* v = findProjectPatch(*shell);
    REQUIRE(v != nullptr);
    return *v;
  }
  const Node& node() const {
    const uint32_t n = view().patch().nodeOf(g);
    REQUIRE(n != kNone);
    return view().patch().nodes[n];
  }
  Vec2 at(Vec2 local) const {
    const Node& n = node();
    return view().canvas().toDevice({n.x + local.x * n.scale, n.y + local.y * n.scale});
  }
  size_t history() const { return ctx.store().history().cursor(); }
  Menu* menu() {
    for (size_t i = shell->overlay().childCount(); i-- > 0;)
      if (auto* m = dynamic_cast<Menu*>(&shell->overlay().child(i))) return m;
    return nullptr;
  }
};

}  // namespace

TEST_CASE("MX.19 math face: a click on Reset (real dispatch) sends one reset of the module — no document change, no undo "
          "step; the compact face has no button") {
  MathUi u("A + 0.5 * y[-1]");
  const doc::PanelElement* e = elementOf(*u.ctx.doc(), u.g, doc::kMathResetId);
  REQUIRE(e != nullptr);
  CHECK(e->kind == doc::kResetKind);
  REQUIRE(e->binding(0) != nullptr);
  CHECK(e->binding(0)->device == u.g);
  const doc::Snapshot before = u.ctx.doc();
  const size_t h0 = u.history();
  u.d.click(u.at({e->x + e->w * 0.5f, e->y + e->h - 8.0f}));
  u.d.step();
  CHECK(resets(u.port, u.g) == 1);
  CHECK(u.history() == h0);
  CHECK(u.ctx.doc() == before);
  u.d.click(u.at({e->x + e->w * 0.5f, e->y + e->h - 8.0f}));
  u.d.step();
  CHECK(resets(u.port, u.g) == 2);
  // A module inside a Math module (MX.9: the compact face) has none: it is reset with the one around it, or from its
  // block menu.
  CHECK(doc::mathPanel(*doc::parseMathExpr("A * B"), doc::MathRoles{}, true).elements.size() > 0);
  for (const doc::PanelElement& c : doc::mathPanel(*doc::parseMathExpr("A * B"), doc::MathRoles{}, true).elements)
    CHECK(c.kind != doc::kResetKind);
}

TEST_CASE("MX.19 block menu: Reset State on a Math module (and on any block: a VCA) sends its reset — no undo step") {
  MathUi u("A * B + 1");  // (MX.18b: two operations — the full face, its plate beside the Reset button)
  const size_t h0 = u.history();
  const doc::PanelElement* e = elementOf(*u.ctx.doc(), u.g, doc::kMathResetId);
  REQUIRE(e != nullptr);
  // A right-click on the plate beside the button (no element there) opens the block menu.
  u.d.click(u.at({e->x + e->w + 8.0f, e->y + e->h - 4.0f}), mod::kNone, PointerButton::Right);
  Menu* m = u.menu();
  REQUIRE(m != nullptr);
  int32_t item = -1;
  for (int32_t i = 0; i < static_cast<int32_t>(m->items().size()); ++i)
    if (m->items()[static_cast<size_t>(i)].label == "Reset State") item = i;
  REQUIRE(item >= 0);
  m->choose(item);
  u.d.step();
  CHECK(resets(u.port, u.g) == 1);
  CHECK(u.history() == h0);
}

TEST_CASE("render: math-face-reset (MX.19: the Reset button in the full face's foot, between Tolerance and Out), 1x") {
  FakeTransport port;
  ViewContext ctx{port};
  ctx.setDeviceLibrary(&devLib());
  const doc::DeviceId g = buildMath(ctx.store(), "A == B * 2");  // (Tolerance shown: the whole foot; MX.18b: A == B alone is round)
  const doc::Panel* p = doc::findDevice(*ctx.doc(), g).device->panel.get();
  REQUIRE(p != nullptr);
  TestDriver d(static_cast<uint32_t>(p->width), static_cast<uint32_t>(p->height), 1.0f);
  panel::PanelHost* host = nullptr;
  auto f = std::make_unique<panel::GroupPanelFace>(panel::docPanelSource(ctx, g, false),
                                                   panel::makeDocPanelTarget(ctx, g, [&host]() -> Widget* { return host; }));
  host = &d.setRoot<panel::PanelHost>("panel", std::move(f));
  d.tree().layoutNow();
  REQUIRE(d.enableGpu().ok());
  d.advance(0.05);
  auto img = d.render();
  REQUIRE_MESSAGE(img.ok(), (img.ok() ? "" : img.error().message));
  const std::string name = "math-face-reset-1x";
  auto ref = readPng(std::string(PQ_TEST_DATA_DIR) + "/views/golden/" + name + ".png");
  if (!ref) {
    (void)writePng(name + ".actual.png", *img);
    FAIL_CHECK("no golden " << name << ": wrote " << name << ".actual.png");
  } else {
    ImageDiff diff;
    CHECK(pq::ui::test::matchesGolden(name, *img, *ref, true, &diff));
  }
  d.tree().setRoot(std::make_unique<Widget>());
}
