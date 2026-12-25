// GU.5b (docs/plans/GU.md "Phases" 5a): the modules look as before, an opened group is a circuit.
//   - CLOSED: the Phase Accumulator and the VCA spawn closed, drawn as their panels — the old faces rebuilt from the
//     registered rich elements (pq/views/panel/rich_elements.cpp: dial, arc, orbit): goldens module-phase-acc-panel
//     (with voices on the orbit through a voice reader) and module-vca-panel (2x).
//   - The VCA's MARKERS are points of its curve (dsp::CurvePreset::Vca splits its outers at ±10 / ±100): a marker's tick
//     dragged round the dial through real dispatch moves that point, its opposite mirrored, in one undo step and no
//     recompile (the curve's class kept); the chevron opens the floating popup and a preset chip sets the curve.
//   - The PA's frequency arc dragged up through real dispatch: one undo step, no recompile.
//   - OPEN: a double-click on a closed module's rim opens it (and on the capsule's title strip closes it again), through
//     real dispatch; opened, its blocks are laid out as a circuit (In left, Out right, every block between, atoms drawn
//     as their circuit symbols, value blocks as knobs, the wires among them orthogonal traces): golden
//     project-module-circuits (both modules open).
#include <doctest/doctest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <memory>
#include <numbers>
#include <span>
#include <string>
#include <vector>

#include "../ui/golden_check.h"
#include "pq/document/devices.h"
#include "pq/document/edit_devices.h"
#include "pq/document/edit_tracks.h"
#include "pq/document/modules.h"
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

constexpr float kPi = std::numbers::pi_v<float>;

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

// A MIDI track holding a Phase Accumulator module and a VCA module (doc::modules.h), pasted as the node menu does.
struct ModuleDoc {
  doc::TrackId track;
  doc::PhaseAccumulatorRoles pa;
  doc::VcaRoles vca;
};
ModuleDoc buildModules(doc::DocumentStore& st) {
  ModuleDoc m;
  auto run = [&](const doc::ops::EditResult& e) {
    REQUIRE_MESSAGE(e.ok(), (e.ok() ? std::string() : e.error().message));
    REQUIRE(st.dispatch(e->command).ok());
    return *e;
  };
  m.track = run(doc::ops::createTrack(*st.current(), st.ids(), doc::TrackKind::Midi, {}, "Modules")).tracks.at(0);
  {
    doc::IdSource local;
    doc::PhaseAccumulatorRoles l;
    const doc::ops::Edit e = run(doc::ops::pasteBlocks(*st.current(), st.ids(), m.track, doc::phaseAccumulatorBlocks(local, {}, &l)));
    auto id = [&](doc::DeviceId x) { return x.valid() ? e.devices.at(x.value - 1) : doc::DeviceId{}; };
    m.pa = doc::PhaseAccumulatorRoles{id(l.group), id(l.freq), id(l.phase), id(l.amp), id(l.pitch), id(l.ref), id(l.sum),
                                      id(l.ratio), id(l.pitched), id(l.phasor), id(l.addPhase), id(l.frac), id(l.out)};
  }
  {
    doc::IdSource local;
    doc::VcaRoles l;
    const doc::ops::Edit e = run(doc::ops::pasteBlocks(*st.current(), st.ids(), m.track, doc::vcaBlocks(local, {}, &l)));
    m.vca = doc::VcaRoles{e.devices.at(l.group.value - 1), e.devices.at(l.value.value - 1), e.devices.at(l.mul.value - 1)};
    // BR17.J: the DC block too (its toggle is on the face): a member of the group, by its name.
    if (const doc::Track* t = doc::findTrackPtr(*st.current(), m.track))
      for (const doc::Device* d : doc::groupMembers(t->devices, m.vca.group))
        if (d->name == doc::kVcaDcName) m.vca.dc = d->id;
  }
  return m;
}

// Three voices of a chord on the Phase Accumulator's orbit (110, 220 and 330 Hz at 48 kHz), each with a short trail.
class ChordVoices final : public VoiceTapReader {
public:
  uint32_t read(std::span<FaceVoice> out) override {
    constexpr std::array<double, 3> kHz = {110.0, 220.0, 330.0};
    constexpr std::array<float, 3> kPhase = {0.12f, 0.47f, 0.81f};
    uint32_t n = 0;
    for (size_t v = 0; v < kHz.size() && n < out.size(); ++v) {
      FaceVoice& f = out[n++];
      f.slot = static_cast<uint32_t>(v);
      f.rate = 48000.0f;
      f.increment = static_cast<float>(kHz[v] / 48000.0);
      f.sampleCount = 8;
      for (uint32_t k = 0; k < 8; ++k) f.samples[k] = kPhase[v] - 0.006f * static_cast<float>(7 - k);
      f.phase = kPhase[v];
    }
    return n;
  }
  uint64_t serial() const noexcept override { return 1; }
  bool live() const noexcept override { return false; }
};

// The document target with a voice reader for every Signal binding (as GU.7's lowering tap will give one).
class VoicedTarget final : public panel::PanelTarget {
public:
  VoicedTarget(std::unique_ptr<panel::PanelTarget> inner, VoiceTapReader* voices) : in_(std::move(inner)), voices_(voices) {}
  const panel::BoundInfo& info(const doc::Binding& b) const override { return in_->info(b); }
  double position(const doc::Binding& b) const override { return in_->position(b); }
  std::string format(const doc::Binding& b, double p) const override { return in_->format(b, p); }
  std::optional<double> parse(const doc::Binding& b, std::string_view t) const override { return in_->parse(b, t); }
  void begin(const doc::Binding& b, const char* l) override { in_->begin(b, l); }
  void setPosition(const doc::Binding& b, double p) override { in_->setPosition(b, p); }
  void setCurve(const doc::Binding& b, const dsp::Curve& c) override { in_->setCurve(b, c); }
  void end() override { in_->end(); }
  void cancel() override { in_->cancel(); }
  void setOnce(const doc::Binding& b, double p, const char* l) override { in_->setOnce(b, p, l); }
  void reset(const doc::Binding& b) override { in_->reset(b); }
  uint64_t revision() const override { return in_->revision(); }
  VoiceTapReader* voices(const doc::Binding& b) override { return b.kind == doc::BindingKind::Signal ? voices_ : nullptr; }

private:
  std::unique_ptr<panel::PanelTarget> in_;
  VoiceTapReader* voices_;
};

// One module's panel in a plain tree (as Standalone does a panel): its golden at 2x (the PA's with its voices).
// VC.1: the VCA's DC block (the constant its face's DC toggle switches), by its name.
doc::DeviceId vcaDcBlock(const doc::Project& p, doc::DeviceId vca) {
  doc::DeviceId out;
  doc::forEachDevice(p, [&](const doc::Device& d, const doc::Track&) {
    if (d.group == vca && d.name == doc::kVcaDcName) out = d.id;
  });
  REQUIRE(out.valid());
  return out;
}

Image modulePanelImage(bool vca, bool dcOn = false) {
  FakeTransport port;
  ViewContext ctx{port};
  ctx.setDeviceLibrary(&devLib());
  const ModuleDoc m = buildModules(ctx.store());
  const doc::DeviceId g = vca ? m.vca.group : m.pa.group;
  if (dcOn) {  // VC.1
    const doc::DeviceId one[1] = {vcaDcBlock(*ctx.doc(), m.vca.group)};
    auto e = doc::ops::setDevicesActive(*ctx.doc(), one, true);
    REQUIRE(e.ok());
    REQUIRE(ctx.store().dispatch(e->command).ok());
  }
  const doc::Panel* p = doc::findDevice(*ctx.doc(), g).device->panel.get();
  REQUIRE(p != nullptr);
  const float scale = 2.0f;
  TestDriver d(static_cast<uint32_t>(p->width * scale), static_cast<uint32_t>(p->height * scale), scale);
  panel::PanelHost* host = nullptr;
  ChordVoices chord;
  auto face = std::make_unique<panel::GroupPanelFace>(
      panel::docPanelSource(ctx, g, false),
      std::make_unique<VoicedTarget>(panel::makeDocPanelTarget(ctx, g, [&host]() -> Widget* { return host; }), &chord));
  panel::GroupPanelFace* f = face.get();
  host = &d.setRoot<panel::PanelHost>("panel", std::move(face));
  d.tree().layoutNow();
  REQUIRE(d.enableGpu().ok());
  (void)f->pollVoices();
  CHECK(f->voices() == (vca ? nullptr : &chord));
  d.advance(0.1);
  auto img = d.render();
  REQUIRE_MESSAGE(img.ok(), (img.ok() ? "" : img.error().message));
  Image out = std::move(*img);
  d.tree().setRoot(std::make_unique<Widget>());
  return out;
}

// The modules in the shell's project patch view (they spawn closed), the view at zoom 1 on one.
struct ModuleUi {
  FakeTransport port;
  ViewContext ctx{port};
  TestDriver d{1600, 900};
  std::unique_ptr<Shell> shell;
  ModuleDoc m;
  int structural = 0;
  ViewContext::Subscription sub;

  explicit ModuleUi(bool onVca, bool gpu = false) {
    ctx.setDeviceLibrary(&devLib());
    m = buildModules(ctx.store());
    ctx.setShelved(kNothingShelved);  // SV.1: the pictures have the status bar's Device button
    auto s = Shell::create(d.tree(), ctx);
    REQUIRE_MESSAGE(s.ok(), (s.ok() ? "" : s.error().message));
    shell = std::move(*s);
    d.tree().layoutNow();
    if (gpu) REQUIRE(d.enableGpu().ok());
    view().setPushAnimated(false);
    view().setShown(true, false);
    d.tree().layoutNow();
    frame(onVca ? m.vca.group : m.pa.group);
    d.tree().setFocus(&view().canvas());
    sub = ctx.subscribe([this](const doc::StoreEvent& e) { structural += e.before != e.after && e.changes.structural() ? 1 : 0; });
  }
  ~ModuleUi() {
    sub.reset();
    d.tree().setRoot(std::make_unique<Widget>());
  }
  void frame(doc::DeviceId g) {
    const Node& n = node(g);
    circuit::CircuitCanvas::View v;
    v.zoom = 1.0;
    v.x = n.x - 40.0;
    v.y = n.y - 40.0;
    view().canvas().setView(v);
    d.tree().layoutNow();
    d.step();
  }
  ProjectPatchView& view() const {
    ProjectPatchView* v = findProjectPatch(*shell);
    REQUIRE(v != nullptr);
    return *v;
  }
  const Node& node(doc::DeviceId id) const {
    const uint32_t n = view().patch().nodeOf(id);
    REQUIRE(n != kNone);
    return view().patch().nodes[n];
  }
  // A point of group g's closed panel (panel units), device px.
  Vec2 at(doc::DeviceId g, Vec2 local) const {
    const Node& n = node(g);
    return view().canvas().toDevice({n.x + local.x * n.scale, n.y + local.y * n.scale});
  }
  size_t history() const { return ctx.store().history().cursor(); }
  const doc::Device& dev(doc::DeviceId id) const { return *doc::findDevice(*ctx.doc(), id).device; }
  double position(doc::DeviceId id) const {
    const doc::DeviceValue* v = dev(id).param(doc::kValueParam);
    return v != nullptr ? v->value : 0.0;
  }
  // The control's curve (the declared linear 0 … 1 when the block stores none).
  dsp::Curve curve(doc::DeviceId id) const {
    const dsp::Curve* c = dev(id).curve(doc::kValueParam);
    return c != nullptr ? *c : dsp::curvePreset(dsp::CurvePreset::Linear, 0.0, 1.0);
  }
};

// The dial's geometry (rich_elements.cpp, a 120-unit dial at its panel's origin): the knob's centre, a marker tick's
// middle at knob position t.
constexpr Vec2 kDialC{60.0f, 61.0f};
Vec2 tickAt(double t) {
  const float a = (90.0f + 360.0f * static_cast<float>(t)) * kPi / 180.0f, r = 46.5f + 2.25f + 1.0f + 2.0f;
  return {kDialC.x + r * std::cos(a), kDialC.y + r * std::sin(a)};
}
// The point of curve c whose value is v (its index), or 0.
uint32_t pointOf(const dsp::Curve& c, double v) {
  for (uint32_t i = 1; i < c.segments; ++i)
    if (std::abs(c.min + c.points[i].y * (c.max - c.min) - v) < 1e-6 * std::max(1.0, std::abs(v))) return i;
  return 0;
}

}  // namespace

TEST_CASE("render: module-phase-acc-panel and module-vca-panel (GU.5b: the old faces from rich elements, 2x)") {
  checkImage("module-phase-acc-panel", modulePanelImage(false));
  checkImage("module-vca-panel", modulePanelImage(true));
  checkImage("module-vca-panel-dc", modulePanelImage(true, true));  // VC.1: DC in on
}

// VC.1 (user 2026-12-08; modules.h "DC IN"): the DC toggle on the VCA's dial through real dispatch.
TEST_CASE("VC.1: a click on the VCA's DC toggle switches its DC block on — one undo step, structural, the knob untouched; "
          "Ctrl+Z switches it off; the dial round it still turns") {
  ModuleUi u(true);
  const doc::DeviceId g = u.m.vca.group, dc = vcaDcBlock(*u.ctx.doc(), g);
  CHECK_FALSE(u.dev(dc).active);  // off as placed
  const double knob = u.position(u.m.vca.value);
  const size_t h0 = u.history();
  const Vec2 at = u.at(g, {60.0f, 95.5f});  // the toggle's middle (modules.cpp: 49, 90, 22 × 11)
  u.d.move(at);
  u.d.step();
  u.d.click(at);
  u.d.step();
  CHECK(u.dev(dc).active);
  CHECK(u.history() == h0 + 1);
  CHECK(u.structural == 1);
  CHECK(u.position(u.m.vca.value) == knob);
  // The normal it switches: the DC block's cable into the multiplier, the only one there while nothing feeds the VCA.
  {
    const doc::Wire* normal = nullptr;
    for (const doc::Wire& w : doc::wiresOf(*u.ctx.doc()))
      if (w.from == dc && w.to == u.m.vca.mul) normal = &w;
    REQUIRE(normal != nullptr);
    CHECK(normal->normal);
    CHECK_FALSE(doc::normalOverridden(*u.ctx.doc(), *normal));
  }
  REQUIRE(u.d.press("Ctrl+Z") == KeyResult::Action);
  u.d.step();
  CHECK_FALSE(u.dev(dc).active);
  CHECK(u.history() == h0);
  // A second click, then off again by a click (a toggle).
  u.d.click(at);
  u.d.step();
  CHECK(u.dev(dc).active);
  u.d.click(at);
  u.d.step();
  CHECK_FALSE(u.dev(dc).active);
  // The dial itself is as before: a drag on its ring (left of the hub) turns the knob.
  const size_t h1 = u.history();
  const Vec2 ring = u.at(g, {60.0f - 46.5f, 61.0f});
  u.d.drag(ring, {ring.x, ring.y - 30.0f}, 6);
  u.d.step();
  CHECK(u.position(u.m.vca.value) != knob);
  CHECK(u.history() == h1 + 1);
  CHECK_FALSE(u.dev(dc).active);
}

TEST_CASE("module faces: modules spawn closed as their panels; the VCA is round (its ports orbit the dial), the PA too") {
  ModuleUi u(true);
  for (const doc::DeviceId g : {u.m.vca.group, u.m.pa.group}) {
    CHECK_FALSE(u.view().groupOpen(g));
    const Node& n = u.node(g);
    CHECK(n.groupPanel);
    CHECK(n.panelRound);
    CHECK(n.outline.round);
  }
  CHECK(u.node(u.m.vca.group).w == doctest::Approx(120.0f));  // the old face's size
}

TEST_CASE("module faces: a cable into the Phase Accumulator's main input lands on its Frequency arc (its In is added to "
          "the Frequency value inside); the VCA's (a multiply) keeps its port") {
  ModuleUi u(false);
  {  // Nothing wired into it yet: its main input keeps its port, to be plugged.
    const Node& n = u.node(u.m.pa.group);
    REQUIRE(n.mainIn >= 0);
    CHECK_FALSE(n.inputs[static_cast<size_t>(n.mainIn)].anchored);
    CHECK(n.orbitIn.on);
  }
  doc::DocumentStore& st = u.ctx.store();
  for (const doc::DeviceId g : {u.m.pa.group, u.m.vca.group}) {
    auto e = doc::ops::connectNoteWire(*st.current(), st.ids(), u.m.track, "", g, "");
    REQUIRE_MESSAGE(e.ok(), (e.ok() ? std::string() : e.error().message));
    REQUIRE(st.dispatch(e->command).ok());
  }
  u.d.step();
  const ProjectPatch& pp = u.view().patch();
  const uint32_t pa = pp.nodeOf(u.m.pa.group), vca = pp.nodeOf(u.m.vca.group);
  const Node& n = pp.nodes[pa];
  REQUIRE(n.mainIn >= 0);
  const Port& q = n.inputs[static_cast<size_t>(n.mainIn)];
  CHECK(q.anchored);
  CHECK(q.anchorKey == std::string(doc::kValueParam) + "@" + std::to_string(u.m.pa.freq.value));
  CHECK(q.ax < n.w * 0.5f);  // the Frequency arc runs up the left side of the body
  CHECK_FALSE(n.orbitIn.on);  // its end is the control, not an orbiting port
  const Node& v = pp.nodes[vca];
  REQUIRE(v.mainIn >= 0);
  CHECK_FALSE(v.inputs[static_cast<size_t>(v.mainIn)].anchored);
  CHECK(v.inputs[static_cast<size_t>(v.mainIn)].anchorKey.empty());
  // The note cable (gold) hangs onto the control, and the scene names that control for the canvas to follow.
  REQUIRE(u.view().canvas().scene() != nullptr);
  const circuit::CircuitScene& sc = *u.view().canvas().scene();
  uint32_t found = 0;
  for (uint32_t k = 0; k < pp.edges.size(); ++k) {
    const Edge& e = pp.edges[k];
    // (BR.tuning-block: the lane's link is drawn into the track's tuning block; the cable on from it lands here.)
    if (e.to != pa || e.toPort != static_cast<uint32_t>(n.mainIn) || e.drawnTo != kNone) continue;
    ++found;
    CHECK(e.kind == EdgeKind::Notes);
    CHECK(e.cable);
    CHECK(e.points.back().x == doctest::Approx(n.x + q.ax));
    CHECK(e.points.back().y == doctest::Approx(n.y + q.ay));
    bool named = false;
    for (const circuit::SceneWire& sw : sc.wires)
      if (sw.cable && sw.control != UINT32_MAX && sc.strings[sw.control] == q.anchorKey) named = true;
    CHECK(named);
  }
  CHECK(found == 1);
}

TEST_CASE("module faces: the VCA's markers are its curve's points — a tick dragged round the dial moves the point and its "
          "opposite, one undo step, no recompile; the chevron's popup sets a preset — real dispatch") {
  ModuleUi u(true);
  const doc::DeviceId value = u.m.vca.value, g = u.m.vca.group;
  const dsp::Curve before = u.curve(value);
  const uint32_t p10 = pointOf(before, 10.0), m10 = pointOf(before, -10.0);
  REQUIRE(p10 != 0);
  REQUIRE(m10 != 0);
  const double t10 = before.points[p10].t, tm10 = before.points[m10].t;
  const size_t h0 = u.history();
  // The +10 tick, round the track by 0.04 of the travel.
  const Vec2 from = u.at(g, tickAt(t10)), to = u.at(g, tickAt(t10 + 0.04));
  u.d.drag(from, to, 8);
  u.d.step();
  const dsp::Curve after = u.curve(value);
  CHECK(after.points[p10].t == doctest::Approx(t10 + 0.04).epsilon(0.02));
  CHECK(after.points[m10].t == doctest::Approx(tm10 - (after.points[p10].t - t10)).epsilon(1e-9));  // mirrored
  CHECK(after.points[p10].y == before.points[p10].y);  // the marker keeps its value: it moves along the knob
  CHECK(dsp::curveClass(after) == dsp::curveClass(before));
  CHECK(u.history() == h0 + 1);
  CHECK(u.structural == 0);
  // The knob still plays the law (x1 at 0.7 is untouched by a marker beyond +1).
  CHECK(dsp::evalCurve(after, u.position(value)) == doctest::Approx(1.0).epsilon(1e-9));
  REQUIRE(u.ctx.undo());
  CHECK(u.curve(value) == before);
  // The knob: dragged down, less; one undo step, no recompile.
  const double p0 = u.position(value);
  const Vec2 k = u.at(g, {kDialC.x + 25.0f, kDialC.y});
  u.d.drag(k, {k.x, k.y + 60.0f}, 6);
  u.d.step();
  CHECK(u.position(value) < p0 - 0.1);
  CHECK(u.history() == h0 + 1);
  CHECK(u.structural == 0);
  // The chevron opens the popup under the dial; its "0 -> 1" chip sets that curve (one step).
  u.d.click(u.at(g, {60.0f, 85.0f}));
  u.d.step();
  const size_t h1 = u.history();
  u.d.click(u.at(g, {33.0f, 126.0f + 68.0f}));  // chip 1 (x 25 … 41), its row 63 … 73 under the popup's top (126)
  u.d.step();
  // (linear 0 … 1 is the value block's declared curve: the block stores none then)
  const dsp::Curve* now = u.dev(value).curve(doc::kValueParam);
  CHECK((now == nullptr || *now == dsp::curvePreset(dsp::CurvePreset::Linear, 0.0, 1.0)));
  CHECK_FALSE(u.curve(value) == before);
  CHECK(u.history() == h1 + 1);
}

// BR17.J (ticket 2026-12-17_23-28-00: "cant click on vca open up menu here", the pointer under the VCA's "⌄ DC"): the
// dial's disc below its chevron opens the chevron's menu; the DC toggle there stays a toggle.
TEST_CASE("module faces (BR17.J): a click under the VCA's chevron (beside / below its DC toggle) opens the Range and Curve "
          "menu; the DC toggle still toggles — real dispatch") {
  ModuleUi u(true);
  const doc::DeviceId g = u.m.vca.group;
  // Left of the DC toggle (x 49 … 71, y 90 … 101), inside the dial's disc under the chevron.
  const size_t h0 = u.history();
  u.d.move(u.at(g, {44.0f, 96.0f}));
  u.d.step();
  u.d.click(u.at(g, {44.0f, 96.0f}));
  u.d.step();
  CHECK(u.history() == h0);  // a menu, no edit
  // The popup is open: its "0 -> 1" chip sets that curve (as the chevron's own click does).
  const dsp::Curve before = u.curve(u.m.vca.value);
  u.d.click(u.at(g, {33.0f, 126.0f + 68.0f}));
  u.d.step();
  CHECK_FALSE(u.curve(u.m.vca.value) == before);
  CHECK(u.history() == h0 + 1);
  REQUIRE(u.ctx.undo());
  u.d.press("Escape");
  u.d.step();
  // The DC toggle itself: a click switches the DC block on (one undo step), no menu.
  REQUIRE(u.m.vca.dc.valid());
  const bool dc0 = u.dev(u.m.vca.dc).active;
  u.d.click(u.at(g, {60.0f, 95.5f}));
  u.d.step();
  CHECK(u.dev(u.m.vca.dc).active != dc0);
}

TEST_CASE("module faces: the Phase Accumulator's frequency arc dragged up — one undo step, no recompile — real dispatch") {
  ModuleUi u(false);
  const doc::DeviceId g = u.m.pa.group;
  const double p0 = u.position(u.m.pa.freq);
  // The arc's handle at the value (0: the arc's start, 150° round (60, 64) at radius 39).
  const float a = (150.0f + 90.0f * static_cast<float>(p0)) * kPi / 180.0f;
  const Vec2 h = u.at(g, {60.0f + 39.0f * std::cos(a), 64.0f + 39.0f * std::sin(a)});
  const size_t h0 = u.history();
  u.d.drag(h, {h.x, h.y - 40.0f}, 6);
  u.d.step();
  CHECK(u.position(u.m.pa.freq) > p0 + 0.05);
  CHECK(u.history() == h0 + 1);
  CHECK(u.structural == 0);
  // The pitch arc's scale: the middle half of the travel holds ±12 semitones (the old face's), straight segments.
  const dsp::Curve pitch = u.curve(u.m.pa.pitch);
  CHECK(dsp::evalCurve(pitch, 0.75) == doctest::Approx(1200.0));
  CHECK(dsp::evalCurve(pitch, 0.5) == doctest::Approx(0.0).epsilon(1e-12));
  CHECK(dsp::curveIsLinear(pitch));
}

TEST_CASE("BR.AA module faces: after a click on the Phase Accumulator's Pitch arc, Down / Up step it a semitone and "
          "Shift+Down / Up an octave (the tuning's period), one undo step each — real dispatch on the canvas") {
  ModuleUi u(false);
  const doc::DeviceId g = u.m.pa.group, pitch = u.m.pa.pitch;
  auto cents = [&] { return dsp::evalCurve(u.curve(pitch), u.position(pitch)); };
  REQUIRE(cents() == doctest::Approx(0.0).epsilon(1e-9));
  // The arc's handle at 0 cents (36° − 72° · 0.5 = 0°: 3 o'clock round (60, 64) at radius 39).
  const Vec2 h = u.at(g, {60.0f + 39.0f, 64.0f});
  u.d.click(h);
  u.d.step();
  size_t h0 = u.history();
  REQUIRE(cents() == doctest::Approx(0.0).epsilon(1e-9));  // (a click moves nothing)
  (void)u.d.keyDown(key::kDown);
  u.d.keyUp(key::kDown);
  u.d.step();
  CHECK(cents() == doctest::Approx(-100.0));
  CHECK(u.history() == ++h0);
  (void)u.d.keyDown(key::kDown, mod::kShift);
  u.d.keyUp(key::kDown, mod::kShift);
  u.d.step();
  CHECK(cents() == doctest::Approx(-1300.0));
  CHECK(u.history() == ++h0);
  (void)u.d.keyDown(key::kUp);
  u.d.keyUp(key::kUp);
  (void)u.d.keyDown(key::kUp, mod::kShift);
  u.d.keyUp(key::kUp, mod::kShift);
  u.d.step();
  CHECK(cents() == doctest::Approx(0.0).epsilon(1e-6));
  CHECK(u.history() == h0 + 2);
  CHECK(u.structural == 0);
}

TEST_CASE("module faces: the Phase Accumulator's Amplitude arc (TX.detent) — x1 at the centre of its travel, the knob "
          "latches there, leaves it without a jump, Shift ignores it — real dispatch") {
  ModuleUi u(false);
  const doc::DeviceId g = u.m.pa.group, amp = u.m.pa.amp;
  REQUIRE(u.position(amp) == 0.5);
  CHECK(dsp::evalCurve(u.curve(amp), 0.5) == 1.0);
  // The arc's handle at 0.5 (252° + 40° · 0.5 round (60, 64) at radius 39); its drag is diagonal, 150 px per range:
  // the zone ±4.5 px (±0.03).
  const float a = (252.0f + 40.0f * 0.5f) * kPi / 180.0f;
  const Vec2 h = u.at(g, {60.0f + 39.0f * std::cos(a), 64.0f + 39.0f * std::sin(a)});
  panel::GroupPanelFace* f = dynamic_cast<panel::GroupPanelFace*>(u.view().canvas().panelOn(u.view().scene().sceneNode[u.view().patch().nodeOf(g)]));
  REQUIRE(f != nullptr);
  const doc::Binding b = doc::controlBinding(amp, std::string(doc::kValueParam));
  const size_t h0 = u.history();
  u.d.down(h);
  double prev = 0.5;
  for (int px = 1; px <= 15; ++px) {  // right: up the travel
    u.d.move({h.x + static_cast<float>(px), h.y});
    const double p = f->target().position(b);
    CAPTURE(px);
    if (px <= 4) CHECK(p == 0.5);
    if (px >= 5) CHECK(p == doctest::Approx(0.5 + (px - 4.5) / 150.0));
    CHECK(p - prev <= 1.0 / 150.0 + 1e-9);
    prev = p;
  }
  for (int px = 14; px >= -15; --px) {  // back left through it
    u.d.move({h.x + static_cast<float>(px), h.y});
    const double p = f->target().position(b);
    CAPTURE(px);
    CHECK(p <= prev);
    CHECK(prev - p <= 1.0 / 150.0 + 1e-9);
    if (px >= -4 && px <= 4) CHECK(p == 0.5);
    prev = p;
  }
  // Shift, pressed at -15 px: from the position reached there, a tenth of the way from there (12 px back), no detent
  // (pq/ui/fine_drag.h). It does not leap to where a tenth of the whole way from the press would be (0.498).
  const double reached = 0.5 - (15.0 - 4.5) / 150.0, fine = reached + 0.1 * 12.0 / 150.0;
  CHECK(prev == doctest::Approx(reached));
  u.d.move({h.x - 3.0f, h.y}, mod::kShift);
  CHECK(f->target().position(b) == doctest::Approx(fine));
  u.d.up({h.x - 3.0f, h.y}, PointerButton::Left, mod::kShift);
  u.d.step();
  CHECK(u.history() == h0 + 1);
  CHECK(u.structural == 0);
  CHECK(dsp::evalCurve(u.curve(amp), u.position(amp)) == doctest::Approx(2.0 * fine));  // (0 … 1 over the first half: 2 per travel)
}

TEST_CASE("module faces: a double-click does not open a module; its menu's Open Group opens it into its circuit (atoms "
          "as symbols, values as knobs, cables) and a double-click on its title strip closes it — real dispatch") {
  ModuleUi u(true);
  const doc::DeviceId g = u.m.vca.group;
  const Vec2 rim = u.at(g, {60.0f, 116.0f});  // the dial's rim: the block's
  u.d.doubleClick(rim);
  u.d.step();
  REQUIRE_FALSE(u.view().groupOpen(g));
  u.d.click(rim, mod::kNone, PointerButton::Right);
  u.d.step();
  Menu* menu = nullptr;
  for (size_t i = u.shell->overlay().childCount(); i-- > 0 && menu == nullptr;)
    menu = dynamic_cast<Menu*>(&u.shell->overlay().child(i));
  REQUIRE(menu != nullptr);
  int32_t open = -1;
  for (size_t i = 0; i < menu->items().size(); ++i)
    if (menu->items()[i].label == "Open Group") open = static_cast<int32_t>(i);
  REQUIRE(open >= 0);
  const IRect r = menu->itemRect(open);
  u.d.click({static_cast<float>(r.x + r.w / 2), static_cast<float>(r.y + r.h / 2)});
  u.d.step();
  REQUIRE(u.view().groupOpen(g));
  const ProjectPatch& pp = u.view().patch();
  const Node& cap = u.node(g);
  CHECK_FALSE(cap.groupPanel);
  const Node& in = pp.nodes[cap.groupIn];
  const Node& out = pp.nodes[cap.groupOut];
  const Node& mul = u.node(u.m.vca.mul);
  const Node& val = u.node(u.m.vca.value);
  // The atom is the circuit's multiplier symbol; the value block a knob (its control anchored on it).
  REQUIRE(mul.symbol != nullptr);
  CHECK(mul.symbol->symbol == circuit::Symbol::Multiplier);
  CHECK(mul.w < 60.0f);
  CHECK(val.valueKnob);
  CHECK(val.w == doctest::Approx(metrics::kValueKnobW));
  // Signal flow left to right: In, the knob and the multiplier, Out; all inside the capsule.
  CHECK(in.x < mul.x);
  CHECK(val.x + val.w <= mul.x);
  CHECK(mul.x + mul.w < out.x);
  for (const Node* k : {&in, &out, &mul, &val}) {
    CHECK(k->x >= cap.x);
    CHECK(k->x + k->w <= cap.x + cap.w);
    // (BR.patch-io: In and Out are the frame's edges — strips as tall as the frame; their sockets under its title)
    CHECK(k->y >= cap.y + (k->kind == NodeKind::Terminal ? 0.0f : metrics::kCapsuleTitle));
    CHECK(k->y + k->h <= cap.y + cap.h);
  }
  for (const Node* k : {&in, &out}) {
    CHECK(k->w == 0.0f);
    const std::vector<Port>& ports = k == &in ? k->outputs : k->inputs;
    REQUIRE_FALSE(ports.empty());
    CHECK(ports[0].y >= metrics::kCapsuleTitle);
  }
  // TX.cable-look: the wires among them are hanging cables (two ends: the scene hangs them), as every other.
  size_t cables = 0;
  for (const Edge& e : pp.edges) {
    if (pp.nodes[e.from].capsule != u.view().patch().nodeOf(g) || pp.nodes[e.to].capsule != u.view().patch().nodeOf(g)) continue;
    ++cables;
    CHECK(e.cable);
    CHECK(e.points.size() == 2);
  }
  CHECK(cables == 4);  // In → ×, value → ×, × → Out, and (VC.1) the DC block's normal → ×
  // The title strip: a double-click closes it again (its panel).
  u.d.doubleClick(u.view().canvas().toDevice({cap.x + 40.0f, cap.y + metrics::kCapsuleTitle * 0.5f}));
  u.d.step();
  CHECK_FALSE(u.view().groupOpen(g));
  CHECK(u.node(g).groupPanel);
}

TEST_CASE("render: project-module-circuits (GU.5b: the Phase Accumulator and the VCA opened, each a circuit)") {
  ModuleUi u(false, true);
  u.view().setGroupOpen(u.m.pa.group, true);
  u.view().setGroupOpen(u.m.vca.group, true);
  u.d.tree().layoutNow();
  u.frame(u.m.pa.group);
  u.d.advance(0.1);
  auto img = u.d.render();
  REQUIRE_MESSAGE(img.ok(), (img.ok() ? "" : img.error().message));
  checkImage("project-module-circuits", *img);
}
