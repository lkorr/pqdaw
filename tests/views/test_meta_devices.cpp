// TMM.10: meta modules as chain devices in the views — a chain meta device's Device-view panel IS its face (BR.I: at
// 1:1, interactive: drags are one undo step each, double-click resets, the info view names the control),
// automation LEDs on the face's controls, the device menu's Meta Modules (the kind follows the slot: a Wavetable after
// a Phase accumulator continues its voices), presets load with the slot's kind, hot-swap keeps wires, the generic
// knob's exp0 law (Q167 8), a panel description's "face" control. Goldens: device-meta-chain, project-meta-chain.
#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <vector>

#include "../ui/golden_check.h"
#include "pq/core/time.h"
#include "pq/document/edit_devices.h"
#include "pq/document/edit_meta.h"
#include "pq/document/modules.h"
#include "pq/document/library_files.h"
#include "pq/document/meta.h"
#include "pq/dsp/curve.h"
#include "pq/document/main_path.h"
#include "pq/meta/envelope.h"
#include "pq/meta/registry.h"
#include "pq/meta/wavetable.h"
#include "pq/ui/controls.h"
#include "pq/ui/gpu.h"
#include "pq/ui/image.h"
#include "pq/ui/overlay.h"
#include "pq/ui/test_driver.h"
#include "pq/views/browser/library_load.h"
#include "pq/views/device_chain/device_chain.h"
#include "pq/views/devices/device_model.h"
#include "pq/views/panel/block_frame.h"
#include "pq/views/fake_transport.h"
#include "pq/views/meta/face_targets.h"
#include "pq/views/project_patch/project_patch_view.h"
#include "pq/views/shell/shell.h"
#include "pq/views/view_scenes.h"
#include "views_test_util.h"

using namespace pq;
using namespace pq::ui;
using namespace pq::views;

namespace {

const doc::DeviceLibrary& library() {
  static std::unique_ptr<doc::DeviceLibrary> lib = [] {
    auto r = doc::loadDeviceLibrary(std::string(PQ_TEST_DATA_DIR) + "/../stdlib");
    REQUIRE_MESSAGE(r.ok(), (r.ok() ? std::string() : r.error().message));
    return std::move(*r);
  }();
  return *lib;
}

Vec2 mid(const IRect& r) { return {static_cast<float>(r.x) + static_cast<float>(r.w) / 2.0f, static_cast<float>(r.y) + static_cast<float>(r.h) / 2.0f}; }

void checkScene(const std::string& name) {
  uint32_t w = 0, h = 0;
  viewSceneDefaultSize(name, w, h);
  GpuOptions o;
  o.validation = true;
  auto img = renderViewScene(name, {}, w, h, {}, o, &library());
  REQUIRE_MESSAGE(img.ok(), (img.ok() ? "" : img.error().message));
  const std::string path = std::string(PQ_TEST_DATA_DIR) + "/views/golden/" + name + ".png";
  auto ref = readPng(path);
  if (!ref) {
    (void)writePng(name + ".actual.png", *img);
    FAIL_CHECK("no golden " << name << ": wrote " << name << ".actual.png");
    return;
  }
  ImageDiff d;
  CHECK(pq::ui::test::matchesGolden(name, *img, *ref, true, &d));
  MESSAGE(name << ": " << pq::ui::test::describe(d));
}

// The shell over buildMetaChainProject, the Device view showing Meta Lead.
struct Ui {
  FakeTransport port;
  ViewContext ctx{port};
  TestDriver d{1280, 800};
  std::unique_ptr<Shell> shell;
  project_patch::MetaChainIds ids;

  // defaultHeight (BR.I): the Shell's own Device view height (auto: it follows the tallest panel), else 320.
  explicit Ui(bool defaultHeight = false) {
    ctx.setDeviceLibrary(&library());
    REQUIRE(project_patch::buildMetaChainProject(ctx.store(), &ids).ok());
    ctx.setShelved(kNothingShelved);  // SV.1: the shared code is reached through the Device view
    auto s = Shell::create(d.tree(), ctx);
    REQUIRE_MESSAGE(s.ok(), (s.ok() ? "" : s.error().message));
    shell = std::move(*s);
    if (!defaultHeight) dynamic_cast<Splitter&>(*d.find("main/body")).setPosition(320.0f);
    ctx.setSelectedTrack(ids.lead);
    ctx.setDetailVisible(true);
    ctx.setDetailMode(DetailMode::Device);
    d.tree().layoutNow();
  }
  ~Ui() { d.tree().setRoot(std::make_unique<Widget>()); }
  DeviceChainView& view() const {
    DeviceChainView* v = findDeviceChain(*shell);
    REQUIRE(v != nullptr);
    return *v;
  }
  size_t history() const { return ctx.store().history().cursor(); }
  const doc::Device& dev(doc::DeviceId id) const {
    const doc::Device* x = doc::findDevice(*ctx.doc(), id).device;
    REQUIRE(x != nullptr);
    return *x;
  }
  double wtValue(const char* p) const {
    return doc::metaParamValue(dev(ids.wt), "", meta::wavetableType(), static_cast<size_t>(meta::wavetableType().paramIndex(p)));
  }
  panel::BlockFrame& panel(doc::DeviceId id) {
    d.tree().layoutNow();
    panel::BlockFrame* p = view().panelOf(id);
    REQUIRE(p != nullptr);
    return *p;
  }
  // GU.13: a native engine's face is its module's panel (the face's sections and controls) in the frame's PanelHost.
  panel::PanelHost& faceControl(doc::DeviceId id) { return panel(id).host(); }
  // The block's signature as its frame shows it: its patch's in the form its place on the path gives it (the note source
  // reaching it: an instrument, else an effect: DeviceChainView's pathDevices).
  devices::DeviceSignature sig(doc::DeviceId id) const {
    doc::Device copy = dev(id);
    const doc::DeviceLoc l = doc::findDevice(*ctx.doc(), id);
    for (const doc::ChainStage& st : doc::trackStages(*ctx.doc(), *l.track))
      if (st.device != nullptr && st.device->id == id)
        copy.kind = st.in == doc::ChainSignal::Notes ? doc::DeviceKind::Instrument : doc::DeviceKind::AudioEffect;
    return devices::signatureOf(*library().patchOf(copy));
  }
  // A face-local point (world units) of device `id`'s face, in device px (the face is fitted into its control).
  Vec2 at(doc::DeviceId id, float x, float y, float worldW, float worldH) {
    const IRect r = faceControl(id).rect();
    const float s = std::min(static_cast<float>(r.w) / worldW, static_cast<float>(r.h) / worldH);
    const float ox = std::round(static_cast<float>(r.x) + (static_cast<float>(r.w) - worldW * s) * 0.5f);
    const float oy = std::round(static_cast<float>(r.y) + (static_cast<float>(r.h) - worldH * s) * 0.5f);
    return {ox + x * s, oy + y * s};
  }
  Vec2 wt(float x, float y) { return at(ids.wt, x, y, 204.0f, 248.0f); }
  Menu* lastMenu() {
    for (size_t i = shell->overlay().childCount(); i-- > 0;)
      if (auto* m = dynamic_cast<Menu*>(&shell->overlay().child(i))) return m;
    return nullptr;
  }
};

}  // namespace

TEST_CASE("meta devices (views): a chain meta device's panel is its face at 1:1, whatever the Device view's height (BR.I)") {
  Ui u;
  panel::BlockFrame& wp = u.panel(u.ids.wt);
  CHECK(wp.face().elementCount() > 1);  // its module's panel: the face's sections and plain controls
  CHECK(wp.title() == "Wavetable");
  // (GU.4: the Phase Accumulator is its module — a group, free beside it — and the Wavetable heads the path.)
  CHECK(doc::isGroupDevice(u.dev(u.ids.acc)));
  // BR.I: the face at 1:1 (was fitted to the view's height, 0.5 … 2), the frame as wide as it (or its title's minimum).
  const float s = u.d.tree().scale();
  const IRect fr = u.faceControl(u.ids.wt).rect();
  CHECK(u.faceControl(u.ids.wt).transform().scale == doctest::Approx(s).epsilon(1e-3));
  CHECK(static_cast<float>(fr.h) >= 248.0f * s);
  CHECK(static_cast<float>(fr.w) >= 204.0f * s);
  // The block after it (GU.11: a module where Auto Filter was — a group, its frame its panel) has no leaf frame.
  CHECK(u.view().panelOf(doc::mainPath(*u.ctx.doc(), *doc::findTrackPtr(*u.ctx.doc(), u.ids.lead)).blocks.at(1)->id) == nullptr);
  // A shorter Device view leaves the face's size alone (the chain scrolls instead).
  dynamic_cast<Splitter&>(*u.d.find("main/body")).setPosition(200.0f);
  u.d.tree().layoutNow();
  const IRect fr2 = u.faceControl(u.ids.wt).rect();
  CHECK(fr2.h == fr.h);
  CHECK(fr2.w == fr.w);
  CHECK(u.faceControl(u.ids.wt).transform().scale == doctest::Approx(s).epsilon(1e-3));
  CHECK(u.view().chainScroll().contentSize().h > u.view().chainViewport().h);
}

TEST_CASE("BR.I device view: at the default height a Wavetable shows 1:1 and whole; the height follows the chain (real dispatch)" * doctest::test_suite("shelved")) {
  Ui u(true);
  Splitter& body = dynamic_cast<Splitter&>(*u.d.find("main/body"));
  const float s = u.d.tree().scale();
  panel::PanelHost& h = u.faceControl(u.ids.wt);
  MESSAGE("Device view (auto): body " << body.position() << ", chain " << u.view().chainViewport().h << " of "
          << u.view().chainScroll().contentSize().h << ", Wavetable panel scale " << h.transform().scale / s);
  CHECK(u.ctx.viewPrefs().deviceViewHeight == 0.0f);
  CHECK(h.transform().scale == doctest::Approx(s).epsilon(1e-3));
  CHECK(body.position() > kDetailHeight);  // grown to the Wavetable (its panel is taller than the default's ~181 units)
  // Whole: no vertical scroll needed, the panel inside the chain's viewport.
  CHECK(u.view().chainScroll().contentSize().h <= u.view().chainViewport().h);
  CHECK(ui::intersect(h.rect(), u.view().chainViewport()) == h.rect());
  // A chain change: without the Wavetable the view shrinks back (not below the default); undo grows it again.
  const float grown = body.position();
  auto e = doc::ops::deleteDevices(*u.ctx.doc(), std::vector<doc::DeviceId>{u.ids.wt});
  REQUIRE(e.ok());
  REQUIRE(u.ctx.store().dispatch(e->command).ok());
  u.d.step();
  CHECK(body.position() < grown);
  CHECK(body.position() >= kDetailHeight);
  REQUIRE(u.ctx.undo());
  u.d.step();
  CHECK(body.position() == doctest::Approx(grown));
}

TEST_CASE("BR.I device view: a splitter drag sets the user's height (kept over chain changes); the chain scrolls to the panel's bottom; double-click: auto again" * doctest::test_suite("shelved")) {
  Ui u(true);
  Splitter& body = dynamic_cast<Splitter&>(*u.d.find("main/body"));
  const float s = u.d.tree().scale();
  const float autoH = body.position();
  // Drag the splitter's handle down 120 px: the Device view gets shorter than the Wavetable's panel.
  const IRect hr = body.handleRect();
  const Vec2 grab{static_cast<float>(hr.x) + 300.0f, static_cast<float>(hr.y) + static_cast<float>(hr.h) / 2.0f};
  u.d.drag(grab, {grab.x, grab.y + 120.0f}, 6);
  u.d.step();
  CHECK(body.position() == doctest::Approx(autoH - 120.0f / s).epsilon(0.02));
  CHECK(u.ctx.viewPrefs().deviceViewHeight == doctest::Approx(body.position()));
  // Still 1:1; the chain is taller than its view now and scrolls.
  panel::PanelHost& h = u.faceControl(u.ids.wt);
  CHECK(h.transform().scale == doctest::Approx(s).epsilon(1e-3));
  const IRect vp = u.view().chainViewport();
  REQUIRE(u.view().chainScroll().contentSize().h > vp.h);
  CHECK(h.rect().bottom() > vp.bottom());  // its bottom is below the view
  auto* vbar = dynamic_cast<Scrollbar*>(u.view().find("vscroll"));
  REQUIRE(vbar != nullptr);
  CHECK_FALSE(vbar->thumbRect().empty());  // a visible thumb
  // The wheel over the chain (the add slot: no control takes it) scrolls down until the panel's bottom shows.
  u.d.tree().layoutNow();
  const IRect add = u.view().addSlot()->rect();
  const Vec2 over{static_cast<float>(add.x) + static_cast<float>(add.w) / 2.0f, static_cast<float>(vp.y) + 10.0f};
  for (int i = 0; i < 20 && u.view().chainScroll().scrollY() < u.view().chainScroll().contentSize().h - vp.h; ++i) u.d.wheel(over, -1.0f);
  u.d.tree().layoutNow();
  CHECK(u.view().chainScroll().scrollY() > 0);
  CHECK(u.faceControl(u.ids.wt).rect().bottom() <= u.view().chainViewport().bottom());
  // Shift+wheel still scrolls sideways (where there is more chain to the right) and leaves the vertical position alone.
  const int32_t y0 = u.view().chainScroll().scrollY();
  (void)u.d.wheel(over, -1.0f, 0.0f, mod::kShift);
  CHECK(u.view().chainScroll().scrollY() == y0);
  // The user's height survives a chain change (the Wavetable deleted, then back).
  const float userH = body.position();
  auto e = doc::ops::deleteDevices(*u.ctx.doc(), std::vector<doc::DeviceId>{u.ids.wt});
  REQUIRE(e.ok());
  REQUIRE(u.ctx.store().dispatch(e->command).ok());
  u.d.step();
  CHECK(body.position() == doctest::Approx(userH));
  REQUIRE(u.ctx.undo());
  u.d.step();
  CHECK(body.position() == doctest::Approx(userH));
  // A double-click on the handle: back to auto (the prefs cleared, the height follows the Wavetable again).
  const IRect hr2 = body.handleRect();
  u.d.doubleClick({static_cast<float>(hr2.x) + 300.0f, static_cast<float>(hr2.y) + static_cast<float>(hr2.h) / 2.0f});
  u.d.step();
  CHECK(u.ctx.viewPrefs().deviceViewHeight == 0.0f);
  CHECK(body.position() == doctest::Approx(autoH));
  CHECK(u.view().chainScroll().contentSize().h <= u.view().chainViewport().h);
}

TEST_CASE("meta devices (views): the face's input socket shows where the chain is wired (TMM.10-fix1)") {
  Ui u;
  // GU.4: a second Wavetable after the Lead's (which heads the path, at the notes: no audio socket), where the
  // Phase accumulator's Wavetable was — the first one's voices into its phase.
  CHECK(u.sig(u.ids.wt).audioIn.empty());
  auto add = doc::ops::addMetaDevice(*u.ctx.doc(), u.ctx.store().ids(), u.ids.lead, "wavetable", 1);
  REQUIRE(add.ok());
  REQUIRE(u.ctx.store().dispatch(add->command).ok());
  const doc::DeviceId wt2 = add->devices.at(0);
  (void)u.panel(wt2);
  CHECK(u.sig(wt2).audioIn == "x");  // (GU.11: the type's own input; no chain-input choice any more)
}

TEST_CASE("meta devices (views): face drags in the Device view are one undo step each; double-click resets") {
  Ui u;
  const double s = u.d.tree().scale();
  // Wavetable fold knob: up 30 px (a full travel is the knob's on-screen extent, never less than 150 logical px).
  size_t h0 = u.history();
  Vec2 a = u.wt(38.0f, 212.0f);
  u.d.drag(a, {a.x, a.y - 30.0f}, 6);
  CHECK(u.history() == h0 + 1);
  CHECK(u.wtValue("fold") > 0.0);
  CHECK(u.wtValue("fold") <= 30.0 / (150.0 * s) + 1e-6);
  // Position slider: up 40 px.
  h0 = u.history();
  const double pos0 = u.wtValue("position");
  a = u.wt(178.0f, 172.0f - 94.0f * 0.2f);
  u.d.drag(a, {a.x, a.y - 40.0f}, 6);
  CHECK(u.history() == h0 + 1);
  CHECK(u.wtValue("position") > pos0);
  // (GU.4: the Phase accumulator face's arcs are gone with it: its module's knobs are panel elements,
  // tests/views/test_group_panels.cpp drags them through real dispatch.)
  // The panel follows (the face reads the document): nothing was rebuilt, the frames are the same widgets.
  panel::BlockFrame* before = u.view().panelOf(u.ids.wt);
  // Double-click the fold knob: reset, one step; undo brings it back.
  h0 = u.history();
  u.d.doubleClick(u.wt(38.0f, 212.0f));
  CHECK(u.history() == h0 + 1);
  CHECK(u.wtValue("fold") == 0.0);
  REQUIRE(u.ctx.undo());
  CHECK(u.wtValue("fold") > 0.0);
  CHECK(u.view().panelOf(u.ids.wt) == before);
  // Hovering a control names it in the info view.
  u.d.move(u.wt(89.0f, 212.0f));
  u.d.step();
  const InfoText info = u.faceControl(u.ids.wt).info();
  CHECK(std::string(info.title).find("Warp") != std::string::npos);
}

TEST_CASE("meta devices (views): automation LEDs and Show Automation sit on the face's controls") {
  Ui u;
  // (GU.4: on the Wavetable's face; it was the Phase accumulator's.)
  (void)u.panel(u.ids.wt);
  const std::optional<IRect> freq = u.view().controlRect(u.ids.wt, "position");
  REQUIRE(freq.has_value());
  const IRect face = u.faceControl(u.ids.wt).rect();
  CHECK(freq->x >= face.x - 1);
  CHECK(freq->right() <= face.right() + 1);
  // An automation lane on the Wavetable's position: its LED.
  auto l = std::make_shared<doc::AutomationLane>();
  l->id = u.ctx.store().ids().lane();
  l->param = doc::ParamRef::device(u.ids.wt, "position");
  l->paramName = "position";
  l->points.push_back({0, 0.0f, 0.0f, u.ctx.store().ids().breakpoint()});
  l->points.push_back({4 * kPpq, 0.8f, 0.0f, u.ctx.store().ids().breakpoint()});
  REQUIRE(u.ctx.store().dispatch(doc::AddAutomationLane{u.ids.lead, l}).ok());
  u.d.tree().layoutNow();
  const auto marks = u.view().automationMarks(u.ids.wt);
  REQUIRE(marks.size() == 1);
  CHECK(marks[0].first == "position");
  // TL.6: the face's control follows the envelope at the playhead (the engine's face reads the shown position).
  u.port.setPlayheadTick(2 * kPpq);
  u.view().applyAutomation();
  const std::shared_ptr<MetaFace> ef =
      u.faceControl(u.ids.wt).panelFace()->target().engineFace(doc::dataBinding(u.ids.wt), "", nullptr);
  REQUIRE(ef != nullptr);
  const int32_t pi = ef->type().paramIndex("position");
  REQUIRE(pi >= 0);
  const doc::Device* wd = doc::findDevice(*u.ctx.doc(), u.ids.wt).device;
  REQUIRE(wd != nullptr);
  CHECK(ef->target().value(static_cast<size_t>(pi)) ==
        doctest::Approx(dsp::evalCurve(doc::metaParamCurve(*wd, "", ef->type(), static_cast<size_t>(pi)), 0.4)).epsilon(1e-5));
  // A right-click on the arc offers its lane.
  u.d.click(mid(*freq), mod::kNone, PointerButton::Right);
  u.d.step();
  Menu* m = u.lastMenu();
  REQUIRE(m != nullptr);
  bool show = false;
  for (const MenuItem& it : m->items()) show = show || it.label == "Show Automation";
  CHECK(show);
}

namespace {
// What reaches block `d`'s main input along track `t`'s main path (meta.h trackStages).
template <class U>
doc::ChainSignal stageIn(const U& u, doc::TrackId t, doc::DeviceId d) {
  for (const doc::ChainStage& st : doc::trackStages(*u.ctx.doc(), *doc::findTrackPtr(*u.ctx.doc(), t)))
    if (st.device->id == d) return st.in;
  return doc::ChainSignal::None;
}
}  // namespace

TEST_CASE("meta devices (views): the device menu's Meta Modules — the kind follows the slot") {
  Ui u;
  // After the Lead's Wavetable: another.
  const doc::DeviceId one[1] = {u.ids.wt};
  u.view().select(one);
  std::vector<MenuItem> menu = u.view().deviceMenu();
  bool header = false;
  int32_t wtItem = -1;
  for (size_t i = 0; i < menu.size(); ++i) {
    header = header || menu[i].label == "Modules";
    if (header && menu[i].label == "   Wavetable") wtItem = static_cast<int32_t>(i);
  }
  CHECK(header);
  REQUIRE(wtItem >= 0);
  CHECK(menu[static_cast<size_t>(wtItem)].enabled);
  const size_t h0 = u.history();
  menu[static_cast<size_t>(wtItem)].onChoose();
  CHECK(u.history() == h0 + 1);
  const doc::Track& t = *doc::findTrackPtr(*u.ctx.doc(), u.ids.lead);
  const doc::MainPath path = doc::mainPath(*u.ctx.doc(), t);
  REQUIRE(path.blocks.size() == 3);  // the two Wavetables, Auto Filter
  CHECK(path.blocks[0]->id == u.ids.wt);
  const doc::Device& added = *path.blocks[1];
  CHECK(added.patch == "meta:wavetable");
  CHECK(added.kind == doc::DeviceKind::AudioEffect);
  {  // TMM.10-fix1: the voices reach both Wavetables (doc::trackStages; GU.4: the first at the notes)
    CHECK(stageIn(u, u.ids.lead, u.ids.wt) == doc::ChainSignal::Notes);
    CHECK(stageIn(u, u.ids.lead, added.id) == doc::ChainSignal::Voices);
  }
  // Every meta module fits every slot (no instrument-only or effect-only types).
  for (const MenuItem& m : menu)
    for (const meta::Type* x : metaModuleTypes())
      if (m.label == "   " + std::string(x->name)) CHECK(m.enabled);
  // Its panel is a face too.
  CHECK(u.panel(added.id).face().elementCount() > 1);
  // The browser and the menus name it by its type; GU.4: the modules by their names (no meta type of theirs).
  CHECK(deviceDisplayName(u.ctx, "meta:wavetable") == "Wavetable");
  CHECK(deviceDisplayName(u.ctx, std::string(doc::kModuleItemPrefix) + "phase_acc") == "Phase Accumulator");
  const std::vector<const meta::Type*> types = metaModuleTypes();
  CHECK(std::find(types.begin(), types.end(), &meta::wavetableType()) != types.end());
  for (const meta::Type* x : types) CHECK(x->id != "phase_acc");
  // SMU: one Sampler — the module (with the instruments); its engine is no Meta Module of its own anywhere.
  CHECK(std::count_if(menu.begin(), menu.end(), [](const MenuItem& m) { return m.label == "   Sampler"; }) == 1);
  for (const bool project : {false, true})
    for (const meta::Type* x : metaModuleTypes(project)) CHECK(x->id != "sampler");
}


TEST_CASE("meta devices (views): a preset loads with its slot's kind (state kept); hot-swap keeps the wires") {
  Ui u;
  // A preset of the Lead's Wavetable (an audio-effect kind: it continues the voices).
  doc::Device src = u.dev(u.ids.wt);
  auto text = doc::serializePreset(src, "Lead Table");
  REQUIRE(text.ok());
  const std::string dir = pq::views::test::tempDir("tmm10_presets");
  const std::string path = dir + "/Lead Table.pqpreset";
  std::ofstream(std::filesystem::path(dir) / "Lead Table.pqpreset", std::ios::binary) << *text;
  // Loaded first on Meta Bass: it becomes the instrument there (TX.all-free: first on the path, the notes reach it — a
  // block's kind means nothing on a track), with the same state.
  auto id = loadDeviceItem(u.ctx, path, DeviceSlot{u.ids.bass, 0});
  REQUIRE_MESSAGE(id.ok(), (id.ok() ? "" : id.error().message));
  const doc::Device& loaded = u.dev(*id);
  CHECK(stageIn(u, u.ids.bass, *id) == doc::ChainSignal::Notes);
  CHECK(loaded.params == src.params);
  REQUIRE(loaded.meta);
  CHECK(*loaded.meta == *src.meta);
  // Hot-swap the Lead's Wavetable for a fresh one: a wire into its position is kept (GU.4: was the Phase accumulator's
  // frequency).
  const doc::DeviceId lfo = [&] {
    auto e = doc::ops::addDevice(*u.ctx.doc(), u.ctx.store().ids(), u.ids.bass, "module:lfo", doc::DeviceKind::AudioEffect, doc::ops::kOffPath);
    REQUIRE(e.ok());
    REQUIRE(u.ctx.store().dispatch(e->command).ok());
    return e->devices.at(0);
  }();
  auto w = doc::ops::connectDepthWire(*u.ctx.doc(), u.ctx.store().ids(), lfo, "y", u.ids.wt, "position");
  REQUIRE_MESSAGE(w.ok(), (w.ok() ? "" : w.error().message));
  REQUIRE(u.ctx.store().dispatch(w->command).ok());
  const doc::ChainSignal before = stageIn(u, u.ids.lead, u.ids.wt);
  REQUIRE(hotSwapDevice(u.ctx, u.ids.wt, catalogItemPath("meta:wavetable")).ok());
  const doc::Device& swapped = u.dev(u.ids.wt);
  CHECK(swapped.patch == "meta:wavetable");
  CHECK(stageIn(u, u.ids.lead, u.ids.wt) == before);  // still where it was on the path
  // A module cannot hot-swap a device (it is a group of blocks): refused, saying why.
  CHECK_FALSE(hotSwapDevice(u.ctx, u.ids.wt, catalogItemPath(std::string(doc::kModuleItemPrefix) + "vca")).ok());
  bool kept = false;
  for (const doc::Wire& x : doc::wiresOf(*u.ctx.doc())) kept = kept || (x.to == u.ids.wt && x.param == "position");
  CHECK(kept);
}

TEST_CASE("meta devices (views): the generic knob follows exp0 (Q167 8)") {
  // (GU.4: on the Envelope's attack, exp0 k 15.87; it was the Phase accumulator's frequency.)
  const meta::Type& t = meta::envelopeType();
  auto pre = meta::prelude();
  const meta::Prelude::Entry* e = pre->find(&t);
  REQUIRE(e != nullptr);
  REQUIRE(e->notes.has_value());
  const devices::DeviceSignature sig = devices::signatureOf(*e->notes);
  const devices::ParamInfo* f = sig.findParam("attack");
  REQUIRE(f != nullptr);
  const meta::ParamSpec& spec = t.params[static_cast<size_t>(t.paramIndex("attack"))];
  CHECK(f->exp0 == doctest::Approx(spec.curveK));
  for (const double v : {0.0, 0.01, 0.1, 1.0, 10.0}) {
    CHECK(devices::toPosition(*f, v) == doctest::Approx(meta::valueToTravel(spec, v)).epsilon(1e-9));
    CHECK(devices::fromPosition(*f, meta::valueToTravel(spec, v)) == doctest::Approx(v).epsilon(1e-9));
  }
  CHECK(devices::toPosition(*f, 0.0) == 0.0);
}

TEST_CASE("render: device-meta-chain matches the golden image") { checkScene("device-meta-chain"); }

TEST_CASE("render: project-meta-chain matches the golden image") { checkScene("project-meta-chain"); }
