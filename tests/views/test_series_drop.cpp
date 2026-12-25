// CD.1 (user 2026-12-22, "drag onto a block"): blocks put down in the circuit go into the signal path there — dragged onto a
// block's half, onto a cable or close to one; pasted, spawned from Tab, duplicated — through the window's own events; what is
// lit is what happens; one undo step with the places; Ctrl only moves; groups, tracks, selections, refusals.
#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <memory>
#include <string>
#include <vector>

#include "../support/blocks.h"
#include "pq/document/devices.h"
#include "pq/document/edit_devices.h"
#include "pq/document/edit_tracks.h"
#include "pq/document/main_path.h"
#include "pq/ui/gpu.h"
#include "pq/ui/image.h"
#include "pq/ui/test_driver.h"
#include "pq/views/circuit/node_menu.h"
#include "pq/views/fake_transport.h"
#include "pq/views/project_patch/project_patch_view.h"
#include "pq/views/shell/shell.h"
#include "pq/views/view_scenes.h"
#include "../ui/golden_check.h"

using namespace pq;
using namespace pq::ui;
using namespace pq::views;
using namespace pq::views::circuit;
using namespace pq::views::project_patch;
using Kind = doc::ops::SeriesPlace::Kind;

namespace {

const doc::DeviceLibrary& library() {
  static std::unique_ptr<doc::DeviceLibrary> lib = [] {
    auto r = doc::loadDeviceLibrary(std::string(PQ_TEST_DATA_DIR) + "/../stdlib");
    REQUIRE_MESSAGE(r.ok(), (r.ok() ? std::string() : r.error().message));
    return std::move(*r);
  }();
  return *lib;
}

// "Keys": the default instrument → a → b → c (tanh blocks) → its mixer; an LFO module and a loose tanh block `x` beside
// them, wired to nothing. "Bass" under it.
struct Ui {
  FakeTransport port;
  ViewContext ctx{port};
  TestDriver d{1600, 900};
  std::unique_ptr<Shell> shell;
  doc::TrackId keys, bass;
  doc::DeviceId synth, a, b, c, x, lfo;

  Ui() {
    clearRecentNodes();
    ctx.setDeviceLibrary(&library());
    doc::DocumentStore& st = ctx.store();
    keys = run(doc::ops::createTrack(now(), st.ids(), doc::TrackKind::Midi, {}, "Keys")).tracks.at(0);
    bass = run(doc::ops::createTrack(now(), st.ids(), doc::TrackKind::Midi, keys, "Bass")).tracks.at(0);
    synth = path(keys).at(0);
    for (doc::DeviceId* t : {&a, &b, &c}) *t = add(doc::kAppend);
    auto s = Shell::create(d.tree(), ctx);
    REQUIRE_MESSAGE(s.ok(), (s.ok() ? "" : s.error().message));
    shell = std::move(*s);
    d.tree().layoutNow();
    view().setPushAnimated(false);
    view().setShown(true, false);
    d.tree().layoutNow();
    x = add(doc::ops::kOffPath);
    lfo = test_blocks::addModule(st, keys, "lfo", doc::ops::kOffPath);
    view().sync();
    fit();
    d.tree().setFocus(&view().canvas());
  }
  ~Ui() { d.tree().setRoot(std::make_unique<Widget>()); }

  const doc::Project& now() const { return *ctx.store().current(); }
  doc::ops::Edit run(const doc::ops::EditResult& e) {
    REQUIRE_MESSAGE(e.ok(), (e.ok() ? "" : e.error().message));
    REQUIRE(ctx.store().dispatch(e->command).ok());
    return *e;
  }
  doc::DeviceId add(uint32_t slot) {
    return run(doc::ops::addDevice(now(), ctx.store().ids(), keys, "atom:tanh", doc::DeviceKind::AudioEffect, slot)).devices.at(0);
  }
  doc::WireId wire(doc::DeviceId from, doc::DeviceId to) {
    doc::Wire w;
    w.from = from;
    w.to = to;
    return run(doc::ops::connect(now(), ctx.store().ids(), w)).wires.at(0);
  }
  void show(graph::Point2 topLeft, double zoom) {
    CircuitCanvas::View v;
    v.zoom = zoom;
    v.x = topLeft.x, v.y = topLeft.y;
    canvas().setView(v);
    d.tree().layoutNow();
    d.step();
  }
  void fit() {
    view().sync();
    const Band& bd = pp().bands[pp().bandOf(keys)];
    const ui::IRect r = canvas().rect();
    show({bd.x0 - 40.0f, bd.y - 40.0f},
         std::min({1.0, static_cast<double>(r.w) / static_cast<double>(bd.x1 + 500.0f - bd.x0), static_cast<double>(r.h) / static_cast<double>(bd.h + 80.0f)}));
  }
  ProjectPatchView& view() const {
    ProjectPatchView* v = findProjectPatch(*shell);
    REQUIRE(v != nullptr);
    return *v;
  }
  ProjectCanvas& canvas() const { return view().canvas(); }
  const ProjectPatch& pp() const { return view().patch(); }
  size_t history() const { return ctx.store().history().cursor(); }
  const Node& node(doc::DeviceId id) const {
    const uint32_t n = pp().nodeOf(id);
    REQUIRE(n != kNone);
    return pp().nodes[n];
  }
  const doc::Device& device(doc::DeviceId id) const { return *doc::findDevice(now(), id).device; }
  Vec2 dev(graph::Point2 w) const { return canvas().toDevice(w); }
  Vec2 at(doc::DeviceId id, float fx = 0.5f, float fy = 0.5f) const {
    const Node& n = node(id);
    return dev({n.x + fx * n.w, n.y + fy * n.h});
  }
  std::vector<doc::DeviceId> path(doc::TrackId t) const {
    std::vector<doc::DeviceId> v;
    for (const doc::Device* q : doc::mainPath(now(), *doc::findTrackPtr(now(), t)).blocks) v.push_back(q->id);
    return v;
  }
  bool complete(doc::TrackId t) const { return doc::mainPath(now(), *doc::findTrackPtr(now(), t)).complete; }
  bool wired(doc::DeviceId from, doc::DeviceId to) const {
    for (const doc::Wire& w : doc::wiresOf(now()))
      if (w.from == from && w.to == to && !w.toMixer()) return true;
    return false;
  }
  size_t cables(doc::DeviceId id) const {
    const doc::WireList& ws = doc::wiresOf(now());
    return static_cast<size_t>(std::count_if(ws.begin(), ws.end(), [&](const doc::Wire& w) { return w.from == id || w.to == id; }));
  }
  uint32_t edge(doc::DeviceId from, doc::DeviceId to) const {
    for (uint32_t i = 0; i < pp().edges.size(); ++i)
      if (const Edge& e = pp().edges[i]; pp().nodes[e.from].device == from && pp().nodes[e.to].device == to) return i;
    FAIL("no cable");
    return kNone;
  }
  // A device point on the cable that no block covers.
  Vec2 on(uint32_t e) const {
    const std::vector<graph::Point2>& p = pp().edges[e].points;
    for (size_t i = 0; i + 1 < p.size(); ++i)
      for (const float t : {0.5f, 0.35f, 0.65f, 0.2f, 0.8f}) {
        const Vec2 m = dev({p[i].x + (p[i + 1].x - p[i].x) * t, p[i].y + (p[i + 1].y - p[i].y) * t});
        if (canvas().edgeAt(m) == e) return m;
      }
    FAIL("no point on the cable");
    return {};
  }
  void hold(Vec2 from, Vec2 to, Mods mods = mod::kNone) {
    d.down(from, PointerButton::Left, mods);
    for (const float t : {0.3f, 0.7f, 1.0f}) d.move({from.x + (to.x - from.x) * t, from.y + (to.y - from.y) * t}, mods);
  }
  void drop(Vec2 to, Mods mods = mod::kNone) {
    d.up(to, PointerButton::Left, mods);
    d.step();
    view().sync();
  }
  void drag(Vec2 from, Vec2 to, Mods mods = mod::kNone) {
    hold(from, to, mods);
    drop(to, mods);
  }
  // A block placed with its middle at a world point (view state).
  void place(doc::DeviceId id, graph::Point2 centre) {
    const Node& n = node(id);
    view().nudge(id.value, centre.x - (n.x + 0.5f * n.w), centre.y - (n.y + 0.5f * n.h));
    view().sync();
    d.step();
  }
  graph::Point2 middle(doc::DeviceId id) const { return {node(id).x + 0.5f * node(id).w, node(id).y + 0.5f * node(id).h}; }
  void checkSound() const {
    CHECK(checkAgainstGraph(pp(), now(), *view().lowered()) == "");
    CHECK(view().overlappingBlocks().empty());
  }
  bool leftToRight(std::vector<doc::DeviceId> v) const {
    for (size_t i = 0; i + 1 < v.size(); ++i)
      if (node(v[i]).x + node(v[i]).w > node(v[i + 1]).x) return false;
    return true;
  }
  NodeMenu* menu() const {
    for (size_t i = shell->overlay().childCount(); i-- > 0;)
      if (auto* m = dynamic_cast<NodeMenu*>(&shell->overlay().child(i))) return m;
    return nullptr;
  }
  void pick(std::string_view query, std::string_view key) {
    NodeMenu* m = menu();
    REQUIRE(m != nullptr);
    m->setQuery(std::string(query));
    int32_t row = -1;
    for (int32_t i = 0; row < 0 && i < static_cast<int32_t>(m->rows().size()); ++i)
      if (const NodeMenu::Row& r = m->rows()[static_cast<size_t>(i)]; r.kind == NodeMenu::Row::Kind::Entry && m->catalog().entries[r.entry].key == key) row = i;
    REQUIRE_MESSAGE(row >= 0, "no entry " << std::string(key));
    m->setHighlighted(row);
    REQUIRE(d.press("Return") == KeyResult::Widget);
    d.step();
    view().sync();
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
  void select(std::vector<doc::DeviceId> ids) {
    std::vector<uint32_t> sn;
    for (const doc::DeviceId id : ids) sn.push_back(view().scene().sceneNode[pp().nodeOf(id)]);
    canvas().select(sn, {});
    d.tree().setFocus(&canvas());
  }
};
using Ids = std::vector<doc::DeviceId>;

}  // namespace

TEST_CASE("series drop: a block dragged onto another goes before it (left half) or after it (right half); the row closes and opens") {
  Ui u;
  REQUIRE(u.path(u.keys) == Ids{u.synth, u.a, u.b, u.c});
  REQUIRE(u.leftToRight({u.synth, u.a, u.b, u.c}));
  const size_t h0 = u.history();
  const float ax = u.node(u.a).x, bx = u.node(u.b).x, cx = u.node(u.c).x, sx = u.node(u.synth).x;
  // Onto the right half of c: lit there, nothing changed until the release.
  u.hold(u.at(u.a), u.at(u.c, 0.75f));
  const SeriesDrop lit = u.canvas().seriesDrop();
  CHECK(lit.node == u.pp().nodeOf(u.c));
  CHECK(lit.at.kind == Kind::After);
  CHECK(u.history() == h0);
  u.drop(u.at(u.c, 0.75f));
  CHECK_FALSE(u.canvas().seriesDrop().valid());
  CHECK(u.path(u.keys) == Ids{u.synth, u.b, u.c, u.a});
  CHECK(u.complete(u.keys));
  CHECK(u.history() == h0 + 1);
  u.checkSound();
  // The row in its new order, where the row was: b and c closed up, a stands where c did, level with them.
  CHECK(u.leftToRight({u.synth, u.b, u.c, u.a}));
  CHECK(u.node(u.synth).x == doctest::Approx(sx));
  CHECK(u.node(u.b).x == doctest::Approx(ax).epsilon(0.01));
  CHECK(u.node(u.c).x == doctest::Approx(bx).epsilon(0.01));
  CHECK(u.node(u.a).x == doctest::Approx(cx).epsilon(0.02));
  CHECK(u.middle(u.a).y == doctest::Approx(u.middle(u.c).y).epsilon(0.02));
  // Undo: the path and the places; redo: both again.
  const float ax2 = u.node(u.a).x;
  REQUIRE(u.ctx.undo());
  u.view().sync();
  CHECK(u.path(u.keys) == Ids{u.synth, u.a, u.b, u.c});
  CHECK(u.node(u.a).x == doctest::Approx(ax));
  CHECK(u.node(u.b).x == doctest::Approx(bx));
  CHECK(u.node(u.c).x == doctest::Approx(cx));
  REQUIRE(u.ctx.store().redo());
  u.view().sync();
  CHECK(u.node(u.a).x == doctest::Approx(ax2));
  CHECK(u.node(u.b).x == doctest::Approx(ax).epsilon(0.01));
  // Back: onto the left half of b.
  u.hold(u.at(u.a), u.at(u.b, 0.25f));
  CHECK(u.canvas().seriesDrop().at.kind == Kind::Before);
  u.drop(u.at(u.b, 0.25f));
  CHECK(u.path(u.keys) == Ids{u.synth, u.a, u.b, u.c});
  CHECK(u.node(u.a).x == doctest::Approx(ax).epsilon(0.01));
  CHECK(u.node(u.b).x == doctest::Approx(bx).epsilon(0.01));
  CHECK(u.node(u.c).x == doctest::Approx(cx).epsilon(0.01));
  u.checkSound();
  // Where it is already: nothing lit, the drop only moves it.
  u.hold(u.at(u.a), u.at(u.b, 0.25f));
  CHECK_FALSE(u.canvas().seriesDrop().valid());
  const size_t h1 = u.history();
  u.drop(u.at(u.b, 0.25f));
  CHECK(u.history() == h1);
}

TEST_CASE("series drop: onto a mixer it goes last; onto another track's block it goes there") {
  Ui u;
  const uint32_t mixer = u.pp().bands[u.pp().bandOf(u.keys)].mixer;
  REQUIRE(mixer != kNone);
  const Node m = u.pp().nodes[mixer];
  u.fit();
  const Vec2 to = u.dev({m.x + 0.5f * m.w, m.y + 4.0f});
  REQUIRE(u.canvas().nodeAt(to) == mixer);
  u.hold(u.at(u.a), to);
  CHECK(u.canvas().seriesDrop().node == mixer);
  u.drop(to);
  CHECK(u.path(u.keys) == Ids{u.synth, u.b, u.c, u.a});
  CHECK(u.leftToRight({u.synth, u.b, u.c, u.a}));
  u.checkSound();
  // Bass: after its instrument (drawn opened: its cable to the mixer), then into the instrument, after its last block.
  const doc::DeviceId bassSynth = u.path(u.bass).at(0);
  const Band& bb = u.pp().bands[u.pp().bandOf(u.keys)];
  u.show({bb.x0 - 40.0f, bb.y - 40.0f}, 0.45);
  {
    const Vec2 on = u.on(u.edge(bassSynth, {}));
    u.hold(u.at(u.b), on);
    CHECK(u.canvas().seriesDrop().edge == u.edge(bassSynth, {}));
    u.drop(on);
  }
  CHECK(u.path(u.keys) == Ids{u.synth, u.c, u.a});
  CHECK(u.path(u.bass) == Ids{bassSynth, u.b});
  CHECK(u.complete(u.bass));
  CHECK(u.complete(u.keys));
  CHECK(u.leftToRight({bassSynth, u.b}));
  u.checkSound();
  REQUIRE(u.ctx.undo());
  u.view().sync();
  CHECK(u.path(u.keys) == Ids{u.synth, u.b, u.c, u.a});
  doc::DeviceId last;
  for (const Edge& e : u.pp().edges)
    if (u.pp().nodes[e.to].device == bassSynth && u.pp().nodes[e.to].kind == NodeKind::Terminal) last = u.pp().nodes[e.from].device;
  REQUIRE(last.valid());
  u.drag(u.at(u.b), u.at(last, 0.8f, 0.1f));
  CHECK(u.device(u.b).group == bassSynth);
  CHECK(u.wired(last, u.b));
  CHECK(u.wired(u.b, bassSynth));
  CHECK(u.path(u.bass) == Ids{bassSynth});
  CHECK(u.path(u.keys) == Ids{u.synth, u.c, u.a});
  u.checkSound();
}

TEST_CASE("series drop: onto a cable, or close to one cable, a loose block goes into it; between two, or away from them, nowhere") {
  Ui u;
  const size_t h0 = u.history();
  u.hold(u.at(u.x), u.on(u.edge(u.a, u.b)));
  CHECK(u.canvas().seriesDrop().edge == u.edge(u.a, u.b));
  CHECK(u.canvas().markedWire() != UINT32_MAX);        // the cable shows it …
  CHECK(u.canvas().selection().wires.empty());         // … and is not selected
  u.drop(u.on(u.edge(u.a, u.b)));
  CHECK(u.canvas().markedWire() == UINT32_MAX);
  CHECK(u.path(u.keys) == Ids{u.synth, u.a, u.x, u.b, u.c});
  CHECK(u.history() == h0 + 1);
  CHECK(u.leftToRight({u.synth, u.a, u.x, u.b, u.c}));  // (the row made room)
  u.checkSound();
  REQUIRE(u.ctx.undo());
  u.view().sync();
  // A long cable with nothing in the way: exactly where it is dropped, grabbed by its middle and put beside the cable.
  u.place(u.c, {u.middle(u.b).x + 700.0f, u.middle(u.b).y});
  u.fit();
  const float half = 0.5f * u.node(u.x).h;
  const float y = u.pp().edges[u.edge(u.b, u.c)].points.front().y;
  const graph::Point2 near{0.5f * (u.middle(u.b).x + u.middle(u.c).x), y + half + 6.0f};
  const float bx = u.node(u.b).x, cx = u.node(u.c).x;
  u.hold(u.at(u.x), u.dev(near));
  CHECK(u.canvas().seriesDrop().edge == u.edge(u.b, u.c));
  CHECK(u.canvas().seriesDrop().at.guessed);
  u.drop(u.dev(near));
  CHECK(u.path(u.keys) == Ids{u.synth, u.a, u.b, u.x, u.c});
  CHECK(u.middle(u.x).x == doctest::Approx(near.x).epsilon(0.005));
  CHECK(u.middle(u.x).y == doctest::Approx(near.y).epsilon(0.01));
  CHECK(u.node(u.b).x == doctest::Approx(bx));
  CHECK(u.node(u.c).x == doctest::Approx(cx));
  u.checkSound();
  REQUIRE(u.ctx.undo());
  u.view().sync();
  // Further from it: a plain move.
  const size_t h1 = u.history();
  const graph::Point2 away{near.x, near.y + 60.0f};
  u.hold(u.at(u.x), u.dev(away));
  CHECK_FALSE(u.canvas().seriesDrop().valid());
  u.drop(u.dev(away));
  CHECK(u.history() == h1);
  CHECK(u.middle(u.x).y == doctest::Approx(away.y).epsilon(0.01));
  // Two cables beside it (b → c, and a branch b → e under it): which one is not said …
  const doc::DeviceId e = u.add(doc::ops::kOffPath);
  u.wire(u.b, e);
  u.view().sync();
  u.place(e, {u.middle(u.c).x, u.middle(u.c).y + 2.0f * half + 8.0f});
  u.place(u.x, {near.x, u.middle(e).y + 260.0f});
  u.fit();
  const uint32_t e1 = u.edge(u.b, u.c), e2 = u.edge(u.b, e);
  const float y1 = u.on(e1).y, y2 = u.on(e2).y;
  const Vec2 mid{u.dev(near).x, 0.5f * (y1 + y2)};
  const size_t h2 = u.history();
  if (u.canvas().edgeAt(mid) == kNone) {
    u.hold(u.at(u.x), mid);
    CHECK_FALSE(u.canvas().seriesDrop().valid());
    u.drop(mid);
    CHECK(u.history() == h2);
    CHECK(u.cables(u.x) == 0);
  }
  // … but the one under the pointer is.
  u.place(u.x, {near.x, u.middle(e).y + 260.0f});
  const Vec2 p2 = u.on(e2);
  u.hold(u.at(u.x), p2);
  CHECK(u.canvas().seriesDrop().edge == e2);
  u.drop(p2);
  CHECK(u.wired(u.b, u.x));
  CHECK(u.wired(u.x, e));
  CHECK(u.wired(u.b, u.c));
}

TEST_CASE("series drop: Ctrl only moves, Esc puts it back, what has no input and output is never wired") {
  Ui u;
  const size_t h0 = u.history();
  const Ids path = u.path(u.keys);
  const doc::Snapshot start = u.ctx.doc();
  // Ctrl from the press; Ctrl held at the release.
  u.drag(u.at(u.a), u.at(u.c, 0.75f), mod::kCtrl);
  CHECK(u.ctx.doc() == start);
  u.hold(u.at(u.b), u.at(u.c, 0.75f));
  REQUIRE(u.canvas().seriesDrop().valid());
  u.d.keyDown(key::kLCtrl, mod::kCtrl);  // what is lit follows the key, the pointer still
  CHECK_FALSE(u.canvas().seriesDrop().valid());
  u.d.keyUp(key::kLCtrl, mod::kNone);
  CHECK(u.canvas().seriesDrop().valid());
  u.d.keyDown(key::kLCtrl, mod::kCtrl);
  u.drop(u.at(u.c, 0.75f), mod::kCtrl);
  u.d.keyUp(key::kLCtrl, mod::kNone);
  CHECK(u.ctx.doc() == start);
  CHECK(u.view().overlappingBlocks().empty());
  // Esc in the middle: back where it was, nothing lit.
  const float x0 = u.node(u.x).x;
  u.hold(u.at(u.x), u.at(u.c, 0.75f));
  REQUIRE(u.canvas().seriesDrop().valid());
  u.d.press("Escape");
  CHECK_FALSE(u.canvas().seriesDrop().valid());
  u.drop(u.at(u.c, 0.75f));
  CHECK(u.ctx.doc() == start);
  CHECK(u.node(u.x).x == doctest::Approx(x0));
  // An LFO; the instrument among the effects; an effect before the instrument (the notes).
  u.hold(u.at(u.lfo, 0.5f, 0.02f), u.at(u.c, 0.75f));
  CHECK_FALSE(u.canvas().seriesDrop().valid());
  u.drop(u.at(u.c, 0.75f));
  uint32_t notes = kNone;
  for (uint32_t i = 0; i < u.pp().edges.size() && notes == kNone; ++i)
    if (u.pp().edges[i].kind == EdgeKind::Notes && u.pp().nodes[u.pp().edges[i].to].device == u.synth && u.pp().edges[i].drawnTo == kNone) notes = i;
  REQUIRE(notes != kNone);
  const Vec2 onNotes = u.on(notes);
  u.hold(u.at(u.x), onNotes);
  CHECK_FALSE(u.canvas().seriesDrop().valid());
  u.drop(onNotes);
  CHECK(u.ctx.doc() == start);
  CHECK(u.history() == h0);
  CHECK(u.path(u.keys) == path);
}

TEST_CASE("series drop: a block in the path nudged beside a cable it was next to stays in its place in the path") {
  Ui u;
  // synth → a → b and a branch a → e: its cable passes under b.
  const doc::DeviceId e = u.add(doc::ops::kOffPath);
  u.wire(u.a, e);
  u.view().sync();
  u.place(u.c, {u.middle(u.b).x + 420.0f, u.middle(u.b).y});
  u.place(e, {u.middle(u.b).x + 260.0f, u.middle(u.b).y + 0.5f * u.node(u.b).h + 10.0f + 0.5f * u.node(e).h});
  u.fit();
  const doc::Snapshot start = u.ctx.doc();
  const Vec2 from = u.at(u.b);
  u.hold(from, {from.x + 9.0f, from.y});
  CHECK_FALSE(u.canvas().seriesDrop().valid());
  u.drop({from.x + 9.0f, from.y});
  CHECK(u.ctx.doc() == start);
}

TEST_CASE("series drop: a selection goes as one; Shift takes the pressed block alone") {
  Ui u;
  const size_t h0 = u.history();
  u.select({u.a, u.b});
  u.hold(u.at(u.a), u.at(u.c, 0.75f));
  CHECK(u.canvas().seriesDrop().node == u.pp().nodeOf(u.c));
  u.drop(u.at(u.c, 0.75f));
  CHECK(u.path(u.keys) == Ids{u.synth, u.c, u.a, u.b});
  CHECK(u.history() == h0 + 1);
  CHECK(u.leftToRight({u.synth, u.c, u.a, u.b}));
  u.checkSound();
  // A selection that is no one path (a, and the loose x): only moved.
  u.select({u.a, u.x});
  u.hold(u.at(u.a), u.at(u.c, 0.25f));
  CHECK_FALSE(u.canvas().seriesDrop().valid());
  u.d.press("Escape");
  u.drop(u.at(u.c, 0.25f));
  CHECK(u.history() == h0 + 1);
  // Shift: a alone, though both are selected.
  u.select({u.a, u.b});
  u.drag(u.at(u.a), u.at(u.c, 0.25f), mod::kShift);
  CHECK(u.path(u.keys) == Ids{u.synth, u.a, u.c, u.b});
  // A Shift+click still adds to the selection.
  u.select({u.a});
  u.d.down(u.at(u.c), PointerButton::Left, mod::kShift);
  u.drop(u.at(u.c), mod::kShift);
  CHECK(u.canvas().selection().nodes.size() == 2);
}

TEST_CASE("series drop: inside an opened group, into it and out of it — no cable of the old place stays") {
  Ui u;
  u.select({u.a, u.b, u.c});
  REQUIRE(u.view().groupSelection());
  u.view().sync();
  const doc::DeviceId g = u.device(u.a).group;
  REQUIRE(g.valid());
  REQUIRE(u.node(g).groupOpen);
  u.fit();
  // c before a, inside.
  u.hold(u.at(u.c), u.at(u.a, 0.25f));
  CHECK(u.canvas().seriesDrop().node == u.pp().nodeOf(u.a));
  u.drop(u.at(u.a, 0.25f));
  CHECK(u.wired(g, u.c));
  CHECK(u.wired(u.c, u.a));
  CHECK(u.wired(u.a, u.b));
  CHECK(u.wired(u.b, g));
  for (const doc::DeviceId q : {u.a, u.b, u.c}) CHECK(u.cables(q) == 2);
  CHECK(u.leftToRight({u.c, u.a, u.b}));
  u.checkSound();
  // The loose block into a cable of the group: it joins the group, at the size it had.
  const float w0 = u.node(u.x).w;
  const Vec2 on = u.on(u.edge(u.a, u.b));
  u.hold(u.at(u.x), on);
  CHECK(u.canvas().seriesDrop().edge == u.edge(u.a, u.b));
  u.drop(on);
  CHECK(u.device(u.x).group == g);
  CHECK(u.wired(u.a, u.x));
  CHECK(u.wired(u.x, u.b));
  CHECK_FALSE(u.wired(u.a, u.b));
  CHECK(u.node(u.x).w == doctest::Approx(w0).epsilon(0.02));
  CHECK(u.leftToRight({u.c, u.a, u.x, u.b}));
  u.checkSound();
  // And out of it, after the synth (the frame stands right at the synth: moved off it, to have a cable to drop on).
  u.place(g, {u.middle(g).x + 160.0f, u.middle(g).y});
  u.fit();
  u.drag(u.at(u.x), u.on(u.edge(u.synth, g)));
  CHECK_FALSE(u.device(u.x).group.valid());
  CHECK(u.path(u.keys) == Ids{u.synth, u.x, g});
  CHECK(u.wired(u.a, u.b));
  CHECK(u.cables(u.x) == 2);
  u.checkSound();
  for (int i = 0; i < 3; ++i) REQUIRE(u.ctx.undo());
  u.view().sync();
  CHECK(u.wired(u.a, u.b));
  CHECK(u.wired(u.b, u.c));
  u.checkSound();
}

TEST_CASE("series drop: Tab and paste put blocks into the path where they land; a duplicate goes after its original — one undo step each") {
  Ui u;
  // Tab over the right half of b.
  size_t h = u.history();
  u.d.move(u.at(u.b, 0.75f));
  REQUIRE(u.d.press("Tab") == KeyResult::Widget);
  u.pick("tanh", "atom:tanh");
  const doc::DeviceId t = u.newest();
  CHECK(u.path(u.keys) == Ids{u.synth, u.a, u.b, t, u.c});
  CHECK(u.history() == ++h);
  CHECK(u.leftToRight({u.synth, u.a, u.b, t, u.c}));
  u.checkSound();
  REQUIRE(u.ctx.undo());
  u.view().sync();
  --h;
  CHECK(u.path(u.keys) == Ids{u.synth, u.a, u.b, u.c});
  // Tab on empty canvas: loose, as before.
  const Band& bd = u.pp().bands[u.pp().bandOf(u.keys)];
  u.d.move(u.dev({bd.x1 + 160.0f, bd.y + 60.0f}));
  REQUIRE(u.d.press("Tab") == KeyResult::Widget);
  u.pick("tanh", "atom:tanh");
  CHECK(u.history() == ++h);
  CHECK(u.cables(u.newest()) == 0);
  // A big panel whose corner alone reaches a cable: loose too (the pointer is what says where).
  {
    const Vec2 on = u.on(u.edge(u.c, {}));
    const graph::Point2 w = u.canvas().toWorld(on);
    u.d.move(u.dev({w.x, w.y + 110.0f}));
    REQUIRE(u.canvas().nodeAt(u.dev({w.x, w.y + 110.0f})) == kNone);
    REQUIRE(u.d.press("Tab") == KeyResult::Widget);
    u.pick("saturator", "module:saturator");
    CHECK(u.history() == ++h);
    CHECK(u.node(u.newest()).h > 220.0f);
    CHECK_FALSE(u.view().inSeries(Ids{u.newest()}));
    REQUIRE(u.ctx.undo());
    u.view().sync();
    --h;
  }
  // The pointer off the canvas: the block goes to the last point it was over, here on b; nobody points there now: loose.
  {
    const ui::IRect r = u.canvas().rect();
    u.select({u.x});
    u.d.press("Ctrl+C");
    for (const bool paste : {false, true}) {
      u.d.move(u.at(u.b, 0.75f));
      u.d.move({static_cast<float>(r.x) + 0.5f * static_cast<float>(r.w), static_cast<float>(r.y) - 12.0f});
      REQUIRE_FALSE(r.contains(u.d.tree().pointerPos()));
      u.d.tree().setFocus(&u.canvas());
      if (paste) {
        u.d.press("Ctrl+V");
        u.d.step();
        u.view().sync();
      } else {
        REQUIRE(u.d.press("Tab") == KeyResult::Widget);
        u.pick("tanh", "atom:tanh");
      }
      CHECK(u.history() == ++h);
      CHECK(std::fabs(u.middle(u.newest()).x - u.middle(u.b).x) < 200.0f);  // (beside b)
      CHECK(u.cables(u.newest()) == 0);
      CHECK(u.path(u.keys) == Ids{u.synth, u.a, u.b, u.c});
      REQUIRE(u.ctx.undo());
      u.view().sync();
      --h;
    }
  }
  // Copy x, paste it over the left half of c.
  u.select({u.x});
  u.d.press("Ctrl+C");
  u.d.move(u.at(u.c, 0.25f));
  u.d.press("Ctrl+V");
  u.d.step();
  u.view().sync();
  const doc::DeviceId p = u.newest();
  CHECK(u.path(u.keys) == Ids{u.synth, u.a, u.b, p, u.c});
  CHECK(u.history() == ++h);
  u.checkSound();
  // … and close to one cable.
  u.place(u.c, {u.middle(p).x + 700.0f, u.middle(p).y});
  u.fit();
  const float y = u.pp().edges[u.edge(p, u.c)].points.front().y;
  u.d.move(u.dev({0.5f * (u.middle(p).x + u.middle(u.c).x), y + 0.5f * u.node(u.x).h + 6.0f}));
  u.d.press("Ctrl+V");
  u.d.step();
  u.view().sync();
  const doc::DeviceId q = u.newest();
  CHECK(u.path(u.keys) == Ids{u.synth, u.a, u.b, p, q, u.c});
  CHECK(u.history() == ++h);
  REQUIRE(u.ctx.undo());
  u.view().sync();
  --h;
  // A duplicate: after its original.
  u.select({u.a});
  u.d.press("Ctrl+D");
  u.d.step();
  u.view().sync();
  const doc::DeviceId a2 = u.newest();
  CHECK(u.path(u.keys) == Ids{u.synth, u.a, a2, u.b, p, u.c});
  CHECK(u.history() == ++h);
  CHECK(u.leftToRight({u.synth, u.a, a2, u.b}));
  u.checkSound();
  REQUIRE(u.ctx.undo());
  u.view().sync();
  --h;
  // An original with two output cables, and an instrument: beside it, unwired.
  u.wire(u.a, u.x);
  ++h;
  u.view().sync();
  for (const doc::DeviceId o : {u.a, u.synth}) {
    if (o == u.synth) u.view().selectGroup(o);  // (drawn opened)
    else u.select({o});
    u.d.tree().setFocus(&u.canvas());
    u.d.press("Ctrl+D");
    u.d.step();
    u.view().sync();
    CHECK(u.history() == ++h);
    CHECK_FALSE(u.view().inSeries(Ids{u.newest()}));
    CHECK(u.path(u.keys) == Ids{u.synth, u.a, u.b, p, u.c});
  }
}

TEST_CASE("cut (CX.1): Ctrl+X takes the selected block out as Delete does and Ctrl+V brings it back; a cable under the pointer goes") {
  Ui u;
  uint64_t h = u.history();
  const Ids before = u.path(u.keys);
  REQUIRE(before == Ids{u.synth, u.a, u.b, u.c});
  u.d.move(u.dev({u.middle(u.x).x, u.middle(u.x).y + 2000.0f}));  // (no cable under the pointer)
  // What Delete leaves.
  u.select({u.b});
  u.d.press("Delete");
  u.d.step();
  u.view().sync();
  const Ids deleted = u.path(u.keys);
  CHECK(deleted == Ids{u.synth, u.a, u.c});
  REQUIRE(u.ctx.undo());
  u.view().sync();
  h = u.history();
  // Ctrl+X: the same, one step; then the block comes back over c's left half.
  u.select({u.b});
  u.d.press("Ctrl+X");
  u.d.step();
  u.view().sync();
  CHECK(u.path(u.keys) == deleted);
  CHECK(u.history() == ++h);
  u.d.move(u.at(u.c, 0.25f));
  u.d.press("Ctrl+V");
  u.d.step();
  u.view().sync();
  CHECK(u.path(u.keys) == Ids{u.synth, u.a, u.newest(), u.c});
  CHECK(u.history() == ++h);
  u.checkSound();
  // A cable under the pointer: it goes, the selected block stays.
  u.select({u.a});
  const uint32_t e = u.edge(u.a, u.newest());
  const auto& pts = u.pp().edges[e].points;
  REQUIRE(pts.size() >= 2);
  const size_t cables = doc::wiresOf(*u.ctx.doc()).size();
  u.d.move(u.dev({0.5f * (pts.front().x + pts.back().x), 0.5f * (pts.front().y + pts.back().y)}));
  u.d.step();
  if (u.canvas().hovered().kind == circuit::CanvasHit::Kind::Wire) {
    u.d.press("Ctrl+X");
    u.d.step();
    u.view().sync();
    CHECK(doc::wiresOf(*u.ctx.doc()).size() == cables - 1);
    CHECK(doc::findDevice(*u.ctx.doc(), u.a).device != nullptr);
  } else {
    FAIL_CHECK("the pointer is not on the cable");
  }
  // Nothing selected: nothing happens, and nothing behind the circuit is cut.
  u.select({});
  u.d.move(u.dev({u.middle(u.x).x, u.middle(u.x).y + 2000.0f}));
  h = u.history();
  u.d.press("Ctrl+X");
  CHECK(u.history() == h);
}

TEST_CASE("cut (CX.1): an instrument cut from in front of its effects leaves them without the notes, as Delete does; pasted, it is in front again") {
  Ui u;
  const auto into = [&](doc::DeviceId id) {
    const doc::WireList& ws = doc::wiresOf(u.now());
    return std::count_if(ws.begin(), ws.end(), [&](const doc::Wire& w) { return w.to == id && w.param.empty(); });  // (into its main input)
  };
  const auto selectSynth = [&] {  // (an opened group is selected by its frame: a click there does this)
    u.canvas().clearSelection();
    u.view().selectGroup(u.synth);
    u.d.tree().setFocus(&u.canvas());
    REQUIRE(u.view().selectedDevices() == Ids{u.synth});
  };
  REQUIRE(into(u.a) == 1);
  u.d.move(u.dev({u.middle(u.x).x, u.middle(u.x).y + 2000.0f}));  // (no cable under the pointer)
  selectSynth();
  u.d.press("Delete");
  u.d.step();
  u.view().sync();
  REQUIRE(doc::findDevice(u.now(), u.synth).device == nullptr);
  const Ids deleted = u.path(u.keys);
  const auto left = into(u.a);
  CHECK(left == 0);
  REQUIRE(u.ctx.undo());
  u.view().sync();
  const uint64_t h = u.history();
  selectSynth();
  u.d.press("Ctrl+X");
  u.d.step();
  u.view().sync();
  CHECK(u.history() == h + 1);
  CHECK(doc::findDevice(u.now(), u.synth).device == nullptr);
  CHECK(u.path(u.keys) == deleted);
  CHECK(into(u.a) == left);
  u.checkSound();
  u.d.move(u.at(u.a, 0.25f));
  u.d.press("Ctrl+V");
  u.d.step();
  u.view().sync();
  CHECK(u.path(u.keys) == Ids{u.newest(), u.a, u.b, u.c});
  CHECK(u.complete(u.keys));
  CHECK(into(u.a) == 1);
  u.checkSound();
  // Pasted once more, on empty canvas: the notes stay with the one that plays them, no second cable.
  const auto noteCables = [&] {
    const doc::WireList& ws = doc::wiresOf(u.now());
    return std::count_if(ws.begin(), ws.end(), [](const doc::Wire& w) { return !w.from.valid() && w.mainLink() && !w.toMixer(); });
  };
  const doc::DeviceId playing = u.newest();
  const auto fed = noteCables();
  CHECK(into(playing) == 1);
  const Vec2 beside = u.dev({u.node(u.x).x + u.node(u.x).w + 120.0f, u.middle(u.x).y});
  REQUIRE(u.pp().bands[u.canvas().bandAt(beside)].track == u.keys);
  u.d.move(beside);
  u.d.press("Ctrl+V");
  u.d.step();
  u.view().sync();
  REQUIRE(u.newest() != playing);
  CHECK(into(u.newest()) == 0);
  CHECK(noteCables() == fed);
  CHECK(u.path(u.keys) == Ids{playing, u.a, u.b, u.c});
  REQUIRE(u.ctx.undo());
  u.view().sync();
  // One undo takes the paste and its notes cable back.
  REQUIRE(u.ctx.undo());
  u.view().sync();
  CHECK(doc::findDevice(u.now(), playing).device == nullptr);
  CHECK(noteCables() == fed - 1);
  CHECK(into(u.a) == 0);
  // Pasted on empty canvas instead: in front as well (nothing else plays the notes).
  const Vec2 empty = u.dev({u.node(u.x).x + u.node(u.x).w + 120.0f, u.middle(u.x).y});
  REQUIRE(u.canvas().rect().contains(empty));
  REQUIRE(u.canvas().nodeAt(empty) == kNone);
  REQUIRE(u.pp().bands[u.canvas().bandAt(empty)].track == u.keys);
  u.d.move(empty);
  u.d.press("Ctrl+V");
  u.d.step();
  u.view().sync();
  CHECK(u.path(u.keys) == Ids{u.newest(), u.a, u.b, u.c});
  CHECK(u.complete(u.keys));
  // Off the path and dragged back onto the first effect's left half: the notes again.
  const doc::DeviceId again = u.newest();
  std::vector<doc::WireId> mine;
  for (const doc::Wire& w : doc::wiresOf(u.now()))
    if (w.mainLink() && (w.to == again || (w.from == again && w.to == u.a))) mine.push_back(w.id);
  REQUIRE(mine.size() == 2);
  u.run(doc::ops::deleteWires(u.now(), mine));
  u.view().sync();
  CHECK(into(u.a) == 0);
  doc::ops::SeriesPlace before;
  before.kind = doc::ops::SeriesPlace::Kind::Before;
  before.block = u.a;
  const doc::DeviceId one[1] = {again};
  u.run(doc::ops::placeInSeries(u.now(), u.ctx.store().ids(), u.ctx.deviceLibrary(), one, before));
  u.view().sync();
  CHECK(u.path(u.keys) == Ids{again, u.a, u.b, u.c});
  CHECK(u.complete(u.keys));
}

// BR25.E (edit_devices.h "SOUND STAYS"): on a cable of the path what does not let the sound out again leaves the cable as it is.
TEST_CASE("series drop: Tab or a drop on a cable of the path with a module that gives no sound: the cable stays, the module beside it") {
  Ui u;
  const Ids path = u.path(u.keys);
  // Its cables to and from other blocks.
  const auto outer = [&](doc::DeviceId d) {
    const doc::WireList& ws = doc::wiresOf(u.now());
    return std::count_if(ws.begin(), ws.end(), [&](const doc::Wire& w) {
      return (w.from == d && w.port != doc::kGroupInPort) || (w.to == d && w.param != doc::kGroupOutPort);
    });
  };
  size_t h = u.history();
  const std::pair<const char*, const char*> mods[] = {
      {"lfo", "module:lfo"}, {"noise", "module:noise"}, {"envelope f", "module:envelope_follower"}, {"spread", "module:spread"}};
  for (const auto& [query, key] : mods) {
    CAPTURE(std::string(key));
    const bool listens = std::string_view(key) == "module:envelope_follower";
    u.d.move(u.on(u.edge(u.a, u.b)));
    REQUIRE(u.d.press("Tab") == KeyResult::Widget);
    u.pick(query, key);
    CHECK(u.history() == ++h);
    CHECK(u.path(u.keys) == path);
    CHECK(u.wired(u.a, u.newest()) == listens);
    CHECK(outer(u.newest()) == (listens ? 1 : 0));
    CHECK(u.ctx.status().find("does not pass the sound on") != std::string::npos);
    CHECK(u.view().overlappingBlocks().empty());
    REQUIRE(u.ctx.undo());
    u.view().sync();
    --h;
  }
  // Dragged onto the cable: a Noise is not lit there and only moves; an Envelope Follower gets a cable from what the cable carries and stays
  // where it was dropped.
  const doc::DeviceId noise = test_blocks::addModule(u.ctx.store(), u.keys, "noise", doc::ops::kOffPath);
  const doc::DeviceId ef = test_blocks::addModule(u.ctx.store(), u.keys, "envelope_follower", doc::ops::kOffPath);
  u.view().sync();
  u.fit();
  const doc::Snapshot start = u.ctx.doc();
  u.hold(u.at(noise, 0.5f, 0.02f), u.on(u.edge(u.a, u.b)));
  CHECK_FALSE(u.canvas().seriesDrop().valid());
  u.drop(u.on(u.edge(u.a, u.b)));
  CHECK(u.ctx.doc() == start);
  REQUIRE(u.ctx.undo());  // (the two modules again, in their places)
  REQUIRE(u.ctx.redo());
  u.view().sync();
  h = u.history();
  const Vec2 to = u.on(u.edge(u.b, u.c));
  u.hold(u.at(ef, 0.5f, 0.02f), to);
  CHECK(u.canvas().seriesDrop().edge == u.edge(u.b, u.c));
  u.drop(to);
  CHECK(u.history() == h + 1);
  CHECK(u.path(u.keys) == path);
  CHECK(u.wired(u.b, ef));
  CHECK(outer(ef) == 1);
  u.checkSound();
}

// Beside a path is what the edit left there, not what has no cable out of it.
TEST_CASE("series drop: a block dropped on the right half of a loose one is cabled to it and set down beside it; nothing is said of a path") {
  Ui u;
  const Ids path = u.path(u.keys);
  const size_t h0 = u.history();
  const Vec2 to = u.at(u.lfo, 0.75f, 0.9f);  // (low on it: level with it only if it is set down there)
  u.hold(u.at(u.x), to);
  CHECK(u.canvas().seriesDrop().node == u.pp().nodeOf(u.lfo));
  CHECK(u.canvas().seriesDrop().at.kind == Kind::After);
  u.drop(to);
  CHECK(u.history() == h0 + 1);
  CHECK(u.wired(u.lfo, u.x));
  CHECK(u.cables(u.x) == 1);
  CHECK(u.path(u.keys) == path);
  CHECK(u.leftToRight({u.lfo, u.x}));
  CHECK(u.node(u.x).x - (u.node(u.lfo).x + u.node(u.lfo).w) < 2.0f * metrics::kNodeGap);
  CHECK(std::fabs(u.middle(u.x).y - u.middle(u.lfo).y) < 1.0f);
  CHECK(u.ctx.status().find("does not pass the sound on") == std::string::npos);
  u.checkSound();
}

TEST_CASE("series drop: the blocks glide to their places when the view animates") {
  Ui u;
  u.view().setPushAnimated(true);
  const float cx = u.node(u.c).x;
  u.hold(u.at(u.a), u.at(u.c, 0.75f));
  const Vec2 to = u.at(u.c, 0.75f);
  u.d.up(to);
  CHECK(u.view().pushing());
  for (int i = 0; i < 240 && u.view().pushing(); ++i) u.d.step();
  CHECK_FALSE(u.view().pushing());
  u.view().sync();
  CHECK(u.node(u.a).x == doctest::Approx(cx).epsilon(0.02));
  CHECK(u.leftToRight({u.synth, u.b, u.c, u.a}));
  u.checkSound();
}

TEST_CASE("render: series-drop-block (a block held over another's right half: lit there, a bar along that edge) and "
          "series-drop-cable (held close to a cable: the cable lit)") {
  Ui u;
  u.view().sync();
  u.place(u.c, {u.middle(u.b).x + 260.0f, u.middle(u.b).y});
  u.show({u.node(u.a).x - 40.0f, u.middle(u.a).y - 90.0f}, 2.0);
  auto image = [&](const std::string& name) {
    REQUIRE(u.d.enableGpu().ok());
    u.d.advance(0.5);
    auto img = u.d.render();
    REQUIRE_MESSAGE(img.ok(), (img.ok() ? "" : img.error().message));
    // (cropped to the row)
    const ui::IRect r = u.canvas().rect();
    Image crop;
    crop.width = 1000, crop.height = 360;
    REQUIRE(static_cast<uint32_t>(r.x) + crop.width <= img->width);
    for (uint32_t row = 0; row < crop.height; ++row) {
      const uint8_t* from = img->pixel(static_cast<uint32_t>(r.x), static_cast<uint32_t>(r.y) + row);
      crop.rgba.insert(crop.rgba.end(), from, from + size_t{crop.width} * 4);
    }
    auto ref = readPng(std::string(PQ_TEST_DATA_DIR) + "/views/golden/" + name + ".png");
    if (!ref) {
      (void)writePng(name + ".actual.png", crop);
      FAIL_CHECK("no golden " << name << ": wrote " << name << ".actual.png");
      return;
    }
    ImageDiff diff;
    CHECK(pq::ui::test::matchesGolden(name, crop, *ref, true, &diff));
    MESSAGE(name << ": " << pq::ui::test::describe(diff));
  };
  u.hold(u.at(u.a, 0.3f), u.at(u.b, 0.8f, 0.9f));
  REQUIRE(u.canvas().seriesDrop().at.kind == Kind::After);
  image("series-drop-block");
  const float y = u.pp().edges[u.edge(u.b, u.c)].points.front().y;
  const Vec2 near = u.dev({u.middle(u.b).x + 130.0f, y + 0.5f * u.node(u.a).h + 4.0f});
  u.d.move(near);
  REQUIRE(u.canvas().seriesDrop().edge == u.edge(u.b, u.c));
  image("series-drop-cable");
  u.d.press("Escape");
  u.drop(near);
}
