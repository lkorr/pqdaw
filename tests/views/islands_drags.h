#pragma once

// Drags in the circuit as islands, by the window's own events (test_islands_drag.cpp, test_islands_places.cpp).

#include "islands_ui.h"

using Drag = ProjectCanvas::Drag;
using Names = std::vector<std::string>;

namespace islands_ui {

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
  // At rest: nothing lifted, the model is the document's, no place of a block outside a group is the view's.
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

}  // namespace islands_ui
