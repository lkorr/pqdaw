// IS.16: in which way the islands of the circuit lie, by the window's own events: the row of the master and of a group (sum, effects,
// mixer) on the right unless the user takes it elsewhere, by a drag or by the menu; the project remembers it; the rest stays where it is.

#include <filesystem>

#include "islands_drags.h"

using namespace islands_ui;

namespace {

struct Sides : Drags {
  using Drags::Drags;
  const Node& sum(doc::TrackId t) const { return pp().nodes[pp().bands[pp().bandOf(t)].source]; }
  const Node& mixer(doc::TrackId t) const { return pp().nodes[pp().bands[pp().bandOf(t)].mixer]; }
  doc::TrackId master() const { return pp().bands[pp().master].track; }
  uint32_t around(uint32_t i) const { return i == pp().master ? kNone : pp().regions[i].parent != kNone ? pp().regions[i].parent : pp().master; }
  Vec2 middle(const Node& n) const { return dev({n.x + 0.5f * n.w, n.y + 0.5f * n.h}); }
  Vec2 frame(const Node& n) {  // a point of the mixer that is none of its controls
    for (float fx = 0.03f; fx < 1.0f; fx += 0.06f)
      for (const float fy : {0.03f, 0.97f, 0.5f})
        if (const Vec2 p = dev({n.x + fx * n.w, n.y + fy * n.h}); canvas().rect().contains(p) && canvas().nodeAt(p) == pp().bands[n.band].mixer && !canvas().pinAt(p).valid() && cursor(p) == Cursor::Move) return p;
    FAIL("no hold on the mixer");
    return {};
  }
  Vec2 by(float x, float y) const { return {x * canvas().deviceScale(), y * canvas().deviceScale()}; }
  void carry(Vec2 at, float dx, float dy) {  // world units; let go there
    const Vec2 way = by(dx, dy);
    take(at, {at.x + way.x, at.y + way.y});
  }
  // The row of `t` in the island it is the row of, and round those in it.
  IslandRect row(doc::TrackId t) const {
    IslandRect r{1e30f, 1e30f, -1e30f, -1e30f, 0.0f};
    for (const Node& n : pp().nodes)
      if (n.band == pp().bandOf(t) && n.capsule == kNone && !n.folded && n.kind != NodeKind::Output)
        r = {std::min(r.x0, n.x), std::min(r.y0, n.y), std::max(r.x1, n.x + n.w), std::max(r.y1, n.y + n.h), 0.0f};
    return r;
  }
  IslandRect named(doc::TrackId t) const {  // … and its name over it
    IslandRect r = row(t);
    const Island& is = pp().islands[pp().bandOf(t)];
    r.y0 = std::min(r.y0, is.nameY - is.nameSize);
    return r;
  }
  std::vector<uint32_t> in(doc::TrackId t) const {
    std::vector<uint32_t> v;
    for (uint32_t i = 0; i < pp().bands.size(); ++i)
      if (around(i) == pp().bandOf(t)) v.push_back(i);
    return v;
  }
  IslandRect block(doc::TrackId t) const {
    IslandRect r{1e30f, 1e30f, -1e30f, -1e30f, 0.0f};
    for (const uint32_t i : in(t)) {
      const IslandRect& o = pp().islands[i].outline.outerBounds;
      r = {std::min(r.x0, o.x0), std::min(r.y0, o.y0), std::max(r.x1, o.x1), std::max(r.y1, o.y1), 0.0f};
    }
    return r;
  }
  // Every island's place in the one around it, by track.
  using Homes = std::vector<std::pair<uint32_t, graph::Point2>>;
  Homes homes() const {
    Homes v;
    for (uint32_t i = 0; i < pp().bands.size(); ++i)
      if (i != pp().master) v.push_back({pp().bands[i].track.value, {pp().islands[i].x - pp().islands[around(i)].x, pp().islands[i].y - pp().islands[around(i)].y}});
    return v;
  }
  static size_t apart(const Homes& a, const Homes& b) {
    REQUIRE(a.size() == b.size());
    size_t n = 0;
    for (size_t i = 0; i < a.size(); ++i) n += std::hypot(a[i].second.x - b[i].second.x, a[i].second.y - b[i].second.y) > 1.0f ? 1 : 0;
    return n;
  }
  graph::Point2 rowFrom(doc::TrackId t) const {  // its row, in its island
    const Island& is = pp().islands[pp().bandOf(t)];
    return {sum(t).x - is.x, sum(t).y - is.y};
  }
  doc::RowSide side(doc::TrackId t) const { return doc::rowSide(now(), doc::CircuitLayout::Islands, t.value); }
  uint32_t shuffles() const { return now().circuitPlaces ? now().circuitPlaces->of(doc::CircuitLayout::Islands).shuffles : 0; }
  uint32_t arranged() const { return view().layoutCache().arranged; }
  // No island on another one beside it, or on the row it lies round.
  std::string clear() const {
    const auto on = [](const IslandRect& p, const IslandRect& q) { return p.x0 < q.x1 - 0.5f && q.x0 < p.x1 - 0.5f && p.y0 < q.y1 - 0.5f && q.y0 < p.y1 - 0.5f; };
    for (uint32_t i = 0; i < pp().bands.size(); ++i) {
      if (i == pp().master) continue;
      if (on(pp().islands[i].outline.outerBounds, row(pp().bands[around(i)].track))) return pp().islands[i].name + " on the row of " + pp().islands[around(i)].name;
      for (uint32_t j = 0; j < i; ++j)
        if (j != pp().master && around(j) == around(i) && on(pp().islands[i].outline.bounds, pp().islands[j].outline.bounds)) return pp().islands[i].name + " on " + pp().islands[j].name;
    }
    return {};
  }
  // A right click, then through the menus.
  void menu(Vec2 at, std::initializer_list<const char*> path) {
    d.click(at, mod::kNone, PointerButton::Right);
    d.step();
    pick(path);
  }
  void pick(std::initializer_list<const char*> path) {
    d.tree().layoutNow();
    auto* m = dynamic_cast<Menu*>(shell->overlay().top());
    REQUIRE(m != nullptr);
    for (const char* label : path) {
      int32_t at = -1;
      for (size_t i = 0; i < m->items().size() && at < 0; ++i)
        if (m->items()[i].label.starts_with(label)) at = static_cast<int32_t>(i);
      REQUIRE_MESSAGE(at >= 0, "no menu item " << label);
      REQUIRE(m->selectable(at));
      m->setHighlighted(at);
      if (label != *(path.end() - 1)) {
        m = m->openSubmenu();
        REQUIRE(m != nullptr);
        d.tree().layoutNow();
      }
    }
    CHECK(d.press("Return") == KeyResult::Widget);
    d.step();
    rest();
  }
  void order(const char* name) {
    click(bar("order"));
    pick({name});
  }
  void undo() {
    d.press("Ctrl+Z");
    rest();
  }
  void redo() {
    d.press("Ctrl+Y");
    rest();
  }
};

bool near(graph::Point2 a, graph::Point2 b, float eps = 1.0f) { return std::fabs(a.x - b.x) <= eps && std::fabs(a.y - b.y) <= eps; }

}  // namespace

TEST_CASE("islands sides (IS.16): unless it is put elsewhere the row of the master and of a group stands right of what is in it, inside the outline") {
  Sides u;
  u.all();
  for (const doc::TrackId t : {u.master(), u.synths}) {
    const IslandRect row = u.row(t);
    CHECK(u.side(t) == doc::RowSide::Right);
    for (const uint32_t b : u.in(t)) {
      const IslandRect& o = u.pp().islands[b].outline.outerBounds;
      CHECK_FALSE((o.x0 > row.x1 && o.y0 < row.y1 && o.y1 > row.y0));
    }
    const IslandOutline& line = u.pp().islands[u.pp().bandOf(t)].outline;
    CHECK(line.contains({row.x0, row.y0}));
    CHECK(line.contains({row.x1, row.y1}));
  }
  CHECK(u.clear() == "");
  // The Out stands outside, on that side.
  const Node& out = u.pp().nodes[u.pp().bands[u.pp().master].output];
  CHECK(out.x > u.pp().islands[u.pp().master].outline.bounds.x1);
  u.settled();
}

TEST_CASE("islands sides (IS.16): Mixer Side in the menu of the master and of a group: one undo step each; the rest stays, but for what is in the way") {
  Sides u;
  u.all();
  for (const bool master : {true, false}) {
    INFO(master);
    const doc::TrackId t = master ? u.master() : u.synths;
    const Sides::Homes was = u.homes();
    const graph::Point2 from = u.rowFrom(t);
    const size_t h = u.history();
    u.menu(u.name(t), {"Mixer Side", "Bottom"});
    CHECK(u.history() == h + 1);
    CHECK(u.side(t) == doc::RowSide::Bottom);
    CHECK(0.5f * (u.row(t).y0 + u.row(t).y1) > 0.5f * (u.block(t).y0 + u.block(t).y1));
    CHECK(u.apart(was, u.homes()) < was.size());
    CHECK(u.clear() == "");
    CHECK(u.frames(song()));
    u.menu(u.frame(u.mixer(t)), {"Mixer Side", "Top"});  // (its mixer's menu has it too)
    CHECK(u.side(t) == doc::RowSide::Top);
    CHECK(0.5f * (u.row(t).y0 + u.row(t).y1) < 0.5f * (u.block(t).y0 + u.block(t).y1));
    CHECK(u.clear() == "");
    u.menu(u.name(t), {"Mixer Side", "Right"});
    CHECK(u.side(t) == doc::RowSide::Right);
    CHECK(u.apart(was, u.homes()) == 0);
    CHECK(std::fabs(u.rowFrom(t).x - from.x) < 0.5f * (u.row(t).x1 - u.row(t).x0));  // (right of the rest again, at a free height)
    CHECK(u.clear() == "");
    for (int i = 0; i < 3; ++i) u.undo();
    CHECK(u.history() == h);
    CHECK(u.apart(was, u.homes()) == 0);
    CHECK(near(u.rowFrom(t), from));
  }
  // A track's has none.
  u.d.click(u.name(u.bass), mod::kNone, PointerButton::Right);
  u.d.step();
  const auto* m = dynamic_cast<const Menu*>(u.shell->overlay().top());
  REQUIRE(m != nullptr);
  CHECK(std::none_of(m->items().begin(), m->items().end(), [](const MenuItem& i) { return i.label == "Mixer Side"; }));
}

TEST_CASE("islands sides (IS.16): all of the song in view has the end of its cable in it, whichever side that is on") {
  Sides u;
  for (const doc::RowSide side : {doc::RowSide::Bottom, doc::RowSide::Top, doc::RowSide::Middle, doc::RowSide::Right}) {
    CAPTURE(static_cast<int>(side));
    REQUIRE(u.view().setMixerSide(u.master(), side));
    REQUIRE(u.view().goToLevel({}, false));
    u.rest();
    const IRect cv = u.canvas().rect();
    size_t ends = 0;
    for (const Node& n : u.pp().nodes) {
      if (n.kind != NodeKind::Output || n.band != u.pp().master) continue;
      ++ends;
      const Vec2 p = u.dev({n.x, n.y}), q = u.dev({n.x + n.w, n.y + n.h});
      CHECK(p.x >= static_cast<float>(cv.x));
      CHECK(p.y >= static_cast<float>(cv.y));
      CHECK(q.x <= static_cast<float>(cv.right()));
      CHECK(q.y <= static_cast<float>(cv.bottom()));
    }
    CHECK(ends == 1);
    CHECK_FALSE(u.view().animatingView());
  }
}

TEST_CASE("islands sides (IS.16): the master dragged to the bottom, by its name, its sum or its mixer: it stands where it was let go, and the project remembers it") {
  Sides u;
  u.all();
  const doc::TrackId t = u.master();
  const Sides::Homes was = u.homes();
  const graph::Point2 from = u.rowFrom(t);
  const size_t h = u.history();
  const IslandRect row = u.row(t), block = u.block(t);
  const float dx = 0.5f * (block.x0 + block.x1) - 0.5f * (row.x0 + row.x1), dy = block.y1 + 120.0f - u.named(t).y0;
  Vec2 hold{};
  SUBCASE("its name") { hold = u.name(t); }
  SUBCASE("its sum") { hold = u.middle(u.sum(t)); }
  SUBCASE("its mixer") { hold = u.frame(u.mixer(t)); }
  CHECK(u.cursor(hold) == Cursor::Move);
  const Vec2 way = u.by(dx, dy), to{hold.x + way.x, hold.y + way.y};
  u.hold(hold, to);
  CHECK(u.canvas().drag() == Drag::MoveRow);
  CHECK(u.canvas().heldOnGround());
  CHECK(u.canvas().cursorAt(to) == Cursor::Move);
  // All of the row is held, no island; the outline goes round it there, its name with it.
  size_t nodes = 0;
  for (uint32_t i = 0; i < u.view().scene().modelNode.size(); ++i) nodes += u.view().scene().modelNode[i] != kNone && u.pp().nodes[u.view().scene().modelNode[i]].band == u.pp().master ? 1 : 0;
  u.lifted(nodes, way);
  for (uint32_t b = 0; b < u.pp().bands.size(); ++b) CHECK_FALSE(u.canvas().bandCarried(b));
  const Island& live = u.canvas().islandNow(u.pp().master);
  CHECK(live.outline.contains({row.x0 + dx, row.y1 + dy}));
  CHECK(live.nameY == doctest::Approx(u.pp().islands[u.pp().master].nameY + dy).epsilon(0.02));
  CHECK(u.history() == h);
  u.drop(to);
  CHECK(u.canvas().drag() == Drag::None);
  u.rest();
  CHECK(u.history() == h + 1);
  CHECK(u.side(t) == doc::RowSide::Bottom);
  INFO("the row ", u.rowFrom(t).x, " ", u.rowFrom(t).y, ", let go at ", from.x + dx, " ", from.y + dy, ", ", row.y1 - row.y0, " high");
  CHECK(near(u.rowFrom(t), {from.x + dx, from.y + dy}, 0.35f * (row.y1 - row.y0)));  // (a little off what it only just touched)
  CHECK(u.apart(was, u.homes()) == 0);  // nothing was in its way
  CHECK(u.clear() == "");
  CHECK(u.frames(song()));
  u.settled();
  const graph::Point2 put = u.rowFrom(t);
  u.undo();
  CHECK(u.history() == h);
  CHECK(u.side(t) == doc::RowSide::Right);
  CHECK(u.rowFrom(t) == from);
  CHECK(u.apart(was, u.homes()) == 0);
  u.redo();
  CHECK(u.rowFrom(t) == put);
}

TEST_CASE("islands sides (IS.16): the master let go on others: they make room, the rest stands; the file has it") {
  const std::string dir = (std::filesystem::temp_directory_path() / "pq_islands_sides.pqd").string();
  Sides::Homes homes;
  graph::Point2 at;
  {
    Sides u;
    u.all();
    const doc::TrackId t = u.master();
    const Sides::Homes was = u.homes();
    const IslandRect row = u.row(t);
    const IslandRect& bass = u.pp().islands[u.pp().bandOf(u.bass)].outline.outerBounds;
    const graph::Point2 from = u.rowFrom(t);
    const float dx = 0.5f * (bass.x0 + bass.x1) - 0.5f * (row.x0 + row.x1), dy = 0.5f * (bass.y0 + bass.y1) - 0.5f * (row.y0 + row.y1);
    u.carry(u.middle(u.sum(t)), dx, dy);
    CHECK(near(u.rowFrom(t), {from.x + dx, from.y + dy}, 2.0f));
    CHECK(u.apart(was, u.homes()) > 0);
    CHECK(u.apart(was, u.homes()) < was.size());
    CHECK(u.clear() == "");
    u.settled();
    homes = u.homes(), at = u.rowFrom(t);
    REQUIRE(u.ctx.saveProjectAs(dir).ok());
  }
  Sides u;  // (the same ids)
  REQUIRE(u.ctx.openProject(dir).ok());
  u.d.step();
  u.rest();
  REQUIRE(u.view().shown());
  CHECK(near(u.rowFrom(u.master()), at));
  CHECK(u.apart(homes, u.homes()) == 0);
  CHECK_FALSE(u.ctx.dirty());
}

TEST_CASE("islands sides (IS.16): a group's own row by its sum: about in its island, not out of it; its name still takes the group") {
  Sides u;
  u.all();
  const size_t h = u.history();
  const doc::TrackId t = u.synths;
  const IslandRect row = u.row(t), block = u.block(t);
  const Vec2 sum = u.middle(u.sum(t));
  SUBCASE("to the top of its island") {
    const Sides::Homes was = u.homes();
    u.carry(sum, 0.5f * (block.x0 + block.x1) - 0.5f * (row.x0 + row.x1), block.y0 - 120.0f - row.y1);
    CHECK(u.history() == h + 1);
    CHECK(u.side(t) == doc::RowSide::Top);
    CHECK(u.side(u.master()) == doc::RowSide::Right);
    CHECK(u.row(t).y1 < u.block(t).y0 + 1.0f);
    CHECK(u.apart(was, u.homes()) < was.size());
    CHECK(u.clear() == "");
    u.settled();
  }
  SUBCASE("onto another track: refused") {
    const IslandRect& o = u.pp().islands[u.pp().bandOf(u.drums)].outline.bounds;
    const Vec2 to = u.dev({0.5f * (o.x0 + o.x1), 0.5f * (o.y0 + o.y1)});
    const graph::Point2 from = u.rowFrom(t);
    u.hold(sum, to);
    CHECK(u.canvas().drag() == Drag::MoveRow);
    CHECK(u.canvas().cursorAt(to) == Cursor::NotAllowed);
    CHECK_FALSE(u.canvas().heldOnGround());
    u.drop(to);
    u.rest();
    CHECK(u.history() == h);
    CHECK(u.rowFrom(t) == from);
    u.settled();
  }
  SUBCASE("Esc on the way") {
    const graph::Point2 from = u.rowFrom(t);
    u.hold(sum, {sum.x - 60.0f, sum.y + 40.0f});
    CHECK(u.canvas().drag() == Drag::MoveRow);
    u.d.press("Escape");
    u.d.up({sum.x - 60.0f, sum.y + 40.0f});
    u.rest();
    CHECK(u.history() == h);
    CHECK(u.rowFrom(t) == from);
    u.settled();
  }
  SUBCASE("its name") {
    const Vec2 at = u.name(t);
    u.hold(at, {at.x + 30.0f, at.y + 60.0f});
    CHECK(u.canvas().drag() == Drag::MoveTrack);
    CHECK(u.canvas().bandCarried(u.pp().bandOf(u.keys)));
    u.d.press("Escape");
    u.d.up({at.x + 30.0f, at.y + 60.0f});
    u.rest();
  }
  SUBCASE("a click") {
    const View v = u.canvas().view();
    u.d.click(sum, mod::kShift);
    u.rest();
    CHECK(u.history() == h);
    CHECK(u.canvas().view() == v);
    const std::vector<doc::TrackId> picked = u.view().selectedTracks();
    CHECK(std::find(picked.begin(), picked.end(), t) != picked.end());
    u.settled();
  }
}

TEST_CASE("islands sides (IS.16): Shuffle: another arrangement, one undo step; an island put by hand stays there, a row on its side; undo has the last one again") {
  Sides u;
  u.all();
  const doc::TrackId t = u.master();
  const IslandRect row = u.row(t), block = u.block(t);
  u.carry(u.name(t), 0.5f * (block.x0 + block.x1) - 0.5f * (row.x0 + row.x1), block.y1 + 120.0f - u.named(t).y0);
  REQUIRE(u.side(t) == doc::RowSide::Bottom);
  u.carry(u.name(u.drums), 500.0f, -60.0f);
  const auto place = [&](const Sides::Homes& v, doc::TrackId of) {
    return std::find_if(v.begin(), v.end(), [&](const auto& e) { return e.first == of.value; })->second;
  };
  const Sides::Homes was = u.homes();
  const size_t h = u.history();
  u.all();
  const View v = u.canvas().view();
  REQUIRE(u.onBar("shuffle"));
  u.click(u.bar("shuffle"));
  CHECK_FALSE(u.view().animatingView());  // (all of it is elsewhere: no flight over it)
  u.rest();
  CHECK(u.history() == h + 1);
  CHECK(u.shuffles() == 1);
  CHECK(u.side(t) == doc::RowSide::Bottom);
  CHECK(near(place(u.homes(), u.drums), place(was, u.drums)));
  CHECK(0.5f * (u.row(t).y0 + u.row(t).y1) > u.block(t).y0 + 0.75f * (u.block(t).y1 - u.block(t).y0));  // (where the bottom is now)
  CHECK(u.clear() == "");
  CHECK(u.frames(song()));
  const Sides::Homes then = u.homes();
  u.click(u.bar("shuffle"));
  u.rest();
  CHECK(u.shuffles() == 2);
  CHECK(u.side(t) == doc::RowSide::Bottom);
  CHECK((u.apart(was, then) > 0 || u.apart(then, u.homes()) > 0));
  u.undo();
  CHECK(u.apart(then, u.homes()) == 0);
  u.undo();
  CHECK(u.history() == h);
  CHECK(u.apart(was, u.homes()) == 0);
  CHECK(u.canvas().view().zoom == doctest::Approx(v.zoom).epsilon(0.01));
  u.redo();
  CHECK(u.apart(then, u.homes()) == 0);
  u.settled();
}

TEST_CASE("islands sides (IS.16): shuffled again and again, and all of it undone: all of the song is in view each time") {
  Sides u;
  u.all();
  for (int i = 0; i < 6; ++i) {
    CAPTURE(i);
    u.click(u.bar("shuffle"));
    u.rest();
    REQUIRE(u.shuffles() == static_cast<uint32_t>(i) + 1);
    CHECK(u.frames(song()));
  }
  for (int i = 6; i-- > 0;) {
    CAPTURE(i);
    u.undo();
    u.rest();
    REQUIRE(u.shuffles() == static_cast<uint32_t>(i));
    CHECK(u.frames(song()));
  }
  u.settled();
}

TEST_CASE("islands sides (IS.16): close up a shuffle leaves the track one is on where it is on the screen") {
  Sides u;
  REQUIRE(u.frames(track(u.keys)));
  u.d.wheel(u.at(u.b), 1.0f, 0.0f, mod::kCtrl);  // (no level is framed: one is in it)
  u.rest();
  const Vec2 a = u.at(u.a, 0.0f, 0.0f), b = u.at(u.b, 0.0f, 0.0f);
  const double zoom = u.canvas().view().zoom;
  u.click(u.bar("shuffle"));
  u.rest();
  REQUIRE(u.shuffles() == 1);
  CHECK(u.canvas().view().zoom == zoom);
  CHECK(near({u.at(u.a, 0.0f, 0.0f).x, u.at(u.a, 0.0f, 0.0f).y}, {a.x, a.y}));
  CHECK(near({u.at(u.b, 0.0f, 0.0f).x, u.at(u.b, 0.0f, 0.0f).y}, {b.x, b.y}));
}

TEST_CASE("islands sides (IS.16): Order: by name, age or size, as the menu says; a setting of the app: the project stays as it is") {
  Sides u;
  u.all();
  const size_t h = u.history();
  const bool dirty = u.ctx.dirty();
  const Sides::Homes was = u.homes();
  // The tracks beside each other in the order asked for: each right of those before it, or under them.
  const auto follow = [&](const Names& names) {
    std::vector<IslandRect> r;
    for (const std::string& name : names)
      for (const Island& is : u.pp().islands)
        if (is.name == name && is.look != Island::Look::Instrument) r.push_back(is.outline.outerBounds);
    REQUIRE(r.size() == names.size());
    for (size_t i = 0; i < r.size(); ++i)
      for (size_t k = i + 1; k < r.size(); ++k)
        if (r[i].x1 > r[k].x0 + 1.0f && r[i].y1 > r[k].y0 + 1.0f) return false;
    return true;
  };
  CHECK(follow({"Synths", "Bass", "Drums"}));
  CHECK(dynamic_cast<Button&>(u.bar("order")).text() == "Order");
  u.order("Name");
  CHECK(u.ctx.viewPrefs().islandOrder == IslandOrder::Name);
  CHECK(follow({"Bass", "Drums", "Synths"}));
  CHECK(follow({"Keys", "Pads"}));
  CHECK(dynamic_cast<Button&>(u.bar("order")).text() == "Order: Name");
  CHECK(u.frames(song()));
  CHECK(u.clear() == "");
  u.order("Date Added");  // (Keys, Pads, Bass, Drums, then the group)
  CHECK(follow({"Bass", "Drums", "Synths"}));
  u.order("Size");
  CHECK(follow({"Synths", "Bass", "Drums"}));
  u.order("Track Order");
  CHECK(u.apart(was, u.homes()) == 0);
  CHECK(u.tracks() == Names{"Synths", "Bass", "Drums"});
  CHECK(u.history() == h);
  CHECK(u.ctx.dirty() == dirty);
  u.settled();
}

TEST_CASE("islands sides (IS.16): nothing is arranged while one looks, plays, turns a knob, drags or selects; a new track, a shuffle and a side do") {
  Sides u;
  const doc::DeviceId utility = u.run(doc::ops::addDevice(u.now(), u.ctx.store().ids(), u.keys, "module:utility", doc::DeviceKind::AudioEffect)).devices.at(0);
  u.all();
  const uint32_t n = u.arranged();
  REQUIRE(n > 0);
  const Vec2 middle = u.middle(u.sum(u.synths));
  for (int i = 0; i < 6; ++i) u.d.wheel(middle, i < 3 ? 1.0f : -1.0f, 0.0f, mod::kCtrl);
  u.rest();
  u.header(u.bass);
  u.rest();
  u.header(u.keys);
  u.rest();
  u.port.play(0);
  u.d.advance(1.0);
  u.port.stop();
  u.d.step();
  const auto knob = [&] {
    const Node& k = u.node(utility);
    for (float y = 0.0f; y < k.h; y += 2.0f)
      for (float x = 0.0f; x < k.w; x += 2.0f)
        if (const Vec2 p = u.dev({k.x + x, k.y + y}); u.view().controlAt(p).device.valid() && !u.canvas().pinAt(p).valid()) return Vec2{p.x + 2.0f, p.y + 2.0f};
    FAIL("no knob");
    return Vec2{};
  }();
  const size_t h = u.history();
  u.d.drag(knob, {knob.x, knob.y - 30.0f}, 8);
  u.rest();
  CHECK(u.history() == h + 1);
  u.all();
  const Vec2 sum = u.middle(u.sum(u.master()));
  u.hold(sum, {sum.x - 80.0f, sum.y + 50.0f});
  CHECK(u.arranged() == n);
  u.d.press("Escape");
  u.d.up({sum.x - 80.0f, sum.y + 50.0f});
  u.rest();
  u.view().rebuildFresh();  // (the oracle: kept or not, the same picture)
  const Sides::Homes fresh = u.homes();
  const uint32_t again = u.arranged();
  CHECK(again == 1);
  REQUIRE(u.ctx.store().dispatch(doc::SetTrackMute{u.keys, true}).ok());  // laid out again, with nothing another size
  u.rest();
  CHECK(u.arranged() == again);
  CHECK(u.apart(fresh, u.homes()) == 0);
  u.click(u.bar("shuffle"));
  u.rest();
  CHECK(u.arranged() == again + 1);
  u.menu(u.name(u.master()), {"Mixer Side", "Top"});
  CHECK(u.arranged() == again + 2);
}

TEST_CASE("islands sides (IS.16): a song of two dozen tracks, shuffled again and again: all of it is in view each time") {
  FakeTransport port;
  ViewContext ctx{port};
  ctx.setDeviceLibrary(&islands_ui::library());
  REQUIRE(buildWideProject(ctx.store(), 24).ok());
  TestDriver d{1600, 900};
  auto shell = Shell::create(d.tree(), ctx);
  REQUIRE(shell.ok());
  REQUIRE(d.enableGpu().ok());
  ProjectPatchView& v = *findProjectPatch(**shell);
  v.setCircuitLayout(doc::CircuitLayout::Islands);
  v.setShown(true, false);
  d.tree().layoutNow();
  d.step();
  REQUIRE(v.goToLevel({}, false));
  for (int i = 0; i < 5; ++i) {
    CAPTURE(i);
    v.shuffleLayout();
    d.advance(1.0);
    REQUIRE(ctx.doc()->circuitPlaces->of(doc::CircuitLayout::Islands).shuffles == static_cast<uint32_t>(i) + 1);
    const ProjectPatch& pp = v.patch();
    const IslandRect r = pp.islands[pp.master].outline.outerBounds;
    const View& at = v.canvas().view();
    const IRect cv = v.canvas().rect();
    const double w = cv.w / at.zoom, h = cv.h / at.zoom;
    CHECK(r.x0 >= at.x);
    CHECK(r.y0 >= at.y);
    CHECK(r.x1 <= at.x + w);
    CHECK(r.y1 <= at.y + h);
    CHECK(((r.x1 - r.x0) > 0.85 * w || (r.y1 - r.y0) > 0.85 * h));
  }
}

TEST_CASE("islands sides (IS.16): in a song of two dozen tracks the master goes from the right to the bottom: hardly any of the others move") {
  FakeTransport port;
  ViewContext ctx{port};
  ctx.setDeviceLibrary(&islands_ui::library());
  REQUIRE(buildWideProject(ctx.store(), 24).ok());
  TestDriver d{1600, 900};
  auto shell = Shell::create(d.tree(), ctx);
  REQUIRE(shell.ok());
  REQUIRE(d.enableGpu().ok());
  ProjectPatchView& v = *findProjectPatch(**shell);
  v.setCircuitLayout(doc::CircuitLayout::Islands);
  v.setShown(true, false);
  d.tree().layoutNow();
  d.step();
  const ProjectPatch& pp = v.patch();
  const auto places = [&] {
    std::vector<graph::Point2> p;
    for (const Island& is : pp.islands) p.push_back({is.x, is.y});
    p.resize(pp.bands.size());
    return p;
  };
  const std::vector<graph::Point2> was = places();
  IslandRect all{1e30f, 1e30f, -1e30f, -1e30f, 0.0f};
  for (uint32_t b = 0; b < pp.bands.size(); ++b)
    if (const IslandRect& o = pp.islands[b].outline.outerBounds; b != pp.master) all = {std::min(all.x0, o.x0), std::min(all.y0, o.y0), std::max(all.x1, o.x1), std::max(all.y1, o.y1), 0.0f};
  const Node& sum = pp.nodes[pp.bands[pp.master].source];
  REQUIRE(v.moveRow(pp.bands[pp.master].track, 0.35f * (all.x0 + all.x1) - sum.x, all.y1 - sum.y));
  d.step();
  const std::vector<graph::Point2> is = places();
  size_t moved = 0;
  float most = 0.0f;
  for (uint32_t b = 0; b < pp.bands.size(); ++b)
    if (const float by = std::hypot(is[b].x - was[b].x, is[b].y - was[b].y); by > 1.0f) ++moved, most = std::max(most, by);
  MESSAGE(moved << " of " << pp.bands.size() - 1 << " islands moved, " << most << " units at most, of a song " << all.x1 - all.x0 << " wide and " << all.y1 - all.y0 << " high");
  CHECK(moved * 3 <= pp.bands.size());
  d.tree().setRoot(std::make_unique<Widget>());
}
