// IS.8c: groups in an opened group, opened and closed one after the other in many orders, in the islands and in Classic: no
// block or frame of one lies on another's, and what the layout put there does not depend on what was opened before.

#include <map>
#include <random>
#include <set>

#include "islands_ui.h"
#include "pq/document/serialize.h"

using namespace islands_ui;

namespace {

struct Orders : Ui {
  std::vector<doc::DeviceId> nested;  // the closed groups in the instrument's group

  explicit Orders(bool islands) : Ui(islands) {
    header(keys);
    open();
    if (!view().groupOpen(synth)) view().setGroupOpen(synth, true);
    for (const Node& n : pp().nodes)
      if (n.group && !n.groupOpen && n.kind == NodeKind::Device && n.capsule != kNone && pp().nodes[n.capsule].device == synth) nested.push_back(n.device);
    std::sort(nested.begin(), nested.end());
    if (islands) REQUIRE(view().goToLevel(group(synth)));
    d.advance(1.0);
  }
  const char* name(doc::DeviceId id) const { return doc::findDevice(now(), id).device->name.c_str(); }
  // The user's way: its menu, from a spot of it that is no control.
  void turn(doc::DeviceId id, bool on) {
    REQUIRE(view().groupOpen(id) != on);
    if (view().levels().size() > 1) REQUIRE(view().goToLevel(group(synth)));
    else canvas().fitAll();
    d.advance(1.0);
    const std::string_view label = on ? "Open Group" : "Close Group";
    for (const float fy : {0.03f, 0.08f, 0.15f, 0.25f, 0.9f})
      for (const float fx : {0.5f, 0.3f, 0.7f}) {
        const Vec2 p = at(id, fx, fy);
        if (!canvas().rect().contains(p) || canvas().nodeAt(p) != pp().nodeOf(id)) continue;
        d.click(p, mod::kNone, PointerButton::Right);
        d.step();
        auto* m = dynamic_cast<Menu*>(shell->overlay().top());
        if (m == nullptr) continue;
        if (std::any_of(m->items().begin(), m->items().end(), [&](const MenuItem& it) { return it.label == label; })) {
          views::test::clickMenuItem(d, shell->overlay(), label);
          d.advance(2.0);
          REQUIRE(view().groupOpen(id) == on);
          return;
        }
        d.press("Escape");
        d.step();
      }
    FAIL("no spot of " << name(id) << " with a menu");
  }
  void settle() {
    d.advance(2.0);
    REQUIRE_FALSE(view().pushing());
  }
};

bool holds(const ProjectPatch& pp, uint32_t outer, uint32_t n) {
  for (; n != kNone; n = pp.nodes[n].capsule)
    if (n == outer) return true;
  return false;
}
bool shown(const ProjectPatch& pp, uint32_t n) {  // (not one of a circuit area, which is as small as it has to be)
  for (uint32_t c = pp.nodes[n].capsule; c != kNone; c = pp.nodes[c].capsule)
    if (!pp.nodes[c].groupOpen) return false;
  return true;
}
const IslandOutline* outlineOf(const ProjectPatch& pp, uint32_t n) {
  for (uint32_t r = static_cast<uint32_t>(pp.bands.size()); r < pp.islands.size(); ++r)
    if (pp.regions[r].node == n) return &pp.islands[r].outline;
  return nullptr;
}

// Every two things of a track that lie on each other, neither in the other: blocks, the strips and the frames of opened groups;
// in the islands the names on their lines too, on a block, a strip or another name.
std::vector<std::string> overlaps(const ProjectPatch& pp) {
  std::vector<uint32_t> all;
  for (uint32_t i = 0; i < pp.nodes.size(); ++i) {
    const Node& n = pp.nodes[i];
    if ((n.kind == NodeKind::Device || n.kind == NodeKind::Strip) && n.w > 0.0f && !n.folded && shown(pp, i)) all.push_back(i);
  }
  const auto rects = [](const Node& a, const Node& b) {
    return std::min(a.x + a.w - b.x, b.x + b.w - a.x) > 1.0f && std::min(a.y + a.h - b.y, b.y + b.h - a.y) > 1.0f;
  };
  const auto on = [&](const IslandOutline& o, const Node& b) {  // a point of its rect in the line
    for (int i = 0; i <= 8; ++i)
      for (int j = 0; j <= 8; ++j)
        if (o.contains({b.x + b.w * static_cast<float>(i) / 8.0f, b.y + b.h * static_cast<float>(j) / 8.0f})) return true;
    return false;
  };
  std::vector<std::string> out;
  for (size_t i = 0; i < all.size(); ++i)
    for (size_t j = i + 1; j < all.size(); ++j) {
      const Node &a = pp.nodes[all[i]], &b = pp.nodes[all[j]];
      if (a.band != b.band || !rects(a, b) || holds(pp, all[i], all[j]) || holds(pp, all[j], all[i])) continue;
      const IslandOutline *oa = outlineOf(pp, all[i]), *ob = outlineOf(pp, all[j]);
      if (oa != nullptr && ob != nullptr) {
        bool hit = false;
        for (const graph::Point2& p : oa->line()) hit = hit || ob->contains(p);
        for (const graph::Point2& p : ob->line()) hit = hit || oa->contains(p);
        if (!hit) continue;
      } else if ((oa != nullptr && !on(*oa, b)) || (ob != nullptr && !on(*ob, a))) {
        continue;
      }
      out.push_back(a.title + (a.kind == NodeKind::Strip ? "strip" : "") + " | " + b.title + (b.kind == NodeKind::Strip ? "strip" : ""));
    }
  struct Name {
    const Island* is;
    uint32_t band;
    IslandRect at;
  };
  std::vector<Name> names;
  for (uint32_t r = static_cast<uint32_t>(pp.bands.size()); r < pp.islands.size(); ++r)
    if (const Island& is = pp.islands[r]; !is.name.empty() && is.nameSize > 0.0f && pp.regions[r].node != kNone)
      names.push_back({&is, pp.nodes[pp.regions[r].node].band, {is.nameX, is.nameY - 0.35f * is.nameSize, is.nameX + nameEms(is.name) * is.nameSize, is.nameY + 0.35f * is.nameSize, 0.0f}});
  const auto meet = [](const IslandRect& p, const IslandRect& q) { return p.x0 < q.x1 && q.x0 < p.x1 && p.y0 < q.y1 && q.y0 < p.y1; };
  for (size_t i = 0; i < names.size(); ++i) {
    for (const uint32_t k : all)
      if (const Node& n = pp.nodes[k]; n.band == names[i].band && !(n.group && n.groupOpen) && meet(names[i].at, {n.x, n.y, n.x + n.w, n.y + n.h, 0.0f})) out.push_back("the name " + names[i].is->name + " | " + n.title);
    for (size_t j = i + 1; j < names.size(); ++j)
      if (names[i].band == names[j].band && meet(names[i].at, names[j].at)) out.push_back("the names " + names[i].is->name + " | " + names[j].is->name);
  }
  return out;
}
// The signal cables between two things in one group that lead back to the left, and are no loop.
std::vector<std::string> backwards(const ProjectPatch& pp) {
  std::map<uint32_t, std::set<uint32_t>> on;
  const auto plain = [&](const Edge& e) {
    const Node &a = pp.nodes[e.from], &b = pp.nodes[e.to];
    return a.kind == NodeKind::Device && b.kind == NodeKind::Device && a.capsule == b.capsule && a.capsule != kNone && shown(pp, e.from) && e.kind != EdgeKind::Modulation;
  };
  for (const Edge& e : pp.edges)
    if (plain(e)) on[e.from].insert(e.to);
  const auto leads = [&](uint32_t from, uint32_t to) {
    std::set<uint32_t> seen{from};
    std::vector<uint32_t> todo{from};
    while (!todo.empty()) {
      const uint32_t n = todo.back();
      todo.pop_back();
      if (n == to) return true;
      for (const uint32_t k : on[n])
        if (seen.insert(k).second) todo.push_back(k);
    }
    return false;
  };
  std::vector<std::string> out;
  for (const Edge& e : pp.edges)
    if (const Node &a = pp.nodes[e.from], &b = pp.nodes[e.to]; plain(e) && b.x < a.x + 0.5f * a.w && !leads(e.to, e.from)) out.push_back("back " + a.title + " > " + b.title);
  return out;
}
// The names of opened groups that a cable beside them, in the same group, runs through, as both are drawn.
std::vector<std::string> crossed(const Orders& u) {
  const ProjectPatch& pp = u.pp();
  const ProjectScene& sc = u.view().scene();
  std::vector<std::string> out;
  for (uint32_t r = static_cast<uint32_t>(pp.bands.size()); r < pp.islands.size(); ++r) {
    const Island& is = pp.islands[r];
    const uint32_t g = pp.regions[r].node;
    if (is.name.empty() || g == kNone || pp.nodes[g].capsule == kNone) continue;
    const float x0 = is.nameX, x1 = is.nameX + nameEms(is.name) * is.nameSize, y0 = is.nameY - 0.35f * is.nameSize, y1 = is.nameY + 0.35f * is.nameSize;
    for (uint32_t w = 0; w < sc.modelEdge.size(); ++w) {
      if (sc.modelEdge[w] == kNone) continue;
      const Edge& e = pp.edges[sc.modelEdge[w]];
      if (pp.nodes[e.from].capsule != pp.nodes[g].capsule || pp.nodes[e.to].capsule != pp.nodes[g].capsule) continue;
      const std::span<const graph::Point2> way = u.canvas().cablePoints(w);
      bool in = false;
      for (size_t i = 0; i + 1 < way.size() && !in; ++i)
        for (int k = 0; k <= 16 && !in; ++k) {
          const float t = static_cast<float>(k) / 16.0f, x = way[i].x + t * (way[i + 1].x - way[i].x), y = way[i].y + t * (way[i + 1].y - way[i].y);
          in = x > x0 && x < x1 && y > y0 && y < y1;
        }
      if (in) out.push_back(is.name + " by " + pp.nodes[e.from].title + " > " + pp.nodes[e.to].title);
    }
  }
  return out;
}
std::string list(const std::vector<std::string>& v) {
  std::string s;
  for (size_t i = 0; i < v.size() && i < 6; ++i) s += (i > 0 ? ", " : "") + v[i];
  return s;
}
// Where everything of the track is, from the corner of the instrument's group.
std::map<uint32_t, std::pair<float, float>> places(const Orders& u) {
  std::map<uint32_t, std::pair<float, float>> out;
  const Node& g = u.node(u.synth);
  for (const Node& n : u.pp().nodes)
    if (n.kind == NodeKind::Device && n.capsule != kNone && n.band == g.band) out[n.device.value] = {std::round(n.x - g.x), std::round(n.y - g.y)};
  return out;
}
size_t stored(const Orders& u, doc::DeviceId in) {
  size_t n = 0;
  for (const auto& [id, e] : u.ctx.store().view().patchNudges) n += e.placeIn != 0 && (!in.valid() || e.placeIn == in.value);
  return n;
}
// `led`: the cables that led back before (a block put to the right of the next one, by hand).
void good(const Orders& u, const std::string& how, const std::vector<std::string>& led = {}, bool order = true) {
  const std::vector<std::string> o = overlaps(u.pp());
  std::vector<std::string> b = backwards(u.pp());
  std::erase_if(b, [&](const std::string& s) { return std::find(led.begin(), led.end(), s) != led.end(); });
  CHECK_MESSAGE(o.empty(), how << ": " << list(o));
  if (order) CHECK_MESSAGE(b.empty(), how << ": " << list(b));
}

// Groups of the keys' track opened and closed at random, now and then something else done before.
enum class Between : uint8_t { Nothing, Moved, Added, Resized };
void walk(bool islands, Between between, uint32_t seed, int steps) {
  Orders u(islands);
  (void)u.run(doc::ops::addDevice(u.now(), u.ctx.store().ids(), u.keys, "module:operator", doc::DeviceKind::Instrument));
  u.settle();
  std::mt19937 rng(seed);
  std::string how = (islands ? "islands, seed " : "Classic, seed ") + std::to_string(seed) + ":";
  for (int step = 0; step < steps; ++step) {
    std::vector<doc::DeviceId> can;
    for (uint32_t i = 0; i < u.pp().nodes.size(); ++i)
      if (const Node& n = u.pp().nodes[i]; n.group && n.kind == NodeKind::Device && shown(u.pp(), i) && n.band == u.pp().bandOf(u.keys)) can.push_back(n.device);
    const doc::DeviceId d = can[rng() % can.size()];
    const bool on = !u.view().groupOpen(d);
    if (!on && rng() % 3 != 0) continue;  // (more open than shut)
    if (between != Between::Nothing && rng() % 4 == 0) {
      how += between == Between::Moved ? " moved" : between == Between::Added ? " added" : " resized";
      if (between == Between::Moved && u.node(d).capsule != kNone) u.view().nudge(d.value, 40.0f, 30.0f);
      if (between == Between::Added) (void)u.add("atom:gain");
      if (between == Between::Resized) u.view().setBlockScale(d, 1.5f);
      u.settle();
    }
    const std::vector<std::string> led = backwards(u.pp());
    u.view().setGroupOpen(d, on);
    u.settle();
    how += std::string(on ? " +" : " -") + u.name(d);
    good(u, how, led, islands || between != Between::Moved);  // (Classic takes a block that was put by hand no further than it has to)
  }
}

}  // namespace

TEST_CASE("groups (IS.8c): what is in an instrument opened in every order from its menu: nothing on another, the signal left to right, one picture") {
  for (const bool islands : {true, false}) {
    std::map<uint32_t, std::pair<float, float>> first, shut;
    std::vector<size_t> order{0, 1, 2};
    do {
      Orders u(islands);
      REQUIRE(u.nested.size() == 3);  // (Phase Accumulator, Wavetable, Envelope)
      if (shut.empty()) shut = places(u);
      std::string how = islands ? "islands:" : "Classic:";
      const auto turn = [&](size_t k, bool on) {
        u.turn(u.nested[k], on);
        how += std::string(on ? " +" : " -") + u.name(u.nested[k]);
        good(u, how);
        const std::vector<std::string> c = crossed(u);
        CHECK_MESSAGE(c.empty(), how << ": " << list(c));
      };
      for (const size_t k : order) turn(k, true);
      const auto all = places(u);
      if (first.empty()) first = all;
      CHECK_MESSAGE(all == first, how);  // (what is open decides, not the order)
      turn(order[1], false);
      turn(order[1], true);
      CHECK_MESSAGE(places(u) == first, how);
      for (const size_t k : order) turn(k, false);
      CHECK_MESSAGE(places(u) == shut, how);
      CHECK(stored(u, {}) == 0);
    } while (std::next_permutation(order.begin(), order.end()));
  }
}

TEST_CASE("groups (IS.8c): opened and closed at random beside an Operator, with edits between: nothing on another") {
  for (const bool islands : {true, false})
    for (const Between b : {Between::Nothing, Between::Moved, Between::Added, Between::Resized}) walk(islands, b, 1, 12);
}
TEST_CASE("groups (IS.8c): … many more of those" * doctest::test_suite("slow")) {
  for (const bool islands : {true, false})
    for (const Between b : {Between::Nothing, Between::Moved, Between::Added, Between::Resized})
      for (uint32_t seed = 2; seed <= 5; ++seed) walk(islands, b, seed, 24);
}

TEST_CASE("groups (IS.8c): a block put somewhere by hand keeps its place when a group beside it opens; nothing else is remembered for that") {
  for (const bool islands : {true, false}) {
    CAPTURE(islands);
    Orders u(islands);
    const doc::DeviceId op = u.run(doc::ops::addDevice(u.now(), u.ctx.store().ids(), u.pads, "module:operator", doc::DeviceKind::Instrument)).devices.at(0);
    u.settle();
    if (!u.view().groupOpen(op)) u.view().setGroupOpen(op, true);
    u.settle();
    const doc::DeviceId phase = u.nested[0], wave = u.nested[1], env = u.nested[2];
    // The Envelope dragged by the pointer, down and to the right.
    if (islands) REQUIRE(u.view().goToLevel(group(u.synth)));
    u.d.advance(1.0);
    const auto from = [&](doc::DeviceId d) { return graph::Point2{u.node(d).x - u.node(phase).x, u.node(d).y - u.node(phase).y}; };
    const graph::Point2 was = from(env);
    std::optional<Vec2> p;
    for (const float fx : {0.5f, 0.3f, 0.7f, 0.05f, 0.95f})
      for (const float fy : {0.02f, 0.05f, 0.9f, 0.97f})
        if (const Vec2 q = u.at(env, fx, fy); !p && u.canvas().nodeAt(q) == u.pp().nodeOf(env)) p = q;
    REQUIRE(p.has_value());
    const float k = u.canvas().deviceScale();
    u.d.drag(*p, {p->x + 40.0f * k, p->y + 60.0f * k});
    u.settle();
    const graph::Point2 put = from(env);
    CHECK(put.y > was.y + 30.0f);
    CHECK(stored(u, u.synth) == 3);
    CHECK(stored(u, {}) == 3);  // (not the Operator's)
    // Phase Accumulator, left of both, opens: they make room to the right, no further than they have to, and stay in their order.
    const float down = u.node(env).y - u.node(wave).y;
    u.turn(phase, true);
    good(u, "Phase Accumulator opened");
    CHECK(u.node(env).y - u.node(wave).y == doctest::Approx(down).epsilon(0.01));
    CHECK(u.node(wave).x >= u.node(phase).x + u.node(phase).w);
    CHECK(u.node(env).x >= u.node(wave).x + u.node(wave).w);
    CHECK(stored(u, {}) == 3);
    // Saved and read again it is still the user's.
    const auto text = doc::serializeProject(u.now(), u.ctx.store().view());
    REQUIRE(text.ok());
    const auto back = doc::parseProject(*text);
    REQUIRE(back.ok());
    for (const doc::DeviceId d : u.nested) {
      const doc::PatchNudge &now = u.ctx.store().view().patchNudges.at(d.value), &then = back->view.patchNudges.at(d.value);
      CHECK(now == then);
      CHECK(then.byHand == (d == env));
    }
    u.view().resetLayout();
    u.settle();
    CHECK(stored(u, {}) == 0);
    good(u, "reset");
  }
}

TEST_CASE("groups (IS.8c): opened and closed from its menu, the group is where it stood and its track's row stays where it is; all of it is in view") {
  Orders u(true);
  // As one comes to it: its track framed by a click in the arrangement, then a little down with the wheel.
  u.header(u.pads);
  u.rest();
  u.header(u.keys);
  u.rest();
  const IRect cv = u.canvas().rect();
  const auto row = [&] {
    for (const Node& n : u.pp().nodes)
      if (n.kind == NodeKind::Track && n.band == u.pp().bandOf(u.keys)) return u.dev({n.x, n.y});
    FAIL("no track node");
    return Vec2{};
  };
  const auto box = [&](doc::DeviceId d) {
    const Vec2 p = u.at(d, 0.0f, 0.0f), q = u.at(d, 1.0f, 1.0f);
    return ui::Rect{p.x, p.y, q.x, q.y};
  };
  const auto holds = [](const ui::Rect& a, const ui::Rect& b) { return a.x0 <= b.x0 + 1.5f && a.y0 <= b.y0 + 1.5f && a.x1 >= b.x1 - 1.5f && a.y1 >= b.y1 - 1.5f; };
  const auto menu = [&](doc::DeviceId d, std::string_view label) {
    for (const float fy : {0.03f, 0.08f, 0.15f, 0.25f, 0.9f})
      for (const float fx : {0.5f, 0.3f, 0.7f}) {
        const Vec2 p = u.at(d, fx, fy);
        if (!u.canvas().rect().contains(p) || u.canvas().nodeAt(p) != u.pp().nodeOf(d)) continue;
        u.d.click(p, mod::kNone, PointerButton::Right);
        u.d.step();
        auto* m = dynamic_cast<Menu*>(u.shell->overlay().top());
        if (m != nullptr && std::any_of(m->items().begin(), m->items().end(), [&](const MenuItem& it) { return it.label == label; })) {
          views::test::clickMenuItem(u.d, u.shell->overlay(), label);
          u.d.advance(1.5);
          return;
        }
        u.d.press("Escape");
        u.d.step();
      }
    FAIL("no menu");
  };
  menu(u.nested[2], "Open Group");  // (Envelope)
  u.d.wheel({static_cast<float>(cv.x) + 0.5f * static_cast<float>(cv.w), static_cast<float>(cv.bottom()) - 10.0f}, -1.0f);
  u.d.advance(1.0);
  for (const size_t k : {size_t{0}, size_t{1}, size_t{2}}) {
    const doc::DeviceId d = u.nested[k];
    const bool open = !u.view().groupOpen(d);
    const Vec2 stood = row();
    const ui::Rect was = box(d);
    const View from = u.canvas().view();
    menu(d, open ? "Open Group" : "Close Group");
    REQUIRE(u.view().groupOpen(d) == open);
    const ui::Rect now = box(d);
    CAPTURE(std::string(u.name(d)));
    CHECK(u.canvas().view().zoom == doctest::Approx(from.zoom));
    CHECK(std::fabs(row().x - stood.x) < 1.5f);
    CHECK(std::fabs(row().y - stood.y) < 1.5f);
    const ui::Rect &one = open ? was : now, &all = open ? now : was;  // shut, opened
    const Vec2 mid{0.5f * (one.x0 + one.x1), 0.5f * (one.y0 + one.y1)};
    CHECK((mid.x > all.x0 && mid.x < all.x1 && mid.y > all.y0 && mid.y < all.y1));
    CHECK(holds({static_cast<float>(cv.x), static_cast<float>(cv.y), static_cast<float>(cv.right()), static_cast<float>(cv.bottom())}, now));
    if (!open) continue;
    menu(d, "Close Group");  // back: the very same picture
    CHECK(std::fabs(row().x - stood.x) < 1.5f);
    CHECK(std::fabs(row().y - stood.y) < 1.5f);
    menu(d, "Open Group");
  }
  // One that does not fit where it is: the view moves so that it does.
  menu(u.nested[0], "Close Group");
  const ui::Rect at = box(u.nested[0]);
  View v = u.canvas().view();
  v.x += (at.x1 - static_cast<float>(cv.right())) / (v.zoom * static_cast<double>(u.d.tree().scale())) + 20.0;  // (at the window's right edge)
  u.canvas().setView(v);
  u.d.advance(0.5);
  menu(u.nested[0], "Open Group");
  const ui::Rect now = box(u.nested[0]);
  CHECK(holds({static_cast<float>(cv.x), static_cast<float>(cv.y), static_cast<float>(cv.right()), static_cast<float>(cv.bottom())}, now));
}
