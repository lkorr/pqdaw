// IS.8: an opened group as an island, by the window's own events (project_patch/arrange_islands.cpp addStripTo, island_label.cpp).
//   - its Mix / oversampling strip is in it, under what is in it: part of its outline, its controls and cables work there, with the
//     preset of a module
//   - its buttons stand right of its name while the pointer is in it, nothing of them elsewhere
//   - a name on its island's line is typed over with a double click, a group's and a track's

#include "islands_ui.h"
#include "pq/document/modules.h"
#include "pq/document/edit_devices.h"
#include "pq/document/panel.h"
#include "pq/document/racks.h"
#include "pq/views/panel/panel_window.h"

using namespace islands_ui;

namespace {

struct Groups : Ui {
  doc::DeviceId g;  // "a" and "b", opened

  Groups() {
    header(keys);
    open();
    d.click(at(a, 0.5f, 0.06f));
    d.click(at(b, 0.5f, 0.06f), mod::kShift);
    REQUIRE(view().selectedDevices().size() == 2);
    d.press("Ctrl+G");
    rest();
    g = in(a);
    REQUIRE(g.valid());
    if (!view().groupOpen(g)) view().setGroupOpen(g, true);
    rest();
    REQUIRE(view().goToLevel(group(g)));
    rest();
  }
  doc::DeviceId in(doc::DeviceId id) const { return doc::findDevice(now(), id).device->group; }
  const Island& isle(doc::DeviceId id) const {
    for (uint32_t r = static_cast<uint32_t>(pp().bands.size()); r < pp().regions.size(); ++r)
      if (pp().nodes[pp().regions[r].node].device == id) return pp().islands[r];
    FAIL("no island");
    return pp().islands[0];
  }
  const Node& strip(doc::DeviceId id) const {
    const uint32_t s = node(id).strip;
    REQUIRE(s != kNone);
    return pp().nodes[s];
  }
  Vec2 middle(const LaneRect& r) const { return dev({0.5f * (r.x0 + r.x1), 0.5f * (r.y0 + r.y1)}); }
  Vec2 name(const Island& is) const { return dev({is.nameX + 0.8f * is.nameSize, is.nameY}); }
  Widget* field() const { return canvas().find("rename"); }
  void twice(Vec2 p) {
    d.move(p);
    d.doubleClick(p);
    d.step();
  }
};

// The strip of `id` is inside its island's line, on nothing else in it, close under what is over it.
void fits(const Groups& u, doc::DeviceId id) {
  const Node &s = u.strip(id), &g = u.node(id);
  CHECK_FALSE(s.folded);
  const IslandOutline& o = u.isle(id).outline;
  for (const float fx : {0.0f, 0.5f, 1.0f})
    for (const float fy : {0.0f, 1.0f}) CHECK(o.contains({s.x + fx * s.w, s.y + fy * s.h}));
  float over = -1e30f;
  for (const uint32_t m : g.members) {
    const Node& n = u.pp().nodes[m];
    CHECK_FALSE((n.x < s.x + s.w && s.x < n.x + n.w && n.y < s.y + s.h && s.y < n.y + n.h));
    if (n.x < s.x + s.w && s.x < n.x + n.w) over = std::max(over, n.y + n.h);
  }
  CHECK(over < s.y);
  CHECK(s.y - over < 60.0f);
  const IslandOutline& t = u.pp().islands[g.band].outline;
  CHECK(t.contains({s.x, s.y + s.h}));
  CHECK(t.contains({s.x + s.w, s.y + s.h}));
}

}  // namespace

TEST_CASE("islands (IS.8): an opened group's Mix / oversampling strip stands in its island under what is in it, and works there") {
  Groups u;
  fits(u, u.g);
  const Node& s = u.strip(u.g);
  REQUIRE(s.mixBar);
  const size_t h = u.history();
  // Its bar, where its face draws it: dragged to the left it makes the group's Mix, one step.
  doc::Panel bare;
  bare.width = std::round(s.w / s.scale);
  const doc::Panel face = doc::withStrip(bare, u.g, {}, true);
  const doc::PanelElement* mix = face.find(doc::kStripMixId);
  REQUIRE(mix != nullptr);
  const auto on = [&](float fx) { return u.dev({s.x + s.scale * (mix->x + fx * mix->w), s.y + s.scale * (mix->y + 0.5f * mix->h)}); };
  u.d.drag(on(0.95f), on(0.4f), 6);
  u.rest();
  CHECK(u.history() == h + 1);
  const auto index = [&] { return doc::GroupMixIndex(u.now()); };
  const doc::Device* block = index().mixBlock(u.g);
  REQUIRE(block != nullptr);
  const doc::DeviceId mixId = block->id;
  fits(u, u.g);
  {  // now it has a port there, on the bar
    const Node& now = u.strip(u.g);
    REQUIRE(now.inputs.size() == 1);
    CHECK(now.inputs[0].anchored);
    CHECK(now.inputs[0].ax / now.scale > mix->x);
    CHECK(now.inputs[0].ax / now.scale < mix->x + mix->w);
    CHECK(checkAgainstGraph(u.pp(), u.now(), *u.view().lowered()) == "");
    // … where the view says its control is.
    const auto at = u.view().controlWorld(doc::controlBinding(mixId, std::string(doc::kValueParam)));
    REQUIRE(at.has_value());
    CHECK(at->x > now.x + now.scale * mix->x);
    CHECK(at->x < now.x + now.scale * (mix->x + mix->w));
    CHECK(at->y > now.y);
    CHECK(at->y < now.y + now.h);
  }
  REQUIRE(u.ctx.undo());
  u.rest();
  CHECK(index().mixBlock(u.g) == nullptr);
  fits(u, u.g);
}

TEST_CASE("islands (IS.8): a module's preset is on its strip there, a click on it opens the list; no strip shows it in Classic") {
  Groups u;
  const doc::DeviceId m = u.add("module:saturator");
  REQUIRE(doc::findModule(doc::findDevice(u.now(), m).device->module) != nullptr);
  u.view().setGroupOpen(m, true);
  u.rest();
  REQUIRE(u.view().goToLevel(group(m)));
  u.rest();
  fits(u, m);
  REQUIRE(doc::stripPresetOf(*doc::findDevice(u.now(), m).device) != doc::StripPreset::None);
  const Node& s = u.strip(m);
  const auto shows = [&] {
    const uint32_t n = u.view().scene().sceneNode[u.node(m).strip];
    REQUIRE(n != kNone);
    auto* f = dynamic_cast<const panel::GroupPanelFace*>(u.canvas().panelOn(n));
    REQUIRE(f != nullptr);
    return f->panel() != nullptr && f->panel()->find(doc::kStripPresetId) != nullptr;
  };
  CHECK(shows());
  const size_t h = u.history();
  u.d.click(u.dev({s.x + s.scale * 20.0f, s.y + 0.5f * s.h}));
  u.d.step();
  CHECK(dynamic_cast<Menu*>(u.shell->overlay().top()) != nullptr);
  u.d.press("Escape");
  u.d.step();
  CHECK(u.history() == h);
  ViewPrefs p = u.ctx.viewPrefs();
  p.circuitLayout = std::nullopt;
  u.ctx.setViewPrefs(p);
  u.rest();
  CHECK_FALSE(shows());
}

TEST_CASE("islands (IS.8): a group in a group has its own strip; a block moved, a group opened: each strip moves with what is over it") {
  Groups u;
  u.view().setGroupOpen(u.synth, true);
  u.rest();
  int nested = 0;
  for (int pass = 0; pass < 2; ++pass) {
    std::vector<doc::DeviceId> shut;
    for (const Node& n : u.pp().nodes)
      if (n.group && !n.groupOpen && !n.circuit && n.band == u.pp().bandOf(u.keys)) shut.push_back(n.device);
    for (const doc::DeviceId d : shut) u.view().setGroupOpen(d, true);
    u.rest();
  }
  for (const Node& n : u.pp().nodes)
    if (n.group && n.groupOpen && n.labelK > 0.0f) {
      fits(u, n.device);
      nested += n.capsule != kNone ? 1 : 0;
    }
  CHECK(nested >= 3);
}

TEST_CASE("islands (IS.8): a group's buttons stand right of its name while the pointer is in it: panel window, Bypass, close") {
  Groups u;
  const Node& n = u.node(u.g);
  REQUIRE(n.labelK > 0.0f);
  const Island& is = u.isle(u.g);
  CHECK(n.labelX > is.nameX + 2.0f * is.nameSize);
  const LaneRect win = u.view().labelButton(n, 0), shut = u.view().closeButtonRect(n);
  LaneRect by;
  REQUIRE(u.view().bypassButton(n, by));
  CHECK(win.x1 < by.x0);
  const float ds = u.canvas().deviceScale(), us = u.d.tree().scale();
  CHECK((win.x1 - win.x0) * ds >= 13.9f * us);  // however small the name is
  CHECK(by.x1 < shut.x0);
  const uint32_t at = u.pp().nodeOf(u.g);
  const auto away = [&] { return u.ground(u.keys); };  // (beside it)
  // Not there while the pointer is elsewhere: a press there is no button's.
  u.d.move(away());
  CHECK_FALSE(u.canvas().labelButtons(at));
  u.d.move(u.at(u.a));  // (on a block in it: the group's too)
  CHECK(u.canvas().labelButtons(at));
  u.d.move(u.name(is));
  CHECK(u.canvas().labelButtons(at));
  size_t h = u.history();
  u.d.move(u.middle(win));
  u.d.click(u.middle(win));
  u.rest();
  CHECK(u.view().panelWindowOpen(u.g));
  CHECK(u.history() == h);
  REQUIRE(u.view().togglePanelWindow(u.g));
  u.rest();
  u.d.move(u.middle(by));
  u.d.click(u.middle(by));
  u.rest();
  CHECK_FALSE(doc::findDevice(u.now(), u.g).device->active);
  CHECK(u.history() == h + 1);
  u.d.move(away());
  CHECK_FALSE(u.canvas().labelButtons(at));
  REQUIRE(u.ctx.undo());
  u.rest();
  h = u.history();
  const Vec2 x = u.middle(u.view().closeButtonRect(u.node(u.g)));
  u.d.move(u.name(u.isle(u.g)));  // (they come with the pointer in the group)
  u.d.move(x);
  CHECK(u.canvas().info().title == "Close Group");
  u.d.click(x);
  u.rest();
  CHECK_FALSE(u.view().groupOpen(u.g));
  CHECK(u.history() == h);
}

TEST_CASE("islands (IS.8): the buttons stay at the group under a resting pointer when an undo takes a block of another track away") {
  Groups u;
  (void)u.run(doc::ops::addDevice(u.now(), u.ctx.store().ids(), u.synths, "atom:gain", doc::DeviceKind::AudioEffect));  // (its nodes are before Keys')
  u.rest();
  const uint32_t before = u.pp().nodeOf(u.g);
  u.d.move(u.at(u.a));
  REQUIRE(u.canvas().labelButtons(before));
  CHECK(u.d.press("Ctrl+Z") == KeyResult::Action);
  const uint32_t now = u.pp().nodeOf(u.g);
  REQUIRE(now != kNone);
  REQUIRE(now != before);
  CHECK(u.canvas().labelButtons(now));
}

TEST_CASE("islands (IS.4): the last letter of a wide name is painted when nothing but its place is") {
  Ui u;
  (void)u.run(doc::ops::renameTrack(u.now(), u.bass, "WARM MOOG"));
  u.header(u.bass);
  u.open();
  const Island is = u.pp().islands[u.pp().bandOf(u.bass)];
  REQUIRE(is.name == "WARM MOOG");
  constexpr float size = 30.0f;  // px: letters, no shapes
  View v = u.canvas().view();
  const IRect cv = u.canvas().rect();
  v.zoom *= static_cast<double>(size / (is.nameSize * u.canvas().deviceScale()));
  const double us = static_cast<double>(u.d.tree().scale());
  v.x = static_cast<double>(is.nameX) - 0.25 * static_cast<double>(cv.w) / (us * v.zoom);
  v.y = static_cast<double>(is.nameY) - 0.5 * static_cast<double>(cv.h) / (us * v.zoom);
  u.canvas().setView(v);
  REQUIRE(u.d.render().ok());
  const Vec2 at = u.dev({is.nameX, is.nameY});
  const Rect g{at.x + 6.1f * size, at.y - 0.7f * size, at.x + 7.2f * size, at.y + 0.7f * size};  // the G
  REQUIRE(cv.contains({g.x1, g.y1}));
  const auto letters = [&](const DrawList& dl) {
    const Vec2 white = dl.whiteUv();
    return std::count_if(dl.vertices().begin(), dl.vertices().end(), [&](const Vertex& p) {
      return p.pos.x >= g.x0 && p.pos.x <= g.x1 && p.pos.y >= g.y0 && p.pos.y <= g.y1 && (p.uv.x != white.x || p.uv.y != white.y);
    });
  };
  CHECK(letters(u.d.drawList()) > 0);
  DrawList part;
  part.reset(u.d.tree().width(), u.d.tree().height());
  u.d.tree().paint(part, u.d.resources(), u.d.now(), IRect{static_cast<int32_t>(g.x0), static_cast<int32_t>(g.y0), static_cast<int32_t>(size), static_cast<int32_t>(1.4f * size)});
  CHECK(letters(part) > 0);
}

TEST_CASE("islands (IS.8): an opened chain of a rack has its M and S there too, between Bypass and close") {
  Ui u;
  u.header(u.keys);
  u.open();
  const doc::DeviceId one = u.run(doc::ops::addRack(u.now(), u.ctx.store().ids(), u.keys, false)).devices.at(0);
  const doc::DeviceId two = u.run(doc::ops::addChain(u.now(), u.ctx.store().ids(), one)).devices.at(0);
  if (!u.view().groupOpen(one)) u.view().setGroupOpen(one, true);
  u.rest();
  REQUIRE(u.view().goToLevel(group(one)));
  u.rest();
  const auto chain = [&](doc::DeviceId id) {
    const std::optional<doc::RackInfo> r = doc::rackOf(u.now(), id);
    REQUIRE(r.has_value());
    REQUIRE(r->findChain(id) != nullptr);
    return *r->findChain(id);
  };
  const auto press = [&](bool solo) {
    const Node& n = u.node(one);
    REQUIRE(n.labelK > 0.0f);
    LaneRect by, m, s;
    REQUIRE(u.view().bypassButton(n, by));
    REQUIRE(u.view().chainButton(n, false, m));
    REQUIRE(u.view().chainButton(n, true, s));
    CHECK(by.x1 < m.x0);
    CHECK(m.x1 < s.x0);
    CHECK(s.x1 < u.view().closeButtonRect(n).x0);
    const LaneRect& r = solo ? s : m;
    const Vec2 p = u.dev({0.5f * (r.x0 + r.x1), 0.5f * (r.y0 + r.y1)});
    u.d.move(u.dev({n.labelX0 + 2.0f, n.labelY}));  // (its name: they come)
    u.d.move(p);
    REQUIRE(u.canvas().labelButtons(u.pp().nodeOf(one)));
    u.d.click(p);
    u.rest();
  };
  const size_t h = u.history();
  REQUIRE(chain(one).active);
  press(false);
  CHECK_FALSE(chain(one).active);
  CHECK(chain(two).active);
  press(false);
  CHECK(chain(one).active);
  press(true);
  CHECK(chain(one).solo);
  CHECK_FALSE(chain(two).solo);
  CHECK(u.history() == h + 3);
  CHECK(u.view().groupOpen(one));
}

TEST_CASE("islands (IS.8): a group's buttons are drawn wherever they can be pressed, also with its name out of view") {
  Groups u;
  const Island& is = u.isle(u.g);
  // The canvas's left edge between the name and the buttons.
  View v = u.canvas().view();
  v.x = 0.5 * (is.nameX + is.nameSize * nameEms(is.name) + u.view().labelButton(u.node(u.g), 0).x0) + 0.2 * is.nameSize;
  u.canvas().setView(v);
  u.d.tree().layoutNow();
  u.d.step();
  const Vec2 x = u.middle(u.view().closeButtonRect(u.node(u.g)));
  REQUIRE(u.canvas().rect().contains(x));
  const auto light = [&] {
    const auto image = u.d.render();
    REQUIRE(image.ok());
    const uint8_t* q = image->pixel(static_cast<uint32_t>(x.x), static_cast<uint32_t>(x.y));
    return q[0] + q[1] + q[2];
  };
  u.d.move(u.ground(u.keys));
  const int before = light();
  REQUIRE(u.canvas().rect().contains(u.at(u.b)));
  u.d.move(u.at(u.b));
  u.d.move(x);
  REQUIRE(u.canvas().labelButtons(u.pp().nodeOf(u.g)));
  CHECK(std::abs(light() - before) > 60);  // (the middle of the cross, on its plate)
  u.d.click(x);
  u.rest();
  CHECK_FALSE(u.view().groupOpen(u.g));
}

TEST_CASE("islands (IS.8): a double click on a name on its island's line types a new one there, a group's and a track's") {
  Groups u;
  size_t h = u.history();
  SUBCASE("a group") {
    // Also on the half of it over the line; the group stays open.
    for (const float up : {0.0f, -0.35f}) {
      const Island& is = u.isle(u.g);
      const Vec2 p = u.dev({is.nameX + 0.5f * is.nameSize, is.nameY + up * is.nameSize});
      u.twice(p);
      REQUIRE(u.field() != nullptr);
      CHECK(u.d.tree().focus() == u.field());
      const IRect r = u.field()->rect();
      CHECK(static_cast<float>(r.x) <= p.x);
      CHECK(static_cast<float>(r.right()) > p.x);
      const float mid = u.dev({is.nameX, is.nameY}).y;
      CHECK(std::fabs(static_cast<float>(r.y) + 0.5f * static_cast<float>(r.h) - mid) <= 1.0f);
      CHECK(u.view().groupOpen(u.g));
      u.d.type(up == 0.0f ? "Dirt" : "Grit");
      CHECK(u.history() == h);
      u.d.press("Return");
      u.rest();
      CHECK(u.history() == ++h);
      CHECK(doc::findDevice(u.now(), u.g).device->name == (up == 0.0f ? "Dirt" : "Grit"));
      CHECK(u.isle(u.g).name == (up == 0.0f ? "Dirt" : "Grit"));
      CHECK(u.field() == nullptr);
    }
  }
  SUBCASE("a track, right after a click on its header") {
    u.header(u.pads);
    u.rest();
    for (const float up : {0.0f, -0.35f}) {
      const Island& is = u.pp().islands[u.pp().bandOf(u.pads)];
      const Vec2 p = u.dev({is.nameX + 0.8f * is.nameSize, is.nameY + up * is.nameSize});
      u.twice(p);
      REQUIRE(u.field() != nullptr);
      u.d.type(up == 0.0f ? "Air" : "Mist");
      u.d.press("Return");
      u.rest();
      CHECK(u.history() == ++h);
      CHECK(doc::findTrackPtr(u.now(), u.pads)->name == (up == 0.0f ? "Air" : "Mist"));
      CHECK(u.pp().islands[u.pp().bandOf(u.pads)].name == (up == 0.0f ? "Air" : "Mist"));
    }
  }
  SUBCASE("Esc leaves it") {
    const Island& is = u.isle(u.g);
    const std::string old = is.name;
    u.twice(u.name(is));
    REQUIRE(u.field() != nullptr);
    u.d.type("No");
    u.d.press("Escape");
    u.rest();
    CHECK(u.history() == h);
    CHECK(u.field() == nullptr);
    CHECK(u.isle(u.g).name == old);
    CHECK(u.view().groupOpen(u.g));
  }
}
