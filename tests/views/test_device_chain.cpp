// T4.1 the Device view through the real shell: the selected track's chain left → right, one frame per block of its
// main path (GU.11: a group — a module — shows its panel; GU.13: a leaf its synthetic panel of the same system); add (the device menu), reorder (dragging a title bar), remove (Delete), deactivate (`0`), copy / paste /
// duplicate (keys), a param drag and a structural const — each exactly one undo step; a param change from elsewhere
// repaints only its control. Golden: device-chain.

#include <doctest/doctest.h>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <vector>

#include "../support/blocks.h"
#include "pq/views/panel/group_panel_face.h"
#include "pq/document/edit_devices.h"
#include "pq/document/edit_tracks.h"
#include "pq/document/main_path.h"
#include "pq/document/modules_instruments.h"
#include "pq/document/racks.h"
#include "pq/document/samples.h"
#include "pq/ui/controls.h"
#include "pq/ui/gpu.h"
#include "pq/ui/image.h"
#include "pq/ui/overlay.h"
#include "pq/ui/test_driver.h"
#include "pq/views/clipboards.h"
#include "pq/views/device_chain/device_chain.h"
#include "pq/views/panel/block_frame.h"
#include "pq/views/fake_transport.h"
#include "pq/views/shell/shell.h"
#include "pq/views/view_scenes.h"
#include "../ui/golden_check.h"
#include "views_test_util.h"

using namespace pq;
using namespace pq::ui;
using namespace pq::views;
namespace fs = std::filesystem;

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

// The shell over a project with one MIDI track (the default instrument), shown in the Device view.
struct Ui {
  FakeTransport port;
  ViewContext ctx{port};
  TestDriver d{2200, 800};  // (GU.11: the default instrument group's frame is wide: the + slot in view)
  std::unique_ptr<Shell> shell;
  doc::TrackId keys, grp;

  Ui() {
    ctx.setDeviceLibrary(&library());
    doc::DocumentStore& st = ctx.store();
    auto run = [&](const doc::ops::EditResult& e) {
      REQUIRE(e.ok());
      REQUIRE(st.dispatch(e->command).ok());
      return *e;
    };
    keys = run(doc::ops::createTrack(*st.current(), st.ids(), doc::TrackKind::Midi, {}, "Keys")).tracks[0];
    grp = run(doc::ops::createTrack(*st.current(), st.ids(), doc::TrackKind::Group, {}, "Bus")).tracks[0];
    ctx.setShelved(kNothingShelved);  // SV.1: the shared code is reached through the Device view
    auto s = Shell::create(d.tree(), ctx);
    REQUIRE_MESSAGE(s.ok(), (s.ok() ? "" : s.error().message));
    shell = std::move(*s);
    dynamic_cast<Splitter&>(*d.find("main/body")).setPosition(300.0f);
    ctx.setSelectedTrack(keys);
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
  const doc::Track& track(doc::TrackId id) const { return *doc::findTrackPtr(*ctx.doc(), id); }
  // TX.all-free: the track's main path (what the Device view lists), in signal order.
  std::vector<std::string> chain(doc::TrackId id) const {
    std::vector<std::string> v;
    for (const doc::Device* dev : doc::mainPath(*ctx.doc(), track(id)).blocks) v.push_back(dev->name + (dev->active ? "" : "(off)"));
    return v;
  }
  size_t history() const { return ctx.store().history().cursor(); }
  // TX.all-free: the block at `slot` of the main path.
  doc::DeviceId onPath(doc::TrackId id, size_t slot) const { return doc::mainPath(*ctx.doc(), track(id)).blocks.at(slot)->id; }
  // GU.11: the element of group `group`'s panel (its frame) bound to block `control`'s value: its rect, device px.
  IRect element(doc::DeviceId group, doc::DeviceId control) {
    d.tree().layoutNow();
    Widget* f = view().frameOf(group);
    REQUIRE(f != nullptr);
    auto* host = dynamic_cast<panel::PanelHost*>(f->find("panel[" + std::to_string(group.value) + "]"));
    REQUIRE(host != nullptr);
    auto& face = static_cast<panel::GroupPanelFace&>(host->face());
    for (size_t i = 0; i < face.elementCount(); ++i)
      if (const doc::Binding* b = face.element(i).binding(); b != nullptr && b->device == control && b->name == doc::kValueParam) {
        const doc::PanelElement& e = face.element(i).desc();
        const Vec2 a = host->transform().map({e.x, e.y}), z = host->transform().map({e.x + e.w, e.y + e.h});
        return {static_cast<int32_t>(a.x), static_cast<int32_t>(a.y), static_cast<int32_t>(z.x - a.x), static_cast<int32_t>(z.y - a.y)};
      }
    FAIL("no element bound to the control");
    return {};
  }
  IRect frame(doc::DeviceId id) {
    d.tree().layoutNow();
    Widget* f = view().frameOf(id);
    REQUIRE(f != nullptr);
    return f->rect();
  }
  // Chooses the device menu item labelled `name` (the + slot's menu).
  void addFromMenu(const std::string& name) {
    Widget* slot = view().addSlot();
    REQUIRE(slot != nullptr);
    d.tree().layoutNow();
    d.click(mid(slot->rect()));
    Menu* menu = nullptr;
    for (size_t i = 0; i < shell->overlay().childCount() && !menu; ++i) menu = dynamic_cast<Menu*>(&shell->overlay().child(i));
    REQUIRE(menu != nullptr);
    for (int32_t i = 0; i < static_cast<int32_t>(menu->items().size()); ++i)
      if (menu->items()[static_cast<size_t>(i)].label == "   " + name) {
        menu->choose(i);
        d.step();
        return;
      }
    FAIL("no menu item " << name);
  }
};

}  // namespace

TEST_CASE("device view: shows the selected track's chain, one frame per block — a group's panel, a leaf's synthetic panel" * doctest::test_suite("shelved")) {
  Ui u;
  DeviceChainView& v = u.view();
  CHECK(v.track() == u.keys);
  // The default instrument: a group (GU.10) — its frame shows its panel / mini circuit, no leaf frame of its own.
  const doc::DeviceId inst = u.onPath(u.keys, 0);
  REQUIRE(doc::isGroupDevice(*doc::findDevice(*u.ctx.doc(), inst).device));
  REQUIRE(v.frameOf(inst) != nullptr);
  CHECK(v.panelOf(inst) == nullptr);
  // A module from the menu: its group's panel (elements bound to its value blocks).
  u.addFromMenu("Utility");
  const doc::DeviceId util = u.onPath(u.keys, 1);
  REQUIRE(v.frameOf(util) != nullptr);
  CHECK(v.panelOf(util) == nullptr);
  CHECK(u.element(util, test_blocks::member(*u.ctx.doc(), util, "Width")).w > 0);
  // A leaf (an atom block): GU.13 a synthetic panel of the group-panel system, one control element per param and setting.
  auto e = doc::ops::addDevice(*u.ctx.doc(), u.ctx.store().ids(), u.keys, "atom:gain", doc::DeviceKind::AudioEffect);
  REQUIRE_MESSAGE(e.ok(), (e.ok() ? "" : e.error().message));
  REQUIRE(u.ctx.store().dispatch(e->command).ok());
  const doc::DeviceId atom = e->devices.at(0);
  panel::BlockFrame* p = v.panelOf(atom);
  REQUIRE(p != nullptr);
  const doc::Device& ad = *doc::findDevice(*u.ctx.doc(), atom).device;
  CHECK(ad.patch == "atom:gain");
  u.d.tree().layoutNow();
  const devices::DeviceSignature sig = devices::signatureOf(*library().patchOf(ad));
  for (const devices::ParamInfo& pi : sig.params)
    if (!pi.hidden) CHECK_MESSAGE(v.controlRect(atom, pi.name).has_value(), pi.name);
  for (const devices::ConstInfo& ci : sig.consts) {
    bool found = false;
    for (size_t i = 0; i < p->face().elementCount(); ++i)
      if (const doc::Binding* b = p->face().element(i).binding(); b != nullptr && *b == doc::settingBinding(atom, ci.name)) found = true;
    CHECK_MESSAGE(found, ci.name);
  }
  // Selecting another track shows its (empty) chain.
  u.ctx.setSelectedTrack(u.grp);
  CHECK(v.track() == u.grp);
  CHECK(v.frameOf(inst) == nullptr);
}

TEST_CASE("device view: add, reorder, remove, deactivate, copy / paste and duplicate are one undo step each" * doctest::test_suite("shelved")) {
  Ui u;
  DeviceChainView& v = u.view();
  const size_t h0 = u.history();
  // Add from the device menu (after the selected device, else at the end).
  u.addFromMenu("Utility");
  CHECK(u.history() == h0 + 1);
  u.addFromMenu("Saturator");
  CHECK(u.history() == h0 + 2);
  CHECK(u.chain(u.keys) == std::vector<std::string>{"Basic Synth", "Utility", "Saturator"});
  const doc::DeviceId util = u.onPath(u.keys, 1), sat = u.onPath(u.keys, 2);
  CHECK(v.selection().size() == 1);
  CHECK(v.selection()[0] == sat);  // the new device is selected

  // Reorder: drag Saturator's title bar left of Utility's.
  const IRect fs = u.frame(sat), fu = u.frame(util);
  u.d.drag({static_cast<float>(fs.x + fs.w / 2), static_cast<float>(fs.y + 18)}, {static_cast<float>(fu.x + 10), static_cast<float>(fu.y + 18)}, 8);
  CHECK(u.history() == h0 + 3);
  CHECK(u.chain(u.keys) == std::vector<std::string>{"Basic Synth", "Saturator", "Utility"});
  // TX.all-free: the path has no order rule — dragged to the far left, the Utility goes before the instrument (one
  // step; undone here).
  const IRect fu2 = u.frame(util), fi = u.frame(u.onPath(u.keys, 0));
  u.d.drag({static_cast<float>(fu2.x + fu2.w / 2), static_cast<float>(fu2.y + 18)}, {static_cast<float>(fi.x + 2), static_cast<float>(fi.y + 18)}, 8);
  CHECK(u.history() == h0 + 4);
  CHECK(u.chain(u.keys) == std::vector<std::string>{"Utility", "Basic Synth", "Saturator"});
  REQUIRE(u.ctx.undo());
  CHECK(u.chain(u.keys) == std::vector<std::string>{"Basic Synth", "Saturator", "Utility"});
  // Onto the Saturator's left half: between the instrument and the Saturator.
  const IRect fu4 = u.frame(util), fs4 = u.frame(sat);
  u.d.drag({static_cast<float>(fu4.x + fu4.w / 2), static_cast<float>(fu4.y + 18)}, {static_cast<float>(fs4.x + 10), static_cast<float>(fs4.y + 18)}, 8);
  CHECK(u.history() == h0 + 4);
  CHECK(u.chain(u.keys) == std::vector<std::string>{"Basic Synth", "Utility", "Saturator"});

  // Deactivate: select Saturator (its title bar), `0`.
  const IRect fs1 = u.frame(sat);
  u.d.click({static_cast<float>(fs1.x + fs1.w / 2), static_cast<float>(fs1.y + 18)});
  REQUIRE(v.selection().size() == 1);
  CHECK(v.selection()[0] == sat);
  CHECK(u.d.press("0") == KeyResult::Action);
  CHECK(u.history() == h0 + 5);
  CHECK(u.chain(u.keys) == std::vector<std::string>{"Basic Synth", "Utility", "Saturator(off)"});
  CHECK_FALSE(doc::findDevice(*u.ctx.doc(), sat).device->active);

  // Keys: select Utility (a click on its title), Ctrl+D duplicates, 0 toggles, Ctrl+C / Ctrl+V on the group, Delete.
  const IRect fu3 = u.frame(util);
  u.d.click({static_cast<float>(fu3.x + fu3.w / 2), static_cast<float>(fu3.y + 18)});
  REQUIRE(v.selection().size() == 1);
  CHECK(v.selection()[0] == util);
  CHECK(u.d.press("Ctrl+D") == KeyResult::Action);
  CHECK(u.history() == h0 + 6);
  CHECK(u.chain(u.keys) == std::vector<std::string>{"Basic Synth", "Utility", "Utility", "Saturator(off)"});
  CHECK(u.d.press("0") == KeyResult::Action);  // the duplicate is selected now
  CHECK(u.history() == h0 + 7);
  CHECK(u.chain(u.keys) == std::vector<std::string>{"Basic Synth", "Utility", "Utility(off)", "Saturator(off)"});
  CHECK(u.d.press("Ctrl+C") == KeyResult::Action);
  u.ctx.setSelectedTrack(u.grp);
  u.d.click(mid(v.rect()));  // focus the view (empty space)
  CHECK(u.d.press("Ctrl+V") == KeyResult::Action);
  CHECK(u.history() == h0 + 8);
  CHECK(u.chain(u.grp) == std::vector<std::string>{"Utility(off)"});
  u.ctx.setSelectedTrack(u.keys);
  const IRect fs2 = u.frame(sat);
  u.d.click({static_cast<float>(fs2.x + fs2.w / 2), static_cast<float>(fs2.y + 18)});
  CHECK(u.d.press("Delete") == KeyResult::Action);
  CHECK(u.history() == h0 + 9);
  CHECK(u.chain(u.keys) == std::vector<std::string>{"Basic Synth", "Utility", "Utility(off)"});

  // Every step undoes on its own, back to the start.
  for (size_t k = 0; k < 9; ++k) REQUIRE(u.ctx.undo());
  CHECK(u.chain(u.keys) == std::vector<std::string>{"Basic Synth"});
  CHECK(u.chain(u.grp).empty());
}

TEST_CASE("device view (AU.8, real dispatch): a drag takes every selected device along, in order, as one undo step; a plain click "
          "on one of several leaves it alone selected" * doctest::test_suite("shelved")) {
  Ui u;
  DeviceChainView& v = u.view();
  u.addFromMenu("Utility");
  u.addFromMenu("Saturator");
  u.addFromMenu("Utility");
  using Ids = std::vector<doc::DeviceId>;
  const auto path = [&] { return Ids{u.onPath(u.keys, 0), u.onPath(u.keys, 1), u.onPath(u.keys, 2), u.onPath(u.keys, 3)}; };
  const Ids start = path();
  const doc::DeviceId synth = start[0], a = start[1], b = start[2], c = start[3];
  const auto title = [&](doc::DeviceId id) {
    const IRect f = u.frame(id);
    return Vec2{static_cast<float>(f.x + f.w / 2), static_cast<float>(f.y + 18)};
  };
  const auto selected = [&] { return Ids(v.selection().begin(), v.selection().end()); };
  // Drags the title of `grip` to `to`; the path is then `now`, one undo step, there and back.
  const auto drag = [&](doc::DeviceId grip, Vec2 to, const Ids& now) {
    const Ids was = path();
    const size_t h = u.history();
    u.d.drag(title(grip), to, 8);
    CHECK(u.history() == h + 1);
    CHECK(path() == now);
    CHECK(selected().size() == 2);  // still the two, for the next edit
    REQUIRE(u.ctx.undo());
    CHECK(path() == was);
    REQUIRE(u.ctx.redo());
    CHECK(path() == now);
  };
  // The first two behind the third, gripped by either.
  u.d.click(title(b));
  u.d.click(title(a), mod::kCtrl);
  REQUIRE(selected().size() == 2);
  const IRect fc = u.frame(c);
  drag(a, {static_cast<float>(fc.right() - 6), static_cast<float>(fc.y + 18)}, {synth, c, a, b});
  REQUIRE(u.ctx.undo());
  u.d.click(title(a));
  u.d.click(title(b), mod::kCtrl);
  const IRect fc2 = u.frame(c);
  drag(b, {static_cast<float>(fc2.right() - 6), static_cast<float>(fc2.y + 18)}, {synth, c, a, b});
  REQUIRE(u.ctx.undo());
  // Two that are not neighbours: dropped at the first one's own place, the other joins it there.
  u.d.click(title(a));
  u.d.click(title(c), mod::kCtrl);
  const IRect fa = u.frame(a);
  drag(c, {static_cast<float>(fa.x + 10), static_cast<float>(fa.y + 18)}, {synth, a, c, b});
  REQUIRE(u.ctx.undo());

  // Neighbours dropped in front of, between or behind themselves: nothing moved, nothing to undo.
  u.d.click(title(a));
  u.d.click(title(b), mod::kCtrl);
  const size_t h = u.history();
  const IRect na = u.frame(a), nb = u.frame(b);
  for (const float x : {static_cast<float>(na.x + 10), static_cast<float>(nb.x + 10), static_cast<float>(nb.right() - 6)}) {
    INFO(x);
    u.d.drag(title(a), {x, static_cast<float>(na.y + 18)}, 8);
    CHECK(path() == start);
    CHECK(u.history() == h);
    CHECK(selected().size() == 2);
  }

  // Esc: nothing moved, nothing to undo, both still selected.
  u.d.move(title(a));
  u.d.down(title(a));
  u.d.move({title(a).x + 200.0f, title(a).y});
  CHECK(u.d.press("Escape") == KeyResult::Widget);
  u.d.up({title(a).x + 200.0f, title(a).y});
  CHECK(path() == start);
  CHECK(u.history() == h);
  CHECK(selected().size() == 2);
  // A click without a drag: that one alone; with Ctrl it is taken out, as before.
  u.d.click(title(a));
  CHECK(selected() == Ids{a});
  u.d.click(title(b), mod::kCtrl);
  u.d.click(title(a), mod::kCtrl);
  CHECK(selected() == Ids{b});
  CHECK(u.history() == h);
}

TEST_CASE("device view: a param drag is one undo step of Param changes; a const is one structural step") {
  Ui u;
  u.addFromMenu("Saturator");
  const doc::DeviceId sat = u.onPath(u.keys, 1);
  const doc::DeviceId drive = test_blocks::member(*u.ctx.doc(), sat, "Drive");
  REQUIRE(drive.valid());
  const double v0 = doc::findDevice(*u.ctx.doc(), drive).device->param(doc::kValueParam) != nullptr
                        ? doc::findDevice(*u.ctx.doc(), drive).device->param(doc::kValueParam)->value
                        : 0.5;
  const size_t h0 = u.history();
  // GU.11: the Drive knob of the Saturator's panel (an element bound to its Drive value block).
  const Vec2 c = mid(u.element(sat, drive));
  u.d.drag(c, {c.x, c.y - 40.0f}, 6);
  CHECK(u.history() == h0 + 1);
  const doc::ChangeSet& cs = u.ctx.store().history().entries()[h0].changes;
  CHECK(cs.paramOnly());
  REQUIRE(cs.params.size() == 1);
  CHECK(cs.params[0] == doc::ParamRef::device(drive, std::string(doc::kValueParam)));
  const doc::Device& d = *doc::findDevice(*u.ctx.doc(), drive).device;
  REQUIRE(d.param(doc::kValueParam) != nullptr);
  CHECK(d.param(doc::kValueParam)->value > v0);  // up (GU.1: the param stores the knob position)
  // A structural const through a leaf's panel target (an atom block's setting): one structural step, shown back.
  auto e = doc::ops::addDevice(*u.ctx.doc(), u.ctx.store().ids(), u.keys, "atom:gain", doc::DeviceKind::AudioEffect);
  REQUIRE_MESSAGE(e.ok(), (e.ok() ? "" : e.error().message));
  REQUIRE(u.ctx.store().dispatch(e->command).ok());
  const doc::DeviceId atom = e->devices.at(0);
  const size_t h1 = u.history();
  REQUIRE(u.view().panelOf(atom) != nullptr);
  panel::PanelTarget& target = u.view().panelOf(atom)->target();  // GU.13: the document's panel target
  const doc::Binding sb = doc::settingBinding(atom, "start");
  REQUIRE(target.info(sb).valid);
  const double p0 = target.position(sb);
  const double want = p0 > 0.5 ? 0.0 : 1.0;
  target.setOnce(sb, want, "Set");
  CHECK(u.history() == h1 + 1);
  CHECK(u.ctx.store().history().entries()[h1].changes.structural());
  REQUIRE(doc::findDevice(*u.ctx.doc(), atom).device->setting("start") != nullptr);
  CHECK(target.position(sb) == doctest::Approx(want));
  REQUIRE(u.ctx.undo());
  CHECK(target.position(sb) == doctest::Approx(p0));  // undo comes back to the panel
}

TEST_CASE("device view: a param change from elsewhere repaints only its control") {
  // GU.11 / GU.13: on a generic knob — a rack's macro (its macro panel: a panel of the one system), on the Bus track (no group frame beside it: a
  // group frame repaints its whole panel or mini circuit on any document change; a native engine's face is one
  // control).
  Ui u;
  auto add = doc::ops::addDevice(*u.ctx.doc(), u.ctx.store().ids(), u.grp, std::string(doc::kAudioEffectRack), doc::DeviceKind::AudioEffect);
  REQUIRE_MESSAGE(add.ok(), (add.ok() ? "" : add.error().message));
  REQUIRE(u.ctx.store().dispatch(add->command).ok());
  const doc::DeviceId rack = add->devices.at(0);
  {  // macro 1 mapped (an unmapped macro has no value): onto a Value block in the rack's first chain, off its series
    const std::optional<doc::RackInfo> ri = doc::rackOf(*u.ctx.doc(), rack);
    REQUIRE(ri.has_value());
    REQUIRE_FALSE(ri->chains.empty());
    auto v = doc::ops::addDevice(*u.ctx.doc(), u.ctx.store().ids(), u.grp, std::string(doc::kValueDevice), doc::DeviceKind::AudioEffect,
                                 doc::ops::kOffPath);
    REQUIRE(v.ok());
    REQUIRE(u.ctx.store().dispatch(v->command).ok());
    auto g = doc::ops::setDeviceGroup(*u.ctx.doc(), u.ctx.store().ids(), &library(), v->devices.at(0), ri->chains[0].id);
    REQUIRE_MESSAGE(g.ok(), (g.ok() ? "" : g.error().message));
    REQUIRE(u.ctx.store().dispatch(g->command).ok());
    auto m = doc::ops::mapMacro(*u.ctx.doc(), u.ctx.store().ids(), rack, 0, v->devices.at(0), std::string(doc::kValueParam));
    REQUIRE_MESSAGE(m.ok(), (m.ok() ? "" : m.error().message));
    REQUIRE(u.ctx.store().dispatch(m->command).ok());
  }
  u.ctx.setSelectedTrack(u.grp);
  u.d.tree().layoutNow();
  // (a first change: the shell shows the project changed — the change below is the one measured)
  REQUIRE(u.ctx.store().dispatch(doc::ops::setMacroValue(*u.ctx.doc(), rack, 0, 0.25 * doc::kMacroMax)->command).ok());
  u.d.step();
  u.d.step();  // settle: nothing damaged
  panel::BlockFrame* panel = u.view().panelOf(rack);
  REQUIRE(panel != nullptr);
  const std::optional<IRect> knob = u.view().controlRect(rack, "macro1");
  REQUIRE(knob.has_value());
  auto e = doc::ops::setMacroValue(*u.ctx.doc(), rack, 0, 0.75 * doc::kMacroMax);
  REQUIRE(e.ok());
  REQUIRE(u.ctx.store().dispatch(e->command).ok());
  CHECK(panel->target().position(doc::controlBinding(rack, "macro1")) == doctest::Approx(0.75).epsilon(1e-9));
  IRect rects[Damage::kMaxRects];
  int64_t area = 0;
  const uint32_t n = u.d.tree().damageRects(rects, area);
  REQUIRE(n >= 1);
  const IRect rf = u.view().frameOf(rack)->rect();
  for (uint32_t i = 0; i < n; ++i) {  // inside the control (a knob may damage its value readout with it)
    const IRect& r = rects[i];
    const IRect& w = *knob;
    // (GU.9: the rack frame's strip — its left column — follows every edit of what the rack derives from)
    if (r.x >= rf.x && r.right() <= rf.x + 40) continue;
    CAPTURE(r.x);
    CAPTURE(r.y);
    CAPTURE(r.w);
    CAPTURE(r.h);
    CHECK(r.x >= w.x - 40);
    CHECK(r.right() <= w.right() + 40);
    CHECK(r.y >= w.y - 40);
    CHECK(r.bottom() <= w.bottom() + 40);
  }
  CHECK(area < static_cast<int64_t>(panel->rect().w) * panel->rect().h / 4 + 40LL * rf.h);
}

TEST_CASE("render: device-chain matches the golden image" * doctest::test_suite("shelved")) {
  uint32_t w = 0, h = 0;
  viewSceneDefaultSize("device-chain", w, h);
  GpuOptions o;
  o.validation = true;
  auto img = renderViewScene("device-chain", {}, w, h, {}, o, &library());
  REQUIRE_MESSAGE(img.ok(), (img.ok() ? "" : img.error().message));
  const std::string path = std::string(PQ_TEST_DATA_DIR) + "/views/golden/device-chain.png";
  auto ref = readPng(path);
  if (!ref) (void)writePng("device-chain.actual.png", *img);
  REQUIRE_MESSAGE(ref.ok(), (ref.ok() ? "" : ref.error().message));
  ImageDiff d;
  CHECK(pq::ui::test::matchesGolden("device-chain", *img, *ref, true, &d));
  MESSAGE("device-chain: " << pq::ui::test::describe(d));
}

namespace pq::views {
std::vector<doc::PluginRef> demoPluginCatalog();  // pq/views/browser/demo_index.h (not included: its `library` namespace)
}

TEST_CASE("device view (DU.1): Ctrl+D duplicates every kind of effect — a module group, an Audio Effect Rack with its "
          "chains, a plugin — right after it, the copy selected, one step each (real dispatch)") {
  Ui u;
  DeviceChainView& v = u.view();
  u.addFromMenu("Utility");
  u.addFromMenu("Audio Effect Rack");
  {
    doc::PluginRef ref;
    for (const doc::PluginRef& r : demoPluginCatalog())
      if (r.name == "Tape Echo") ref = r;
    REQUIRE(!ref.uid.empty());
    auto e = doc::ops::addPluginDevice(*u.ctx.doc(), u.ctx.store().ids(), u.keys, ref, false, doc::kAppend);
    REQUIRE(e.ok());
    REQUIRE(u.ctx.store().dispatch(e->command).ok());
  }
  u.d.tree().layoutNow();
  REQUIRE(u.chain(u.keys).size() == 4);
  auto deviceCount = [&] { return u.track(u.keys).devices.size(); };
  // The devices inside group `g` at any depth.
  auto inside = [&](doc::DeviceId g) {
    size_t n = 0;
    for (const doc::DevicePtr& x : u.track(u.keys).devices)
      for (doc::DeviceId up = x->group; up.valid(); up = doc::findDevice(*u.ctx.doc(), up).device->group)
        if (up == g) {
          ++n;
          break;
        }
    return n;
  };
  for (size_t slot : {3u, 2u, 1u}) {  // the plugin, the rack, Utility (each copy lands right after its original; last first: the frames before stay in view)
    const doc::DeviceId id = u.onPath(u.keys, slot);
    const std::string name = u.chain(u.keys)[slot];
    const size_t h = u.history(), n0 = deviceCount();
    const IRect f = u.frame(id);
    u.d.click({static_cast<float>(f.x + f.w / 2), static_cast<float>(f.y + 18)});
    INFO("slot " << slot << " " << name);
    REQUIRE(v.selection().size() == 1);
    REQUIRE(v.selection()[0] == id);
    CHECK(u.d.press("Ctrl+D") == KeyResult::Action);
    CHECK(u.history() == h + 1);
    REQUIRE(u.chain(u.keys).size() > slot + 1);
    CHECK(u.chain(u.keys)[slot + 1] == name);
    const doc::DeviceId copy = u.onPath(u.keys, slot + 1);
    CHECK(copy != id);
    REQUIRE(v.selection().size() >= 1);
    CHECK(v.selection()[0] == copy);
    // A group's contents come along: the track grows by the block and everything inside it.
    CHECK(deviceCount() == n0 + 1 + inside(id));
    CHECK(doc::findDevice(*u.ctx.doc(), copy).device->patch == doc::findDevice(*u.ctx.doc(), id).device->patch);
  }
  CHECK(u.chain(u.keys).size() == 7);
}

TEST_CASE("device view (AQ.7): Ctrl+X and Ctrl+V move a module and a rack whole, in one step each, also with both "
          "selected (real dispatch)") {
  Ui u;
  DeviceChainView& v = u.view();
  u.addFromMenu("Utility");
  u.addFromMenu("Audio Effect Rack");
  u.d.tree().layoutNow();
  REQUIRE(u.chain(u.keys).size() == 3);
  const std::vector<std::string> names = u.chain(u.keys);
  const size_t blocks = u.track(u.keys).devices.size();
  const doc::DeviceId util = u.onPath(u.keys, 1), rack = u.onPath(u.keys, 2);
  const auto panelOf = [&](doc::DeviceId d) {
    const doc::Device* x = doc::findDevice(*u.ctx.doc(), d).device;
    REQUIRE(x != nullptr);
    return x->panel ? x->panel->elements.size() : size_t{0};
  };
  const size_t face = panelOf(util);
  REQUIRE(face > 0);
  const auto click = [&](doc::DeviceId id, Mods mods) {
    const IRect f = u.frame(id);
    u.d.click({static_cast<float>(f.x + f.w / 2), static_cast<float>(f.y + 18)}, mods);
  };
  click(util, mod::kNone);
  click(rack, mod::kCtrl);
  REQUIRE(v.selection().size() == 2);
  const size_t h = u.history();
  CHECK(u.d.press("Ctrl+X") == KeyResult::Action);
  CHECK(u.history() == h + 1);
  u.d.tree().layoutNow();
  REQUIRE(u.chain(u.keys).size() == 1);
  // (one clipboard with the circuit's: everything that went is in it)
  CHECK(u.ctx.blockClipboard().devices.size() == blocks - u.track(u.keys).devices.size());
  CHECK(u.d.press("Ctrl+V") == KeyResult::Action);
  CHECK(u.history() == h + 2);
  u.d.tree().layoutNow();
  CHECK(u.chain(u.keys) == names);
  CHECK(u.track(u.keys).devices.size() == blocks);
  CHECK(panelOf(u.onPath(u.keys, 1)) == face);
  const std::vector<doc::RackInfo> racks = doc::findRacks(*u.ctx.doc(), u.track(u.keys));
  REQUIRE(racks.size() == 1);
  CHECK(v.selection().size() == 2);  // (what was pasted, its frames)
  // The synth on slot 0 is not doubled: a track plays one instrument.
  click(u.onPath(u.keys, 0), mod::kNone);
  const size_t h2 = u.history();
  (void)u.d.press("Ctrl+D");
  CHECK(u.history() == h2);
  CHECK(u.chain(u.keys) == names);
}

// TB.1: the document names a plugin's state as last SAVED; what it is set to now goes with the copy.
TEST_CASE("device view (TB.1, real dispatch): a pasted plugin starts as the original was at Ctrl+C, a duplicated one as it is now; blocks "
          "that play samples are not pasted into another project") {
  Ui u;
  std::vector<uint8_t> live{1, 2, 3};
  std::vector<std::pair<doc::DeviceId, std::vector<uint8_t>>> seeded;
  doc::PluginRef ref;
  for (const doc::PluginRef& r : demoPluginCatalog())
    if (r.name == "Tape Echo") ref = r;
  auto e = doc::ops::addPluginDevice(*u.ctx.doc(), u.ctx.store().ids(), u.keys, ref, false, doc::kAppend);
  REQUIRE(e.ok());
  REQUIRE(u.ctx.store().dispatch(e->command).ok());
  const doc::DeviceId fx = e->devices.at(0);
  u.ctx.setPluginStateHooks([&](doc::DeviceId d) { return d == fx ? live : std::vector<uint8_t>{}; },
                            [&](doc::DeviceId d, std::vector<uint8_t> s) {
                              CHECK(doc::findDevice(*u.ctx.doc(), d).device == nullptr);  // before the edit: it is made with it
                              seeded.emplace_back(d, std::move(s));
                            });
  const auto click = [&](doc::DeviceId id) {
    const IRect f = u.frame(id);
    u.d.click({static_cast<float>(f.x + f.w / 2), static_cast<float>(f.y + 18)});
  };
  click(fx);
  CHECK(u.d.press("Ctrl+C") == KeyResult::Action);
  live = {9};
  CHECK(u.d.press("Ctrl+V") == KeyResult::Action);
  REQUIRE(seeded.size() == 1);
  CHECK(seeded[0].first == u.onPath(u.keys, 2));
  CHECK(seeded[0].second == std::vector<uint8_t>{1, 2, 3});
  click(fx);
  CHECK(u.d.press("Ctrl+D") == KeyResult::Action);
  REQUIRE(seeded.size() == 2);
  CHECK(seeded[1].first == u.onPath(u.keys, 2));
  CHECK(seeded[1].second == std::vector<uint8_t>{9});
  u.ctx.setPluginStateHooks({}, {});

  // Another project (the same ids): the plugin comes over, a Sampler too (TB.9; one whose sample its own project does not
  // know plays none, not whatever has that id here).
  const auto another = [&] {
    u.ctx.store().reset(u.ctx.doc());
    u.ctx.setSelectedTrack(u.keys);
    u.d.tree().layoutNow();
  };
  another();
  const size_t n = u.chain(u.keys).size();
  CHECK(u.view().paste());
  CHECK(u.chain(u.keys).size() == n + 1);
  doc::IdSource local;
  doc::SamplerOptions o;
  o.sample = 1;
  u.ctx.setBlockClipboard(doc::ops::deviceSetOf(doc::samplerBlocks(local, o)));
  another();
  CHECK(u.view().paste());
  std::vector<uint32_t> played;
  for (const doc::DevicePtr& d : u.track(u.keys).devices) doc::metaSamplesOf(*d, played);
  CHECK(played.empty());
}

// TB.9: two projects open side by side share the clipboard.
TEST_CASE("device view (TB.9, real dispatch): a Sampler copied in one project is pasted in another with its sample; the first may be "
          "closed; a take of an unsaved project comes along") {
  const fs::path home = fs::temp_directory_path() / "pq_test_carry_views";
  fs::remove_all(home);
  for (const char* d : {"a/unsaved/1", "b/unsaved/2", "files"}) fs::create_directories(home / d);
  const auto u8 = [](const fs::path& p) {
    const std::u8string s = p.generic_u8string();
    return std::string(s.begin(), s.end());
  };
  std::ofstream(home / "files" / "kick.wav", std::ios::binary) << "kick, as bytes";
  std::ofstream(home / "a/unsaved/1/take.wav", std::ios::binary) << "a take, as bytes";
  auto shared = std::make_shared<Clipboards>();
  shared->setFolder(u8(home / "s" / "cache" / "clipboard"));
  auto unsavedIn = [&](ViewContext& c, const char* root, const char* dir) {
    ViewContext::UnsavedRecordings un;
    un.root = u8(home / root);
    un.current = u8(home / root / dir);
    c.setUnsavedRecordings(un);
    c.setClipboards(shared);
  };
  const auto probe = [](std::string_view) -> Result<doc::SampleProbe> { return doc::SampleProbe{4800, 48000.0, 1}; };
  Ui b;
  unsavedIn(b.ctx, "b/unsaved", "2");
  // b has other samples: the ids do not agree.
  for (const char* n : {"x.wav", "y.wav"}) {
    std::ofstream(home / "files" / n, std::ios::binary) << n;
    auto r = doc::makeSampleRef(b.ctx.store().ids(), u8(home / "files" / n), {}, probe);
    REQUIRE(r.ok());
    REQUIRE(b.ctx.store().dispatch(doc::AddSample{*r}).ok());
  }
  auto a = std::make_unique<Ui>();
  unsavedIn(a->ctx, "a/unsaved", "1");
  std::vector<doc::SampleRef> refs;
  std::vector<uint32_t> ids;
  for (const fs::path& f : {home / "files" / "kick.wav", home / "a/unsaved/1/take.wav"}) {
    auto r = doc::makeSampleRef(a->ctx.store().ids(), u8(f), {}, probe);
    REQUIRE(r.ok());
    REQUIRE(a->ctx.store().dispatch(doc::AddSample{*r}).ok());
    ids.push_back(r->id.value);
    refs.push_back(*r);
  }
  const auto paste = [&](uint32_t sample) {
    doc::SamplerOptions o;
    o.sample = sample;
    a->ctx.setBlockClipboard(doc::ops::deviceSetOf(doc::samplerBlocks(a->ctx.store().ids(), o)));
    b.ctx.setSelectedTrack(b.keys);
    b.d.tree().layoutNow();
    const size_t undo = b.ctx.store().history().cursor();
    REQUIRE(b.view().paste());
    CHECK(b.ctx.store().history().cursor() == undo + 1);
    std::vector<uint32_t> played;
    for (const doc::DevicePtr& d : b.track(b.keys).devices) doc::metaSamplesOf(*d, played);
    REQUIRE_FALSE(played.empty());
    const doc::SampleRef* r = doc::findSample(*b.ctx.doc(), doc::SampleId{played.back()});
    REQUIRE(r != nullptr);
    return *r;
  };
  // A file somewhere: referenced there. Pasted twice it is one entry.
  const size_t table = doc::samplesOf(*b.ctx.doc()).size();
  const doc::SampleRef kick = paste(ids[0]);
  CHECK(kick.displayName == "kick");
  CHECK(fs::equivalent(fs::path(std::u8string(kick.path.begin(), kick.path.end())), home / "files" / "kick.wav"));
  CHECK(b.ctx.status() == "Pasted: 1 sample added to the project");
  CHECK(paste(ids[0]).id == kick.id);
  CHECK(doc::samplesOf(*b.ctx.doc()).size() == table + 1);
  // In its own project, after what added the sample there was undone: its entry comes back with the blocks.
  const doc::SampleId kickThere{ids[0]};
  while (doc::findSample(*a->ctx.doc(), kickThere) != nullptr) REQUIRE(a->ctx.store().undo());
  a->ctx.setSelectedTrack(a->keys);
  a->d.tree().layoutNow();
  REQUIRE(a->view().paste());
  REQUIRE(doc::findSample(*a->ctx.doc(), kickThere) != nullptr);
  REQUIRE(a->ctx.store().undo());
  CHECK(doc::findSample(*a->ctx.doc(), kickThere) == nullptr);
  if (doc::findSample(*a->ctx.doc(), refs[1].id) == nullptr) REQUIRE(a->ctx.store().dispatch(doc::AddSample{refs[1]}).ok());  // the paste ended the redo
  // A take: this project's own copy, whatever becomes of the other project.
  a->ctx.setBlockClipboard({});
  doc::SamplerOptions o;
  o.sample = ids[1];
  a->ctx.setBlockClipboard(doc::ops::deviceSetOf(doc::samplerBlocks(a->ctx.store().ids(), o)));
  a.reset();
  fs::remove_all(home / "a");
  REQUIRE(b.view().paste());
  const doc::SampleRef take = doc::samplesOf(*b.ctx.doc()).back();
  CHECK(take.displayName == "take");
  CHECK(fs::exists(home / "b/unsaved/2/take.wav"));
  CHECK(fs::equivalent(fs::path(std::u8string(take.path.begin(), take.path.end())), home / "b/unsaved/2/take.wav"));
  // The clipboard's own link goes with the entry.
  CHECK(fs::exists(home / "s"));
  b.ctx.setBlockClipboard({});
  CHECK_FALSE(fs::exists(home / "s"));
  std::error_code ec;
  fs::remove_all(home, ec);
}
