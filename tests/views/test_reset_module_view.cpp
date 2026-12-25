// RD.1 (docs/plans/RD.md "RD.1"; edit_ops.h resetModule): "Reset to Default" in the module menus, through real window
// dispatch (a right-click on the block, a click on the item): the circuit's block menu on a stock module (Utility), a
// meta engine (Stereo Imager), a Math module (back to its default equation) and a group-made module with inner values
// (Phase Accumulator); the Device view's frame menu. Values back, cables intact, one undo step restores everything.
// Absent on a user's own group and on a plain block.
// VS.46: "Merge into the EQ Before" in the same two menus.
#include <doctest/doctest.h>

#include <algorithm>
#include <memory>
#include <string>
#include <vector>

#include "../support/blocks.h"
#include "pq/document/devices.h"
#include "pq/document/edit_devices.h"
#include "pq/document/edit_meta.h"
#include "pq/document/edit_modules.h"
#include "pq/document/edit_panels.h"
#include "pq/document/edit_tracks.h"
#include "pq/document/modules.h"
#include "pq/document/modules_imager.h"
#include "pq/document/modules_math.h"
#include "pq/document/main_path.h"
#include "pq/document/paint_eq.h"
#include "pq/ui/overlay.h"
#include "pq/ui/test_driver.h"
#include "pq/views/device_chain/device_chain.h"
#include "pq/views/fake_transport.h"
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

constexpr std::string_view kItem = "Reset to Default";

// An audio track with the modules on its path (Utility → Stereo Imager), a Phase Accumulator and a Math module off it,
// an LFO off it cabled into the Utility's Gain.
struct ResetUi {
  FakeTransport port;
  ViewContext ctx{port};
  TestDriver d{1600, 900};
  std::unique_ptr<Shell> shell;
  doc::TrackId track;
  doc::DeviceId util, imager, pa, math, lfo;
  doc::WireId lfoWire;

  ResetUi() {
    ctx.setDeviceLibrary(&devLib());
    doc::DocumentStore& st = ctx.store();
    auto t = doc::ops::createTrack(*st.current(), st.ids(), doc::TrackKind::Audio, {}, "A");
    REQUIRE(t.ok());
    REQUIRE(st.dispatch(t->command).ok());
    track = t->tracks.at(0);
    util = test_blocks::addModule(st, track, "utility");
    imager = test_blocks::addModule(st, track, "stereo_imager");
    pa = test_blocks::addModule(st, track, "phase_acc", doc::ops::kOffPath);
    math = test_blocks::addModule(st, track, "math", doc::ops::kOffPath);
    lfo = test_blocks::addModule(st, track, "lfo", doc::ops::kOffPath);
    doc::Wire w;
    w.id = st.ids().wire();
    w.from = lfo;
    w.to = gain();
    w.param = std::string(doc::kValueParam);
    w.law = doc::WireLaw::Depth;
    w.amount = 0.5;
    REQUIRE(st.dispatch(doc::AddWire{w}).ok());
    lfoWire = w.id;
    ctx.setShelved(kNothingShelved);  // SV.1: the shared code is reached through the Device view
    auto s = Shell::create(d.tree(), ctx);
    REQUIRE_MESSAGE(s.ok(), (s.ok() ? "" : s.error().message));
    shell = std::move(*s);
    d.tree().layoutNow();
  }
  ~ResetUi() { d.tree().setRoot(std::make_unique<Widget>()); }

  doc::DeviceId gain() const { return test_blocks::member(*ctx.doc(), util, "Gain"); }
  size_t history() const { return ctx.store().history().cursor(); }
  ProjectPatchView& view() const {
    ProjectPatchView* v = findProjectPatch(*shell);
    REQUIRE(v != nullptr);
    return *v;
  }
  void showCircuit() {
    view().setPushAnimated(false);
    view().setShown(true, false);
    d.tree().layoutNow();
    d.tree().setFocus(&view().canvas());
  }
  // The circuit framed at zoom 1 on block `g`; then a right-click on it: the block menu.
  Menu* blockMenu(doc::DeviceId g) {
    const uint32_t i = view().patch().nodeOf(g);
    REQUIRE(i != kNone);
    const Node& n = view().patch().nodes[i];
    circuit::CircuitCanvas::View v;
    v.zoom = 1.0;
    v.x = n.x - 40.0;
    v.y = n.y - 40.0;
    view().canvas().setView(v);
    d.tree().layoutNow();
    d.step();
    // Down from its top edge to the first point whose right-click opens the block's own menu (its title strip; a face
    // control there has a menu of its own).
    const Node m = view().patch().nodes[view().patch().nodeOf(g)];
    for (float y = 2.0f; y < m.h; y += 3.0f) {
      d.click(view().canvas().toDevice({m.x + m.w * 0.5f, m.y + y}), mod::kNone, PointerButton::Right);
      d.step();
      if (Menu* menu = topMenu(); menu != nullptr && offers(*menu, "Copy")) return menu;
      if (topMenu() != nullptr || OverlayLayer::of(view().canvas())->top() != nullptr) d.press("Escape");
      d.step();
    }
    return nullptr;
  }
  Menu* topMenu() const {
    for (size_t i = shell->overlay().childCount(); i-- > 0;)
      if (auto* m = dynamic_cast<Menu*>(&shell->overlay().child(i))) return m;
    return nullptr;
  }
  static bool offers(const Menu& m, std::string_view label) {
    return std::any_of(m.items().begin(), m.items().end(), [&](const MenuItem& it) { return it.label == label; });
  }
  // Clicks item `label` of `m` (its rect, through the window).
  void choose(Menu& m, std::string_view label) {
    int32_t item = -1;
    for (int32_t i = 0; i < static_cast<int32_t>(m.items().size()); ++i)
      if (m.items()[static_cast<size_t>(i)].label == label) item = i;
    std::string all;
    for (const MenuItem& it : m.items()) all += it.label + " | ";
    const std::string why = std::string(label) + " not in: " + all;
    REQUIRE_MESSAGE(item >= 0, why);
    const IRect r = m.itemRect(item);
    d.click({static_cast<float>(r.x) + 0.5f * static_cast<float>(r.w), static_cast<float>(r.y) + 0.5f * static_cast<float>(r.h)});
    d.step();
  }
  void knob(doc::DeviceId block, double pos) {
    auto e = doc::ops::setDeviceParam(*ctx.doc(), block, std::string(doc::kValueParam), pos);
    REQUIRE(e.ok());
    REQUIRE(ctx.store().dispatch(e->command).ok());
  }
  double knobOf(doc::DeviceId block) const {
    const doc::DeviceValue* v = doc::findDevice(*ctx.doc(), block).device->param(doc::kValueParam);
    return v != nullptr ? v->value : -1.0;
  }
  // Every wire of the project (the cables to keep).
  doc::WireList wires() const { return doc::wiresOf(*ctx.doc()); }
};

}  // namespace

TEST_CASE("RD.1 reset (circuit block menu): Utility, Stereo Imager, Phase Accumulator and Math back to their defaults "
          "— real dispatch, cables intact, one undo step each") {
  ResetUi u;
  u.showCircuit();
  // Utility: its Gain knob (an LFO cabled into it).
  const double g0 = u.knobOf(u.gain());
  u.knob(u.gain(), 0.9);
  // Stereo Imager: a preset curve and its Wide knob.
  const doc::StereoImagerInfo i0 = *doc::stereoImagerInfo(*u.ctx.doc(), u.imager);
  {
    auto e = doc::ops::setImagerPreset(*u.ctx.doc(), u.imager, doc::ImagerPreset::Alternating);
    REQUIRE(e.ok());
    REQUIRE(u.ctx.store().dispatch(e->command).ok());
  }
  const double w0 = u.knobOf(i0.roles.wide);
  u.knob(i0.roles.wide, 0.95);
  // Phase Accumulator: Frequency and Pitch.
  const doc::DeviceId freq = test_blocks::member(*u.ctx.doc(), u.pa, std::string(doc::kPaFrequency));
  const doc::DeviceId pitch = test_blocks::member(*u.ctx.doc(), u.pa, std::string(doc::kPaPitch));
  const double f0 = u.knobOf(freq), p0 = u.knobOf(pitch);
  u.knob(freq, 0.7);
  u.knob(pitch, 0.2);
  // Math: another equation.
  {
    auto e = doc::ops::setMathEquation(*u.ctx.doc(), u.ctx.store().ids(), u.math, "tanh(A * B)");
    REQUIRE(e.ok());
    REQUIRE(u.ctx.store().dispatch(e->command).ok());
  }
  REQUIRE(doc::mathInfo(*u.ctx.doc(), u.math)->equation != doc::kMathDefaultEquation);
  u.d.step();
  const doc::Snapshot edited = u.ctx.store().current();
  const doc::WireList wires0 = u.wires();
  const size_t h0 = u.history();

  Menu* m = u.blockMenu(u.util);
  REQUIRE(m != nullptr);
  u.choose(*m, kItem);
  CHECK(u.history() == h0 + 1);
  CHECK(u.knobOf(u.gain()) == g0);
  CHECK(u.wires() == wires0);  // (only knobs moved: every cable as it was)
  CHECK(doc::findWire(*u.ctx.doc(), u.lfoWire) != nullptr);

  m = u.blockMenu(u.imager);
  REQUIRE(m != nullptr);
  u.choose(*m, kItem);
  CHECK(u.history() == h0 + 2);
  CHECK(doc::stereoImagerInfo(*u.ctx.doc(), u.imager)->curve == i0.curve);
  CHECK(u.knobOf(i0.roles.wide) == w0);
  CHECK(doc::mainPath(*u.ctx.doc(), *doc::findTrackPtr(*u.ctx.doc(), u.track)).complete);

  m = u.blockMenu(u.pa);
  REQUIRE(m != nullptr);
  u.choose(*m, kItem);
  CHECK(u.history() == h0 + 3);
  CHECK(u.knobOf(freq) == f0);
  CHECK(u.knobOf(pitch) == p0);

  m = u.blockMenu(u.math);
  REQUIRE(m != nullptr);
  u.choose(*m, kItem);
  CHECK(u.history() == h0 + 4);
  CHECK(doc::mathInfo(*u.ctx.doc(), u.math)->equation == doc::kMathDefaultEquation);
  // Every cable outside the modules as it was (the path, the LFO's).
  for (const doc::Wire& w : wires0)
    if (doc::findDevice(*u.ctx.doc(), w.from).device == nullptr || doc::findDevice(*u.ctx.doc(), w.to).device == nullptr) continue;
    else if (const doc::Device* a = doc::findDevice(*u.ctx.doc(), w.from).device; a->group != u.math && a->id != u.math) {
      const doc::Wire* now = doc::findWire(*u.ctx.doc(), w.id);
      CHECK(now != nullptr);
    }
  CHECK(doc::findWire(*u.ctx.doc(), u.lfoWire) != nullptr);
  // Undo, one step each, back to the edited project exactly.
  for (int i = 0; i < 4; ++i) REQUIRE(u.ctx.store().undo());
  CHECK(*u.ctx.store().current() == *edited);
}

TEST_CASE("RD.1 reset (Device view frame menu): the item on a module's frame, one undo step") {
  ResetUi u;
  u.ctx.setSelectedTrack(u.track);
  u.ctx.setDetailVisible(true);
  u.ctx.setDetailMode(DetailMode::Device);
  u.d.tree().layoutNow();
  u.d.step();
  DeviceChainView* chain = findDeviceChain(*u.shell);
  REQUIRE(chain != nullptr);
  const double g0 = u.knobOf(u.gain());
  u.knob(u.gain(), 0.85);
  u.d.tree().layoutNow();
  u.d.step();
  Widget* f = chain->frameOf(u.util);
  REQUIRE(f != nullptr);
  const IRect r = f->rect();
  const size_t h0 = u.history();
  u.d.click({static_cast<float>(r.x + r.w / 2), static_cast<float>(r.y + 8)}, mod::kNone, PointerButton::Right);
  Menu* m = u.topMenu();
  REQUIRE(m != nullptr);
  u.choose(*m, kItem);
  CHECK(u.history() == h0 + 1);
  CHECK(u.knobOf(u.gain()) == g0);
  CHECK(doc::findWire(*u.ctx.doc(), u.lfoWire) != nullptr);
  REQUIRE(u.ctx.store().undo());
  CHECK(u.knobOf(u.gain()) == doctest::Approx(0.85));
}

TEST_CASE("RD.1 reset (circuit block menu): absent on a user's own group") {
  ResetUi u;
  doc::DocumentStore& st = u.ctx.store();
  const doc::DeviceId mine = st.ids().device();
  REQUIRE(st.dispatch(doc::Batch{"Group", {doc::AddDevice{u.track, doc::makeGroup(mine), doc::kAppend},
                                           doc::SetDeviceGroup{u.pa, mine}}}).ok());
  u.showCircuit();
  Menu* m = u.blockMenu(mine);
  REQUIRE(m != nullptr);
  CHECK(ResetUi::offers(*m, "Copy"));
  CHECK_FALSE(ResetUi::offers(*m, kItem));
}

TEST_CASE("VS.46 merge: an EQ into the one before it, from the circuit's block menu and from the Device view's; off, with the reason, where it cannot be") {
  constexpr std::string_view kMerge = "Merge into the EQ Before";
  ResetUi u;
  doc::DocumentStore& st = u.ctx.store();
  const doc::DeviceId a = test_blocks::addModule(st, u.track, "eq"), pan = test_blocks::addModule(st, u.track, "utility"), b = test_blocks::addModule(st, u.track, "eq");
  const auto left = [&] { return doc::findDevice(*u.ctx.doc(), b).device == nullptr && doc::findDevice(*u.ctx.doc(), a).device != nullptr; };
  u.showCircuit();
  Menu* m = u.blockMenu(a);
  REQUIRE(m != nullptr);
  CHECK_FALSE(ResetUi::offers(*m, kMerge));  // (nothing before it)
  u.d.press("Escape");
  m = u.blockMenu(pan);
  REQUIRE(m != nullptr);
  CHECK_FALSE(ResetUi::offers(*m, kMerge));
  u.d.press("Escape");
  const size_t h0 = u.history();
  m = u.blockMenu(b);
  REQUIRE(m != nullptr);
  u.choose(*m, kMerge);
  CHECK(u.history() == h0 + 1);
  CHECK(left());
  CHECK(doc::eqInfo(*u.ctx.doc(), a)->bands[0].size() == 8);
  REQUIRE(st.undo());
  CHECK_FALSE(left());

  // Between them now what is none.
  const doc::DeviceId squeeze = test_blocks::addModule(st, u.track, "compressor", 4);
  REQUIRE(doc::eqMerge(*u.ctx.doc(), b).problem.find("does not do the same") != std::string::npos);
  u.d.tree().layoutNow();
  u.d.step();
  m = u.blockMenu(b);
  REQUIRE(m != nullptr);
  const auto off = std::find_if(m->items().begin(), m->items().end(), [&](const MenuItem& i) { return i.label == kMerge; });
  REQUIRE(off != m->items().end());
  CHECK_FALSE(off->enabled);
  CHECK(off->info.find("does not do the same") != std::string::npos);
  u.choose(*m, kMerge);
  CHECK_FALSE(left());
  u.d.press("Escape");
  REQUIRE(st.dispatch(doc::SetDeviceActive{squeeze, false}).ok());

  u.ctx.setSelectedTrack(u.track);
  u.ctx.setDetailVisible(true);
  u.ctx.setDetailMode(DetailMode::Device);
  u.d.tree().layoutNow();
  u.d.step();
  DeviceChainView* chain = findDeviceChain(*u.shell);
  REQUIRE(chain != nullptr);
  chain->revealDevice(b);
  u.d.tree().layoutNow();
  u.d.step();
  Widget* f = chain->frameOf(b);
  REQUIRE(f != nullptr);
  const IRect r = f->rect();
  u.d.click({static_cast<float>(r.x + r.w / 2), static_cast<float>(r.y + 8)}, mod::kNone, PointerButton::Right);
  m = u.topMenu();
  REQUIRE(m != nullptr);
  u.choose(*m, kMerge);
  CHECK(left());
}
