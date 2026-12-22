// BR22.B: layout and drawing of the circuit (tickets 2026-12-21), through real window dispatch where a gesture is meant:
//   22-04-16  Ctrl+G packs the modules (order and rows kept, no overlap, the frame round them), one undo takes every place
//             back; every user group has the Mix + OS strip on its frame / closed face, its Mix block made by the first
//             drag; an instrument group has OS alone
//   22-57-31  the notes come out of one jack on the track's left edge, any number of cables; tuning and groove: no pins
//   22-59-10  an opened panel is laid out again at every zoom, also after the view moved into the circuit window
//   23-26-11  room for a module between a band's last block and its mixer, wherever the mixer is
//   23-32-36  nothing crosses the track's left edge; a group growing left pushes the content right
//   22-26-09  a cable out of a folded track is drawn
//   22-42-41  "on" is the theme's face.on; the automation-mode button's colour is a token of its own

#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <memory>
#include <string>
#include <vector>

#include "../support/blocks.h"
#include "pq/document/devices.h"
#include "pq/document/edit_devices.h"
#include "pq/document/edit_panels.h"
#include "pq/document/edit_tracks.h"
#include "pq/document/main_path.h"
#include "pq/document/panel.h"
#include "pq/ui/overlay.h"
#include "pq/ui/test_driver.h"
#include "pq/ui/theme.h"
#include "pq/views/fake_transport.h"
#include "pq/views/meta/meta_face.h"
#include "pq/views/project_patch/project_patch_view.h"
#include "pq/views/shell/shell.h"
#include "views_test_util.h"

using namespace pq;
using namespace pq::ui;
using namespace pq::views;
using namespace pq::views::project_patch;

namespace {

const doc::DeviceLibrary& library() {
  static std::unique_ptr<doc::DeviceLibrary> lib = [] {
    auto r = doc::loadDeviceLibrary(std::string(PQ_TEST_DATA_DIR) + "/../stdlib");
    REQUIRE_MESSAGE(r.ok(), (r.ok() ? std::string() : r.error().message));
    return std::move(*r);
  }();
  return *lib;
}

// "Keys": the default instrument → gain → tanh → gain on its path; "Bass": the default instrument.
struct Ui {
  FakeTransport port;
  ViewContext ctx{port};
  TestDriver d{1600, 900};
  std::unique_ptr<Shell> shell;
  doc::TrackId keys, bass;
  doc::DeviceId synth, a, b, c;

  doc::ops::EditResult run(const doc::ops::EditResult& e) {
    REQUIRE_MESSAGE(e.ok(), (e.ok() ? "" : e.error().message));
    REQUIRE(ctx.store().dispatch(e->command).ok());
    return e;
  }
  Ui() {
    ctx.setDeviceLibrary(&library());
    doc::DocumentStore& st = ctx.store();
    keys = run(doc::ops::createTrack(*st.current(), st.ids(), doc::TrackKind::Midi, {}, "Keys"))->tracks.at(0);
    bass = run(doc::ops::createTrack(*st.current(), st.ids(), doc::TrackKind::Midi, keys, "Bass"))->tracks.at(0);
    synth = doc::mainPath(*st.current(), *doc::findTrackPtr(*st.current(), keys)).blocks.at(0)->id;
    a = run(doc::ops::addDevice(*st.current(), st.ids(), keys, "atom:gain", doc::DeviceKind::AudioEffect))->devices.at(0);
    b = run(doc::ops::addDevice(*st.current(), st.ids(), keys, "atom:tanh", doc::DeviceKind::AudioEffect))->devices.at(0);
    c = run(doc::ops::addDevice(*st.current(), st.ids(), keys, "atom:gain", doc::DeviceKind::AudioEffect))->devices.at(0);
    auto s = Shell::create(d.tree(), ctx);
    REQUIRE_MESSAGE(s.ok(), (s.ok() ? "" : s.error().message));
    shell = std::move(*s);
    d.tree().layoutNow();
    view().setPushAnimated(false);
    view().setShown(true, false);
    d.tree().layoutNow();
    view().focusBand(keys, false);
    d.tree().layoutNow();
  }
  ~Ui() { d.tree().setRoot(std::make_unique<Widget>()); }

  ProjectPatchView& view() const {
    ProjectPatchView* v = findProjectPatch(*shell);
    REQUIRE(v != nullptr);
    return *v;
  }
  const ProjectPatch& pp() const { return view().patch(); }
  size_t history() const { return ctx.store().history().cursor(); }
  const Band& band(doc::TrackId t) const { return pp().bands[pp().bandOf(t)]; }
  const Node& node(doc::DeviceId id) const {
    const uint32_t n = pp().nodeOf(id);
    REQUIRE(n != kNone);
    return pp().nodes[n];
  }
  Vec2 dev(graph::Point2 w) const { return view().canvas().toDevice(w); }
  // The Keys band in view with room around it.
  void fit(double zoom = 0.0) {
    view().sync();
    const Band& bd = band(keys);
    const IRect r = view().canvas().rect();
    circuit::CircuitCanvas::View v;
    v.zoom = zoom > 0.0 ? zoom : std::min(1.0, static_cast<double>(r.w) / static_cast<double>(bd.x1 + 300.0f - (bd.x0 - 60.0f)));
    v.x = bd.x0 - 60.0f, v.y = bd.y - 20.0f;
    view().canvas().setView(v);
    d.tree().layoutNow();
    d.step();
  }
  void around(graph::Point2 w, double zoom) {  // world point w at the canvas's centre
    const IRect r = view().canvas().rect();
    const double px = zoom * static_cast<double>(d.tree().scale());
    circuit::CircuitCanvas::View v;
    v.zoom = zoom, v.x = w.x - 0.5 * r.w / px, v.y = w.y - 0.5 * r.h / px;
    view().canvas().setView(v);
    d.tree().layoutNow();
    d.step();
  }
  void dragTitle(doc::DeviceId id, Vec2 by) {
    const Node& n = node(id);
    const bool open = n.group && n.groupOpen;
    const Vec2 from = dev({n.x + (open ? n.w * 0.5f : n.w * 0.5f), n.y + (open ? metrics::kCapsuleTitle * 0.5f : 3.0f)});
    d.drag(from, {from.x + by.x, from.y + by.y}, 8);
    d.step();
  }
  void select(std::vector<doc::DeviceId> ids) {
    std::vector<uint32_t> sn;
    for (const doc::DeviceId i : ids) sn.push_back(view().scene().sceneNode[pp().nodeOf(i)]);
    std::sort(sn.begin(), sn.end());
    view().canvas().select(sn, {});
    d.tree().setFocus(&view().canvas());
  }
  doc::DeviceId groupOf(doc::DeviceId id) const { return doc::findDevice(*ctx.doc(), id).device->group; }
  doc::DeviceId group(std::vector<doc::DeviceId> ids) {
    REQUIRE_MESSAGE(view().groupDevices(ids), ctx.status());
    d.step();
    return groupOf(ids.front());
  }
  // Points on a group's strip: the Mix bar (at 80 % of its length), the OS selector.
  graph::Point2 onStrip(doc::DeviceId g, bool os) const {
    REQUIRE(node(g).strip != kNone);
    const Node& s = pp().nodes[node(g).strip];
    const float u = s.scale;
    const float right = s.w - (doc::kStripOsW + 2.0f * doc::kStripPad) * u;
    return {s.x + (os ? s.w - (doc::kStripPad + doc::kStripOsW * 0.5f) * u : right * 0.8f), s.y + s.h * 0.5f};
  }
  const doc::Device* mixOf(doc::DeviceId g) const {
    const doc::DeviceLoc l = doc::findDevice(*ctx.doc(), g);
    REQUIRE(l.track != nullptr);
    return doc::groupMixBlockOf(*l.track, g);
  }
};

// The band's blocks (top-level) that overlap each other.
bool overlap(const ProjectPatch& pp, uint32_t x, uint32_t y) {
  const Node &a = pp.nodes[x], &b = pp.nodes[y];
  return a.x < b.x + b.w && b.x < a.x + a.w && a.y < b.y + b.h && b.y < a.y + a.h;
}

}  // namespace

TEST_CASE("circuit layout (BR22.B): packBlocks keeps the order and the rows, closes the space, overlaps nothing") {
  // Two rows far apart, each spread out: A –– B –––– C over D –––––– E, A cabled to B, B to D.
  const LaneRect in[] = {{0, 0, 100, 60}, {900, 10, 1000, 60}, {2400, 0, 2460, 40}, {1000, 700, 1300, 760}, {2900, 710, 2950, 760}};
  const std::pair<uint32_t, uint32_t> cables[] = {{0, 1}, {1, 3}};
  const std::vector<graph::Point2> at = packBlocks(in, cables);
  REQUIRE(at.size() == 5);
  auto w = [&](size_t i) { return in[i].x1 - in[i].x0; };
  auto h = [&](size_t i) { return in[i].y1 - in[i].y0; };
  float right = 0, bottom = 0;
  for (size_t i = 0; i < 5; ++i) {
    right = std::max(right, at[i].x + w(i)), bottom = std::max(bottom, at[i].y + h(i));
    for (size_t j = 0; j < i; ++j) {
      INFO(i << " " << j);
      CHECK_FALSE((at[i].x < at[j].x + w(j) && at[j].x < at[i].x + w(i) && at[i].y < at[j].y + h(j) && at[j].y < at[i].y + h(i)));
      if (in[j].x0 < in[i].x0) CHECK(at[j].x <= at[i].x);
      if (in[i].x0 < in[j].x0) CHECK(at[i].x <= at[j].x);
      if (in[j].y1 <= in[i].y0) CHECK(at[j].y <= at[i].y);
    }
  }
  CHECK(at[1].x - w(0) >= metrics::kNodeGap);  // a cable's room
  CHECK(at[1].x < at[2].x);
  CHECK(at[3].x < at[4].x);
  CHECK(right < 700.0f);  // from 2950
  CHECK(bottom < 200.0f);  // from 760
}

TEST_CASE("circuit layout (BR22.B, ticket 22-04-16): Ctrl+G packs what it groups, the frame hugs it; undo takes every place back, redo again") {
  Ui u;
  u.fit();
  // Spread out by hand: the second far right, the third further, lower.
  u.view().nudge(u.b.value, 500.0f, 0.0f);
  u.view().nudge(u.c.value, 1300.0f, 220.0f);
  u.d.step();
  u.fit();
  struct P { float x, y; };
  auto places = [&] {
    std::vector<P> p;
    for (const doc::DeviceId i : {u.synth, u.a, u.b, u.c}) p.push_back({u.node(i).x, u.node(i).y});
    return p;
  };
  auto same = [](const std::vector<P>& p, const std::vector<P>& q) {
    for (size_t i = 0; i < p.size(); ++i) {
      CAPTURE(i);
      CHECK(std::fabs(p[i].x - q[i].x) < 0.6f);
      CHECK(std::fabs(p[i].y - q[i].y) < 0.6f);
    }
  };
  const std::vector<P> spread = places();
  REQUIRE(spread[3].x - spread[1].x > 1200.0f);
  const size_t h0 = u.history();
  u.select({u.a, u.b, u.c});
  CHECK(u.d.press("Ctrl+G") != KeyResult::Unhandled);
  u.d.step();
  CHECK(u.history() == h0 + 1);
  const doc::DeviceId g = u.groupOf(u.a);
  REQUIRE(g.valid());
  {
    const Node &cap = u.node(g), &a = u.node(u.a), &b = u.node(u.b), &c = u.node(u.c);
    CHECK(a.x < b.x);
    CHECK(b.x < c.x);
    CHECK(c.y > a.y);  // its row
    CHECK_FALSE(overlap(u.pp(), u.pp().nodeOf(u.a), u.pp().nodeOf(u.b)));
    CHECK_FALSE(overlap(u.pp(), u.pp().nodeOf(u.b), u.pp().nodeOf(u.c)));
    CHECK_FALSE(overlap(u.pp(), u.pp().nodeOf(u.a), u.pp().nodeOf(u.c)));
    CHECK(c.x + c.w - a.x <= a.w + b.w + c.w + 2.0f * metrics::kNodeGap + 1.0f);
    CHECK(a.x - cap.x <= 90.0f);  // (the In's and Out's cable room)
    CHECK(cap.x + cap.w - (c.x + c.w) <= 90.0f);
    CHECK(cap.h < a.h + c.h + 160.0f);
    CHECK_FALSE(overlap(u.pp(), u.pp().nodeOf(u.synth), u.pp().nodeOf(g)));
  }
  const std::vector<P> packed = places();
  CHECK(u.d.press("Ctrl+Z") != KeyResult::Unhandled);
  u.d.step();
  REQUIRE_FALSE(u.groupOf(u.a).valid());
  same(places(), spread);
  CHECK(u.d.press("Ctrl+Y") != KeyResult::Unhandled);
  u.d.step();
  REQUIRE(u.groupOf(u.a) == g);
  same(places(), packed);
  CHECK(u.d.press("Ctrl+Z") != KeyResult::Unhandled);
  u.d.step();
  same(places(), spread);
}

TEST_CASE("circuit layout (BR22.B, ticket 22-04-16): a user group's strip — open and closed; the first drag makes its Mix, one undo step (real dispatch)") {
  Ui u;
  const doc::DeviceId g = u.group({u.a, u.b});
  const doc::Snapshot plain = u.ctx.doc();
  REQUIRE(u.mixOf(g) == nullptr);
  for (const bool open : {true, false}) {
    CAPTURE(open);
    u.view().setGroupOpen(g, open);
    u.d.step();
    const size_t h0 = u.history();
    u.around(u.onStrip(g, false), 1.5);
    const Node& strip = u.pp().nodes[u.node(g).strip];
    CHECK(strip.mixBar);
    // On the group: inside its frame, under the blocks.
    const Node& cap = u.node(g);
    CHECK(strip.x >= cap.x - 0.5f);
    CHECK(strip.x + strip.w <= cap.x + cap.w + 0.5f);
    CHECK(strip.y + strip.h <= cap.y + cap.h + 0.5f);
    if (open) CHECK(strip.y >= u.node(u.a).y + u.node(u.a).h);
    const Vec2 from = u.dev(u.onStrip(g, false));
    // A press and a release on it: nothing made.
    u.d.click(from);
    u.d.step();
    CHECK(u.ctx.doc() == plain);
    // A drag left: a Mix block below 100 %, one step; the bar is then the block's.
    u.d.drag(from, {from.x - 60.0f, from.y}, 6);
    u.d.step();
    CHECK(u.history() == h0 + 1);
    const doc::Device* mix = u.mixOf(g);
    REQUIRE(mix != nullptr);
    CHECK(mix->params.at(0).value < 0.95);
    CHECK(mix->params.at(0).value >= 0.0);
    CHECK(u.d.press("Ctrl+Z") != KeyResult::Unhandled);
    u.d.step();
    CHECK(u.history() == h0);
    CHECK(u.mixOf(g) == nullptr);
    // Dragged away and back to 100 % in one gesture: no block, no step.
    REQUIRE(u.d.down(from));
    u.d.move({from.x - 40.0f, from.y});
    u.d.step();
    CHECK(u.mixOf(g) != nullptr);
    u.d.move({from.x + 400.0f, from.y});
    u.d.step();
    u.d.up({from.x + 400.0f, from.y});
    u.d.step();
    CHECK(u.history() == h0);
    CHECK(u.mixOf(g) == nullptr);
  }
}

TEST_CASE("circuit layout (BR22.B, ticket 22-04-16): the instrument group's strip is its OS selector alone; a pick is one step (real dispatch)") {
  Ui u;
  u.view().setGroupOpen(u.synth, true);
  u.d.step();
  const Node& cap = u.node(u.synth);
  REQUIRE(cap.strip != kNone);
  CHECK_FALSE(u.pp().nodes[cap.strip].mixBar);
  u.around(u.onStrip(u.synth, true), 1.5);
  const size_t h0 = u.history();
  u.d.click(u.dev(u.onStrip(u.synth, true)));
  u.d.step();
  test::clickMenuItem(u.d, u.shell->overlay(), "4");
  CHECK(u.history() == h0 + 1);
  CHECK(doc::groupOversampleFactor(*doc::findDevice(*u.ctx.doc(), u.synth).device) == 4);
}

TEST_CASE("circuit layout (BR22.B, ticket 22-57-31): one jack on the track's left edge gives any number of note cables; tuning and groove have no pins") {
  Ui u;
  // A second instrument on Keys, not wired.
  const doc::DeviceId second = test_blocks::addModule(u.ctx.store(), u.keys, "wavetable", doc::ops::kOffPath);
  u.view().sync();
  u.fit();
  auto notesOut = [&] {  // the cables drawn out of the jack
    std::vector<uint32_t> to;
    for (const Edge& e : u.pp().edges)
      if (e.kind == EdgeKind::Notes && (e.from == u.band(u.keys).input || e.drawnTo == u.band(u.keys).input) && e.to != u.band(u.keys).input) to.push_back(e.to);
    return to;
  };
  const Band& b = u.band(u.keys);
  REQUIRE(b.input != kNone);
  CHECK(u.pp().nodes[b.input].x < u.node(u.synth).x);
  CHECK(std::fabs(u.pp().nodes[b.input].x - b.x0) <= 16.0f);
  REQUIRE(b.tuning != kNone);
  CHECK(u.pp().nodes[b.tuning].inputs.empty());
  CHECK(u.pp().nodes[b.tuning].outputs.empty());
  for (const Edge& e : u.pp().edges) {
    CHECK(e.from != b.tuning);
    CHECK(e.to != b.tuning);
    CHECK(e.drawnTo != b.tuning);
  }
  const size_t before = notesOut().size();
  CHECK(before >= 1);  // the wire the document has already
  // With that cable there, a second is dragged from the jack.
  const size_t h0 = u.history();
  const Vec2 jack = u.dev(u.view().canvas().portWorld(b.input, 0, false));
  const Vec2 in = u.dev(u.view().canvas().portWorld(u.pp().nodeOf(second), 0, true));
  REQUIRE(u.view().canvas().rect().contains(in));
  u.d.drag(jack, in, 8);
  u.d.step();
  CHECK_MESSAGE(u.history() == h0 + 1, u.ctx.status());
  const std::vector<uint32_t> now = notesOut();
  CHECK(now.size() > before);  // (the first is still there)
  CHECK(std::find(now.begin(), now.end(), u.pp().nodeOf(second)) != now.end());
  CHECK(checkAgainstGraph(u.pp(), *u.ctx.doc(), *u.view().lowered()) == "");
}

TEST_CASE("circuit layout (BR22.B, ticket 22-26-09): a cable out of a folded track is drawn, from the track's row") {
  Ui u;
  REQUIRE(u.view().connect(u.synth, "", u.c, "g"));
  const doc::DeviceId bassSynth = doc::mainPath(*u.ctx.doc(), *doc::findTrackPtr(*u.ctx.doc(), u.bass)).blocks.at(0)->id;
  REQUIRE(u.view().connect(bassSynth, "", u.a, "g"));
  u.d.step();
  doc::WireId wire;
  for (const Edge& e : u.pp().edges)
    if (e.wire.valid() && e.from == u.pp().nodeOf(bassSynth) && e.to == u.pp().nodeOf(u.a)) wire = e.wire;
  auto drawn = [&]() -> const circuit::SceneWire* {
    const auto& me = u.view().scene().modelEdge;
    for (uint32_t w = 0; w < me.size(); ++w)
      if (me[w] != kNone && u.pp().edges[me[w]].wire == wire && u.pp().edges[me[w]].to == u.pp().nodeOf(u.a))
        return &u.view().canvas().scene()->wires[w];
    return nullptr;
  };
  REQUIRE(drawn() != nullptr);
  u.view().setBandFolded(u.bass, true);
  u.d.step();
  REQUIRE(u.band(u.bass).folded);
  const circuit::SceneWire* w = drawn();
  REQUIRE(w != nullptr);
  REQUIRE(w->pointCount >= 2);
  const graph::Point2 p = u.view().canvas().scene()->points[w->firstPoint];
  const Band& bd = u.band(u.bass);
  CHECK(p.y >= bd.y - 1.0f);
  CHECK(p.y <= bd.y + bd.h + 1.0f);
}

TEST_CASE("circuit layout (BR22.B, ticket 23-32-36): nothing crosses the track's left edge — a drag stops there, a group growing left pushes the rest right") {
  Ui u;
  u.fit();
  // A block dragged far past the edge.
  u.dragTitle(u.synth, {-600.0f, 0.0f});
  const float wall = bandWall(u.band(u.keys));
  CHECK(u.node(u.synth).x >= wall - 0.5f);
  CHECK(u.node(u.synth).x <= wall + 1.0f);
  // A member of an opened group dragged left out of its frame: the frame grows, stops at the edge, its blocks go right.
  Ui v;
  const doc::DeviceId g = v.group({v.a, v.b});
  v.view().nudge(v.synth.value, 0.0f, 500.0f);
  v.view().nudge(g.value, bandWall(v.band(v.keys)) - v.node(g).x, 0.0f);
  v.d.step();
  REQUIRE(v.node(g).x == doctest::Approx(bandWall(v.band(v.keys))).epsilon(0.01));
  v.fit();
  const float cx = v.node(v.c).x, bx = v.node(v.b).x, ax = v.node(v.a).x;
  const Vec2 from = v.dev({v.node(v.a).x + v.node(v.a).w * 0.5f, v.node(v.a).y + 3.0f});
  const float s = static_cast<float>(v.view().canvas().view().zoom);
  REQUIRE(v.view().canvas().nodeAt(from) == v.pp().nodeOf(v.a));
  REQUIRE(v.d.down(from));
  for (int i = 1; i <= 6; ++i) v.d.move({from.x - 16.0f * s * static_cast<float>(i), from.y});
  CHECK(v.view().canvas().drag() == ProjectCanvas::Drag::MoveDevice);
  v.d.up({from.x - 96.0f * s, from.y});
  INFO(v.ctx.status());
  v.d.step();
  REQUIRE(v.groupOf(v.a) == g);
  for (const Node& n : v.pp().nodes)
    if (n.kind == NodeKind::Device && n.capsule == kNone && n.band == v.pp().bandOf(v.keys)) CHECK(n.x >= bandWall(v.band(v.keys)) - 0.5f);
  MESSAGE("a " << ax << " -> " << v.node(v.a).x << ", b " << bx << " -> " << v.node(v.b).x << ", c " << cx << " -> " << v.node(v.c).x);
  CHECK(v.node(v.b).x > bx + 60.0f);
  CHECK(v.node(v.b).x - v.node(v.a).x > bx - ax + 60.0f);  // the member did move apart from its neighbour
}

TEST_CASE("circuit layout (BR22.B, ticket 23-26-11): room for a module before the mixer — laid out, after a drag, and with a mixer placed by hand") {
  Ui u;
  u.fit();
  auto room = [&] {
    const Band& b = u.band(u.keys);
    REQUIRE(b.mixer != kNone);
    const Node& m = u.pp().nodes[b.mixer];
    float right = 0.0f;
    for (const Node& n : u.pp().nodes)
      if (n.kind == NodeKind::Device && n.capsule == kNone && n.band == u.pp().bandOf(u.keys) && mixerGivesWay(m.x, m.y, m.h, n.x, n.y, n.h))
        right = std::max(right, n.x + n.w);
    return m.x - right;
  };
  CHECK(room() >= metrics::kMixerRoom - 0.5f);
  const float was = u.node(u.c).x;
  u.dragTitle(u.c, {200.0f, 0.0f});
  CHECK(u.node(u.c).x > was + 100.0f);
  CHECK(room() >= metrics::kMixerRoom - 0.5f);
  // Placed by hand right behind the last block: it stands kMixerRoom off.
  doc::PatchNudge& nu = u.ctx.store().view().patchNudges[u.keys.value];
  nu.mixerPlaced = true;
  nu.mixerX = u.node(u.c).x + u.node(u.c).w + 10.0f - u.band(u.keys).x0;
  nu.mixerY = u.node(u.c).y - u.band(u.keys).y;
  u.view().setBandFolded(u.bass, true);  // (laid out again)
  u.d.step();
  CHECK(room() >= metrics::kMixerRoom - 0.5f);
}

TEST_CASE("circuit layout (BR22.B, ticket 22-59-10): an opened panel is laid out at the zoom it is shown at — every zoom, resized, UI scale 2, and in the circuit window") {
  for (const float ui : {1.0f, 2.0f}) {
    CAPTURE(ui);
    Ui u;
    if (ui != 1.0f) u.d.resize(1600, 900, ui), u.d.tree().layoutNow();
    u.view().setTuningOpen(u.keys, true);
    u.view().setGrooveOpen(u.keys, true);
    u.d.step();
    auto sharp = [&](const char* what) {
      INFO(std::string(what) << " at " << u.view().canvas().view().zoom);
      const Band& b = u.band(u.keys);
      for (const uint32_t n : {b.tuning, b.groove}) {
        const Node& t = u.pp().nodes[n];
        const IRect r = u.view().canvas().rect();
        const Vec2 p0 = u.dev({t.x, t.y}), p1 = u.dev({t.x + t.w, t.y + t.h});
        if (p1.x < static_cast<float>(r.x) || p0.x > static_cast<float>(r.right()) || p1.y < static_cast<float>(r.y) || p0.y > static_cast<float>(r.bottom())) {
          CHECK(n != b.tuning);  // (out of view: laid out when it comes into it)
          continue;
        }
        Face* f = u.view().canvas().panelOn(u.view().scene().sceneNode[n]);
        REQUIRE(f != nullptr);
        CHECK_FALSE(f->needsPrepare(static_cast<float>(u.view().canvas().view().zoom) * ui * t.scale));
      }
    };
    auto frame = [&](double zoom) {
      const Node& t = u.pp().nodes[u.band(u.keys).tuning];
      u.around({t.x, t.y + 60.0f}, zoom);
    };
    auto wheel = [&](float notches) {
      const IRect r = u.view().canvas().rect();
      u.d.wheel({static_cast<float>(r.x) + r.w * 0.5f, static_cast<float>(r.y) + r.h * 0.5f}, notches, 0.0f, mod::kCtrl);
    };
    frame(1.0);
    u.d.advance(0.5);
    sharp("opened");
    wheel(6.0f);
    u.d.advance(0.5);
    sharp("zoomed in");
    wheel(-9.0f);
    u.d.advance(0.5);
    sharp("zoomed out");
    // Moved into the circuit window while the zoom is settling (its timer and frame requests go with it).
    frame(1.0);
    wheel(4.0f);
    ViewPrefs p = u.ctx.viewPrefs();
    p.circuitMode = CircuitMode::Floating;
    u.ctx.setViewPrefs(p);
    u.d.advance(1.0);
    REQUIRE(u.view().floating());
    frame(2.3);
    u.d.advance(0.5);
    sharp("in the window");
    wheel(3.0f);
    u.d.advance(0.5);
    sharp("zoomed in the window");
  }
}

TEST_CASE("circuit layout (BR22.B, ticket 22-42-41): face.on is warm white in Ribbon & Silicon, the readout colour elsewhere; so the automation-mode button") {
  for (const ThemePreset& t : themePresets()) {
    CAPTURE(t.id);
    const auto th = loadThemeChoice(t.id, {});
    REQUIRE_MESSAGE(th.ok(), (th.ok() ? "" : th.error().message));
    if (std::string_view(t.id) == "ribbon-silicon") {
      for (const Rgba c : {th->face.on, th->accent.automationMode}) {
        CHECK((c & 0xFFu) > 220u);
        CHECK(((c >> 8) & 0xFFu) > 200u);  // white, warm: not the theme's red
        CHECK(((c >> 16) & 0xFFu) < (c & 0xFFu));
      }
    } else {
      CHECK(th->face.on == th->face.value);
      CHECK(th->accent.automationMode == th->accent.arm);
    }
  }
}
