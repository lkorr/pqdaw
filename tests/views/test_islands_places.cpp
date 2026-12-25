// IS.7b: places by hand in the circuit as islands, by the window's own events, from a track framed by a click on its header in the
// arrangement (project_patch/island_places.cpp, island_drag.cpp, arrange_islands.cpp placeHands, island_live.cpp).
//   - a block, a mixer, one track or several let go on their own ground stay there: one undo step, which nothing compiles
//   - they stand so far from where the row (the island around the track) begins, whatever is wired or opened there; what comes to lie
//     on one moves it out of the way, and back when it is gone
//   - while something is held the lines around it are where the release has them
//   - Reset Layout; the file; the picture at an undo; a double click on a closed group

#include <filesystem>

#include "islands_drags.h"

using namespace islands_ui;

namespace {

struct Places : Drags {
  using Drags::Drags;
  graph::Point2 row(doc::TrackId t) const {  // where it begins
    const Node& s = pp().nodes[pp().bands[pp().bandOf(t)].source];
    return {s.x, outPortPoint(s, 0).y};
  }
  graph::Point2 from(const Node& n) const {
    const graph::Point2 r = row(pp().bands[n.band].track);
    return {n.x - r.x, n.y - r.y};
  }
  graph::Point2 place(doc::DeviceId id) const { return from(node(id)); }
  const Node& mixer(doc::TrackId t) const { return pp().nodes[pp().bands[pp().bandOf(t)].mixer]; }
  graph::Point2 origin(doc::TrackId t) const {  // of its island, in the one around it
    const uint32_t i = pp().bandOf(t), in = pp().regions[i].parent != kNone ? pp().regions[i].parent : pp().master;
    return {pp().islands[i].x - pp().islands[in].x, pp().islands[i].y - pp().islands[in].y};
  }
  Vec2 by(float x, float y) const { return {x * canvas().deviceScale(), y * canvas().deviceScale()}; }
  void carry(Vec2 at, float dx, float dy, Mods m = mod::kNone) {  // world units; let go there
    const Vec2 way = by(dx, dy);
    take(at, {at.x + way.x, at.y + way.y}, m);
  }
  const doc::LayoutPlaces* kept() const { return now().circuitPlaces ? &now().circuitPlaces->of(doc::CircuitLayout::Islands) : nullptr; }
  size_t moved() const { return kept() != nullptr ? kept()->places.size() : 0; }
  // Off the buttons of a track's node.
  Vec2 clipNode(doc::TrackId t) {
    const uint32_t s = pp().bands[pp().bandOf(t)].source;
    const Node& n = pp().nodes[s];
    for (const float fy : {0.5f, 0.7f, 0.3f, 0.9f})
      for (const float fx : {0.5f, 0.3f, 0.7f})
        if (const Vec2 p = dev({n.x + fx * n.w, n.y + fy * n.h}); canvas().rect().contains(p) && canvas().nodeAt(p) == s && cursor(p) == Cursor::Move) return p;
    FAIL("no hold on the track's node");
    return {};
  }
  // Nothing of the song lies on anything else: blocks and mixers of a track, an opened group as its island; islands side by side.
  std::string clear() const {
    std::vector<std::pair<uint32_t, IslandRect>> all;
    const auto outline = [&](uint32_t n) -> const IslandOutline* {
      for (uint32_t r = static_cast<uint32_t>(pp().bands.size()); r < pp().regions.size(); ++r)
        if (pp().regions[r].node == n) return &pp().islands[r].outline;
      return nullptr;
    };
    for (uint32_t i = 0; i < pp().nodes.size(); ++i) {
      const Node& n = pp().nodes[i];
      if (n.capsule != kNone || n.folded || (n.kind != NodeKind::Device && n.kind != NodeKind::Mixer && n.kind != NodeKind::Track)) continue;
      IslandRect r{n.x, n.y, n.x + n.w, n.y + n.h, 0.0f};
      if (n.group && n.groupOpen)
        if (const IslandOutline* o = outline(i)) r = o->bounds;
      all.push_back({i, r});
    }
    const auto on = [](const IslandRect& p, const IslandRect& q) { return p.x0 < q.x1 - 0.5f && q.x0 < p.x1 - 0.5f && p.y0 < q.y1 - 0.5f && q.y0 < p.y1 - 0.5f; };
    for (size_t i = 0; i < all.size(); ++i)
      for (size_t k = i + 1; k < all.size(); ++k)
        if (on(all[i].second, all[k].second)) return pp().nodes[all[i].first].title + " on " + pp().nodes[all[k].first].title;
    for (uint32_t i = 0; i < pp().bands.size(); ++i)
      for (uint32_t k = i + 1; k < pp().bands.size(); ++k)
        if (i != pp().master && k != pp().master && pp().regions[i].parent == pp().regions[k].parent && on(pp().islands[i].outline.bounds, pp().islands[k].outline.bounds))
          return pp().islands[i].name + " on " + pp().islands[k].name;
    return {};
  }
  bool around(const IslandOutline& o, graph::Point2 at, float w, float h) const {  // all of a rect in the line
    return o.contains({at.x, at.y}) && o.contains({at.x + w, at.y}) && o.contains({at.x, at.y + h}) && o.contains({at.x + w, at.y + h});
  }
  const IslandOutline& now(uint32_t region) const { return canvas().islandNow(region).outline; }  // as drawn
  using Ui::now;
};

bool near(graph::Point2 a, graph::Point2 b, float eps = 1.0f) { return std::fabs(a.x - b.x) <= eps && std::fabs(a.y - b.y) <= eps; }
bool same(const IslandRect& a, const IslandRect& b, float eps) {
  return std::fabs(a.x0 - b.x0) <= eps && std::fabs(a.y0 - b.y0) <= eps && std::fabs(a.x1 - b.x1) <= eps && std::fabs(a.y1 - b.y1) <= eps;
}

}  // namespace

TEST_CASE("islands places (IS.7b): a block let go on its track's ground stays there: one undo step, back with it, there again with redo") {
  Places u;
  REQUIRE(u.frames(track(u.keys)));
  const size_t h = u.history();
  const Ids path = u.path(u.keys);
  const graph::Point2 was = u.place(u.b), other = u.place(u.a), mix = u.from(u.mixer(u.keys));
  const uint32_t keys = u.pp().bandOf(u.keys);
  const float dy = u.pp().islands[keys].outline.bounds.y1 - u.node(u.b).y + 40.0f;  // under the line
  const Vec2 from = u.grip(u.b), d = u.by(24.0f, dy);
  u.hold(from, {from.x + d.x, from.y + d.y});
  CHECK(u.lit() == "");
  CHECK(u.canvas().heldOnGround());
  u.lifted(1, d);
  // The line goes round it as it is held; the release has the same.
  const graph::Point2 off = u.canvas().nodeDragOffset();
  const Node& n = u.node(u.b);
  CHECK(u.around(u.now(keys), {n.x + off.x, n.y + off.y}, n.w, n.h));
  CHECK_FALSE(u.around(u.pp().islands[keys].outline, {n.x + off.x, n.y + off.y}, n.w, n.h));
  const IslandRect held = u.now(keys).bounds;
  const graph::Point2 row = u.row(u.keys);
  const Vec2 still = u.at(u.a, 0.0f, 0.0f), let = u.at(u.b, 0.0f, 0.0f);
  const float px = u.canvas().deviceScale();
  u.drop({from.x + d.x, from.y + d.y});
  // The picture stands (all of the track is still in view), the block is where it was let go.
  CHECK(near({u.at(u.a, 0.0f, 0.0f).x, u.at(u.a, 0.0f, 0.0f).y}, {still.x, still.y}));
  CHECK(near({u.at(u.b, 0.0f, 0.0f).x, u.at(u.b, 0.0f, 0.0f).y}, {let.x + d.x, let.y + d.y}, 1.5f));
  u.rest();
  CHECK(u.canvas().deviceScale() == px);
  CHECK(near({u.at(u.b, 0.0f, 0.0f).x, u.at(u.b, 0.0f, 0.0f).y}, {let.x + d.x, let.y + d.y}, 1.5f));
  CHECK(u.history() == h + 1);
  CHECK(u.path(u.keys) == path);
  CHECK(near(u.place(u.b), {was.x + 24.0f, was.y + dy}));
  CHECK(near(u.place(u.a), other));
  CHECK(near(u.from(u.mixer(u.keys)), mix));
  const graph::Point2 moved = u.row(u.keys);
  const IslandRect is = u.pp().islands[u.pp().bandOf(u.keys)].outline.bounds;
  CHECK(same({held.x0 - row.x, held.y0 - row.y, held.x1 - row.x, held.y1 - row.y}, {is.x0 - moved.x, is.y0 - moved.y, is.x1 - moved.x, is.y1 - moved.y}, 2.0f));
  CHECK(u.clear() == "");
  u.settled();
  // At rest nothing runs (its two cables swing a while).
  u.d.advance(3.0);
  const uint64_t drawn = u.d.framesDrawn();
  u.d.advance(1.0);
  CHECK(u.d.framesDrawn() == drawn);
  const graph::Point2 put = u.place(u.b);
  u.d.press("Ctrl+Z");
  u.rest();
  CHECK(u.history() == h);
  CHECK(u.place(u.b) == was);
  CHECK(u.moved() == 0);
  u.d.press("Ctrl+Y");
  u.rest();
  CHECK(u.place(u.b) == put);
}

TEST_CASE("islands places (IS.7b): in the water around its track a block takes the line out to it; several go together") {
  Places u;
  u.all();
  const size_t h = u.history();
  const graph::Point2 a = u.place(u.a), b = u.place(u.b);
  u.d.click(u.grip(u.a), mod::kShift);
  u.d.click(u.grip(u.b), mod::kShift);
  const Vec2 from = u.grip(u.b);
  const float dy = u.pp().islands[u.pp().bandOf(u.keys)].outline.outerBounds.y0 - u.node(u.b).y - 60.0f;
  const Vec2 d = u.by(0.0f, dy);
  u.hold(from, {from.x + d.x, from.y + d.y});
  CHECK(u.lit() == "");
  CHECK(u.canvas().heldOnGround());
  u.drop({from.x + d.x, from.y + d.y});
  u.rest();
  CHECK(u.history() == h + 1);
  CHECK(u.moved() == 2);
  CHECK(near(u.place(u.a), {a.x, a.y + dy}, 2.0f));
  CHECK(near(u.place(u.b), {b.x, b.y + dy}, 2.0f));
  CHECK(u.clear() == "");
  u.settled();
}

TEST_CASE("islands places (IS.7b): a mixer stays where it is put on its island, and goes back from another one") {
  Places u;
  const size_t h = u.history();
  const graph::Point2 was = u.from(u.mixer(u.keys));
  const auto grip = [&] { return u.dev({u.mixer(u.keys).x + 0.5f * u.mixer(u.keys).w, u.mixer(u.keys).y + 3.0f}); };
  CHECK(u.cursor(grip()) == Cursor::Move);
  u.hold(grip(), {grip().x + u.by(80.0f, 0.0f).x, grip().y + u.by(0.0f, 120.0f).y});
  CHECK(u.canvas().drag() == Drag::MoveMixer);
  CHECK(u.canvas().heldOnGround());
  u.d.press("Escape");
  u.rest();
  CHECK(u.history() == h);
  u.drop(grip());
  const Vec2 still = u.at(u.a, 0.0f, 0.0f), let = grip(), off = u.by(80.0f, 120.0f);
  u.carry(grip(), 80.0f, 120.0f);
  CHECK(near({u.at(u.a, 0.0f, 0.0f).x, u.at(u.a, 0.0f, 0.0f).y}, {still.x, still.y}));
  CHECK(near({grip().x, grip().y}, {let.x + off.x, let.y + off.y}, 1.5f));
  CHECK(u.history() == h + 1);
  CHECK(near(u.from(u.mixer(u.keys)), {was.x + 80.0f, was.y + 120.0f}));
  CHECK(u.clear() == "");
  u.settled();
  const graph::Point2 put = u.from(u.mixer(u.keys));
  u.all();
  u.take(grip(), u.ground(u.bass));
  CHECK(u.history() == h + 1);
  CHECK(u.from(u.mixer(u.keys)) == put);
  u.settled();
}

TEST_CASE("islands places (IS.7b): a track by its node: about on its own ground, its island goes there and the lines around follow; its buttons are buttons") {
  Places u;
  REQUIRE(u.frames(track(u.keys)));
  const size_t h = u.history();
  const graph::Point2 was = u.origin(u.keys);
  const uint32_t keys = u.pp().bandOf(u.keys), synths = u.pp().bandOf(u.synths);
  const Vec2 from = u.clipNode(u.keys), d = u.by(-60.0f, -90.0f);
  u.hold(from, {from.x + d.x, from.y + d.y});
  CHECK(u.canvas().drag() == Drag::MoveTrack);
  CHECK(u.canvas().bandCarried(keys));
  CHECK_FALSE(u.canvas().bandCarried(synths));
  CHECK(u.lit() == "");
  CHECK(u.canvas().heldOnGround());
  const graph::Point2 off = u.canvas().nodeDragOffset();
  const IslandRect& k = u.pp().islands[keys].outline.bounds;
  CHECK(u.now(synths).bounds.y0 < k.y0 + off.y);
  CHECK(u.now(synths).bounds.x0 < k.x0 + off.x);
  u.drop({from.x + d.x, from.y + d.y});
  u.rest();
  CHECK(u.history() == h + 1);
  CHECK(u.tracks(u.synths) == Names{"Keys", "Pads"});
  CHECK(near(u.origin(u.keys), {was.x - 60.0f, was.y - 90.0f}, 1.5f));
  CHECK(u.clear() == "");
  u.settled();
  // Wide away, over the island beside it: what is there makes room.
  u.d.press("Ctrl+Z");
  u.rest();
  CHECK(u.origin(u.keys) == was);
}

TEST_CASE("islands places (IS.7b): a track too small to aim into is taken hold of anywhere: a drag moves it, a click goes one layer towards it (NV.1), a double click goes in") {
  Places u;
  u.all();
  const auto high = [&] { return u.pp().nodes[u.pp().bands[u.pp().bandOf(u.keys)].source].h * u.canvas().deviceScale(); };
  REQUIRE(high() > 6.0f);
  for (int i = 0; i < 14; ++i) u.run(doc::ops::createTrack(u.now(), u.ctx.store().ids(), doc::TrackKind::Midi, u.drums, "More"));  // a big song
  u.rest();
  u.all();
  REQUIRE(high() < 6.0f);
  const size_t h = u.history();
  const Node& k = u.mixer(u.keys);
  const Vec2 points[] = {u.grip(u.b), u.at(u.synth), u.dev({k.x + 0.5f * k.w, k.y + 0.5f * k.h}), u.clipNode(u.keys), u.dev({u.pp().islands[u.pp().bandOf(u.keys)].outline.bounds.x0 + 14.0f, u.row(u.keys).y})};
  for (const Vec2 p : points) CHECK(u.cursor(p) == Cursor::Move);
  const graph::Point2 was = u.origin(u.keys), block = u.place(u.b);
  const Vec2 d = u.by(-40.0f, -150.0f);
  u.hold(points[0], {points[0].x + d.x, points[0].y + d.y});
  CHECK(u.canvas().drag() == Drag::MoveTrack);
  CHECK(u.canvas().bandCarried(u.pp().bandOf(u.keys)));
  u.drop({points[0].x + d.x, points[0].y + d.y});
  u.rest();
  CHECK(u.history() == h + 1);
  CHECK(near(u.origin(u.keys), {was.x - 40.0f, was.y - 150.0f}, 0.5f / u.canvas().deviceScale()));
  CHECK(near(u.place(u.b), block));
  CHECK(u.path(u.keys) == Ids{u.synth, u.a, u.b, u.c});
  u.d.press("Ctrl+Z");
  u.rest();
  u.d.click(u.grip(u.b));
  u.d.step();
  CHECK(u.ctx.selectedTrack() == u.synths);
  CHECK(u.where() == "Master > Synths");
  CHECK(u.view().selectedDevices().empty());
  u.rest();
  u.all();
  u.d.doubleClick(u.grip(u.b));
  u.rest();
  CHECK(u.frames(track(u.keys)));
  CHECK(u.history() == h);
}

TEST_CASE("islands places (IS.7b): several selected tracks go together, about on the master's ground and into a group") {
  Places u(&Ui::bass);
  u.header(u.drums, mod::kShift);
  u.rest();
  REQUIRE(u.view().selectedTracks().size() == 2);
  u.click(u.bar("step0"));  // the whole song
  u.rest();
  REQUIRE(u.view().selectedTracks().size() == 2);
  const size_t h = u.history();
  const graph::Point2 bass = u.origin(u.bass), drums = u.origin(u.drums);
  SUBCASE("onto the master's ground") {
    const Vec2 from = u.name(u.bass), d = u.by(500.0f, 140.0f), node = u.clipNode(u.bass);
    u.hold(from, {from.x + d.x, from.y + d.y});
    CHECK(u.canvas().bandCarried(u.pp().bandOf(u.bass)));
    CHECK(u.canvas().bandCarried(u.pp().bandOf(u.drums)));
    CHECK(u.canvas().heldOnGround());
    u.drop({from.x + d.x, from.y + d.y});
    CHECK(near({u.clipNode(u.bass).x, u.clipNode(u.bass).y}, {node.x + d.x, node.y + d.y}, 1.5f));  // (where it was let go; all is in view)
    u.rest();
    CHECK(u.moved() == 2);
    CHECK(near(u.origin(u.bass), {bass.x + 500.0f, bass.y + 140.0f}, 2.0f));
    CHECK(near(u.origin(u.drums), {drums.x + 500.0f, drums.y + 140.0f}, 2.0f));
    CHECK(u.tracks() == Names{"Synths", "Bass", "Drums"});
  }
  SUBCASE("into the group, in their order") {
    const IslandRect& r = u.pp().islands[u.pp().bandOf(u.pads)].outline.bounds;
    const Vec2 to = u.dev({0.5f * (r.x0 + r.x1), r.y1 - 6.0f});
    u.hold(u.name(u.drums), to);
    CHECK(u.lit() == "Synths");
    u.drop(to);
    u.rest();
    CHECK(u.tracks() == Names{"Synths"});
    CHECK(u.tracks(u.synths) == Names{"Keys", "Pads", "Bass", "Drums"});
  }
  CHECK(u.history() == h + 1);
  CHECK(u.clear() == "");
  u.settled();
  u.d.press("Ctrl+Z");
  u.rest();
  CHECK(u.tracks() == Names{"Synths", "Bass", "Drums"});
  CHECK(u.origin(u.bass) == bass);
}

TEST_CASE("islands places (IS.7b): a track dropped on the ground of another group, or out onto the master's, stands where it was let go") {
  Places u(&Ui::bass);
  u.all();
  const size_t h = u.history();
  SUBCASE("into a group") {
    const uint32_t g = u.pp().bandOf(u.synths);
    const IslandOutline& o = u.pp().islands[g].outline;
    Vec2 to{};  // its own ground, on none of its tracks
    for (float y = o.bounds.y0 + 4.0f; y < o.bounds.y1 && !(to.x > 0.0f); y += 6.0f)
      for (float x = o.bounds.x0 + 10.0f; x < o.bounds.x1 && !(to.x > 0.0f); x += 12.0f) {
        const Vec2 p = u.dev({x, y});
        if (o.contains({x, y}) && u.canvas().bandAt(p) == g && u.canvas().nodeAt(p) == kNone && u.canvas().rect().contains(p)) to = p;
      }
    REQUIRE(to.x > 0.0f);
    const Vec2 from = u.name(u.bass);
    const float k = u.canvas().deviceScale();
    const graph::Point2 at{u.pp().islands[u.pp().bandOf(u.bass)].x + (to.x - from.x) / k - u.pp().islands[g].x, u.pp().islands[u.pp().bandOf(u.bass)].y + (to.y - from.y) / k - u.pp().islands[g].y};
    const graph::Point2 keys = u.origin(u.keys), pads = u.origin(u.pads);
    u.hold(from, to);
    CHECK(u.lit() == "Synths");
    CHECK(u.canvas().islandDrop().beside == kNone);
    u.drop(to);
    u.rest();
    CHECK(u.tracks(u.synths).size() == 3);
    // There, or the short way (along one axis) off the tracks it would lie on; those stand.
    const graph::Point2 is = u.origin(u.bass);
    CHECK((std::fabs(is.x - at.x) < 2.0f || std::fabs(is.y - at.y) < 2.0f));
    CHECK(near(u.origin(u.keys), keys));
    CHECK(near(u.origin(u.pads), pads));
    CHECK(u.moved() == 1);
  }
  SUBCASE("out of one") {
    const Vec2 from = u.name(u.keys), to = u.water(true);
    const float k = u.canvas().deviceScale();
    const uint32_t m = u.pp().master, b = u.pp().bandOf(u.keys);
    const graph::Point2 at{u.pp().islands[b].x + (to.x - from.x) / k - u.pp().islands[m].x, u.pp().islands[b].y + (to.y - from.y) / k - u.pp().islands[m].y};
    u.hold(from, to);
    CHECK(u.lit() == "Master");
    u.drop(to);
    u.rest();
    CHECK(u.tracks(u.synths) == Names{"Pads"});
    const graph::Point2 is = u.origin(u.keys);
    CHECK((std::fabs(is.x - at.x) < 2.0f || std::fabs(is.y - at.y) < 2.0f));
  }
  CHECK(u.history() == h + 1);
  CHECK(u.clear() == "");
  u.settled();
}

TEST_CASE("islands places (IS.7b): a track let go half on others goes the short way off them itself; nothing else moves for it") {
  Places u(&Ui::bass);
  u.all();
  const graph::Point2 synths = u.origin(u.synths), drums = u.origin(u.drums), bass = u.origin(u.bass);
  const auto box = [&](doc::TrackId t) { return u.pp().islands[u.pp().bandOf(t)].outline.outerBounds; };
  const uint32_t b = u.pp().bandOf(u.bass);
  // Its name just under the group's outermost line: its own lines are over that.
  const float y = box(u.synths).y1 + 6.0f - u.pp().islands[b].nameY, x = 0.5f * (box(u.synths).x0 + box(u.synths).x1) - u.pp().islands[b].nameX;
  const Vec2 from = u.name(u.bass), d = u.by(x, y);
  REQUIRE(box(u.bass).y0 + y < box(u.synths).y1);
  u.hold(from, {from.x + d.x, from.y + d.y});
  CHECK(u.canvas().heldOnGround());
  const Vec2 still = u.name(u.synths);
  u.drop({from.x + d.x, from.y + d.y});
  CHECK(near({u.name(u.synths).x, u.name(u.synths).y}, {still.x, still.y}, 1.5f));  // (nor the picture)
  CHECK(u.canvas().settling());
  u.rest();
  CHECK(near(u.origin(u.synths), synths));
  CHECK(near(u.origin(u.drums), drums));
  CHECK(u.origin(u.bass).x == doctest::Approx(bass.x + x).epsilon(0.01));
  CHECK(u.origin(u.bass).y > bass.y + y);
  CHECK(u.clear() == "");
  u.settled();
}

TEST_CASE("islands places (IS.7b): what was put stands still while the row is wired; an opened group moves it out of the way, and closed it is back") {
  Places u;
  const float dy = u.pp().islands[u.pp().bandOf(u.keys)].outline.bounds.y1 - u.node(u.b).y + 30.0f;
  u.carry(u.grip(u.b), 0.0f, dy);
  const graph::Point2 put = u.place(u.b);
  REQUIRE(u.moved() == 1);
  SUBCASE("a block goes before it in the row, and one from the row away") {
    u.run(doc::ops::addDevice(u.now(), u.ctx.store().ids(), u.keys, "atom:gain", doc::DeviceKind::AudioEffect, 1));
    u.d.step();
    CHECK(near(u.place(u.b), put));
    const std::vector<doc::DeviceId> gone{u.a};
    u.run(doc::ops::deleteDevices(u.now(), gone));
    u.d.step();
    CHECK(near(u.place(u.b), put));
  }
  SUBCASE("a group opens over it") {
    u.view().setGroupOpen(u.synth, false);
    u.rest();
    const graph::Point2 shut = u.place(u.b);
    u.view().setGroupOpen(u.synth, true);
    u.rest();
    CHECK(u.clear() == "");
    u.view().setGroupOpen(u.synth, false);
    u.rest();
    CHECK(near(u.place(u.b), shut));
    CHECK(u.moved() == 1);
  }
  SUBCASE("into the path again by a drop on the cable: its place is the row's") {
    const Vec2 to = u.cable(u.synth, u.a);
    u.take(u.grip(u.b), to);
    CHECK(u.path(u.keys) == Ids{u.synth, u.b, u.a, u.c});
    CHECK(u.moved() == 0);
    u.d.press("Ctrl+Z");
    u.rest();
    CHECK(near(u.place(u.b), put));
  }
  CHECK(u.clear() == "");
  u.settled();
}

TEST_CASE("islands places (IS.7b): Reset Layout puts a track, or all of the song, back where the layout has them: one undo step") {
  Places u;
  const graph::Point2 b = u.place(u.b), bass = u.origin(u.bass), keys = u.origin(u.keys);
  const float dy = u.pp().islands[u.pp().bandOf(u.keys)].outline.bounds.y1 - u.node(u.b).y + 30.0f;
  u.carry(u.grip(u.b), 0.0f, dy);
  u.all();
  u.carry(u.name(u.bass), 700.0f, 60.0f);
  REQUIRE(u.moved() == 2);
  const graph::Point2 away = u.origin(u.bass);
  const size_t h = u.history();
  const auto menu = [&](Vec2 at, const char* what) {
    u.d.click(at, mod::kNone, PointerButton::Right);
    u.d.step();
    views::test::clickMenuItem(u.d, u.shell->overlay(), what);
    u.rest();
  };
  SUBCASE("a track's") {
    menu(u.ground(u.keys), "Reset Track Layout");
    CHECK(near(u.place(u.b), b));
    CHECK(near(u.origin(u.bass), away));
    CHECK(u.moved() == 1);
  }
  SUBCASE("all") {
    menu(u.ground(u.keys), "Reset Layout");
    CHECK(near(u.place(u.b), b));
    CHECK(near(u.origin(u.bass), bass));
    CHECK(near(u.origin(u.keys), keys));
    CHECK(u.moved() == 0);
  }
  CHECK(u.history() == h + 1);
  CHECK(u.clear() == "");
  u.d.press("Ctrl+Z");
  u.rest();
  CHECK(u.moved() == 2);
  CHECK(near(u.origin(u.bass), away));
  u.settled();
}

TEST_CASE("islands places (IS.7b): the file has them, with where the layout put the rest") {
  const std::string dir = (std::filesystem::temp_directory_path() / "pq_islands_places.pqd").string();
  std::vector<graph::Point2> was;
  const auto all = [](const Places& u) {
    std::vector<graph::Point2> out;
    for (const doc::TrackId t : {u.synths, u.keys, u.pads, u.bass, u.drums}) out.push_back(u.origin(t));
    out.push_back(u.place(u.b)), out.push_back(u.from(u.mixer(u.keys)));
    return out;
  };
  {
    Places u;
    u.carry(u.grip(u.b), 40.0f, u.pp().islands[u.pp().bandOf(u.keys)].outline.bounds.y1 - u.node(u.b).y + 30.0f);
    u.all();
    u.carry(u.name(u.drums), 640.0f, -80.0f);
    REQUIRE(u.moved() == 2);
    was = all(u);
    REQUIRE(u.ctx.saveProjectAs(dir).ok());
  }
  Places u;  // (the same ids)
  REQUIRE(u.ctx.openProject(dir).ok());
  u.d.step();
  u.rest();
  REQUIRE(u.view().shown());
  REQUIRE(u.moved() == 2);
  const std::vector<graph::Point2> is = all(u);
  for (size_t i = 0; i < was.size(); ++i) CHECK_MESSAGE(near(is[i], was[i]), i);
  CHECK_FALSE(u.ctx.dirty());
}

TEST_CASE("islands places (IS.7b): a double click on a closed group opens it and goes in, off its controls") {
  Places u;
  u.view().setGroupOpen(u.synth, false);
  u.rest();
  const size_t h = u.history();
  const Vec2 at = u.grip(u.synth);
  REQUIRE(u.cursor(at) == Cursor::Move);
  u.d.doubleClick(at);
  u.rest();
  CHECK(u.view().groupOpen(u.synth));
  CHECK(u.frames(group(u.synth)));
  CHECK(u.where().ends_with("Keys > " + doc::findDevice(u.now(), u.synth).device->name));
  CHECK(u.history() == h);
  // On its controls they are theirs; on the ground of the opened one it goes to it, as before.
  u.d.press("Escape");
  u.rest();
  CHECK(u.where().ends_with("Keys"));
  CHECK(u.view().groupOpen(u.synth));
}

TEST_CASE("islands places (IS.7b): the undo of a drop that took the picture along shows all of the level again, unless it was moved since") {
  Places u;
  REQUIRE(u.frames(track(u.keys)));
  const size_t h = u.history();
  const auto away = [&] {  // the view follows
    u.run(doc::ops::addDevice(u.now(), u.ctx.store().ids(), u.keys, "atom:gain", doc::DeviceKind::AudioEffect, 1));
    u.d.step();
    u.rest();
  };
  away();
  SUBCASE("left alone") {
    u.d.press("Ctrl+Z");
    u.rest();
    CHECK(u.history() == h);
    CHECK(u.frames(track(u.keys)));
  }
  SUBCASE("zoomed by hand since: the picture stands") {
    const IRect cv = u.canvas().rect();
    u.d.wheel({static_cast<float>(cv.x) + 0.3f * static_cast<float>(cv.w), static_cast<float>(cv.y) + 0.5f * static_cast<float>(cv.h)}, 2.0f, 0.0f, mod::kCtrl);
    u.rest();
    const double z = u.canvas().view().zoom;
    u.d.press("Ctrl+Z");
    u.rest();
    CHECK(u.canvas().view().zoom == doctest::Approx(z));
  }
}

TEST_CASE("islands places (IS.7b): a module dropped onto another track from a track that fills the view, and undone: all of the track is in view again") {
  Places u;
  REQUIRE(u.frames(track(u.keys)));
  const size_t h = u.history();
  const Vec2 to = u.ground(u.pads);
  REQUIRE(u.canvas().rect().contains(to));
  u.take(u.grip(u.b), to);
  REQUIRE(u.on(u.b) == u.pads);
  CHECK(u.seen(u.b));
  u.d.press("Ctrl+Z");
  u.rest();
  CHECK(u.history() == h);
  CHECK(u.on(u.b) == u.keys);
  CHECK(u.frames(track(u.keys)));
}
