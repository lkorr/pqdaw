// IS.7a: what a drag changes in the circuit as islands, by the window's own events (project_patch/island_drag.cpp, series_drop.cpp).
//   - a block, a selection or an opened group goes onto a cable, before or after a block, onto another track's island, into an opened
//     group and out of it: one undo step, the picture held by what stands there; with Ctrl a copy goes there
//   - what is held follows the pointer and the island that takes it is lit; where a release changes nothing it goes back to its place,
//     without an edit
//   - a track goes by its island's name into a group, out of it, to another place in the order

#include "islands_ui.h"
#include "pq/document/edit_modules.h"
#include "pq/document/modules_math.h"
#include "pq/ui/theme.h"
#include "pq/views/panel/panel_window.h"

using namespace islands_ui;
using Drag = ProjectCanvas::Drag;
using Names = std::vector<std::string>;

namespace {

struct Drags : Ui {
  explicit Drags(doc::TrackId Ui::*first = &Ui::keys) {
    header(this->*first);
    open();
    view().setPushAnimated(true);
  }
  void all() {  // the whole song in front
    d.press("F");
    rest();
  }
  Vec2 grip(doc::DeviceId id) const { return at(id, 0.5f, 0.06f); }  // off its controls
  Vec2 name(doc::TrackId t) const {
    const Island& is = pp().islands[pp().bandOf(t)];
    return dev({is.nameX + 0.8f * is.nameSize, is.nameY});
  }
  // The middle of the cable between two blocks, off both.
  Vec2 cable(doc::DeviceId source, doc::DeviceId target) const {
    return cableTo(source, pp().nodeOf(target));
  }
  Vec2 cableTo(doc::DeviceId source, uint32_t target) const {
    const uint32_t from = pp().nodeOf(source);
    for (uint32_t w = 0; w < view().scene().modelEdge.size(); ++w)
      if (const uint32_t e = view().scene().modelEdge[w]; e != kNone && pp().edges[e].to == target && (pp().edges[e].from == from || pp().nodes[from].groupOut == pp().edges[e].from)) {
        const std::span<const graph::Point2> p = canvas().cablePoints(w);
        for (size_t i = 0; i + 1 < p.size(); ++i)
          for (int k = 0; k < 16; ++k) {
            const float f = static_cast<float>(k) / 16.0f;
            if (const Vec2 at = dev({p[i].x + (p[i + 1].x - p[i].x) * f, p[i].y + (p[i + 1].y - p[i].y) * f}); canvas().nodeAt(at) == kNone && canvas().edgeAt(at) == e) return at;
          }
        MESSAGE("a cable of " << p.size() << " points, none of it free");
      }
    FAIL("no cable");
    return {};
  }
  void hold(Vec2 from, Vec2 to, Mods m = mod::kNone) {  // pressed and dragged there, not let go
    d.move(from, m);
    d.down(from, PointerButton::Left, m);
    for (int i = 1; i <= 8; ++i) {
      const float f = static_cast<float>(i) / 8.0f;
      d.move({from.x + (to.x - from.x) * f, from.y + (to.y - from.y) * f}, m);
      d.step();
    }
  }
  void drop(Vec2 at, Mods m = mod::kNone) {
    d.up(at, PointerButton::Left, m);
    d.step();
  }
  void take(Vec2 from, Vec2 to, Mods m = mod::kNone) {
    hold(from, to, m);
    drop(to, m);
    rest();
  }
  const doc::Track& of(doc::TrackId t) const { return *doc::findTrackPtr(now(), t); }
  doc::TrackId on(doc::DeviceId id) const { return doc::findDevice(now(), id).track->id; }
  doc::DeviceId in(doc::DeviceId id) const { return doc::findDevice(now(), id).device->group; }
  Names tracks(doc::TrackId parent = {}) const {
    Names out;
    for (const doc::TrackPtr& t : parent.valid() ? of(parent).children : now().tracks)
      if (t->kind != doc::TrackKind::Master) out.push_back(t->name);
    return out;
  }
  std::string lit() const {  // the island that would take it
    const uint32_t r = canvas().islandDrop().region;
    return r == kNone ? std::string() : r == pp().master ? "Master" : pp().islands[r].name;
  }
  // The lifted blocks are where the pointer has them; nothing else is moved.
  void lifted(size_t blocks, Vec2 by) const {
    REQUIRE(canvas().draggedNodes().size() == blocks);
    const float k = canvas().deviceScale();
    CHECK(canvas().nodeDragOffset().x * k == doctest::Approx(by.x).epsilon(0.02));
    CHECK(canvas().nodeDragOffset().y * k == doctest::Approx(by.y).epsilon(0.02));
  }
  // At rest: nothing lifted, the model is the document's, no place of a block outside a group is kept.
  void settled() const {
    CHECK(canvas().draggedNodes().empty());
    CHECK_FALSE(canvas().settling());
    CHECK(checkAgainstGraph(pp(), now(), *view().lowered()) == "");
    for (const auto& [id, n] : ctx.store().view().patchNudges)
      if (n.placeIn == 0) CHECK_MESSAGE((n.dx == 0.0f && n.dy == 0.0f), id);
  }
  void grouped() {  // a and b in an opened group
    d.click(grip(a));
    d.click(grip(b), mod::kShift);
    REQUIRE(view().selectedDevices().size() == 2);
    d.press("Ctrl+G");
    rest();
    g = in(a);
    REQUIRE(g.valid());
    if (!view().groupOpen(g)) view().setGroupOpen(g, true);
    rest();
  }
  doc::DeviceId g;
};

}  // namespace

TEST_CASE("islands drags (IS.7a): a block onto a cable, before and after a block: one undo step, and what stands there stays on the screen") {
  Drags u;
  const Ids before = u.path(u.keys);
  REQUIRE(before == Ids{u.synth, u.a, u.b, u.c});
  const size_t h = u.history();
  Vec2 to{};
  Ids then;
  doc::DeviceId still;
  bool close = false;
  SUBCASE("before a block, the track not all in view") {
    const IRect cv = u.canvas().rect();
    u.d.wheel({static_cast<float>(cv.x) + 0.5f * static_cast<float>(cv.w), static_cast<float>(cv.y) + 0.5f * static_cast<float>(cv.h)}, 1.0f, 0.0f, mod::kCtrl);
    u.rest();
    close = true;
    to = u.at(u.a, 0.2f, 0.5f);
    then = {u.synth, u.c, u.a, u.b}, still = u.a;
  }
  SUBCASE("onto a cable") {
    to = u.cable(u.synth, u.a);
    then = {u.synth, u.c, u.a, u.b}, still = u.synth;
  }
  SUBCASE("before a block") {
    to = u.at(u.a, 0.2f, 0.5f);
    then = {u.synth, u.c, u.a, u.b}, still = u.synth;
  }
  SUBCASE("after a block") {
    to = u.at(u.a, 0.8f, 0.5f);
    then = {u.synth, u.a, u.c, u.b}, still = u.a;
  }
  const Vec2 from = u.grip(u.c), was = u.at(still);
  CHECK(u.cursor(from) == Cursor::Move);
  u.hold(from, to);
  CHECK(u.canvas().drag() == Drag::MoveDevice);
  CHECK(u.canvas().seriesDrop().valid());
  CHECK(u.lit() == "Keys");
  CHECK(u.canvas().cursorAt(to) == Cursor::Move);
  u.lifted(1, {to.x - from.x, to.y - from.y});
  CHECK(u.history() == h);
  u.drop(to);
  CHECK(u.history() == h + 1);
  CHECK(u.path(u.keys) == then);
  CHECK(std::fabs(u.at(still).x - was.x) < 1.5f);  // (at once: no way there and back)
  u.rest();
  CHECK(u.history() == h + 1);
  CHECK(u.frames(track(u.keys)) != close);
  CHECK(std::fabs(u.at(still).x - was.x) < 1.5f);
  CHECK(std::fabs(u.at(still).y - was.y) < 1.5f);
  CHECK(u.lit() == "");
  u.settled();
  u.d.press("Ctrl+Z");
  u.rest();
  CHECK(u.path(u.keys) == before);
  CHECK(u.history() == h);
}

TEST_CASE("islands drags (IS.7a): all along a cable, from one block to the next, a drop goes into the path") {
  Drags u;
  const uint32_t from = u.pp().nodeOf(u.synth), to = u.pp().nodeOf(u.a);
  const Vec2 p = u.dev(u.canvas().portWorld(from, 0, false)), q = u.dev(u.canvas().portWorld(to, 0, true));
  REQUIRE(q.x > p.x + 20.0f);
  const Vec2 at = u.grip(u.c);
  u.d.move(at);
  u.d.down(at);
  for (int i = 0; i <= 40; ++i) {
    INFO(i);
    const float f = static_cast<float>(i) / 40.0f;
    u.d.move({p.x + (q.x - p.x) * f, p.y + (q.y - p.y) * f});
    CHECK(u.canvas().seriesDrop().valid());
    CHECK(u.lit() == "Keys");
  }
  u.drop(q);
  CHECK(u.path(u.keys) == Ids{u.synth, u.c, u.a, u.b});
}

TEST_CASE("islands drags (IS.7a): where a release changes nothing the block goes back to its place: no edit, the picture stands") {
  Drags u;
  u.all();
  const size_t h = u.history();
  const doc::Snapshot doc = u.ctx.doc();
  const View v = u.canvas().view();
  const Vec2 from = u.grip(u.b);
  Vec2 to = u.ground(u.keys);
  SUBCASE("its own track's ground") {}
  SUBCASE("the water") { to = u.water(true); }
  SUBCASE("beside the canvas") { to = {static_cast<float>(u.canvas().rect().x) - 60.0f, from.y}; }
  u.hold(from, to);
  CHECK(u.lit() == "");
  CHECK_FALSE(u.canvas().seriesDrop().valid());
  u.lifted(1, {to.x - from.x, to.y - from.y});
  u.drop(to);
  CHECK(u.canvas().settling());
  const auto far = [&] { return std::hypot(u.canvas().nodeDragOffset().x, u.canvas().nodeDragOffset().y); };
  float left = far();
  CHECK(left > 0.0f);
  int frames = 0;
  for (; u.canvas().settling() && frames < 200; ++frames) {
    u.d.advance(1.0 / 60.0);
    CHECK(far() <= left);
    left = far();
  }
  CHECK(frames < 40);
  u.rest();
  CHECK(u.history() == h);
  CHECK(u.ctx.doc() == doc);
  CHECK(u.canvas().view() == v);
  u.settled();
  // At rest nothing runs.
  const uint64_t drawn = u.d.framesDrawn();
  u.d.advance(1.0);
  CHECK(u.d.framesDrawn() == drawn);
}

TEST_CASE("islands drags (IS.7a): Esc on the way puts it back, also while a copy is dragged; a press while it goes back takes it where it stands") {
  Drags u;
  const size_t h = u.history();
  const Vec2 from = u.grip(u.b), to = u.at(u.a, 0.2f, 0.5f);
  for (const Mods m : {mod::kNone, mod::kCtrl}) {
    u.hold(from, to, m);
    REQUIRE(u.canvas().seriesDrop().valid());
    u.d.press("Escape");
    CHECK(u.canvas().drag() == Drag::None);
    CHECK_FALSE(u.canvas().copying());
    u.drop(to, m);
    u.rest();
    CHECK(u.history() == h);
    u.settled();
  }
  u.hold(from, u.ground(u.keys));
  u.drop(u.ground(u.keys));
  REQUIRE(u.canvas().settling());
  u.d.down(from);
  CHECK_FALSE(u.canvas().settling());
  u.d.up(from);
  CHECK(u.view().selectedDevices() == Ids{u.b});
  u.settled();
}

TEST_CASE("islands drags (IS.7a): right after a click on a track's header, the keys still the arrangement's: the drag, Esc in it, its undo") {
  Drags u;
  const size_t h = u.history();
  const Ids before = u.path(u.keys);
  const auto fromHeader = [&] {
    u.header(u.bass);
    u.rest();
    u.header(u.keys);
    u.rest();
    REQUIRE(u.frames(track(u.keys)));
    REQUIRE_FALSE(u.canvas().focused());
  };
  fromHeader();
  u.hold(u.grip(u.b), u.at(u.a, 0.2f, 0.5f));
  REQUIRE(u.canvas().seriesDrop().valid());
  u.d.press("Escape");
  CHECK(u.canvas().drag() == Drag::None);
  u.drop(u.at(u.a, 0.2f, 0.5f));
  u.rest();
  CHECK(u.history() == h);
  CHECK(u.frames(track(u.keys)));  // (Esc was the drag's, no way out)
  fromHeader();
  u.take(u.grip(u.b), u.at(u.a, 0.2f, 0.5f));
  CHECK(u.path(u.keys) == Ids{u.synth, u.b, u.a, u.c});
  u.d.press("Ctrl+Z");
  u.rest();
  CHECK(u.path(u.keys) == before);
  CHECK(u.history() == h);
  fromHeader();
  REQUIRE(u.view().goToLevel(song()));
  u.rest();
  u.take(u.grip(u.b), u.ground(u.bass));
  CHECK(u.on(u.b) == u.bass);
  u.settled();
}

TEST_CASE("islands drags (IS.7a): onto another track's island: it is lit, the block goes there off its path, which closes; what a track cannot take is refused") {
  Drags u;
  u.all();
  const size_t h = u.history();
  SUBCASE("a block") {
    const Vec2 from = u.grip(u.b), to = u.ground(u.bass);
    u.hold(from, to);
    CHECK(u.lit() == "Bass");
    CHECK(u.canvas().cursorAt(to) == Cursor::Move);
    u.drop(to);
    CHECK(u.history() == h + 1);
    CHECK(u.on(u.b) == u.bass);
    CHECK(u.path(u.keys) == Ids{u.synth, u.a, u.c});
    u.rest();
    u.settled();
    CHECK(u.seen(u.b));
    u.d.press("Ctrl+Z");
    u.rest();
    CHECK(u.path(u.keys) == Ids{u.synth, u.a, u.b, u.c});
  }
  SUBCASE("into another track's path") {
    const doc::DeviceId other = u.path(u.bass).at(0);
    const Vec2 to = u.cableTo(other, u.pp().bands[u.pp().bandOf(u.bass)].mixer);
    u.hold(u.grip(u.b), to);
    REQUIRE(u.canvas().seriesDrop().valid());
    CHECK(u.lit() == "Bass");
    u.drop(to);
    CHECK(u.path(u.bass) == Ids{other, u.b});
    CHECK(u.path(u.keys) == Ids{u.synth, u.a, u.c});
    CHECK(u.history() == h + 1);
    u.rest();
    u.settled();
  }
  SUBCASE("a selection") {
    u.d.click(u.grip(u.a));
    u.d.click(u.grip(u.b), mod::kShift);
    const Vec2 from = u.grip(u.b), to = u.ground(u.bass);
    u.hold(from, to);
    u.lifted(2, {to.x - from.x, to.y - from.y});
    u.drop(to);
    CHECK(u.history() == h + 1);
    CHECK(u.on(u.a) == u.bass);
    CHECK(u.on(u.b) == u.bass);
    CHECK(u.path(u.keys) == Ids{u.synth, u.c});
    u.rest();
    u.settled();
  }
  SUBCASE("a frozen track") {
    REQUIRE(u.ctx.store().dispatch(doc::SetTrackFrozen{u.bass, true}).ok());
    u.rest();
    const Vec2 to = u.ground(u.bass);
    for (const Mods m : {mod::kNone, mod::kCtrl}) {
      u.hold(u.grip(u.b), to, m);
      REQUIRE(u.canvas().drag() == Drag::MoveDevice);
      CHECK(u.lit() == "");
      CHECK(u.canvas().cursorAt(to) == Cursor::NotAllowed);
      u.drop(to, m);
      u.rest();
      CHECK(u.history() == h + 1);
      CHECK(u.on(u.b) == u.keys);
      u.settled();
    }
  }
}

TEST_CASE("islands drags (IS.7a): into an opened group and out of it, one block or several, from its own track or from another") {
  Drags u;
  u.grouped();
  u.all();
  const size_t h = u.history();
  const auto inside = [&] {  // the group's own ground
    const Node& n = u.node(u.g);
    for (float fy = 0.95f; fy > 0.05f; fy -= 0.05f)
      for (float fx = 0.05f; fx < 0.95f; fx += 0.03f)
        if (const Vec2 p = u.dev({n.x + fx * n.w, n.y + fy * n.h}); u.canvas().nodeAt(p) == u.pp().nodeOf(u.g) && u.canvas().interiorAt(u.pp().nodeOf(u.g), p) && u.canvas().edgeAt(p) == kNone) return p;
    FAIL("no ground in the group");
    return Vec2{};
  };
  const std::string name = u.pp().islands.back().name;
  SUBCASE("into it") {
    const Vec2 to = inside();
    u.hold(u.grip(u.c), to);
    CHECK(u.lit() != "");
    CHECK(u.lit() != "Keys");
    CHECK(u.canvas().islandDrop().group == u.g);
    u.drop(to);
    CHECK(u.in(u.c) == u.g);
    CHECK(u.history() == h + 1);
  }
  SUBCASE("from another track") {
    const doc::DeviceId d = u.run(doc::ops::addDevice(u.now(), u.ctx.store().ids(), u.bass, "atom:tanh", doc::DeviceKind::AudioEffect)).devices.at(0);
    u.d.step();
    u.all();
    const Vec2 to = inside();
    u.hold(u.grip(d), to);
    CHECK(u.canvas().islandDrop().group == u.g);
    u.drop(to);
    CHECK(u.in(d) == u.g);
    CHECK(u.on(d) == u.keys);
    CHECK(u.history() == h + 2);
    u.rest();
    u.d.press("Ctrl+Z");
    CHECK(u.on(d) == u.bass);
  }
  SUBCASE("two out of it") {
    u.d.click(u.grip(u.a));
    u.d.click(u.grip(u.b), mod::kShift);
    const Vec2 to = u.ground(u.keys);
    u.hold(u.grip(u.b), to);
    CHECK(u.lit() == "Keys");
    u.drop(to);
    CHECK_FALSE(u.in(u.a).valid());
    CHECK_FALSE(u.in(u.b).valid());
    CHECK(u.history() == h + 1);
  }
  SUBCASE("the group itself, by its title, with what is in it") {
    const Node& n = u.node(u.g);
    const Vec2 from = u.dev({n.x + 0.5f * n.w, n.y + 4.0f}), to = u.ground(u.bass);
    REQUIRE(u.canvas().nodeAt(from) == u.pp().nodeOf(u.g));
    CHECK(u.cursor(from) == Cursor::Move);
    u.hold(from, to);
    CHECK(u.canvas().draggedNodes().size() >= 2);
    CHECK(u.lit() == "Bass");
    u.drop(to);
    CHECK(u.on(u.g) == u.bass);
    CHECK(u.on(u.a) == u.bass);
    CHECK(u.in(u.a) == u.g);
    CHECK(u.history() == h + 1);
  }
  SUBCASE("about in it: where it was put, no edit") {
    const Vec2 from = u.grip(u.b), to = u.at(u.b, 0.6f, 0.4f);
    const doc::Snapshot doc = u.ctx.doc();
    u.hold(from, to);
    CHECK(u.lit() == "");
    u.drop(to);
    CHECK(u.ctx.doc() == doc);
    CHECK(u.in(u.b) == u.g);
  }
  u.rest();
  u.settled();
}

TEST_CASE("islands drags (IS.7a): onto the panel window of its group: its controls go there, the block goes back to its place") {
  Drags u;
  u.view().setGroupOpen(u.synth, true);
  REQUIRE(u.view().togglePanelWindow(u.synth));
  u.rest();
  doc::DeviceId held;  // one of the instrument that has something for a panel
  for (const doc::DevicePtr& x : u.of(u.keys).devices)
    if (!held.valid() && x->group == u.synth && !u.view().controlsOf(x->id).empty()) held = x->id;
  REQUIRE(held.valid());
  REQUIRE(u.view().goToLevel(Level{Kind::Group, u.synth.value}));
  u.rest();
  const panel::PanelWindow* w = u.view().panelWindow(u.synth);
  REQUIRE(w != nullptr);
  const IRect r = w->host().rect();
  Vec2 from{0.0f, 0.0f};  // (off its controls; it need not fill its corners)
  for (int i = 1; i < 16 && !(from.x > 0.0f); ++i)
    for (int k = 1; k < 16 && !(from.x > 0.0f); ++k)
      if (const Vec2 q = u.at(held, static_cast<float>(k) / 16.0f, static_cast<float>(i) / 16.0f); u.canvas().nodeAt(q) == u.pp().nodeOf(held) && u.cursor(q) == Cursor::Move) from = q;
  REQUIRE(from.x > 0.0f);
  const Vec2 to{static_cast<float>(r.x) + 0.5f * static_cast<float>(r.w), static_cast<float>(r.y) + 0.5f * static_cast<float>(r.h)};
  REQUIRE(u.view().panelWindowAt(from) == nullptr);
  const auto elements = [&] {
    const doc::Device* d = doc::findDevice(u.now(), u.synth).device;
    return d->panel ? d->panel->elements.size() : 0;
  };
  const size_t was = elements(), h = u.history();
  const auto place = std::pair(u.node(held).x, u.node(held).y);
  u.hold(from, to);
  REQUIRE(u.canvas().drag() == Drag::MoveDevice);
  CHECK(u.lit() == "");
  CHECK_FALSE(u.canvas().seriesDrop().valid());
  CHECK(w->dropTarget());
  u.drop(to);
  CHECK(u.canvas().settling());
  u.rest();
  CHECK(elements() > was);
  CHECK(u.in(held) == u.synth);
  CHECK(std::pair(u.node(held).x, u.node(held).y) == place);
  CHECK(u.history() == h + 1);
  u.settled();
}

TEST_CASE("islands drags (IS.7a): with Ctrl a copy goes there: the original stands with its cables, one undo step takes the copy away") {
  Drags u;
  const Ids before = u.path(u.keys);
  const size_t h = u.history(), blocks = u.of(u.keys).devices.size();
  SUBCASE("into the path, beside itself too") {
    const doc::DeviceId from = u.b;
    for (const doc::DeviceId beside : {u.a, u.b}) {
      const Vec2 to = u.at(beside, 0.2f, 0.5f);
      u.hold(u.grip(from), to, mod::kCtrl);
      CHECK(u.canvas().copying());
      CHECK(u.canvas().dragCopies());
      REQUIRE(u.canvas().seriesDrop().valid());
      CHECK(u.lit() == "Keys");
      CHECK_FALSE(u.canvas().lifted(u.pp().nodeOf(from)));  // (it stands there)
      u.drop(to, mod::kCtrl);
      CHECK(u.history() == h + 1);
      const Ids now = u.path(u.keys);
      REQUIRE(now.size() == before.size() + 1);
      const auto at = std::find(now.begin(), now.end(), beside);
      REQUIRE(at != now.begin());
      const doc::DeviceId copy = *(at - 1);
      CHECK(std::find(before.begin(), before.end(), copy) == before.end());
      CHECK(doc::findDevice(u.now(), copy).device->patch == doc::findDevice(u.now(), from).device->patch);
      u.rest();
      CHECK(u.view().selectedDevices() == Ids{copy});
      u.settled();
      u.d.press("Ctrl+Z");
      u.rest();
      CHECK(u.path(u.keys) == before);
      CHECK(u.of(u.keys).devices.size() == blocks);
      CHECK(u.history() == h);
    }
  }
  SUBCASE("onto another track") {
    u.all();
    const size_t there = u.of(u.bass).devices.size();
    const Vec2 to = u.ground(u.bass);
    u.hold(u.grip(u.b), to, mod::kCtrl);
    CHECK(u.lit() == "Bass");
    u.drop(to, mod::kCtrl);
    CHECK(u.of(u.bass).devices.size() == there + 1);
    CHECK(u.path(u.keys) == before);
    CHECK(u.history() == h + 1);
    u.rest();
    u.settled();
  }
  SUBCASE("an opened group, with what is in it") {
    u.all();
    const size_t whole = u.of(u.keys).devices.size() - 3, there = u.of(u.bass).devices.size();  // (the synth's own; a, b, c beside it)
    const Node& n = u.node(u.synth);
    const Vec2 to = u.ground(u.bass);
    u.hold(u.dev({n.x + 0.5f * n.w, n.y + 4.0f}), to, mod::kCtrl);
    REQUIRE(u.canvas().copying());
    u.drop(to, mod::kCtrl);
    CHECK(u.of(u.bass).devices.size() == there + whole);
    CHECK(u.path(u.keys) == before);
    CHECK(u.history() == h + 1);
    u.rest();
    u.settled();
  }
  SUBCASE("Ctrl pressed and let go on the way") {
    const Vec2 to = u.at(u.a, 0.2f, 0.5f);
    u.hold(u.grip(u.b), to);
    CHECK_FALSE(u.canvas().copying());
    CHECK(u.canvas().lifted(u.pp().nodeOf(u.b)));
    u.d.keyDown(key::kLCtrl, mod::kCtrl);
    CHECK(u.canvas().copying());
    CHECK_FALSE(u.canvas().lifted(u.pp().nodeOf(u.b)));
    u.d.step();
    u.d.keyUp(key::kLCtrl);
    CHECK_FALSE(u.canvas().copying());
    CHECK(u.canvas().lifted(u.pp().nodeOf(u.b)));
    u.drop(to);
    CHECK(u.path(u.keys) == Ids{u.synth, u.b, u.a, u.c});
    u.rest();
    u.settled();
  }
  SUBCASE("a click with Ctrl still picks it") {
    u.d.click(u.grip(u.a));
    u.d.click(u.grip(u.b), mod::kCtrl);
    CHECK(u.view().selectedDevices().size() == 2);
    CHECK(u.history() == h);
  }
}

TEST_CASE("islands drags (IS.7a): a track by its island's name: into a group, out of it, to another place in the order; the master and a mixer stay") {
  Drags u;
  u.all();
  REQUIRE(u.tracks() == Names{"Synths", "Bass", "Drums"});
  REQUIRE(u.tracks(u.synths) == Names{"Keys", "Pads"});
  const size_t h = u.history();
  const auto half = [&](doc::TrackId t, bool under) {  // over a track's island, off its middle
    const IslandRect& r = u.pp().islands[u.pp().bandOf(t)].outline.bounds;
    return u.dev({0.5f * (r.x0 + r.x1), under ? r.y1 - 6.0f : r.y0 + 6.0f});
  };
  const auto bar = [&](doc::TrackId t, bool under) {  // the mark along that island's edge, as drawn
    const IslandRect& r = u.pp().islands[u.pp().bandOf(t)].outline.outerBounds;
    const IRect cv = u.canvas().rect();
    const Vec2 p = u.dev({r.x0 + 0.9f * (r.x1 - r.x0), under ? r.y1 : r.y0});
    const auto image = u.d.render();
    REQUIRE(image.ok());
    const Rgba c = u.d.resources().theme->circuit.selected;
    const float y = std::clamp(p.y + (under ? 1.5f : -1.5f), static_cast<float>(cv.y) + 1.0f, static_cast<float>(cv.bottom()) - 2.0f);
    const uint8_t* q = image->pixel(static_cast<uint32_t>(p.x), static_cast<uint32_t>(y));
    return std::abs(q[0] - static_cast<int>(redOf(c))) < 12 && std::abs(q[1] - static_cast<int>(greenOf(c))) < 12 && std::abs(q[2] - static_cast<int>(blueOf(c))) < 12;
  };
  SUBCASE("into the group, after its last track") {
    const Vec2 from = u.name(u.bass), to = half(u.pads, true);
    CHECK(u.cursor(from) == Cursor::Move);
    u.hold(from, to);
    CHECK(u.canvas().drag() == Drag::MoveTrack);
    CHECK(u.canvas().bandCarried(u.pp().bandOf(u.bass)));
    CHECK_FALSE(u.canvas().bandCarried(u.pp().bandOf(u.drums)));
    CHECK(u.lit() == "Synths");
    CHECK(bar(u.pads, true));
    CHECK_FALSE(bar(u.pads, false));
    u.drop(to);
    CHECK(u.tracks() == Names{"Synths", "Drums"});
    CHECK(u.tracks(u.synths) == Names{"Keys", "Pads", "Bass"});
  }
  SUBCASE("out of it, onto the master's ground") {
    const Vec2 to = u.water(true);
    u.hold(u.name(u.keys), to);
    CHECK(u.lit() == "Master");
    u.drop(to);
    CHECK(u.tracks(u.synths) == Names{"Pads"});
    CHECK(u.tracks().size() == 4);
  }
  SUBCASE("before another one") {
    const Vec2 to = half(u.bass, false);
    u.hold(u.name(u.drums), to);
    CHECK(u.canvas().islandDrop().before == u.bass);
    u.drop(to);
    CHECK(u.tracks() == Names{"Synths", "Drums", "Bass"});
  }
  SUBCASE("before one at the upper edge of the canvas: over that there was no view of it, so the picture goes there") {
    const IRect cv = u.canvas().rect();
    View v = u.canvas().view();
    const IslandRect top = u.pp().islands[u.pp().bandOf(u.bass)].outline.bounds;
    v.y = top.y0;
    u.canvas().setView(v);
    u.d.step();
    const Vec2 to = half(u.bass, false);
    REQUIRE(cv.contains(u.name(u.drums)));
    u.hold(u.name(u.drums), to);
    REQUIRE(u.canvas().islandDrop().before == u.bass);
    CHECK(bar(u.bass, false));  // (at the canvas's edge)
    u.drop(to);
    u.rest();
    CHECK(u.tracks() == Names{"Synths", "Drums", "Bass"});
    const auto seen = [&](doc::TrackId t) {
      const IslandRect& r = u.pp().islands[u.pp().bandOf(t)].outline.bounds;
      return std::pair{u.dev({r.x0, r.y0}), u.dev({r.x1, r.y1})};
    };
    const auto [a, b] = seen(u.drums);
    CHECK(cv.contains(a));
    CHECK(cv.contains({b.x - 1.0f, b.y - 1.0f}));
    CHECK(seen(u.bass).first.y > static_cast<float>(cv.y) + 20.0f);  // (what stands beside it was held at the edge, and it out of view)
  }
  SUBCASE("a group with its tracks") {
    const Vec2 to = half(u.drums, true);
    u.hold(u.name(u.synths), to);
    CHECK(u.canvas().bandCarried(u.pp().bandOf(u.keys)));
    u.drop(to);
    CHECK(u.tracks() == Names{"Bass", "Drums", "Synths"});
    CHECK(u.tracks(u.synths) == Names{"Keys", "Pads"});
  }
  SUBCASE("where it stands: back, no edit") {
    const Vec2 to = half(u.pads, false);
    u.hold(u.name(u.keys), to);
    CHECK(u.lit() == "");
    u.drop(to);
    CHECK(u.canvas().settling());
    u.rest();
    CHECK(u.history() == h);
    u.settled();
    return;
  }
  SUBCASE("the master, a mixer: no drag") {
    const Node& mx = u.pp().nodes[u.pp().bands[u.pp().bandOf(u.keys)].mixer];
    for (const Vec2 from : {u.name(u.pp().bands[u.pp().master].track), u.dev({mx.x + 0.5f * mx.w, mx.y + 3.0f})}) {
      CHECK(u.cursor(from) == Cursor::Arrow);
      u.hold(from, {from.x + 60.0f, from.y + 40.0f});
      CHECK(u.canvas().draggedNodes().empty());
      u.drop({from.x + 60.0f, from.y + 40.0f});
    }
    CHECK(u.history() == h);
    return;
  }
  CHECK(u.history() == h + 1);
  u.rest();
  u.settled();
  u.d.press("Ctrl+Z");
  u.rest();
  CHECK(u.tracks() == Names{"Synths", "Bass", "Drums"});
  CHECK(u.tracks(u.synths) == Names{"Keys", "Pads"});
  u.settled();
}

TEST_CASE("islands drags (IS.7a): the inside of a Math module is no island: a block moves about in it, goes in and comes out, and is copied there") {
  Drags u;
  doc::IdSource local;
  doc::MathRoles roles;
  const doc::DeviceId m = u.run(doc::ops::pasteBlocks(u.now(), u.ctx.store().ids(), u.keys, doc::mathBlocks(local, {}, &roles))).devices.at(roles.group.value - 1);
  (void)u.run(doc::ops::setMathEquation(u.now(), u.ctx.store().ids(), m, "A * (1 - B) + sin(C)"));
  u.d.step();
  REQUIRE(u.view().goToLevel(ProjectPatchView::Level{ProjectPatchView::Level::Kind::Area, m.value}));
  u.rest();
  const auto kids = [&] { return u.node(m).areaKids; };
  const auto members = [&] { return doc::groupMembers(u.of(u.keys).devices, m).size(); };
  const auto room = [&] {  // in the area, on nothing
    const Node& o = u.node(m);
    for (float fy = 0.95f; fy > 0.05f; fy -= 0.05f)
      for (float fx = 0.05f; fx < 0.95f; fx += 0.05f) {
        const Vec2 q = u.dev({o.areaX + o.areaW * fx, o.areaY + o.areaH * fy});
        if (u.canvas().rect().contains(q) && u.canvas().nodeAt(q) == u.pp().nodeOf(m) && u.canvas().areaAt(u.canvas().toWorld(q)) == u.pp().nodeOf(m) && u.canvas().edgeAt(q) == kNone) return q;
      }
    const Node& at = u.node(m);
    FAIL("no room in the area: it shows at " << at.areaScale * u.canvas().view().zoom);
    return Vec2{};
  };
  REQUIRE(kids().size() == 4);
  const doc::DeviceId inner = u.pp().nodes[kids().at(0)].device;
  const size_t h = u.history(), before = members();
  const Vec2 from = u.at(inner);
  REQUIRE(u.canvas().nodeAt(from) == u.pp().nodeOf(inner));
  SUBCASE("about in it") {
    const Node was = u.node(inner);
    Vec2 to = from;
    u.hold(from, {from.x + 12.0f, from.y + 12.0f});
    for (int i = 0; i < 64 && (to.x == from.x || u.canvas().seriesDrop().valid() || u.canvas().areaAt(u.canvas().toWorld(to)) != u.pp().nodeOf(m)); ++i) {  // (near a cable it would go into it)
      to = {from.x + 14.0f * static_cast<float>(i % 8 + 1), from.y + 14.0f * static_cast<float>(i / 8 + 1)};
      u.d.move(to);
    }
    REQUIRE_FALSE(u.canvas().seriesDrop().valid());
    CHECK(u.lit() == "");
    u.drop(to);
    u.rest();
    CHECK(u.in(inner) == m);
    CHECK(members() == before);
    CHECK(u.history() == h);
    CHECK((std::fabs(u.node(inner).x - was.x) > 1.0f || std::fabs(u.node(inner).y - was.y) > 1.0f));
  }
  SUBCASE("a copy in it") {
    const Vec2 to = room();
    u.hold(from, to, mod::kCtrl);
    REQUIRE(u.canvas().copying());
    CHECK(u.canvas().islandDrop().group == m);
    u.drop(to, mod::kCtrl);
    u.rest();
    CHECK(u.history() == h + 1);
    CHECK(kids().size() == 5);
    u.d.press("Ctrl+Z");
    u.rest();
    CHECK(kids().size() == 4);
  }
  SUBCASE("out of it, and in again") {
    const auto under = [&] { return u.dev({u.node(m).x + 0.5f * u.node(m).w, u.node(m).y + u.node(m).h + 14.0f}); };  // Keys' ground
    for (int i = 0; i < 20 && !u.canvas().rect().contains(under()); ++i) {
      const IRect cv = u.canvas().rect();
      u.d.wheel({static_cast<float>(cv.x) + 0.5f * static_cast<float>(cv.w), static_cast<float>(cv.y) + 4.0f}, -1.0f, 0.0f, mod::kCtrl);
      u.d.step();
    }
    u.rest();
    const Vec2 a = u.at(inner), to = under();
    REQUIRE(u.canvas().nodeAt(a) == u.pp().nodeOf(inner));
    REQUIRE(u.canvas().nodeAt(to) == kNone);
    u.hold(a, to);
    REQUIRE_FALSE(u.canvas().seriesDrop().valid());
    CHECK(u.lit() == "Keys");
    const Vec2 was = u.at(m, 0.0f, 0.0f);
    u.drop(to);
    CHECK(std::fabs(u.at(m, 0.0f, 0.0f).x - was.x) < 1.5f);
    CHECK(std::fabs(u.at(m, 0.0f, 0.0f).y - was.y) < 1.5f);
    u.rest();
    CHECK(u.seen(inner));
    CHECK_FALSE(u.in(inner).valid());
    CHECK(u.on(inner) == u.keys);
    CHECK(u.history() == h + 1);
    CHECK(kids().size() == 3);
    u.settled();
    // (It stands over the module now, and the view went to show it: both in view again.)
    for (int i = 0; i < 12 && !(u.canvas().rect().contains(u.at(inner)) && u.canvas().rect().contains(u.at(m, 0.5f, 0.98f))); ++i) {
      u.d.wheel(u.at(inner), -1.0f, 0.0f, mod::kCtrl);
      u.d.step();
    }
    u.rest();
    const Vec2 b = u.at(inner), back = room();
    REQUIRE(u.canvas().nodeAt(b) == u.pp().nodeOf(inner));
    u.hold(b, back);
    CHECK(u.canvas().islandDrop().group == m);
    u.drop(back);
    u.rest();
    CHECK(u.in(inner) == m);
    CHECK(kids().size() == 4);
    CHECK(u.history() == h + 2);
  }
  u.settled();
}
