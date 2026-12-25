#pragma once

// The circuit window as islands over the shell, driven by the window's own events (test_islands_camera.cpp, test_islands_drag.cpp).

#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <functional>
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

namespace islands_ui {

inline const doc::DeviceLibrary& library() {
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

  // `before`: with the project made, the window not yet.
  explicit Ui(bool islands = true, bool browser = false, const std::function<void(ViewContext&)>& before = {}) {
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
    if (before) before(ctx);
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

inline Level song() { return {}; }
inline Level track(doc::TrackId t) { return ProjectPatchView::levelOf(t); }
inline Level group(doc::DeviceId g) { return {Kind::Group, g.value}; }

}  // namespace islands_ui
