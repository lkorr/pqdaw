// SV.2 (src/views/src/project_patch/chain_buttons.cpp): a rack's chain in the circuit switched on / off and soloed, through
// REAL DISPATCH in the shell's project patch view: the M and S on its block (open and closed), Ctrl+click, several chains
// selected, the menu of the chain and of its Mixer group, undo, a rack in a chain, a copied one, a rack imported from a Live
// set with a chain off and one soloed, and the veil over a silent one. SV.3a: Delete on the soloed chain.
#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <string>
#include <vector>

#include "../support/blocks.h"
#include "../ui/golden_check.h"
#include "pq/document/als_import.h"
#include "pq/document/devices.h"
#include "pq/document/edit_devices.h"
#include "pq/document/edit_tracks.h"
#include "pq/document/racks.h"
#include "pq/ui/image.h"
#include "pq/ui/overlay.h"
#include "pq/ui/test_driver.h"
#include "pq/views/fake_transport.h"
#include "pq/views/project_patch/project_patch_view.h"
#include "pq/views/shell/shell.h"
#include "views_test_util.h"

using namespace pq;
using namespace pq::ui;
using namespace pq::views;
using namespace pq::views::project_patch;
using pq::views::test::clickMenuItem;

namespace {

const doc::DeviceLibrary& devLib() {
  static std::unique_ptr<doc::DeviceLibrary> lib = [] {
    auto r = doc::loadDeviceLibrary(std::string(PQ_TEST_DATA_DIR) + "/../stdlib");
    REQUIRE_MESSAGE(r.ok(), (r.ok() ? std::string() : r.error().message));
    return std::move(*r);
  }();
  return *lib;
}

struct ChainUi {
  FakeTransport port;
  ViewContext ctx{port};
  TestDriver d{1600, 900};
  std::unique_ptr<Shell> shell;

  ChainUi() { ctx.setDeviceLibrary(&devLib()); }
  ~ChainUi() { d.tree().setRoot(std::make_unique<Widget>()); }
  doc::ops::Edit run(const doc::ops::EditResult& e) {
    REQUIRE_MESSAGE(e.ok(), (e.ok() ? std::string() : e.error().message));
    REQUIRE(ctx.store().dispatch(e->command).ok());
    return *e;
  }
  void show(doc::TrackId track, bool gpu = false) {
    auto s = Shell::create(d.tree(), ctx);
    REQUIRE_MESSAGE(s.ok(), (s.ok() ? "" : s.error().message));
    shell = std::move(*s);
    ctx.setSelectedTrack(track);
    d.tree().layoutNow();
    if (gpu) REQUIRE(d.enableGpu().ok());
    view().setPushAnimated(false);
    view().setShown(true, false);
    view().canvas().setCablesAnimated(false);
    view().setBandFolded(track, false);
    settle();
    d.tree().setFocus(&canvas());
  }
  void settle() {
    d.step();
    view().sync();
    d.tree().layoutNow();
  }
  ProjectPatchView& view() const {
    ProjectPatchView* v = findProjectPatch(*shell);
    REQUIRE(v != nullptr);
    return *v;
  }
  ProjectCanvas& canvas() const { return view().canvas(); }
  const Node& node(doc::DeviceId id) const {
    const uint32_t n = view().patch().nodeOf(id);
    REQUIRE(n != kNone);
    REQUIRE(view().patch().nodes[n].device == id);
    return view().patch().nodes[n];
  }
  void open(doc::DeviceId id, bool on) {
    view().setGroupOpen(id, on);
    settle();
    REQUIRE(node(id).groupOpen == on);
  }
  // World point `w` in the middle of the canvas at zoom 1; where it is then (device px).
  Vec2 look(float x, float y) {
    const IRect r = canvas().rect();
    circuit::CircuitCanvas::View v;
    v.zoom = 1.0;
    v.x = x - 0.5f * static_cast<float>(r.w);
    v.y = y - 0.5f * static_cast<float>(r.h);
    canvas().setView(v);
    settle();
    const Vec2 at = canvas().toDevice({x, y});
    REQUIRE(canvas().rect().contains(at));
    return at;
  }
  Vec2 button(doc::DeviceId id, bool solo) {
    LaneRect r;
    REQUIRE(view().chainButton(node(id), solo, r));
    return look(0.5f * (r.x0 + r.x1), 0.5f * (r.y0 + r.y1));
  }
  void press(doc::DeviceId id, bool solo, Mods m = mod::kNone) {
    d.click(button(id, solo), m);
    settle();
  }
  bool shows(doc::DeviceId id) const {
    LaneRect r;
    return view().chainButton(node(id), false, r);
  }
  // The menu of block `id`, right-clicked in its header.
  Menu& menu(doc::DeviceId id) {
    const Node& n = node(id);
    const Vec2 at = look(n.x + std::min(0.3f * n.w, 60.0f), n.y + 8.0f);
    d.click(at, mod::kNone, PointerButton::Right);
    d.step();
    auto* m = dynamic_cast<Menu*>(shell->overlay().top());
    REQUIRE(m != nullptr);
    return *m;
  }
  const MenuItem* entry(const Menu& m, std::string_view label) const {
    for (const MenuItem& it : m.items())
      if (it.label == label) return &it;
    return nullptr;
  }
  void choose(doc::DeviceId id, std::string_view label) {
    (void)menu(id);
    clickMenuItem(d, shell->overlay(), label);
    settle();
  }

  doc::RackChain chain(doc::DeviceId id) const {
    const std::optional<doc::RackInfo> r = doc::rackOf(*ctx.doc(), id);
    REQUIRE(r.has_value());
    const doc::RackChain* c = r->findChain(id);
    REQUIRE(c != nullptr);
    return *c;
  }
  bool on(doc::DeviceId id) const { return chain(id).active; }
  bool solo(doc::DeviceId id) const { return chain(id).solo; }
  bool plays(doc::DeviceId id) const {  // its Gate
    const doc::DeviceValue* v = doc::findDevice(*ctx.doc(), chain(id).gateBlock).device->param(doc::kValueParam);
    return v == nullptr || v->value >= 0.5;
  }
  size_t history() const { return ctx.store().history().cursor(); }
};

// An audio track with a rack of two chains, a (a Utility in it) and b, and in b a rack of two chains, c and d2.
struct Racks : ChainUi {
  doc::TrackId track;
  doc::DeviceId a, b, c, d2, util;
  explicit Racks(bool gpu = false) {
    doc::DocumentStore& st = ctx.store();
    track = run(doc::ops::createTrack(*st.current(), st.ids(), doc::TrackKind::Audio, {}, "Racks")).tracks.at(0);
    a = run(doc::ops::addRack(*st.current(), st.ids(), track, false)).devices.at(0);
    b = run(doc::ops::addChain(*st.current(), st.ids(), a)).devices.at(0);
    util = run(doc::ops::addToChain(*st.current(), st.ids(), a, "module:utility", doc::DeviceKind::AudioEffect)).devices.at(0);
    c = run(doc::ops::addRack(*st.current(), st.ids(), track, false)).devices.at(0);
    run(doc::ops::moveIntoChain(*st.current(), st.ids(), c, doc::kAppend, b));
    d2 = run(doc::ops::addChain(*st.current(), st.ids(), c)).devices.at(0);
    REQUIRE(doc::rackOf(*st.current(), a)->chains.size() == 2);
    REQUIRE(doc::rackOf(*st.current(), c)->chains.size() == 2);
    REQUIRE(doc::rackOf(*st.current(), c)->parent == b);
    show(track, gpu);
  }
};

}  // namespace

TEST_CASE("SV.2 chain buttons (real dispatch): M switches a chain off and on, open and closed, one undo step each; the "
          "info line names it") {
  Racks u;
  for (const bool open : {true, false}) {
    CAPTURE(open);
    u.open(u.a, open);
    const size_t h0 = u.history();
    u.d.move(u.button(u.a, false));
    u.d.step();
    CHECK(u.canvas().info().title == "Chain Activator (on)");
    u.press(u.a, false);
    CHECK_FALSE(u.on(u.a));
    CHECK_FALSE(u.plays(u.a));
    CHECK_FALSE(u.node(u.a).chainOn);
    CHECK(doc::findDevice(*u.ctx.doc(), u.a).device->active);  // not its Bypass
    CHECK(u.plays(u.b));
    CHECK(u.history() == h0 + 1);
    CHECK(u.d.press("Ctrl+Z") == KeyResult::Action);
    u.settle();
    CHECK(u.on(u.a));
    CHECK(u.plays(u.a));
    CHECK(u.node(u.a).chainOn);
    CHECK(u.history() == h0);
  }
  // The buttons stand apart from each other and from the Bypass button, in both forms.
  for (const bool open : {true, false}) {
    u.open(u.a, open);
    LaneRect m, s, by;
    const Node& n = u.node(u.a);
    REQUIRE(u.view().chainButton(n, false, m));
    REQUIRE(u.view().chainButton(n, true, s));
    REQUIRE(u.view().bypassButton(n, by));
    CHECK(m.x1 <= s.x0);
    CHECK((s.x1 <= by.x0 || s.y0 >= by.y1));
    CHECK(m.x0 >= n.x);
    CHECK(s.x1 <= n.x + n.w);
  }
}

TEST_CASE("SV.2 chain buttons (real dispatch): S plays one chain alone, the next one instead, Ctrl+click beside it, a lit one off") {
  Racks u;
  const size_t h0 = u.history();
  u.press(u.a, true);
  CHECK(u.solo(u.a));
  CHECK(u.plays(u.a));
  CHECK_FALSE(u.plays(u.b));
  CHECK(u.on(u.b));  // silenced, not switched off
  u.press(u.b, true);
  CHECK_FALSE(u.solo(u.a));
  CHECK(u.solo(u.b));
  CHECK_FALSE(u.plays(u.a));
  u.press(u.a, true, mod::kCtrl);
  CHECK(u.solo(u.a));
  CHECK(u.solo(u.b));
  CHECK(u.plays(u.a));
  CHECK(u.plays(u.b));
  u.press(u.b, true);
  CHECK_FALSE(u.solo(u.b));
  CHECK(u.solo(u.a));
  u.press(u.a, true);
  CHECK_FALSE(u.solo(u.a));
  CHECK(u.plays(u.b));
  CHECK(u.history() == h0 + 5);
  for (int i = 0; i < 5; ++i) CHECK(u.d.press("Ctrl+Z") == KeyResult::Action);
  CHECK(u.history() == h0);
  CHECK(u.plays(u.a));
  CHECK(u.plays(u.b));
}

TEST_CASE("SV.2 chain buttons (real dispatch): on a selected chain a press does the same to every selected one, one undo step") {
  Racks u;
  u.open(u.a, false);
  u.open(u.b, false);
  auto select = [&] {
    const ProjectScene& sc = u.view().scene();
    const uint32_t sel[] = {sc.sceneNode[u.view().patch().nodeOf(u.a)], sc.sceneNode[u.view().patch().nodeOf(u.b)]};
    REQUIRE(sel[0] != kNone);
    REQUIRE(sel[1] != kNone);
    u.canvas().select(sel, {});
    u.d.step();
    REQUIRE(u.view().selectedDevices().size() == 2);
  };
  select();
  const size_t h0 = u.history();
  u.press(u.a, false);
  CHECK_FALSE(u.on(u.a));
  CHECK_FALSE(u.on(u.b));
  CHECK(u.history() == h0 + 1);
  CHECK(u.d.press("Ctrl+Z") == KeyResult::Action);
  u.settle();
  CHECK(u.on(u.a));
  CHECK(u.on(u.b));
  select();
  u.press(u.b, true);  // both beside each other, not one after the other alone
  CHECK(u.solo(u.a));
  CHECK(u.solo(u.b));
  CHECK(u.history() == h0 + 1);
}

TEST_CASE("SV.2 chain buttons (real dispatch): the menu of a chain and of its Mixer has Chain On and Solo Chain; other blocks' has not") {
  Racks u;
  u.open(u.a, true);
  const size_t h0 = u.history();
  {
    Menu& m = u.menu(u.a);
    const MenuItem *on = u.entry(m, "Chain On"), *solo = u.entry(m, "Solo Chain");
    REQUIRE(on != nullptr);
    REQUIRE(solo != nullptr);
    CHECK(on->checked);
    CHECK_FALSE(solo->checked);
    clickMenuItem(u.d, u.shell->overlay(), "Chain On");
    u.settle();
  }
  CHECK_FALSE(u.on(u.a));
  CHECK(u.history() == h0 + 1);
  const doc::DeviceId mixer = u.chain(u.a).mixer;
  u.choose(mixer, "Chain On");
  CHECK(u.on(u.a));
  u.choose(mixer, "Solo Chain");
  CHECK(u.solo(u.a));
  CHECK_FALSE(u.plays(u.b));
  CHECK(u.history() == h0 + 3);
  CHECK_FALSE(u.shows(mixer));  // the buttons: the chain's block alone
  CHECK_FALSE(u.shows(u.util));
  const Menu& other = u.menu(u.util);
  CHECK(u.entry(other, "Chain On") == nullptr);
  CHECK(u.entry(other, "Solo Chain") == nullptr);
  u.d.press("Escape");
}

TEST_CASE("SV.2 chain buttons (real dispatch): a rack in a chain has its own; a copied one is on its own from there") {
  Racks u;
  u.open(u.b, true);
  u.press(u.c, true);
  CHECK(u.solo(u.c));
  CHECK_FALSE(u.plays(u.d2));
  CHECK(u.plays(u.a));
  CHECK(u.plays(u.b));
  CHECK_FALSE(u.solo(u.b));
  u.press(u.b, false);  // the outer chain off: the inner rack stays as it is
  CHECK_FALSE(u.plays(u.b));
  CHECK(u.solo(u.c));
  u.press(u.b, false);
  CHECK(u.plays(u.b));

  // Ctrl+D on the chain that holds it: the copy's rack has the same settings, and its buttons are its own.
  std::vector<doc::DeviceId> before;
  for (const doc::DevicePtr& x : doc::findTrackPtr(*u.ctx.doc(), u.track)->devices) before.push_back(x->id);
  u.view().selectGroup(u.b);
  u.d.tree().setFocus(&u.canvas());
  u.d.press("Ctrl+D");
  u.settle();
  doc::DeviceId copy, first;
  for (const doc::DevicePtr& x : doc::findTrackPtr(*u.ctx.doc(), u.track)->devices) {
    if (std::find(before.begin(), before.end(), x->id) != before.end() || !doc::isGroupDevice(*x)) continue;
    if (!x->group.valid()) copy = x->id;
  }
  REQUIRE(copy.valid());
  const doc::RackInfo inner = [&] {
    for (const doc::RackInfo& r : doc::findRacks(*u.ctx.doc(), *doc::findTrackPtr(*u.ctx.doc(), u.track)))
      if (r.parent == copy) return r;
    FAIL("the copy holds no rack");
    return doc::RackInfo{};
  }();
  REQUIRE(inner.chains.size() == 2);
  for (const doc::RackChain& x : inner.chains)
    if (x.solo) first = x.id;
  REQUIRE(first.valid());
  if (!u.node(copy).groupOpen) u.open(copy, true);
  u.press(first, true);
  CHECK_FALSE(u.solo(first));
  CHECK(u.solo(u.c));
  for (const doc::RackChain& x : inner.chains) CHECK(u.plays(x.id));
  CHECK_FALSE(u.plays(u.d2));
}

TEST_CASE("SV.3a (real dispatch): Delete on the soloed chain: the other one plays again; Ctrl+Z brings the solo back") {
  for (const char* key : {"Delete", "Ctrl+Delete"}) {
    CAPTURE(key);
    Racks u;
    u.press(u.a, true);
    REQUIRE(u.solo(u.a));
    REQUIRE_FALSE(u.plays(u.b));
    const size_t h0 = u.history();
    u.view().selectGroup(u.a);
    u.d.tree().setFocus(&u.canvas());
    u.d.press(key);
    u.settle();
    CHECK(doc::findDevice(*u.ctx.doc(), u.a).device == nullptr);
    CHECK(u.plays(u.b));
    CHECK(u.on(u.b));
    CHECK(u.shows(u.b));
    CHECK(u.history() == h0 + 1);
    CHECK(u.d.press("Ctrl+Z") == KeyResult::Action);
    u.settle();
    CHECK(u.solo(u.a));
    CHECK_FALSE(u.plays(u.b));
    CHECK(u.history() == h0);
  }
}

TEST_CASE("SV.2 chain buttons (real dispatch): a rack of a Live set with a chain off and one soloed shows both, and they are changed there") {
  std::ifstream f(std::filesystem::path(std::string(PQ_TEST_DATA_DIR)) / "document" / "fixtures" / "als" / "instruments_set.xml", std::ios::binary);
  std::string xml{std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>()};
  // The Audio Effect Rack "Dirt" | "Echo": Dirt's speaker off, Echo soloed.
  const std::string speaker = "<Speaker><Manual Value=\"true\" />", echo = "<Name><EffectiveName Value=\"Echo\"";
  const size_t dirt = xml.find("<Name><EffectiveName Value=\"Dirt\"");
  REQUIRE(dirt != std::string::npos);
  const size_t at = xml.find(speaker, dirt);
  REQUIRE(at != std::string::npos);
  xml.replace(at, speaker.size(), "<Speaker><Manual Value=\"false\" />");
  const size_t at2 = xml.find(echo, dirt);
  REQUIRE(at2 != std::string::npos);
  REQUIRE(at < at2);
  xml.insert(at2, "<IsSoloed Value=\"true\" />");
  auto set = doc::parseAls(std::vector<uint8_t>(xml.begin(), xml.end()));
  REQUIRE_MESSAGE(set.ok(), (set.ok() ? "" : set.error().message));

  ChainUi u;
  doc::ops::AlsImportOptions opt;
  opt.replaceProject = true;
  u.run(doc::ops::importAls(*u.ctx.doc(), u.ctx.store().ids(), *set, opt));
  const doc::Track* fx = nullptr;
  doc::forEachTrack(*u.ctx.doc(), [&](const doc::Track& t, const doc::Track*) {
    if (fx == nullptr && t.name == "FX") fx = &t;
  });
  REQUIRE(fx != nullptr);
  const std::vector<doc::RackInfo> racks = doc::findRacks(*u.ctx.doc(), *fx);
  REQUIRE_FALSE(racks.empty());
  REQUIRE(racks[0].chains.size() == 2);
  const doc::DeviceId off = racks[0].chains[0].id, alone = racks[0].chains[1].id;
  u.show(fx->id);
  CHECK_FALSE(u.node(off).chainOn);
  CHECK_FALSE(u.node(off).chainSolo);
  CHECK(u.node(alone).chainOn);
  CHECK(u.node(alone).chainSolo);
  CHECK_FALSE(u.plays(off));
  u.press(off, false);
  CHECK(u.on(off));
  CHECK_FALSE(u.plays(off));  // the other one is soloed still
  u.press(alone, true);
  CHECK_FALSE(u.solo(alone));
  CHECK(u.plays(off));
  CHECK(u.plays(alone));
}

TEST_CASE("render: a silent chain is veiled, its buttons are not (SV.2)") {
  Racks u(true);
  u.open(u.a, false);
  // The brightest channel in the lower half of a's block (its miniature), and at its M.
  auto brightest = [&](bool button) {
    const Node n = u.node(u.a);
    LaneRect r{n.x + 24.0f, n.y + 40.0f, n.x + n.w - 24.0f, n.y + 76.0f};
    if (button) REQUIRE(u.view().chainButton(n, true, r));
    (void)u.look(n.x + 0.5f * n.w, n.y + 0.5f * n.h);
    u.d.leave();
    u.d.advance(0.3);
    auto img = u.d.render();
    REQUIRE_MESSAGE(img.ok(), (img.ok() ? "" : img.error().message));
    const Vec2 a = u.canvas().toDevice({r.x0, r.y0}), b = u.canvas().toDevice({r.x1, r.y1});
    int most = 0;
    for (int y = static_cast<int>(std::ceil(a.y)); y < static_cast<int>(b.y); ++y)
      for (int x = static_cast<int>(std::ceil(a.x)); x < static_cast<int>(b.x); ++x) {
        const uint8_t* p = img->pixel(static_cast<uint32_t>(x), static_cast<uint32_t>(y));
        most = std::max({most, int{p[0]}, int{p[1]}, int{p[2]}});
      }
    return most;
  };
  const int playing = brightest(false), unlit = brightest(true);
  u.press(u.b, true);  // the other chain soloed
  CHECK_FALSE(u.plays(u.a));
  const int silent = brightest(false), over = brightest(true);
  CAPTURE(playing);
  CHECK(silent < playing * 3 / 4);
  CHECK(std::abs(over - unlit) <= 8);
}

// What the two buttons, the veil and the square beside them look like: two closed chains, the first silent as the second is
// soloed; and the right end of an open one's title.
TEST_CASE("render: a rack's chains with M and S match their goldens, closed and open (SV.2)") {
  Racks u(true);
  auto check = [&](const std::string& name, float x0, float y0, float x1, float y1) {  // world units
    CAPTURE(name);
    (void)u.look(0.5f * (x0 + x1), 0.5f * (y0 + y1));
    u.d.leave();
    u.d.advance(0.3);
    auto img = u.d.render();
    REQUIRE_MESSAGE(img.ok(), (img.ok() ? "" : img.error().message));
    const Vec2 p0 = u.canvas().toDevice({x0, y0}), p1 = u.canvas().toDevice({x1, y1});
    const IRect c = u.canvas().rect();
    const int left = static_cast<int>(p0.x), top = static_cast<int>(p0.y), right = static_cast<int>(p1.x), bottom = static_cast<int>(p1.y);
    REQUIRE((left >= c.x && top >= c.y && right <= c.x + c.w && bottom <= c.y + c.h));
    Image cut;
    cut.width = static_cast<uint32_t>(right - left), cut.height = static_cast<uint32_t>(bottom - top);
    for (int y = top; y < bottom; ++y) {
      const uint8_t* row = img->pixel(static_cast<uint32_t>(left), static_cast<uint32_t>(y));
      cut.rgba.insert(cut.rgba.end(), row, row + 4 * static_cast<size_t>(right - left));
    }
    auto ref = readPng(std::string(PQ_TEST_DATA_DIR) + "/views/golden/" + name + ".png");
    if (!ref) {
      (void)writePng(name + ".actual.png", cut);
      FAIL_CHECK("no golden " << name << ": wrote " << name << ".actual.png");
      return;
    }
    ImageDiff d;
    CHECK(pq::ui::test::matchesGolden(name, cut, *ref, true, &d));
    MESSAGE(name << ": " << pq::ui::test::describe(d));
  };
  u.open(u.a, false);
  u.open(u.b, false);
  u.press(u.b, true);
  CHECK_FALSE(u.plays(u.a));
  const Node a = u.node(u.a), b = u.node(u.b);
  check("chain-buttons-closed", std::min(a.x, b.x) - 24.0f, std::min(a.y, b.y) - 24.0f, std::max(a.x + a.w, b.x + b.w) + 24.0f,
        std::max(a.y + a.h, b.y + b.h) + 24.0f);
  u.open(u.b, true);
  const Node o = u.node(u.b);
  check("chain-buttons-open", o.x + o.w - 220.0f, o.y - 12.0f, o.x + o.w + 12.0f, o.y + 48.0f);
}
