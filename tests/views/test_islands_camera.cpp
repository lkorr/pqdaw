// IS.5: going about in the circuit as islands, by the window's own events (project_patch/levels.cpp, path_bar.h; the bar alone:
// test_path_bar.cpp; the islands themselves: test_islands.cpp).
//   - opened from the arrangement the circuit is the whole song with the selected track in front; a track selected there moves the
//     camera to it, several frame them together; a block clicked in the circuit moves nothing
//   - Zoom out (its button, Esc, Backspace) goes one layer out until the whole song; a step of the path and the menu behind it go
//     where they say; the wheel and F work from the song down to a knob, and the path follows
//   - the layout switch: there and back, the same track in view; it is a setting; Classic shows the selected tracks as before
//   - what the user does with blocks works: drops from the browser, Tab, paste, duplicate, delete, groups, all in view after it;
//     what has a fixed place does not lift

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
#include "pq/document/edit_tracks.h"
#include "pq/document/main_path.h"
#include "pq/library/index.h"
#include "pq/ui/controls.h"
#include "pq/ui/drag.h"
#include "pq/ui/overlay.h"
#include "pq/ui/test_driver.h"
#include "pq/views/arrangement/arrangement.h"
#include "pq/views/browser/browser_panel.h"
#include "pq/views/browser/demo_index.h"
#include "pq/views/browser/library.h"
#include "pq/views/circuit/node_menu.h"
#include "pq/views/fake_transport.h"
#include "pq/views/mixer/mixer.h"
#include "pq/views/project_patch/circuit_window.h"
#include "pq/views/project_patch/project_patch_view.h"
#include "pq/views/shell/shell.h"
#include "views_test_util.h"

using namespace pq;
using namespace pq::ui;
using namespace pq::views;
using namespace pq::views::project_patch;
using Level = ProjectPatchView::Level;
using Kind = Level::Kind;
using View = circuit::CircuitCanvas::View;
using Ids = std::vector<doc::DeviceId>;

namespace {

const doc::DeviceLibrary& library() {
  static std::unique_ptr<doc::DeviceLibrary> lib = [] {
    auto r = doc::loadDeviceLibrary(std::string(PQ_TEST_DATA_DIR) + "/../stdlib");
    REQUIRE_MESSAGE(r.ok(), (r.ok() ? std::string() : r.error().message));
    return std::move(*r);
  }();
  return *lib;
}

// "Synths" (a group) holds "Keys" (the default instrument → gain a → tanh b → gain c) and "Pads"; "Bass" and "Drums" beside it.
struct Ui {
  FakeTransport port;
  ViewContext ctx{port};
  TestDriver d{1600, 1000};
  std::unique_ptr<Shell> shell;
  doc::TrackId synths, keys, pads, bass, drums;
  doc::DeviceId synth, a, b, c;

  explicit Ui(bool islands = true, bool browser = false) {
    circuit::clearRecentNodes();
    ctx.setDeviceLibrary(&library());
    if (browser) ctx.library().setIndex(browserDemoIndex(views::test::fixtureDir("audio") + "/samples", 0));
    doc::DocumentStore& st = ctx.store();
    const auto track = [&](const char* name, doc::TrackId after) { return run(doc::ops::createTrack(now(), st.ids(), doc::TrackKind::Midi, after, name)).tracks.at(0); };
    keys = track("Keys", {});
    pads = track("Pads", keys);
    bass = track("Bass", pads);
    drums = track("Drums", bass);
    const std::vector<doc::TrackId> two{keys, pads};
    synths = run(doc::ops::groupTracks(now(), st.ids(), two, "Synths")).tracks.at(0);
    synth = path(keys).at(0);
    a = add("atom:gain"), b = add("atom:tanh"), c = add("atom:gain");
    ViewPrefs p = ctx.viewPrefs();
    p.circuitMode = CircuitMode::Floating;
    if (islands) p.circuitLayout = doc::CircuitLayout::Islands;
    p.circuitWindowX = 260.0f, p.circuitWindowY = 90.0f, p.circuitWindowW = 1000.0f, p.circuitWindowH = 700.0f;  // (left of the track headers)
    ctx.setViewPrefs(p);
    ctx.setBrowserVisible(browser);
    ctx.setDetailVisible(false);
    auto s = Shell::create(d.tree(), ctx);
    REQUIRE_MESSAGE(s.ok(), (s.ok() ? "" : s.error().message));
    shell = std::move(*s);
    REQUIRE(d.enableGpu().ok());  // (a face lays its controls out when it paints)
    d.tree().layoutNow();
    d.step();
  }
  ~Ui() { d.tree().setRoot(std::make_unique<Widget>()); }

  const doc::Project& now() const { return *ctx.store().current(); }
  doc::ops::Edit run(const doc::ops::EditResult& e) {
    REQUIRE_MESSAGE(e.ok(), (e.ok() ? "" : e.error().message));
    REQUIRE(ctx.store().dispatch(e->command).ok());
    return *e;
  }
  doc::DeviceId add(const char* what) {
    return run(doc::ops::addDevice(now(), ctx.store().ids(), keys, what, doc::DeviceKind::AudioEffect)).devices.at(0);
  }
  Ids path(doc::TrackId t) const {
    Ids v;
    for (const doc::Device* q : doc::mainPath(now(), *doc::findTrackPtr(now(), t)).blocks) v.push_back(q->id);
    return v;
  }
  size_t history() const { return ctx.store().history().cursor(); }
  ArrangementView& arr() const {
    auto* v = dynamic_cast<ArrangementView*>(shell->slot(ShellSlot::TrackArea).find("arrangement"));
    REQUIRE(v != nullptr);
    return *v;
  }
  CircuitWindow& window() const {
    CircuitWindows* w = circuitWindows(*shell);
    REQUIRE(w != nullptr);
    REQUIRE(w->window() != nullptr);
    return *w->window();
  }
  ProjectPatchView& view() const {
    ProjectPatchView* v = findProjectPatch(*shell);
    REQUIRE(v != nullptr);
    return *v;
  }
  ProjectCanvas& canvas() const { return view().canvas(); }
  const ProjectPatch& pp() const { return view().patch(); }
  const Node& node(doc::DeviceId id) const {
    const uint32_t n = pp().nodeOf(id);
    REQUIRE(n != kNone);
    return pp().nodes[n];
  }
  Vec2 dev(graph::Point2 w) const { return canvas().toDevice(w); }
  Vec2 at(doc::DeviceId id, float fx = 0.5f, float fy = 0.5f) const {
    const Node& n = node(id);
    return dev({n.x + fx * n.w, n.y + fy * n.h});
  }
  Widget& bar(const std::string& part) const {
    Widget* w = view().find("path-bar/" + part);
    REQUIRE_MESSAGE(w != nullptr, part);
    return *w;
  }
  bool onBar(const std::string& part) const {
    Widget* w = view().find("path-bar/" + part);
    return w != nullptr && w->visible() && !w->rect().empty();
  }
  // The names along the bar.
  std::string where() const {
    std::string s;
    for (int i = 0; onBar("step" + std::to_string(i)); ++i) s += (i > 0 ? " > " : "") + dynamic_cast<Button&>(bar("step" + std::to_string(i))).text();
    return s;
  }
  void click(const Widget& w) {
    const IRect r = w.rect();
    REQUIRE(!r.empty());
    d.click({static_cast<float>(r.x) + 0.5f * static_cast<float>(r.w), static_cast<float>(r.y) + 0.5f * static_cast<float>(r.h)});
    d.step();
  }
  void rest() {  // the camera arrives
    d.advance(1.0);
    REQUIRE_FALSE(view().animatingView());
  }
  void open() {
    REQUIRE(d.press("Ctrl+W") == KeyResult::Action);
    d.step();
    REQUIRE(view().shown());
    rest();
  }
  void header(doc::TrackId t, Mods m = mod::kNone) {  // a click on its name in the arrangement
    TrackHeader* h = arr().header(t);
    REQUIRE(h != nullptr);
    d.click({static_cast<float>(h->rect().x) + 30.0f, static_cast<float>(h->rect().y) + 6.0f}, m);
    d.step();
  }
  // The outermost line round the song, a track or an opened group.
  IslandRect island(const Level& l) const {
    uint32_t region = pp().master;
    if (l.kind == Kind::Track) region = pp().bandOf(doc::TrackId{l.id});
    if (l.kind == Kind::Group)
      for (uint32_t r = 0; r < pp().regions.size(); ++r)
        if (pp().regions[r].node != kNone && pp().nodes[pp().regions[r].node].device.value == l.id) region = r;
    REQUIRE(region < pp().islands.size());
    return pp().islands[region].outline.outerBounds;
  }
  // All of a level is in view, and as large as fits: to the edges with one of its sides.
  bool frames(const Level& l) const {
    const IslandRect r = island(l);
    const Vec2 p = dev({r.x0, r.y0}), q = dev({r.x1, r.y1});
    const IRect cv = canvas().rect();
    if (p.x < static_cast<float>(cv.x) || p.y < static_cast<float>(cv.y) || q.x > static_cast<float>(cv.right()) || q.y > static_cast<float>(cv.bottom())) return false;
    return (q.x - p.x) > 0.85f * static_cast<float>(cv.w) || (q.y - p.y) > 0.85f * static_cast<float>(cv.h) || canvas().view().zoom >= 1.5;
  }
  bool seen(doc::DeviceId id) const {
    const Vec2 p = at(id, 0.0f, 0.0f), q = at(id, 1.0f, 1.0f);
    const IRect cv = canvas().rect();
    return p.x >= static_cast<float>(cv.x) && p.y >= static_cast<float>(cv.y) && q.x <= static_cast<float>(cv.right()) && q.y <= static_cast<float>(cv.bottom());
  }
  // A point of the song's water: in no track's island (`inside`: in the master's).
  Vec2 water(bool inside = false) const {
    const IRect cv = canvas().rect();
    for (int32_t y = cv.y + 6; y < cv.bottom() - 6; y += 9)
      for (int32_t x = cv.x + 6; x < cv.right() - 6; x += 9) {
        const Vec2 p{static_cast<float>(x), static_cast<float>(y)};
        const graph::Point2 w = canvas().toWorld(p);
        bool in = canvas().hitTest(p).kind != circuit::CanvasHit::Kind::None;
        for (uint32_t i = 0; i < pp().bands.size() && !in; ++i) in = i != pp().master && pp().islands[i].outline.contains(w);
        if (!in && (!inside || pp().islands[pp().master].outline.contains(w))) return p;
      }
    FAIL("no water in view");
    return {};
  }
  Cursor cursor(Vec2 p) {
    d.move(p);
    return canvas().cursorAt(p);
  }
  // A point of a track's own ground, under its blocks: in its island, on nothing.
  Vec2 ground(doc::TrackId t) const {
    const IslandOutline& o = pp().islands[pp().bandOf(t)].outline;
    for (float y = o.bounds.y1 - 4.0f; y > o.bounds.y0; y -= 4.0f)
      for (float x = o.bounds.x0 + 20.0f; x < o.bounds.x1 - 20.0f; x += 16.0f)
        if (const Vec2 p = dev({x, y}); o.contains({x - 16.0f, y}) && o.contains({x + 16.0f, y}) && o.contains({x, y + 6.0f}) && canvas().hitTest(p).kind == circuit::CanvasHit::Kind::None &&
                                        canvas().nodeAt(p) == kNone && canvas().edgeAt(p) == kNone && canvas().rect().contains(p))
          return p;
    FAIL("no ground");
    return {};
  }
  circuit::NodeMenu* nodeMenu() const {
    for (size_t i = shell->overlay().childCount(); i-- > 0;)
      if (auto* m = dynamic_cast<circuit::NodeMenu*>(&shell->overlay().child(i))) return m;
    return nullptr;
  }
  void pick(std::string_view query, std::string_view key) {
    circuit::NodeMenu* m = nodeMenu();
    REQUIRE(m != nullptr);
    m->setQuery(std::string(query));
    int32_t row = -1;
    for (int32_t i = 0; row < 0 && i < static_cast<int32_t>(m->rows().size()); ++i)
      if (const circuit::NodeMenu::Row& r = m->rows()[static_cast<size_t>(i)]; r.kind == circuit::NodeMenu::Row::Kind::Entry && m->catalog().entries[r.entry].key == key) row = i;
    REQUIRE_MESSAGE(row >= 0, "no entry " << std::string(key));
    m->setHighlighted(row);
    REQUIRE(d.press("Return") == KeyResult::Widget);
    d.step();
  }
  doc::DeviceId newest() const {
    doc::DeviceId best;
    doc::forEachTrack(now(), [&](const doc::Track& t, const doc::Track*) {
      for (const doc::DevicePtr& q : t.devices)
        if (q->id.value > best.value) best = q->id;
    });
    const doc::DeviceLoc l = doc::findDevice(now(), best);
    return l.device->group.valid() ? doc::outermostGroup(l.track->devices, best) : best;
  }
};

Level song() { return {}; }
Level track(doc::TrackId t) { return ProjectPatchView::levelOf(t); }
Level group(doc::DeviceId g) { return {Kind::Group, g.value}; }

}  // namespace

TEST_CASE("islands camera (IS.5): opened, the circuit is the whole song with the selected track in front") {
  Ui u;
  u.header(u.pads);
  u.open();
  CHECK(u.pp().bands.size() == 6);  // the four tracks, their group, the master
  CHECK(u.frames(track(u.pads)));
  CHECK(u.where() == "Master > Synths > Pads");
  // Shut and opened again: where it was left; with another track selected meanwhile: that one.
  u.d.press("F");
  u.rest();
  const View all = u.canvas().view();
  CHECK(u.frames(song()));
  for (int i = 0; i < 2; ++i) REQUIRE(u.d.press("Ctrl+W") == KeyResult::Action);
  u.rest();
  CHECK(u.canvas().view() == all);
  REQUIRE(u.d.press("Ctrl+W") == KeyResult::Action);
  u.header(u.bass);
  u.open();
  CHECK(u.frames(track(u.bass)));
  CHECK(u.where() == "Master > Bass");
}

TEST_CASE("islands camera (IS.5): a track selected in the arrangement moves the camera to it, there in under half a second; several are framed together") {
  Ui u;
  u.header(u.keys);
  u.open();
  CHECK(u.frames(track(u.keys)));
  u.d.advance(1.0);
  u.header(u.drums);
  CHECK(u.view().animatingView());
  CHECK(u.where() == "Master > Drums");  // (the bar says at once where it goes)
  u.d.advance(0.45);
  CHECK_FALSE(u.view().animatingView());
  CHECK(u.frames(track(u.drums)));
  // A group: all of it. With Ctrl another: both, and what is around both.
  u.header(u.synths);
  u.rest();
  CHECK(u.frames(track(u.synths)));
  CHECK(u.where() == "Master > Synths");
  u.header(u.keys);
  u.rest();
  u.header(u.pads, mod::kCtrl);
  u.rest();
  CHECK(u.where() == "Master > Synths");
  for (const doc::TrackId t : {u.keys, u.pads}) {
    const IslandRect r = u.island(track(t));
    const IRect cv = u.canvas().rect();
    CHECK(u.dev({r.x0, r.y0}).x >= static_cast<float>(cv.x));
    CHECK(u.dev({r.x0, r.y0}).y >= static_cast<float>(cv.y));
    CHECK(u.dev({r.x1, r.y1}).x <= static_cast<float>(cv.right()));
    CHECK(u.dev({r.x1, r.y1}).y <= static_cast<float>(cv.bottom()));
  }
  u.header(u.bass, mod::kCtrl);
  u.rest();
  CHECK(u.where() == "Master");
  // The song is the same whatever is selected.
  CHECK(u.pp().bands.size() == 6);
}

TEST_CASE("islands camera (IS.5): a selection made in the circuit moves nothing, also in another track; the arrangement follows it") {
  Ui u;
  u.header(u.pads);
  u.open();
  u.d.press("F");
  u.rest();
  const View was = u.canvas().view();
  u.d.click(u.at(u.b, 0.5f, 0.1f));
  u.d.advance(1.0);
  CHECK(u.ctx.selectedTrack() == u.keys);
  CHECK(u.view().selectedDevices() == Ids{u.b});
  CHECK(u.canvas().view() == was);
  // By its island's name too.
  const Island& is = u.pp().islands[u.pp().bandOf(u.bass)];
  u.d.click(u.dev({is.nameX + 0.8f * is.nameSize, is.nameY}));
  u.d.advance(1.0);
  CHECK(u.ctx.selectedTrack() == u.bass);
  CHECK(u.canvas().view() == was);
  // The header of the track it is already on, in the arrangement: the camera goes there.
  u.header(u.bass);
  u.rest();
  CHECK(u.frames(track(u.bass)));
}

TEST_CASE("islands camera (IS.5): Zoom out goes one layer out until the whole song: the button, Esc, Backspace") {
  Ui u;
  u.header(u.keys);
  u.open();
  REQUIRE(u.view().goToLevel(group(u.synth)));
  u.rest();
  CHECK(u.where() == "Master > Synths > Keys > Basic Synth");
  CHECK(u.frames(group(u.synth)));
  SUBCASE("the button") {
    for (const Level& l : {track(u.keys), track(u.synths), song()}) {
      REQUIRE(u.bar("zoom-out").enabled());
      u.click(u.bar("zoom-out"));
      u.rest();
      CHECK(u.frames(l));
    }
    CHECK_FALSE(u.bar("zoom-out").enabled());
    CHECK(u.where() == "Master");
  }
  SUBCASE("Esc: first the selection goes, then a layer each; on the song nothing, and the window stays") {
    const uint32_t sn[] = {u.view().scene().sceneNode[u.pp().nodeOf(u.a)]};
    u.canvas().select(sn, {});
    u.d.tree().setFocus(&u.canvas());
    REQUIRE(u.view().selectedDevices() == Ids{u.a});
    const View was = u.canvas().view();
    u.d.press("Escape");
    u.rest();
    CHECK(u.view().selectedDevices().empty());
    CHECK(u.canvas().view() == was);
    for (const Level& l : {track(u.keys), track(u.synths), song(), song()}) {
      u.d.press("Escape");
      u.rest();
      CHECK(u.frames(l));
    }
    CHECK(u.view().shown());
  }
  SUBCASE("Esc with the pointer on the circuit, the keys still the arrangement's (a track was selected there)") {
    u.header(u.bass);
    u.rest();
    u.header(u.keys);
    u.rest();
    REQUIRE(u.frames(track(u.keys)));
    REQUIRE_FALSE(u.canvas().focused());
    u.d.press("Escape");  // the pointer on the header: the arrangement's
    u.rest();
    CHECK(u.frames(track(u.keys)));
    const IRect cv = u.canvas().rect();
    u.d.move({static_cast<float>(cv.x) + 20.0f, static_cast<float>(cv.bottom()) - 20.0f});
    u.d.press("Escape");
    u.rest();
    CHECK(u.frames(track(u.synths)));
    CHECK_FALSE(u.canvas().focused());
    u.d.press("Escape");
    u.rest();
    CHECK(u.frames(song()));
  }
  SUBCASE("Backspace, with nothing to delete") {
    u.d.tree().setFocus(&u.canvas());
    const size_t h = u.history();
    u.d.press("Backspace");
    u.rest();
    CHECK(u.frames(track(u.keys)));
    CHECK(u.history() == h);
  }
  SUBCASE("moved by hand within a level: all of it first, then its parent") {
    View v = u.canvas().view();
    v.zoom *= 3.0;
    u.canvas().setView(v);
    u.d.step();
    CHECK(u.where() == "Master > Synths > Keys > Basic Synth");
    u.click(u.bar("zoom-out"));
    u.rest();
    CHECK(u.frames(group(u.synth)));
    u.click(u.bar("zoom-out"));
    u.rest();
    CHECK(u.frames(track(u.keys)));
  }
  SUBCASE("pressed again on the way: on from where it goes") {
    u.click(u.bar("zoom-out"));
    u.click(u.bar("zoom-out"));
    u.click(u.bar("zoom-out"));
    u.rest();
    CHECK(u.frames(song()));
  }
}

TEST_CASE("islands camera (IS.5): a step of the path goes there; the menu behind a step goes to what is in it, sideways too") {
  Ui u;
  u.header(u.keys);
  u.open();
  CHECK(u.where() == "Master > Synths > Keys");
  u.click(u.bar("step1"));
  u.rest();
  CHECK(u.frames(track(u.synths)));
  CHECK(u.where() == "Master > Synths");
  // Its last step lists its tracks; to Pads and, over the arrow behind Synths, to Keys beside it.
  u.click(u.bar("inside1"));
  views::test::clickMenuItem(u.d, u.shell->overlay(), "Pads");
  u.rest();
  CHECK(u.frames(track(u.pads)));
  u.click(u.bar("inside1"));
  views::test::clickMenuItem(u.d, u.shell->overlay(), "Keys");
  u.rest();
  CHECK(u.frames(track(u.keys)));
  // In the track: its instrument, opened; from the master's arrow to a track of another group.
  u.click(u.bar("inside2"));
  views::test::clickMenuItem(u.d, u.shell->overlay(), "Basic Synth");
  u.rest();
  CHECK(u.frames(group(u.synth)));
  CHECK(u.where() == "Master > Synths > Keys > Basic Synth");
  u.click(u.bar("inside0"));
  views::test::clickMenuItem(u.d, u.shell->overlay(), "Bass");
  u.rest();
  CHECK(u.frames(track(u.bass)));
  u.click(u.bar("step0"));
  u.rest();
  CHECK(u.frames(song()));
  // Going about selects nothing and is no edit.
  CHECK(u.ctx.selectedTrack() == u.keys);
}

TEST_CASE("islands camera (IS.5): the wheel goes from the song to a knob and back, the path follows; F shows the song; the ground drags") {
  Ui u;
  u.header(u.keys);
  u.open();
  u.d.press("F");
  u.rest();
  REQUIRE(u.frames(song()));
  const double whole = u.canvas().view().zoom;
  // In, with the pointer held on one of the instrument's inner blocks.
  std::vector<std::string> seen;
  const auto note = [&] {
    if (const std::string w = u.where(); seen.empty() || seen.back() != w) seen.push_back(w);
  };
  uint32_t inner = kNone;
  for (uint32_t i = 0; i < u.pp().nodes.size(); ++i)
    if (u.pp().nodes[i].kind == NodeKind::Device && u.pp().nodes[i].capsule == u.pp().nodeOf(u.synth)) inner = i;
  REQUIRE(inner != kNone);
  const Node k = u.pp().nodes[inner];
  for (int i = 0; i < 60 && u.canvas().view().zoom < 4.0; ++i) {
    u.d.wheel(u.dev({k.x + 0.5f * k.w, k.y + 0.5f * k.h}), 1.0f, 0.0f, mod::kCtrl);
    u.d.step();
    note();
  }
  CHECK(u.canvas().view().zoom >= 4.0);  // a knob as large as a hand
  CHECK(seen.back() == "Master > Synths > Keys > Basic Synth");
  CHECK(std::find(seen.begin(), seen.end(), "Master > Synths > Keys") != seen.end());
  // Out again: the whole song, and beyond it only so far.
  for (int i = 0; i < 80; ++i) {
    u.d.wheel(u.dev({k.x + 0.5f * k.w, k.y + 0.5f * k.h}), -1.0f, 0.0f, mod::kCtrl);
    u.d.step();
    note();
  }
  CHECK(u.canvas().view().zoom <= whole);
  CHECK(u.canvas().view().zoom >= 0.4 * whole);
  CHECK(u.where() == "Master");
  u.d.press("F");
  u.rest();
  CHECK(u.frames(song()));
  // The water dragged: a selection box, as over the empty ground of the strips; with the middle button the view moves.
  const View v = u.canvas().view();
  const Vec2 p = u.water();
  u.d.drag(p, {p.x + 60.0f, p.y + 40.0f}, 6, mod::kNone, PointerButton::Middle);
  u.d.step();
  CHECK(u.canvas().view().x == doctest::Approx(v.x - 60.0 / v.zoom));
  CHECK(u.canvas().view().y == doctest::Approx(v.y - 40.0 / v.zoom));
  CHECK(u.canvas().view().zoom == v.zoom);
}

TEST_CASE("islands camera (IS.5): the wheel or a drag of the ground on the way to a track ends the flight there") {
  Ui u;
  u.header(u.keys);
  u.open();
  const IRect cv = u.canvas().rect();
  const Vec2 p{static_cast<float>(cv.x + cv.w / 2), static_cast<float>(cv.y + cv.h / 2)};
  u.header(u.bass);
  u.d.advance(0.1);
  REQUIRE(u.view().animatingView());
  SUBCASE("the wheel") {
    u.d.move(p);
    const double z = u.canvas().view().zoom;
    REQUIRE(u.d.wheel(p, 1.0f, 0.0f, mod::kCtrl));
    CHECK_FALSE(u.view().animatingView());
    CHECK(u.canvas().view().zoom > z);
  }
  SUBCASE("the middle button") {
    const View v = u.canvas().view();
    u.d.move(p);
    u.d.down(p, PointerButton::Middle);
    u.d.move({p.x + 30.0f, p.y});
    u.d.up({p.x + 30.0f, p.y}, PointerButton::Middle);
    CHECK_FALSE(u.view().animatingView());
    CHECK(u.canvas().view().zoom == v.zoom);
    CHECK(u.canvas().view().x < v.x);
  }
  const View now = u.canvas().view();
  u.d.advance(1.0);
  CHECK(u.canvas().view() == now);
}

TEST_CASE("islands camera (IS.5): the layout switch, there and back with the same track in view; a setting; Classic is what it was") {
  Ui u(false);
  u.header(u.pads);
  u.open();
  CHECK(u.pp().islands.empty());
  CHECK_FALSE(u.onBar("step0"));
  const auto bands = [&] {
    std::vector<uint32_t> v;
    for (const Band& b : u.pp().bands) v.push_back(b.track.value);
    return v;
  };
  const std::vector<uint32_t> classic = bands();
  CHECK(classic.size() < 6);  // CV.2: only the selected track (with its group and the master as the strips have them)
  const View was = u.canvas().view();
  Widget* sw = u.window().find("layout-switch");
  REQUIRE(sw != nullptr);
  u.click(*sw->find("islands"));
  u.rest();
  CHECK(u.ctx.viewPrefs().circuitLayout == doc::CircuitLayout::Islands);
  CHECK(bands().size() == 6);
  CHECK(u.frames(track(u.pads)));
  CHECK(u.where() == "Master > Synths > Pads");
  CHECK(dynamic_cast<Toggle&>(*sw->find("islands")).on());
  CHECK_FALSE(u.onBar("layout-switch"));  // (one is enough: the window's)
  u.click(*sw->find("classic"));
  u.rest();
  CHECK_FALSE(u.ctx.viewPrefs().circuitLayout.has_value());
  CHECK(bands() == classic);
  CHECK_FALSE(u.onBar("step0"));
  CHECK(u.canvas().view().zoom == doctest::Approx(was.zoom).epsilon(0.02));
  CHECK(u.canvas().view().y == doctest::Approx(was.y).epsilon(0.02));
  // In place there is no title bar: the path bar has the switch.
  u.click(*sw->find("islands"));
  u.rest();
  REQUIRE(u.d.press("Ctrl+W") == KeyResult::Action);
  ViewPrefs p = u.ctx.viewPrefs();
  p.circuitMode = CircuitMode::InPlace;
  u.ctx.setViewPrefs(p);
  u.d.step();
  REQUIRE(u.d.press("Ctrl+W") == KeyResult::Action);
  u.d.advance(1.5);
  REQUIRE(u.view().shown());
  CHECK_FALSE(u.view().floating());
  CHECK(u.onBar("layout-switch"));
  CHECK(u.where() == "Master > Synths > Pads");
  u.click(u.bar("layout-switch/classic"));
  u.d.advance(1.0);
  CHECK(u.pp().islands.empty());
  // (Classic in place has none to go back by: View > Circuit Layout, which is there in both.)
  p = u.ctx.viewPrefs();
  p.circuitLayout = doc::CircuitLayout::Islands;
  u.ctx.setViewPrefs(p);
  u.d.advance(1.0);
  CHECK(u.pp().islands.size() == u.pp().regions.size());
}

TEST_CASE("islands camera (IS.5): a view at rest asks for no frame, also after a jump, a rebuild and a hover") {
  Ui u;
  u.header(u.keys);
  u.open();
  const auto still = [&] {
    u.d.advance(2.0);  // (the arrangement's own, a click on a header, takes over a second)
    CHECK_FALSE(u.view().animatingView());
    CHECK(u.d.runLoop(1.0).frames == 0);
    // … and by then every block has its picture at this zoom: painted whole now, none is a stretched one from the way here.
    u.canvas().markDirty();
    u.d.step();
    CHECK(u.canvas().stats().faceLayersFromTiles > 0);
    CHECK(u.canvas().stats().faceLayersStretched == 0);
  };
  still();
  u.header(u.bass);
  still();
  (void)u.add("atom:tanh");
  still();
  u.click(u.bar("zoom-out"));
  still();
}

TEST_CASE("islands edits (IS.5): what is done to blocks works by the window's events, and what is new is in view") {
  Ui u;
  u.header(u.keys);
  u.open();
  const size_t h = u.history();
  const auto sound = [&] { CHECK(checkAgainstGraph(u.pp(), u.now(), *u.view().lowered()) == ""); };
  SUBCASE("Tab over the right half of a block: the new one after it") {
    u.d.move(u.at(u.b, 0.75f));
    REQUIRE(u.d.press("Tab") == KeyResult::Widget);
    u.pick("tanh", "atom:tanh");
    u.rest();
    const doc::DeviceId n = u.newest();
    CHECK(u.path(u.keys) == Ids{u.synth, u.a, u.b, n, u.c});
    CHECK(u.history() == h + 1);
    CHECK(u.seen(n));
    CHECK(u.node(n).scale == u.node(u.b).scale);
    sound();
  }
  SUBCASE("Tab over a cable of the row: into it") {
    const Vec2 p = u.at(u.a, 1.0f), q = u.at(u.b, 0.0f);
    std::optional<Vec2> on;
    for (float y = std::min(p.y, q.y) - 30.0f; y < std::max(p.y, q.y) + 30.0f && !on; y += 1.0f)
      if (const Vec2 m{0.5f * (p.x + q.x), y}; u.canvas().edgeAt(m) != kNone) on = m;
    REQUIRE(on.has_value());
    u.d.move(*on);
    REQUIRE(u.d.press("Tab") == KeyResult::Widget);
    u.pick("tanh", "atom:tanh");
    u.rest();
    CHECK(u.path(u.keys) == Ids{u.synth, u.a, u.newest(), u.b, u.c});
    CHECK(u.history() == h + 1);
    sound();
  }
  SUBCASE("Tab from the whole song: the block as large as the others, not as the screen asks") {
    u.d.press("F");
    u.rest();
    u.d.move(u.at(u.b, 0.75f));
    REQUIRE(u.d.press("Tab") == KeyResult::Widget);
    u.pick("tanh", "atom:tanh");
    u.rest();
    CHECK(u.path(u.keys) == Ids{u.synth, u.a, u.b, u.newest(), u.c});
    CHECK(u.node(u.newest()).scale == u.node(u.b).scale);
    CHECK(u.frames(song()));  // all of the song was in view: it still is
    sound();
  }
  SUBCASE("Tab on a track's own ground: into that track, loose, in view") {
    u.d.move(u.ground(u.keys));
    REQUIRE(u.d.press("Tab") == KeyResult::Widget);
    u.pick("tanh", "atom:tanh");
    u.rest();
    CHECK(doc::findDevice(u.now(), u.newest()).track->id == u.keys);
    CHECK(u.path(u.keys) == Ids{u.synth, u.a, u.b, u.c});
    CHECK(u.seen(u.newest()));
    sound();
  }
  SUBCASE("Tab on the water between the tracks: into the track the view is on, else the selected one, else the nearest; beside the master's own mixer: the master") {
    u.d.press("F");  // (from the song: the selected one)
    u.rest();
    u.d.move(u.water());
    REQUIRE(u.d.press("Tab") == KeyResult::Widget);
    u.pick("tanh", "atom:tanh");
    u.rest();
    CHECK(doc::findDevice(u.now(), u.newest()).track->id == u.keys);
    CHECK(u.seen(u.newest()));
    REQUIRE(u.view().goToLevel(track(u.bass)));  // (as a step of the path does; Keys is still the selected one)
    u.rest();
    u.d.move(u.water());
    REQUIRE(u.d.press("Tab") == KeyResult::Widget);
    u.pick("tanh", "atom:tanh");
    u.rest();
    CHECK(doc::findDevice(u.now(), u.newest()).track->id == u.bass);
    CHECK(u.seen(u.newest()));
    u.d.press("F");
    u.rest();
    const Node& mx = u.pp().nodes[u.pp().bands[u.pp().master].mixer];
    u.d.move(u.dev({mx.x + 0.5f * mx.w, mx.y - 12.0f}));
    REQUIRE(u.d.press("Tab") == KeyResult::Widget);
    u.pick("tanh", "atom:tanh");
    u.rest();
    CHECK(doc::findDevice(u.now(), u.newest()).track == u.now().master.get());
    u.ctx.setSelectedTrack({});
    u.d.press("F");
    u.rest();
    const IslandRect drums = u.island(track(u.drums));
    const Vec2 under = u.dev({0.5f * (drums.x0 + drums.x1), drums.y1 + 4.0f});
    REQUIRE(u.canvas().nodeAt(under) == kNone);
    u.d.move(under);
    REQUIRE(u.d.press("Tab") == KeyResult::Widget);
    u.pick("tanh", "atom:tanh");
    u.rest();
    CHECK(doc::findDevice(u.now(), u.newest()).track->id == u.drums);
    sound();
  }
  SUBCASE("copy, paste over a block, duplicate, delete, undo") {
    u.d.click(u.at(u.b, 0.5f, 0.1f));
    u.d.press("Ctrl+C");
    u.d.move(u.at(u.c, 0.25f));
    u.d.press("Ctrl+V");
    u.rest();
    const doc::DeviceId p = u.newest();
    CHECK(u.path(u.keys) == Ids{u.synth, u.a, u.b, p, u.c});
    CHECK(u.seen(p));
    u.d.click(u.at(u.a, 0.5f, 0.1f));
    u.d.press("Ctrl+D");
    u.rest();
    const doc::DeviceId q = u.newest();
    CHECK(u.path(u.keys) == Ids{u.synth, u.a, q, u.b, p, u.c});
    CHECK(u.seen(q));
    u.d.click(u.at(q, 0.5f, 0.1f));
    u.d.press("Delete");
    u.rest();
    CHECK(u.path(u.keys) == Ids{u.synth, u.a, u.b, p, u.c});
    CHECK(u.history() == h + 3);
    for (int i = 0; i < 3; ++i) u.d.press("Ctrl+Z");
    u.rest();
    CHECK(u.path(u.keys) == Ids{u.synth, u.a, u.b, u.c});
    sound();
  }
  SUBCASE("cut and paste over a cable: how a block is moved, until it can be dragged") {
    u.d.click(u.at(u.c, 0.5f, 0.1f));
    u.d.press("Ctrl+X");
    u.rest();
    CHECK(u.path(u.keys) == Ids{u.synth, u.a, u.b});
    u.d.move(u.at(u.a, 0.25f));
    u.d.press("Ctrl+V");
    u.rest();
    CHECK(u.path(u.keys) == Ids{u.synth, u.newest(), u.a, u.b});
    // … and to another track.
    u.d.click(u.at(u.b, 0.5f, 0.1f));
    u.d.press("Ctrl+X");
    u.header(u.bass);
    u.rest();
    const Node& mx = u.pp().nodes[u.pp().bands[u.pp().bandOf(u.bass)].mixer];
    u.d.move(u.dev({mx.x + 0.5f * mx.w, mx.y + 3.0f}));  // (before its mixer)
    u.d.tree().setFocus(&u.canvas());
    u.d.press("Ctrl+V");
    u.rest();
    CHECK(u.path(u.bass).size() == 2);
    CHECK(u.path(u.keys).size() == 3);
    sound();
  }
  SUBCASE("two blocks grouped, the group opened and shut by a double click") {
    u.d.click(u.at(u.a, 0.5f, 0.1f));
    u.d.click(u.at(u.b, 0.5f, 0.1f), mod::kShift);
    CHECK(u.view().selectedDevices().size() == 2);
    u.d.press("Ctrl+G");
    u.rest();
    const doc::DeviceId g = doc::findDevice(u.now(), u.a).device->group;
    REQUIRE(g.valid());
    sound();
    const bool open = u.view().groupOpen(g);
    REQUIRE(open);
    const auto name = [&] {
      for (uint32_t r = 0; r < u.pp().regions.size(); ++r)
        if (u.pp().regions[r].node == u.pp().nodeOf(g)) return u.dev({u.pp().islands[r].nameX + 0.8f * u.pp().islands[r].nameSize, u.pp().islands[r].nameY});
      FAIL("no island");
      return Vec2{};
    };
    u.d.doubleClick(name());
    u.rest();
    CHECK_FALSE(u.view().groupOpen(g));
    CHECK(u.seen(g));
    // (A closed one opens by its menu alone, FD.9: test_project_patch.cpp.)
    u.d.click(u.at(g, 0.5f, 0.04f), mod::kNone, PointerButton::Right);
    u.d.step();
    views::test::clickMenuItem(u.d, u.shell->overlay(), "Open Group");
    u.rest();
    CHECK(u.view().groupOpen(g));
    CHECK(u.frames(track(u.keys)));
    sound();
  }
}

TEST_CASE("islands edits (IS.5): blocks put into a row leave no place behind for Classic") {
  Ui u;
  u.header(u.keys);
  u.open();
  u.view().setPushAnimated(true);
  const auto none = [&] {
    for (const auto& [id, n] : u.ctx.store().view().patchNudges)
      if (n.placeIn == 0 && (n.dx != 0.0f || n.dy != 0.0f)) return "device or track " + std::to_string(id) + ": " + std::to_string(n.dx) + ", " + std::to_string(n.dy);
    return std::string();
  };
  REQUIRE(none() == "");
  SUBCASE("Tab over a cable") {
    const Vec2 p = u.at(u.a, 1.0f), q = u.at(u.b, 0.0f);
    std::optional<Vec2> on;
    for (float y = std::min(p.y, q.y) - 30.0f; y < std::max(p.y, q.y) + 30.0f && !on; y += 1.0f)
      if (const Vec2 m{0.5f * (p.x + q.x), y}; u.canvas().edgeAt(m) != kNone) on = m;
    REQUIRE(on.has_value());
    u.d.move(*on);
    REQUIRE(u.d.press("Tab") == KeyResult::Widget);
    u.pick("tanh", "atom:tanh");
  }
  SUBCASE("Tab over a block") {
    u.d.move(u.at(u.b, 0.8f, 0.5f));
    REQUIRE(u.d.press("Tab") == KeyResult::Widget);
    u.pick("tanh", "atom:tanh");
  }
  SUBCASE("pasted onto a block") {
    u.d.click(u.at(u.b, 0.5f, 0.1f));
    u.d.press("Ctrl+C");
    u.d.move(u.at(u.a, 0.2f, 0.5f));
    u.d.press("Ctrl+V");
  }
  SUBCASE("duplicated") {
    u.d.click(u.at(u.b, 0.5f, 0.1f));
    u.d.press("Ctrl+D");
  }
  u.rest();
  CHECK(none() == "");
}

TEST_CASE("islands edits (IS.5): cables: from an output to an input, off again, and to another track, where it is quiet until an end is asked for") {
  Ui u;
  const doc::DeviceId lfo = test_blocks::addModule(u.ctx.store(), u.keys, "lfo", doc::ops::kOffPath);
  const doc::DeviceId far = u.run(doc::ops::addDevice(u.now(), u.ctx.store().ids(), u.bass, "module:utility", doc::DeviceKind::AudioEffect)).devices.at(0);
  u.header(u.keys);
  u.open();
  u.d.press("F");
  u.rest();
  const auto port = [&](doc::DeviceId id, bool input) {
    const Node& n = u.node(id);
    REQUIRE_FALSE((input ? n.inputs : n.outputs).empty());
    return u.dev(u.canvas().portWorld(u.pp().nodeOf(id), 0, input));
  };
  const auto wires = [&](doc::DeviceId from, doc::DeviceId to) {  // of the blocks, or of what is in them
    const auto is = [&](doc::DeviceId d, doc::DeviceId block) {
      for (const doc::Device* q = doc::findDevice(u.now(), d).device; q != nullptr; q = doc::findDevice(u.now(), q->group).device)
        if (q->id == block) return true;
      return false;
    };
    return std::ranges::count_if(doc::wiresOf(u.now()), [&](const doc::Wire& w) { return is(w.from, from) && is(w.to, to); });
  };
  size_t h = u.history();
  // Within the track: the gain's output to the last gain's input beside the row's own.
  REQUIRE(wires(u.a, u.c) == 0);
  u.d.drag(port(u.a, false), port(u.c, true), 8);
  u.rest();
  CHECK(u.history() == ++h);
  CHECK(wires(u.a, u.c) == 1);
  u.d.press("Ctrl+Z");
  u.rest();
  CHECK(wires(u.a, u.c) == 0);
  h = u.history();
  // To the other track, onto a knob.
  const auto knob = [&] {
    const Node& n = u.node(far);
    for (float y = 0.0f; y < n.h; y += 2.0f)
      for (float x = 0.0f; x < n.w; x += 2.0f)
        if (const Vec2 p = u.dev({n.x + x, n.y + y}); u.view().controlAt(p).device.valid() && !u.canvas().pinAt(p).valid()) return Vec2{p.x + 2.0f, p.y + 2.0f};
    FAIL("no knob");
    return Vec2{};
  };
  u.d.drag(port(lfo, false), knob(), 10);
  u.rest();
  REQUIRE(u.history() == ++h);
  REQUIRE(wires(lfo, far) == 1);
  CHECK(checkAgainstGraph(u.pp(), u.now(), *u.view().lowered()) == "");
  // Quiet from track to track, not within one, and not in Classic.
  const auto quiet = [&] {
    uint32_t n = 0;
    for (const circuit::SceneWire& w : u.canvas().scene()->wires) n += w.quiet ? 1u : 0u;
    return n;
  };
  CHECK(quiet() == 1);
  // As drawn: how bright it is, point by point.
  uint32_t rope = kNone;
  for (uint32_t w = 0; w < u.canvas().scene()->wires.size(); ++w)
    if (u.canvas().scene()->wires[w].quiet) rope = w;
  const auto along = [&] {
    u.rest();
    const auto image = u.d.render();
    REQUIRE(image.ok());
    std::vector<int> v;
    for (const graph::Point2 w : u.canvas().cablePoints(rope)) {
      const Vec2 p = u.dev(w);
      const uint8_t* q = image->pixel(static_cast<uint32_t>(p.x), static_cast<uint32_t>(p.y));
      v.push_back(static_cast<int>(q[0]) + q[1] + q[2]);
    }
    return v;
  };
  u.d.move(u.water());
  const std::vector<int> dim = along();
  const auto brighter = [&] {  // of its points, how many
    const std::vector<int> now = along();
    REQUIRE(now.size() == dim.size());
    size_t n = 0;
    for (size_t i = 0; i < now.size(); ++i) n += now[i] > dim[i] + 40 ? 1 : 0;
    return static_cast<double>(n) / static_cast<double>(now.size());
  };
  for (const doc::DeviceId end : {lfo, far}) {
    u.d.move(u.at(end, 0.5f, 0.04f));
    CHECK(brighter() > 0.6);
  }
  u.d.move(u.water());
  CHECK(brighter() < 0.1);
  u.d.click(u.at(lfo, 0.5f, 0.04f));  // … selected
  u.d.move(u.water());
  CHECK(brighter() > 0.6);
  REQUIRE(u.view().selectedDevices() == Ids{lfo});
  u.d.press("Delete");
  u.rest();
  CHECK(wires(lfo, far) == 0);
  CHECK(quiet() == 0);
}

TEST_CASE("islands edits (IS.5): a cable's segment dragged goes there and stays") {
  Ui u;
  // From the row's last block to two after it, one under the other: the way to the lower one is steep (IS.4: a short way right is a
  // soft rope, which has no segments).
  doc::Wire w;
  for (int i = 0; i < 2; ++i) {
    w = {};
    w.id = u.ctx.store().ids().wire();
    w.from = u.c;
    w.to = u.run(doc::ops::addDevice(u.now(), u.ctx.store().ids(), u.keys, "module:saturator", doc::DeviceKind::AudioEffect, doc::ops::kOffPath)).devices.at(0);
    REQUIRE(u.ctx.store().dispatch(doc::AddWire{w}).ok());
  }
  u.header(u.keys);
  u.open();
  const auto path = [&]() -> const circuit::OrthoPath& {
    for (uint32_t k = 0; k < u.view().scene().modelEdge.size(); ++k)
      if (const uint32_t e = u.view().scene().modelEdge[k]; e != kNone && u.pp().edges[e].wire.valid() && u.pp().edges[e].from == u.pp().nodeOf(u.c))
        if (const circuit::OrthoPath* p = u.canvas().cablePath(k); p != nullptr && p->shape != circuit::OrthoShape::Straight) return *p;
    FAIL("no such cable");
    return *u.canvas().cablePath(0);
  };
  uint32_t dragged = 0;
  for (size_t slot = 0; slot < std::size(path().free); ++slot) {
    const auto f = path().free[slot];
    if (f.seg == circuit::kOrthoNone) continue;
    const graph::Point2 a = path().p[f.seg], b = path().p[f.seg + 1];
    const Vec2 mid = u.dev({0.5f * (a.x + b.x), 0.5f * (a.y + b.y)});
    const bool vertical = f.vertical;
    if (u.cursor(mid) != (vertical ? Cursor::ResizeEW : Cursor::ResizeNS)) continue;  // (something lies over its middle)
    const size_t h = u.history();
    const View v = u.canvas().view();
    const float by = 24.0f;
    u.d.drag(mid, vertical ? Vec2{mid.x + by, mid.y} : Vec2{mid.x, mid.y + by}, 6);
    u.rest();
    CHECK(u.history() == h + 1);
    const float to = std::clamp(f.pos + by / u.canvas().deviceScale(), f.lo, f.hi);  // (between the two blocks)
    REQUIRE(std::fabs(to - f.pos) > 10.0f);
    CHECK(path().free[slot].pos == doctest::Approx(to).epsilon(0.001));
    CHECK(u.canvas().view() == v);
    u.d.press("Ctrl+Z");
    u.rest();
    CHECK(path().free[slot].pos == doctest::Approx(f.pos).epsilon(0.001));
    ++dragged;
  }
  CHECK(dragged > 0);
}

TEST_CASE("islands edits (IS.5): resized with S held, stretched by its edge: a block stays where it is on the screen, the rest makes room") {
  Ui u;
  const doc::DeviceId tap = test_blocks::addModule(u.ctx.store(), u.keys, "delay_tap", 2);
  REQUIRE(u.path(u.keys) == Ids{u.synth, u.a, tap, u.b, u.c});
  u.header(u.keys);
  u.open();
  const auto corner = [&](doc::DeviceId id) { return u.at(id, 0.0f, 0.0f); };
  const auto still = [&](Vec2 was, doc::DeviceId id) {
    const Vec2 is = corner(id);
    CHECK(std::fabs(is.x - was.x) <= 1.0f);
    CHECK(std::fabs(is.y - was.y) <= 1.0f);
  };
  // S and a drag outwards by half the diagonal: half as large again.
  const Node n0 = u.node(tap);
  const Vec2 c0 = corner(tap), from = u.at(tap, 0.5f, 0.1f);
  const Vec2 by{0.5f * (u.at(tap, 1.0f, 0.0f).x - c0.x), 0.5f * (u.at(tap, 0.0f, 1.0f).y - c0.y)};
  u.d.move(from);
  u.d.keyDown('s');
  CHECK(u.canvas().cursorAt(from) == Cursor::ResizeNWSE);
  u.d.down(from);
  for (int i = 1; i <= 6; ++i) {
    u.d.move({from.x + by.x * static_cast<float>(i) / 6.0f, from.y + by.y * static_cast<float>(i) / 6.0f});
    u.d.step();
    still(c0, tap);
  }
  u.d.up({from.x + by.x, from.y + by.y});
  u.d.keyUp('s');
  u.rest();
  CHECK(u.node(tap).w == doctest::Approx(1.5f * n0.w).epsilon(0.02));
  still(c0, tap);
  CHECK(u.node(u.b).x >= u.node(tap).x + u.node(tap).w);
  CHECK(checkAgainstGraph(u.pp(), u.now(), *u.view().lowered()) == "");
  // The right edge drags, the left one is no handle.
  const Vec2 left = u.at(tap, 0.0f, 0.3f), right = u.at(tap, 1.0f, 0.3f);
  CHECK(u.cursor({left.x + 2.0f, left.y}) != Cursor::ResizeEW);
  CHECK(u.cursor({right.x - 2.0f, right.y}) == Cursor::ResizeEW);
  const float w1 = u.node(tap).w;
  const Vec2 c1 = corner(tap);
  const size_t h = u.history();
  u.d.down({right.x - 2.0f, right.y});
  for (int i = 1; i <= 6; ++i) {
    u.d.move({right.x - 2.0f + 15.0f * static_cast<float>(i), right.y});
    u.d.step();
    still(c1, tap);
  }
  u.d.up({right.x + 88.0f, right.y});
  u.rest();
  CHECK(u.node(tap).w > w1);
  CHECK(std::fabs(u.at(tap, 1.0f, 0.3f).x - (right.x + 90.0f)) <= 2.0f);
  CHECK(u.history() == h + 1);
}

TEST_CASE("islands edits (IS.5): the block under the pointer stays there while the row before it grows") {
  Ui u;
  u.header(u.keys);
  u.open();
  const Vec2 was = u.at(u.b, 0.0f, 0.0f);
  u.d.move(u.at(u.b, 0.5f, 0.1f));
  // An edit before it in the row, the pointer on it: it is the row's beginning that moves.
  (void)u.run(doc::ops::addDevice(u.now(), u.ctx.store().ids(), u.keys, "module:utility", doc::DeviceKind::AudioEffect, 1));
  u.d.step();
  u.view().sync();
  const Vec2 is = u.at(u.b, 0.0f, 0.0f);
  CHECK(std::fabs(is.x - was.x) <= 1.0f);
  CHECK(std::fabs(is.y - was.y) <= 1.0f);
}

TEST_CASE("islands edits (IS.5): a group opened from close by: all of it is in view, round where it was") {
  Ui u;
  const doc::DeviceId g = u.run(doc::ops::addDevice(u.now(), u.ctx.store().ids(), u.keys, "module:delay_tap", doc::DeviceKind::AudioEffect, 1)).devices.at(0);
  u.header(u.keys);
  u.open();
  REQUIRE_FALSE(u.view().groupOpen(g));
  // Close by: the block at the canvas's left edge, the one after it in the middle.
  const IRect cv = u.canvas().rect();
  {
    const Node &n = u.node(g), &next = u.node(u.c);
    View v = u.canvas().view();
    const double px = u.canvas().deviceScale() / v.zoom, cx = next.x + 0.5 * next.w, cy = next.y + 0.5 * next.h;
    REQUIRE(cx > n.x);
    v.zoom = (0.5 * cv.w - 20.0) / (px * (cx - n.x));
    v.x = cx - 0.5 * cv.w / (px * v.zoom);
    v.y = cy - 0.5 * cv.h / (px * v.zoom);
    u.canvas().setView(v);
    u.d.step();
  }
  REQUIRE(u.seen(g));
  const Vec2 was = u.at(g, 0.5f, 0.5f);
  u.d.click(u.at(g, 0.5f, 0.04f), mod::kNone, PointerButton::Right);
  u.d.step();
  views::test::clickMenuItem(u.d, u.shell->overlay(), "Open Group");
  REQUIRE(u.view().groupOpen(g));
  {  // At once: round where the block was; then on its way.
    const Node& n = u.node(g);
    const Vec2 is = u.dev({0.5f * (n.frameX0 + n.frameX1), 0.5f * (n.frameY0 + n.frameY1)});
    CHECK(std::fabs(is.x - was.x) <= 2.0f);
    CHECK(std::fabs(is.y - was.y) <= 2.0f);
    CHECK(u.view().animatingView());
  }
  u.rest();
  const Node& n = u.node(g);
  const Vec2 p = u.dev({n.frameX0, n.frameY0}), q = u.dev({n.frameX1, n.frameY1});
  CHECK(p.x >= static_cast<float>(cv.x));
  CHECK(p.y >= static_cast<float>(cv.y));
  CHECK(q.x <= static_cast<float>(cv.right()));
  CHECK(q.y <= static_cast<float>(cv.bottom()));
  CHECK((p.x <= was.x && was.x <= q.x));
  CHECK((p.y <= was.y && was.y <= q.y));
}

TEST_CASE("islands edits (IS.5): a knob turned lays nothing out again, its track's automation lanes open in the arrangement or not") {
  Ui u;
  const doc::DeviceId d = u.run(doc::ops::addDevice(u.now(), u.ctx.store().ids(), u.keys, "module:utility", doc::DeviceKind::AudioEffect)).devices.at(0);
  u.header(u.keys);
  u.open();
  ArrangementView* arr = dynamic_cast<ArrangementView*>(u.d.find("main/body/top/track-area/arrangement"));
  REQUIRE(arr != nullptr);
  SUBCASE("lanes hidden") {}
  SUBCASE("lanes shown") { REQUIRE(arr->automation().addLane(u.keys)); }
  u.rest();
  CHECK(u.view().subLanes().empty());
  const auto knob = [&] {
    const Node& n = u.node(d);
    for (float y = 0.0f; y < n.h; y += 2.0f)
      for (float x = 0.0f; x < n.w; x += 2.0f)
        if (const Vec2 p = u.dev({n.x + x, n.y + y}); u.view().controlAt(p).device.valid() && !u.canvas().pinAt(p).valid()) return Vec2{p.x + 2.0f, p.y + 2.0f};
    FAIL("no knob");
    return Vec2{};
  }();
  const uint64_t built = u.view().stats().rebuilds;
  const size_t h = u.history();
  const View v = u.canvas().view();
  u.d.drag(knob, {knob.x, knob.y - 30.0f}, 8);
  u.rest();
  CHECK(u.history() == h + 1);
  CHECK(u.view().stats().rebuilds == built);
  CHECK(u.canvas().view() == v);
}

TEST_CASE("islands edits (IS.5): the mixer's fader, pan, mute and sends, the groove and the tuning opened, by the window's events") {
  Ui u;
  const doc::TrackId space = u.run(doc::ops::createTrack(u.now(), u.ctx.store().ids(), doc::TrackKind::Return, {}, "Space")).tracks.at(0);
  u.header(u.keys);
  u.open();
  const auto mixer = [&]() -> const Node& { return u.pp().nodes[u.pp().bands[u.pp().bandOf(u.keys)].mixer]; };
  // (the face's own units, as in test_project_patch.cpp)
  const auto on = [&](float x, float y) { return u.dev({mixer().x + x * mixer().scale, mixer().y + y * mixer().scale}); };
  const auto fw = [&] { return mixer().w / mixer().scale; };
  const auto strip = [&]() -> const auto& { return doc::findTrackPtr(u.now(), u.keys)->mixer; };
  size_t h = u.history();
  const Vec2 fader = on(52.0f + (fw() - 66.0f) * static_cast<float>(volumeToFader(strip().volumeDb)), 41.0f);
  const float v0 = strip().volumeDb;
  u.d.drag(fader, {fader.x - 40.0f, fader.y}, 6);
  CHECK(strip().volumeDb < v0);
  CHECK(u.history() == ++h);
  const Vec2 pan = on(27.0f, 45.0f);
  u.d.drag(pan, {pan.x, pan.y - 30.0f}, 6);
  CHECK(strip().pan > 0.0f);
  CHECK(u.history() == ++h);
  u.d.click(on(fw() - 39.5f, 9.5f));
  CHECK(strip().mute);
  CHECK(u.history() == ++h);
  // Its sends: a double-click opens them.
  u.d.doubleClick(on(40.0f, 64.0f));
  u.rest();
  REQUIRE(u.view().mixerExpanded(u.keys));
  const int32_t s = mixer().output("s" + std::to_string(space.value));
  REQUIRE(s >= 1);
  const auto level = [&] {
    for (const doc::Send& x : strip().sends)
      if (x.target == space) return x.levelDb;
    return doc::kMinVolumeDb;
  };
  const float l0 = level();
  const Vec2 send = on(24.0f + (fw() - 74.0f) * static_cast<float>(volumeToFader(l0)), pinOffset(mixer(), static_cast<size_t>(s)) / mixer().scale);
  u.d.drag(send, {send.x + 40.0f, send.y}, 6);
  CHECK(level() > l0);
  CHECK(u.history() == ++h);
  // The groove and the tuning: a double click opens each in its place, another on its header shuts it.
  const Band& band = u.pp().bands[u.pp().bandOf(u.keys)];
  REQUIRE(band.groove != kNone);
  REQUIRE(band.tuning != kNone);
  const auto block = [&](bool groove) -> const Node& {
    const Band& b = u.pp().bands[u.pp().bandOf(u.keys)];
    return u.pp().nodes[groove ? b.groove : b.tuning];
  };
  for (const bool groove : {true, false}) {
    const float w0 = block(groove).w, h0 = block(groove).h;
    const auto middle = [&](float fy) { return u.dev({block(groove).x + 0.5f * block(groove).w, block(groove).y + fy * block(groove).h}); };
    u.d.doubleClick(middle(0.5f));
    u.rest();
    CHECK(block(groove).w > 1.5f * w0);
    CHECK(block(groove).h > 1.5f * h0);
    CHECK(checkAgainstGraph(u.pp(), u.now(), *u.view().lowered()) == "");
    u.d.doubleClick(u.dev({block(groove).x + 0.3f * block(groove).w, block(groove).y + 6.0f * block(groove).scale}));
    u.rest();
    CHECK(block(groove).w == doctest::Approx(w0));
  }
}

TEST_CASE("islands camera (IS.5): Open in Circuit View on a device goes to that device") {
  Ui u;
  u.header(u.bass);
  REQUIRE(u.ctx.openProjectCircuit(u.keys, u.b));
  u.rest();
  REQUIRE(u.view().shown());
  CHECK(u.seen(u.b));
  const IRect cv = u.canvas().rect();
  const Vec2 mid = u.at(u.b);
  CHECK(std::fabs(mid.x - static_cast<float>(cv.x + cv.w / 2)) < 0.2f * static_cast<float>(cv.w));
  CHECK(std::fabs(mid.y - static_cast<float>(cv.y + cv.h / 2)) < 0.2f * static_cast<float>(cv.h));
  CHECK(u.where() == "Master > Synths > Keys");
}

TEST_CASE("islands edits (IS.5): what has a place of its own does not lift: a drag of a block, a mixer or an island is a click") {
  Ui u;
  u.header(u.keys);
  u.open();
  const size_t h = u.history();
  const auto held = [&](Vec2 from, Mods m) {
    const View v = u.canvas().view();
    CHECK(u.cursor(from) == Cursor::Arrow);
    u.d.down(from, PointerButton::Left, m);
    for (const float t : {8.0f, 40.0f, 120.0f}) {
      u.d.move({from.x + t, from.y + t}, m);
      u.d.step();
      CHECK((u.canvas().drag() != ProjectCanvas::Drag::MoveDevice && u.canvas().drag() != ProjectCanvas::Drag::MoveMixer));
      for (uint32_t i = 0; i < u.view().scene().sceneNode.size(); ++i)
        if (const uint32_t sn = u.view().scene().sceneNode[i]; sn != kNone) CHECK((u.canvas().nodeOffset(sn).x == 0.0f && u.canvas().nodeOffset(sn).y == 0.0f));
    }
    u.d.up({from.x + 120.0f, from.y + 120.0f}, PointerButton::Left, m);
    u.rest();
    CHECK(u.canvas().view() == v);
    CHECK(u.history() == h);
  };
  for (const Mods m : {mod::kNone, mod::kCtrl}) {
    held(u.at(u.b, 0.5f, 0.06f), m);
    const Node& mx = u.pp().nodes[u.pp().bands[u.pp().bandOf(u.keys)].mixer];
    held(u.dev({mx.x + 0.5f * mx.w, mx.y + 3.0f}), m);
    const Island& is = u.pp().islands[u.pp().bandOf(u.keys)];
    held(u.dev({is.nameX + 0.8f * is.nameSize, is.nameY}), m);
  }
  u.d.click(u.at(u.b, 0.5f, 0.06f));  // … which selects, as a click does
  CHECK(u.view().selectedDevices() == Ids{u.b});
}

TEST_CASE("islands edits (IS.5): inside an opened group blocks are placed by hand as ever") {
  Ui u;
  u.header(u.keys);
  u.open();
  REQUIRE(u.view().goToLevel(group(u.synth)));
  u.rest();
  uint32_t inner = kNone;
  for (uint32_t i = 0; i < u.pp().nodes.size(); ++i) {
    const Node& n = u.pp().nodes[i];
    if (n.kind == NodeKind::Device && !(n.group && n.groupOpen) && n.capsule == u.pp().nodeOf(u.synth) && u.canvas().nodeAt(u.dev({n.x + 0.5f * n.w, n.y + 3.0f})) == i) inner = i;
  }
  REQUIRE(inner != kNone);
  const Node was = u.pp().nodes[inner];
  const Vec2 from = u.dev({was.x + 0.5f * was.w, was.y + 3.0f});
  CHECK(u.cursor(from) == Cursor::Move);
  u.d.drag(from, {from.x, from.y + 60.0f}, 8, mod::kCtrl);
  u.rest();
  const Node& now = u.node(was.device);
  CHECK((now.y != was.y || now.x != was.x));
  CHECK_FALSE(u.ctx.store().view().patchNudges.empty());
}

TEST_CASE("islands edits (IS.5): a block dragged out of an opened group: onto the water it stays on its track, onto another track it goes there") {
  Ui u;
  u.header(u.keys);
  u.open();
  u.d.click(u.at(u.a, 0.5f, 0.1f));
  u.d.click(u.at(u.b, 0.5f, 0.1f), mod::kShift);
  REQUIRE(u.view().selectedDevices().size() == 2);
  u.d.press("Ctrl+G");
  u.rest();
  const auto in = [&](doc::DeviceId d) { return doc::findDevice(u.now(), d).device->group; };
  const auto on = [&](doc::DeviceId d) { return doc::findDevice(u.now(), d).track->id; };
  const doc::DeviceId g = in(u.a);
  REQUIRE(g.valid());
  if (!u.view().groupOpen(g)) u.view().setGroupOpen(g, true);
  u.rest();
  const size_t h = u.history();
  u.d.press("F");
  u.rest();
  Vec2 to = u.water(true);
  doc::TrackId track = u.keys;
  SUBCASE("onto the water") {}
  SUBCASE("onto another track's ground") {
    to = u.ground(u.bass);
    track = u.bass;
  }
  const Vec2 from = u.at(u.b, 0.5f, 0.06f);
  REQUIRE(u.cursor(from) == Cursor::Move);
  u.d.drag(from, to, 12);
  u.rest();
  CHECK(u.history() == h + 1);
  CHECK(on(u.b) == track);
  CHECK_FALSE(in(u.b).valid());
  CHECK(in(u.a) == g);
  CHECK(checkAgainstGraph(u.pp(), u.now(), *u.view().lowered()) == "");
  u.d.press("Ctrl+Z");
  u.rest();
  CHECK(in(u.b) == g);
}

TEST_CASE("islands edits (IS.5): a device from the browser dropped on a block's half, on a track's ground and on the water") {
  Ui u(true, true);
  u.header(u.keys);
  u.open();
  BrowserPanel* b = findBrowser(*u.shell);
  REQUIRE(b != nullptr);
  b->setSource({BrowserSource::Kind::Category, static_cast<uint32_t>(library::Category::AudioEffects)});
  u.d.tree().layoutNow();
  int32_t row = -1;
  for (size_t i = 0; i < b->rows().size() && row < 0; ++i)
    if (b->rows()[i].device && b->cellText(b->rows()[i], BrowserColumn::Name) == "Saturator") row = static_cast<int32_t>(i);
  REQUIRE(row >= 0);
  const auto drop = [&](Vec2 to) {
    const IRect r = b->rowRect(row);
    const Vec2 from{static_cast<float>(r.x + r.w / 3), static_cast<float>(r.y + r.h / 2)};
    u.d.move(from);
    u.d.down(from);
    u.d.move({from.x + 20.0f, from.y});
    REQUIRE(u.d.tree().dragging());
    u.d.move({to.x - 4.0f, to.y});
    u.d.move(to);
    const DropEffect e = u.d.tree().dropFeedback().effect;
    u.d.up(to);
    u.rest();
    return e;
  };
  size_t h = u.history();
  CHECK(drop(u.at(u.b, 0.75f)) != DropEffect::None);
  CHECK(u.history() == ++h);
  const doc::DeviceId s = u.newest();
  CHECK(u.path(u.keys) == Ids{u.synth, u.a, u.b, s, u.c});
  CHECK(u.seen(s));
  CHECK(drop(u.ground(u.keys)) != DropEffect::None);
  CHECK(u.history() == ++h);
  CHECK(doc::findDevice(u.now(), u.newest()).track->id == u.keys);
  CHECK(u.seen(u.newest()));
  u.d.press("F");
  u.rest();
  CHECK(drop(u.water()) != DropEffect::None);  // the song's ground: the selected track's
  CHECK(u.history() == ++h);
  CHECK(doc::findDevice(u.now(), u.newest()).track->id == u.keys);
  CHECK(u.seen(u.newest()));
  CHECK(checkAgainstGraph(u.pp(), u.now(), *u.view().lowered()) == "");
}
