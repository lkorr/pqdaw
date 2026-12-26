// IS.4: Islands (doc::CircuitLayout::Islands): everything is a nested group. An opened device group, a track, a group track
// and the master are each one closed outline round what is in them (ProjectPatch::islands, island_outline.h); a track's row runs
// from its track node through its chain into its mixer, from there a curve to the Σ of the island around it. Where the
// islands lie: island_shapes.h. All that only this layout knows is
// here and in ground_islands.cpp.

#include <array>
#include <cmath>

#include "builder.h"
#include "island_parts.h"
#include "island_shapes.h"
#include "pq/views/circuit/cables.h"
#include "pq/views/circuit/ortho.h"

namespace pq::views::project_patch {

namespace {

using graph::Point2;
using Look = Island::Look;

constexpr float kDockGap = 6.0f;                       // the closed tuning and groove blocks beside the track node
constexpr float kDockRow = 24.0f;                      // … opened: under it
constexpr float kRowGap = 78.0f, kIslandLess = 20.0f;  // between a row's blocks; between a block and an island (its line) less
constexpr float kSourceGap = 96.0f, kMixerGap = 90.0f;  // after the track node, before the mixer
constexpr float kStripGap = 18.0f;                     // over an opened group's Mix / oversampling strip
constexpr float kUnder = 56.0f;                        // between the rows under each other of one track
constexpr float kPad = 52.0f, kGap = 28.0f, kTopGap = 90.0f, kGutter = 150.0f;  // IslandArrangeParams
constexpr float kSumRing = 60.0f;                      // a Σ's size
constexpr float kNameGap = 34.0f, kNameRoom = kIslandNameRoom;  // a name in its island: over its row; to the line around it
constexpr float kNameMakes = 320.0f, kNameLess = 0.85f;  // the most a track's row gives way for its name; for how much of its size
constexpr float kRound = 70.0f;                        // the corners of a send's cable
constexpr float kBend = 110.0f;                        // … of a cable round islands (IS.16), wider the larger they are
constexpr float kToOut = 60.0f, kOutTurn = 70.0f;      // from the master's outline to its Out; across, where the cable comes from above or below
constexpr float kCorner = 0.045f, kMasterCorner = 0.2f;  // Island::corner (the whole song: a calm outline)
constexpr float kPutGap = 16.0f;                       // IS.7b: what the user has put somewhere: at least this far from the others

using Shape = IslandShape;
// How large an island is (the side of a square as large) when its margins start to grow with it, and how far they do.
struct Growth {
  float from, most;
};
constexpr Growth growthOf(Look look) {
  switch (look) {
    case Look::Track: return {1300.0f, 4.0f};
    case Look::Instrument:
    case Look::Effects: return {1400.0f, 3.0f};
    case Look::Nested: return {0.0f, 1.0f};  // (its neighbours in the group are near)
    case Look::Group: return {2400.0f, 8.0f};
    case Look::Master: return {5000.0f, 12.0f};
  }
  return {};
}
// In steps of a quarter, so that a knob more in a chain moves nothing.
float growth(Look look, float w, float h) noexcept {
  const Growth g = growthOf(look);
  const float r = g.from > 0.0f ? std::sqrt(std::max(0.0f, w * h)) / g.from : 1.0f;
  return r > 1.0f ? std::clamp(std::exp2(std::round(3.0f * std::log2(r)) / 3.0f), 1.0f, g.most) : 1.0f;
}
float outermost(const Shape& s) noexcept {
  float d = s.distance;
  for (const float o : s.outer) d = std::max(d, o);
  return d;
}
constexpr float nameSizeOf(Look look) {
  switch (look) {
    case Look::Track: return 64.0f;
    case Look::Instrument: return 28.0f;
    case Look::Effects: return 26.0f;
    case Look::Nested: return 18.0f;
    case Look::Group: return 104.0f;
    case Look::Master: return 140.0f;
  }
  return 0.0f;
}
float nameWidth(std::string_view s, float size) noexcept { return islandNameWidth(s, size); }

float handleOf(Point2 a, Point2 b) noexcept { return std::max(80.0f, 0.55f * std::fabs(b.x - a.x)); }

// From pts.back() to `b`: level out of the one and into the other.
void curveTo(std::vector<Point2>& pts, Point2 b) {
  const Point2 a = pts.back();
  if (a.y == b.y && b.x >= a.x) {
    pts.push_back(b);
    return;
  }
  const float h = handleOf(a, b);
  const auto n = static_cast<uint32_t>(std::clamp(std::hypot(b.x - a.x, b.y - a.y) / 24.0f, 12.0f, 64.0f));
  for (uint32_t i = 1; i <= n; ++i) {
    const float t = static_cast<float>(i) / static_cast<float>(n), u = 1.0f - t;
    const float c1 = 3.0f * u * u * t, c2 = 3.0f * u * t * t, c0 = u * u * u, c3 = t * t * t;
    pts.push_back({c0 * a.x + c1 * (a.x + h) + c2 * (b.x - h) + c3 * b.x, (c0 + c1) * a.y + (c2 + c3) * b.y});
  }
}
// Along `corners`, each rounded by up to `round`; a small step aside between two runs the same way: one soft bend.
void bendsTo(std::vector<Point2>& pts, std::span<const Point2> corners, float round) {
  for (size_t i = 0; i < corners.size(); ++i) {
    const Point2 a = pts.back(), c = corners[i];
    if (i + 1 == corners.size()) {
      pts.push_back(c);
      break;
    }
    const Point2 b = corners[i + 1];
    const float la = std::hypot(c.x - a.x, c.y - a.y), lb = std::hypot(b.x - c.x, b.y - c.y);
    if (i + 2 < corners.size() && lb < 1.6f * round) {
      const Point2 d = corners[i + 2];
      const float lc = std::hypot(d.x - b.x, d.y - b.y);
      if (la > 0.0f && lc > 0.0f && (c.x - a.x) * (d.x - b.x) + (c.y - a.y) * (d.y - b.y) > 0.99f * la * lc) {
        const float e = std::min({1.3f * round, la, i + 3 == corners.size() ? lc : 0.5f * lc}), ux = (c.x - a.x) / la, uy = (c.y - a.y) / la;
        const Point2 p{c.x - ux * e, c.y - uy * e}, q{b.x + ux * e, b.y + uy * e}, h1{p.x + ux * e, p.y + uy * e}, h2{q.x - ux * e, q.y - uy * e};
        for (int k = 0; k <= 20; ++k) {
          const float t = static_cast<float>(k) / 20.0f, u = 1.0f - t, w0 = u * u * u, w1 = 3.0f * u * u * t, w2 = 3.0f * u * t * t, w3 = t * t * t;
          pts.push_back({w0 * p.x + w1 * h1.x + w2 * h2.x + w3 * q.x, w0 * p.y + w1 * h1.y + w2 * h2.y + w3 * q.y});
        }
        ++i;
        continue;
      }
    }
    const float r = std::min({round, la, i + 2 == corners.size() ? lb : 0.5f * lb});
    if (r < 1.0f) {
      if (la > 0.0f) pts.push_back(c);
      continue;
    }
    const Point2 p{c.x + (a.x - c.x) / la * r, c.y + (a.y - c.y) / la * r}, q{c.x + (b.x - c.x) / lb * r, c.y + (b.y - c.y) / lb * r};
    for (int k = 0; k <= 16; ++k) {
      const float t = static_cast<float>(k) / 16.0f, u = 1.0f - t;
      const float w0 = u * u * u + 3.0f * u * u * t * 0.448f, w3 = t * t * t + 3.0f * u * t * t * 0.448f, wc = 1.0f - w0 - w3;
      pts.push_back({w0 * p.x + wc * c.x + w3 * q.x, w0 * p.y + wc * c.y + w3 * q.y});
    }
  }
}

// Whether `a` comes before `b` in a list by name: without upper and lower case, numbers by their value ("Take 9" before "Take 10").
bool nameBefore(std::string_view a, std::string_view b) noexcept {
  const auto digit = [](char c) { return c >= '0' && c <= '9'; };
  const auto low = [](char c) { return static_cast<uint8_t>(c >= 'A' && c <= 'Z' ? c + ('a' - 'A') : c); };
  size_t i = 0, k = 0;
  while (i < a.size() && k < b.size()) {
    if (digit(a[i]) && digit(b[k])) {
      while (i < a.size() && a[i] == '0') ++i;
      while (k < b.size() && b[k] == '0') ++k;
      size_t n = i, m = k;
      while (n < a.size() && digit(a[n])) ++n;
      while (m < b.size() && digit(b[m])) ++m;
      if (n - i != m - k) return n - i < m - k;
      if (const int c = a.substr(i, n - i).compare(b.substr(k, m - k)); c != 0) return c < 0;
      i = n, k = m;
      continue;
    }
    if (low(a[i]) != low(b[k])) return low(a[i]) < low(b[k]);
    ++i, ++k;
  }
  return a.size() - i < b.size() - k;
}

struct IslandsBuilder final : Builder, IslandParts {
  using Builder::Builder;

  bool trackNodes() const noexcept override { return true; }
  float mixerScale() const noexcept override { return 1.5f; }

  struct Box {
    float x0 = 1e30f, y0 = 1e30f, x1 = -1e30f, y1 = -1e30f;
    bool empty() const noexcept { return x1 < x0; }
    void add(float ax0, float ay0, float ax1, float ay1) {
      x0 = std::min(x0, ax0), y0 = std::min(y0, ay0), x1 = std::max(x1, ax1), y1 = std::max(y1, ay1);
    }
    bool meets(const Box& o, float room = 0.0f) const noexcept {
      return x0 < o.x1 + room && o.x0 < x1 + room && y0 < o.y1 + room && o.y0 < y1 + room;
    }
  };

  std::vector<uint32_t> capsuleOf;           // by node: its index in `capsules`, else kNone
  std::vector<std::vector<uint32_t>> wiresIn;  // the edges with both ends in one island: by region
  std::vector<std::vector<uint32_t>> cablesIn;  // … with those to its own sockets
  std::vector<std::vector<uint32_t>> cablesOn;  // the edges with both ends on one track, its opened groups' too: by band
  std::unordered_map<uint64_t, std::pair<uint32_t, uint32_t>> joins;  // by (from, to): a signal cable's ports
  std::vector<std::vector<Point2>> wayOut;   // by band: from its mixer to the Σ around it

  Island& islandOf(uint32_t capsule) { return out.islands[out.bands.size() + capsule]; }

  // ---- what is in what -------------------------------------------------------------------------------------------

  // The region (index in out.islands) a node stands in: the opened group around it, else its track.
  uint32_t holder(const Node& n) const {
    if (n.capsule != kNone && n.capsule < capsuleOf.size() && capsuleOf[n.capsule] != kNone)
      return static_cast<uint32_t>(out.bands.size()) + capsuleOf[n.capsule];
    return n.capsule == kNone ? n.band : kNone;  // (in a circuit area: in none of its own)
  }
  void sortWires() {
    wiresIn.assign(out.islands.size(), {});
    cablesIn.assign(out.islands.size(), {});
    cablesOn.assign(out.bands.size(), {});
    for (uint32_t k = 0; k < out.edges.size(); ++k) {
      const Edge& e = out.edges[k];
      const Node &a = out.nodes[e.from], &b = out.nodes[e.to];
      if (a.band == b.band && a.band < cablesOn.size()) cablesOn[a.band].push_back(k);
      if (const uint32_t h = holder(a); h != kNone && h == holder(b)) cablesIn[h].push_back(k);
      if (const uint32_t h = holder(a); h != kNone && h == holder(b) && holds(a, b)) wiresIn[h].push_back(k);
    }
  }

  void addWires(uint32_t region) {
    for (const uint32_t k : wiresIn[region]) {
      const Edge& e = out.edges[k];
      const Node &a = out.nodes[e.from], &b = out.nodes[e.to];
      addCable(outPin(a, e.fromPort), inPin(b, e.toPort), a.y + a.h, b.y + b.h, signalCable(e));
    }
  }

  // ---- opened groups ---------------------------------------------------------------------------------------------

  // Every opened group's outline, its rect (the outline's bounds) and its sockets on it, from the innermost out; each group
  // of a track where its own corner is (0, 0).
  void shapeGroups() {
    for (uint32_t c = 0; c < capsules.size(); ++c) {
      Node& n = out.nodes[capsules[c].node];
      if (n.capsule == kNone) n.x = n.y = 0.0f;
    }
    placeContents();  // (a group before those in it)
    reported.clear();
    if (ModelCache* mc = opt.layoutCache)
      for (size_t i = 0; i < mc->placed.size(); ++i)
        if (const ModelCache::Placed& q = mc->placed[i]; q.group != 0 && !q.wall) reported.emplace(uint64_t{q.device} << 1 | (q.pin ? 1u : 0u), i);
    for (uint32_t c = static_cast<uint32_t>(capsules.size()); c-- > 0;) {
      Node& cn = out.nodes[capsules[c].node];
      Island& is = islandOf(c);
      layInside(c);
      is.look = cn.instrument ? Look::Instrument : cn.capsule != kNone ? Look::Nested : Look::Effects;
      is.name = cn.title;
      if (cn.instrument && cn.voices != 1) is.tag = std::to_string(cn.voices == 0 ? doc::kDefaultGroupVoices : cn.voices) + " notes at once";
      for (const uint32_t k : cn.members) {
        const Node& m = out.nodes[k];
        if (k < capsuleOf.size() && capsuleOf[k] != kNone) inside.push_back(&islandOf(capsuleOf[k]).outline);
        else addMember(m);
      }
      addWires(static_cast<uint32_t>(out.bands.size()) + c);
      if (members.empty() && inside.empty()) members.push_back({cn.x, cn.y, cn.x + std::max(cn.w, 80.0f), cn.y + std::max(cn.h, 60.0f), 0.0f});
      if (cn.strip != kNone) addStripTo(cn);
      Box all;
      for (const IslandRect& r : members) all.add(r.x0, r.y0, r.x1, r.y1);
      for (const IslandOutline* o : inside) all.add(o->bounds.x0, o->bounds.y0, o->bounds.x1, o->bounds.y1);
      is.grow = growth(is.look, all.x1 - all.x0, all.y1 - all.y0);
      is.nameSize = is.name.empty() ? 0.0f : is.grow * nameSizeOf(is.look);
      reachSockets(c, all.y0 - is.grow * shapeOf(is.look).distance, all.y1 + is.grow * shapeOf(is.look).distance);
      build(is);
      const IslandRect& r = is.outline.bounds;
      cn.frameX0 = cn.x, cn.frameY0 = cn.y, cn.frameX1 = cn.x + cn.w, cn.frameY1 = cn.y + cn.h;  // (where its members' places count from)
      cn.pinTop = rowIn(cn, r.y0, r.y1) - r.y0;
      cn.x = r.x0, cn.y = r.y0, cn.w = r.x1 - r.x0, cn.h = r.y1 - r.y0;
      frameSockets(capsules[c].node);
      socketsOnLine(cn, is.outline);
      nameMembers(cn.members, static_cast<uint32_t>(out.bands.size()) + c);
    }
  }

  // IS.8c: an opened group in this one is an island now, larger than the frame the layouter knew when it put it beside its
  // neighbours: they are laid out again by the sizes everything has here, from the inside out, each build anew. So what is open
  // decides where things stand, not in which order it was opened. A block with a stored place in the group stays there.
  std::unordered_map<uint64_t, size_t> reported;  // of ModelCache::placed: by member << 1, a group's slot + 1
  void layInside(uint32_t c) {
    Capsule& cap = capsules[c];
    Node& cn = out.nodes[cap.node];
    if (std::none_of(cn.members.begin(), cn.members.end(), [&](uint32_t n) { return isIsland(n); })) return;
    const doc::Device* g = deviceOf(cn.device);
    const auto t = trackById.find(out.bands[cn.band].track.value);
    if (g == nullptr || t == trackById.end()) return;
    const float k = out.nodes[cn.members.front()].frameScale > 0.0f ? out.nodes[cn.members.front()].frameScale : 1.0f;
    std::vector<uint32_t> kids;
    kids.reserve(cap.rel.size());
    for (const auto& [n, r] : cap.rel) kids.push_back(n);
    Node slot;
    std::vector<Point2> rel;
    circuitLayout(*g, *t->second, kids, slot, rel, {}, true, k);
    float x0 = 1e30f;
    for (size_t i = 1; i + 1 < rel.size(); ++i) x0 = std::min(x0, rel[i].x);
    const float ox = m::kCapsulePad, oy = m::kCapsuleTitle + m::kCapsulePad;  // (scaleCapsule: from there on it is scaled)
    const auto report = [&](doc::DeviceId d, bool pin) -> ModelCache::Placed* {
      const auto it = reported.find(uint64_t{d.value} << 1 | (pin ? 1u : 0u));
      return it != reported.end() ? &opt.layoutCache->placed[it->second] : nullptr;
    };
    for (size_t i = 1; i + 1 < kids.size(); ++i) {
      Node& n = out.nodes[kids[i]];
      if (placeIn(n.device, g->id)) continue;
      const float dx = std::round(cn.x + cn.fitL + rel[i].x - x0 - n.x), dy = std::round(cn.y + rel[i].y - n.y);
      if (dx != 0.0f || dy != 0.0f) shift(kids[i], dx, dy);
      Point2& r = cap.rel[i].second;
      r.x += dx, r.y += dy;
      if (ModelCache::Placed* q = report(n.device, false)) {
        q->x = ox + (r.x - ox) / k, q->y = oy + (r.y - oy) / k;
        if (isIsland(kids[i])) q->w = n.w / k, q->h = n.h / k;
      }
    }
    if (ModelCache::Placed* q = report(g->id, true)) {
      cn.pinTop = slot.pinTop;
      q->x = oy + (slot.pinTop - oy) / k;
    }
  }
  void namesIn(const Node& cn) {
    for (const uint32_t n : cn.members)
      if (isIsland(n)) {
        if (const Island& in = islandOf(capsuleOf[n]); in.nameSize > 0.0f)
          taken.push_back({in.nameX, in.nameY - 0.5f * in.nameSize, in.nameX + nameWidth(in.name, in.nameSize), in.nameY + 0.5f * in.nameSize, 0.0f});
        namesIn(out.nodes[n]);
      }
  }

  // IS.8: an opened group's Mix / oversampling strip, with its preset: one more thing in it, under what stands at its right end
  // (`members`, `inside`: all of that so far).
  void addStripTo(const Node& cn) {
    Node& s = out.nodes[cn.strip];
    const doc::Device* g = deviceOf(cn.device);
    const doc::StripPreset preset = g != nullptr ? doc::stripPresetOf(*g) : doc::StripPreset::None;
    const float k = cn.groupIn != kNone ? out.nodes[cn.groupIn].scale : 1.0f;
    Box all;
    for (const IslandRect& r : members) all.add(r.x0, r.y0, r.x1, r.y1);
    for (const IslandOutline* o : inside) all.add(o->bounds.x0, o->bounds.y0, o->bounds.x1, o->bounds.y1);
    const float w = stripWidth(s.mixBar, preset, (all.x1 - all.x0) / k);
    s.scale = k, s.w = w * k, s.h = doc::kStripH * k;
    s.x = std::round(std::max(all.x1 - s.w, std::min(all.x0, 0.5f * (all.x0 + all.x1 - s.w))));
    const float room = kStripGap * k;
    float y = all.y0;
    auto under = [&](float x0, float x1, float y1) {
      if (x0 < s.x + s.w + room && x1 > s.x - room) y = std::max(y, y1 + room);
    };
    for (const IslandRect& r : members) under(r.x0, r.x1, r.y1);
    for (const IslandOutline* o : inside) {  // (what of its line is over the strip, not its lowest place anywhere)
      const std::span<const Point2> line = o->line(0);
      for (size_t i = 0; i + 1 < line.size(); ++i) under(std::min(line[i].x, line[i + 1].x), std::max(line[i].x, line[i + 1].x), std::max(line[i].y, line[i + 1].y));
    }
    s.y = std::round(y);
    addMember(s);
    if (s.inputs.empty()) return;
    doc::Panel bare;
    bare.width = w;
    const doc::Panel face = doc::withStrip(bare, cn.device, doc::DeviceId{1}, false, preset);  // (as its face has it)
    for (const doc::PanelElement& e : face.elements)
      if (e.id == doc::kStripMixId) s.inputs[0].ax = (e.x + 0.5f * e.w) * k, s.inputs[0].ay = (e.y + 0.5f * e.h) * k;
  }
  static float stripWidth(bool mix, doc::StripPreset preset, float inside) {  // (a bar gives way in a narrow group, in steps: a width is a face)
    using enum doc::StripPreset;
    const float most = preset == None ? 200.0f : m::kStripMaxW, least = preset == None ? 128.0f : 184.0f;
    return mix ? std::clamp(8.0f * std::floor(inside / 8.0f), least, most) : preset == Named ? 176.0f : preset == Unnamed ? 110.0f : m::kStripOsOnlyW;
  }

  // IS.8c: the main sockets stand at the height of the row, which may be off the block their cable goes to: the island reaches as
  // far out there as at that block, so the signal goes on from left to right. y0, y1: the island's top and bottom.
  static float rowIn(const Node& cn, float y0, float y1) {
    const float least = y0 + m::kCapsuleTitle + 8.0f;
    return std::clamp(cn.y + cn.pinTop, least, std::max(least, y1 - 8.0f));
  }
  void reachSockets(uint32_t c, float y0, float y1) {
    const Node& cn = out.nodes[capsules[c].node];
    const float row = rowIn(cn, y0, y1);
    std::optional<Point2> first, last;
    for (const uint32_t k : cablesIn[out.bands.size() + c]) {
      const Edge& e = out.edges[k];
      if (e.from == cn.groupIn && e.fromPort == 0)
        if (const Point2 at = inPin(out.nodes[e.to], e.toPort); !first || at.x < first->x) first = at;
      if (e.to == cn.groupOut && e.toPort == 0)
        if (const Point2 at = outPin(out.nodes[e.from], e.fromPort); !last || at.x > last->x) last = at;
    }
    for (const std::optional<Point2>& end : {first, last})
      if (end && std::fabs(end->y - row) > 1.0f) cables.push_back({*end, {end->x, row}, 0.0f});
  }

  // The sockets' rows are frameSockets'; here each goes from the bounds' edge to where the line is at its height.
  void socketsOnLine(Node& cn, const IslandOutline& o) {
    const std::span<const Point2> line = o.line(0);
    auto settle = [&](std::vector<Port>& ports, uint32_t terminal, bool left) {
      std::vector<Port>* twin = terminal == kNone ? nullptr : left ? &out.nodes[terminal].outputs : &out.nodes[terminal].inputs;
      for (size_t i = 0; i < ports.size(); ++i) {
        if (ports[i].y < 0.0f) continue;
        const float y = cn.y + ports[i].y;
        float at = left ? 1e30f : -1e30f;
        for (size_t k = 0; k + 1 < line.size(); ++k) {
          const Point2 a = line[k], b = line[k + 1];
          if ((a.y > y) == (b.y > y)) continue;
          const float x = a.x + (b.x - a.x) * (y - a.y) / (b.y - a.y);
          at = left ? std::min(at, x) : std::max(at, x);
        }
        if (std::fabs(at) > 1e29f) continue;
        ports[i].x = at - (left ? cn.x : cn.x + cn.w);
        if (twin != nullptr && i < twin->size()) (*twin)[i].x = ports[i].x;
      }
    };
    settle(cn.inputs, cn.groupIn, true);
    settle(cn.outputs, cn.groupOut, false);
  }

  static void moveNode(Node& n, float dx, float dy) {
    n.x += dx, n.y += dy;
    n.frameX0 += dx, n.frameY0 += dy, n.frameX1 += dx, n.frameY1 += dy;
  }
  // Block `n` with all that is in it.
  void shift(uint32_t n, float dx, float dy) {
    Node& nd = out.nodes[n];
    moveNode(nd, dx, dy);
    if (n >= capsuleOf.size() || capsuleOf[n] == kNone) return;
    Island& is = islandOf(capsuleOf[n]);
    is.outline.translate(dx, dy);
    is.nameX += dx, is.nameY += dy;
    if (nd.groupIn != kNone) out.nodes[nd.groupIn].x += dx, out.nodes[nd.groupIn].y += dy;
    if (nd.groupOut != kNone) out.nodes[nd.groupOut].x += dx, out.nodes[nd.groupOut].y += dy;
    if (nd.strip != kNone) out.nodes[nd.strip].x += dx, out.nodes[nd.strip].y += dy;
    for (const uint32_t k : nd.members) shift(k, dx, dy);
  }
  bool isIsland(uint32_t n) const { return n < capsuleOf.size() && capsuleOf[n] != kNone; }

  // ---- a track's row ---------------------------------------------------------------------------------------------

  // The signal cable from `from` to `to`: its port at either end; `none` without one.
  std::pair<uint32_t, uint32_t> between(uint32_t from, uint32_t to, std::pair<uint32_t, uint32_t> none) const {
    const auto it = joins.find(uint64_t{from} << 32 | to);
    return it != joins.end() ? it->second : none;
  }
  void findJoins() {
    joins.clear();
    for (const Edge& e : out.edges)
      if (signalCable(e)) joins.try_emplace(uint64_t{e.from} << 32 | e.to, e.fromPort, e.toPort);
  }

  // How far under its top a block's port is where a signal cable leaves or comes in: its pin, or half way down its outline
  // (orbit()'s default side).
  float portY(const Node& n, uint32_t port, bool input) {
    if (isRound(n) && (input ? inOrbits(n) && port == static_cast<uint32_t>(n.mainIn) : outOrbits(n) && port == 0))
      if (const circuit::Outline o = outlineOf(n); o.valid()) return o.centre().y - n.y;
    return (input ? inPin(n, port) : outPin(n, port)).y - n.y;
  }

  // The order in which the signal runs through a track's blocks, by its cables. `way`: the longest way from the track node to
  // the mixer, which is the row. What feeds back (a delay's loop) is no way on: that cable runs backwards.
  struct Order {
    std::vector<uint32_t> sorted, way;
    std::unordered_map<uint32_t, std::vector<uint32_t>> to, from;  // cables on, cables in (without those that feed back)
  };
  Order orderOf(uint32_t bi) const {
    const Band& b = out.bands[bi];
    Order o;
    std::unordered_map<uint32_t, std::vector<uint32_t>> next;
    std::unordered_map<uint32_t, uint8_t> state;  // 0 not seen, 1 on the way to it, 2 done
    for (const uint32_t d : b.devices)
      if (stackUnder.count(d) == 0) state[d] = 0;
    auto join = [&](uint32_t a, uint32_t c) {
      std::vector<uint32_t>& v = next[a];
      if (a != c && std::find(v.begin(), v.end(), c) == v.end()) v.push_back(c);
    };
    const std::vector<uint32_t> path = spineBlocks(b);
    uint32_t before = b.source;
    auto on = [&](uint32_t n) {
      if (before != kNone) join(before, n);
      before = n;
    };
    for (const uint32_t n : path)
      if (state.count(n) != 0) on(n);
    if (b.mixer != kNone) on(b.mixer);
    for (const uint32_t k : cablesOn[bi])
      if (const Edge& e = out.edges[k]; signalCable(e) && (state.count(e.from) != 0 || e.from == b.source) && (state.count(e.to) != 0 || e.to == b.mixer))
        join(e.from, e.to);
    // Depth first: what is still open when a cable comes back to it is the start of a loop.
    std::vector<std::pair<uint32_t, size_t>> todo;
    auto visit = [&](uint32_t n) {
      if (state[n] != 0) return;
      state[n] = 1;
      todo.assign(1, {n, 0});
      while (!todo.empty()) {
        const auto [at, k] = todo.back();
        if (k >= next[at].size()) {
          state[at] = 2;
          o.sorted.push_back(at);
          todo.pop_back();
          continue;
        }
        ++todo.back().second;
        const uint32_t c = next[at][k];
        uint8_t& s = state[c];
        if (s == 1) continue;
        o.to[at].push_back(c), o.from[c].push_back(at);
        if (s == 0) s = 1, todo.push_back({c, 0});
      }
    };
    if (b.source != kNone) visit(b.source);
    for (const uint32_t n : path) visit(n);
    for (const uint32_t d : b.devices)
      if (stackUnder.count(d) == 0) visit(d);
    // (The last done first: the mixer's end of the longest ways.)
    std::unordered_map<uint32_t, std::pair<int, uint32_t>> best;  // how many blocks to the mixer, the next one
    for (const uint32_t n : o.sorted) {
      std::pair<int, uint32_t> m{n == b.mixer ? 0 : -1, kNone};
      for (const uint32_t c : o.to[n])
        if (const int k = best.count(c) != 0 ? best[c].first : -1; k >= 0 && k + 1 > m.first) m = {k + 1, c};
      best[n] = m;
    }
    for (uint32_t n = b.source != kNone ? b.source : path.empty() ? kNone : path[0]; n != kNone; n = best.count(n) != 0 ? best[n].second : kNone)
      if (n != b.source && n != b.mixer) o.way.push_back(n);
    std::reverse(o.sorted.begin(), o.sorted.end());
    std::erase_if(o.sorted, [&](uint32_t n) { return n == b.source || n == b.mixer; });
    return o;
  }

  // Its Σ's or track node's pin at y = 0, its left edge at x = 0. The longest way in one row, each block where the cable into it
  // runs level; the others under it: each right of what feeds it, a modulator under what it moves.
  void placeRow(uint32_t bi) {
    Band& b = out.bands[bi];
    const Order o = orderOf(bi);
    std::unordered_map<uint32_t, float> right;  // where a block (with the chains under it) ends
    std::vector<IslandRect> placed;
    auto level = [&](uint32_t last, uint32_t n) {  // n's top for a level cable from `last`
      const Node& nd = out.nodes[n];
      const std::pair<uint32_t, uint32_t> main{0u, nd.mainIn >= 0 ? static_cast<uint32_t>(nd.mainIn) : 0u}, ports = last != kNone ? between(last, n, main) : main;
      const float from = last != kNone && !out.nodes[last].outputs.empty() ? out.nodes[last].y + portY(out.nodes[last], ports.first, false) : 0.0f;
      return from - (nd.inputs.empty() ? portY(nd, 0, false) : portY(nd, ports.second, true));
    };
    auto put = [&](uint32_t n, float x, float y) {
      const Node& nd = out.nodes[n];
      shift(n, x - nd.x, y - nd.y);
      placed.push_back({nd.x, nd.y, nd.x + nd.w, nd.y + nd.h, 0.0f});
      right[n] = nd.x + nd.w;
    };
    auto gap = [&](uint32_t a, uint32_t n) { return (a == b.source ? kSourceGap : kRowGap) - (isIsland(a) != isIsland(n) ? kIslandLess : 0.0f); };
    if (b.source != kNone) {
      Node& s = out.nodes[b.source];
      s.x = 0.0f;
      s.y = -(outPin(s, 0).y - s.y);
      dock(b, s);
      for (const uint32_t n : {b.source, b.tuning, b.groove, b.audioIn})
        if (n != kNone) placed.push_back({out.nodes[n].x, out.nodes[n].y, out.nodes[n].x + out.nodes[n].w, out.nodes[n].y + out.nodes[n].h, 0.0f});
      right[b.source] = s.w;
    }
    const float start = b.source != kNone ? right[b.source] + kSourceGap : 0.0f;
    // The racks' other chains under the one on the path, the column as wide as its widest.
    std::unordered_map<uint32_t, std::vector<uint32_t>> stacks;
    for (const uint32_t d : stackOrder) {
      if (out.nodes[d].band != bi) continue;
      uint32_t a = stackUnder.at(d);
      for (uint32_t guard = 0; stackUnder.count(a) != 0 && guard < 4096; ++guard) a = stackUnder.at(a);
      stacks[a].push_back(d);
    }
    // How far right n stands: after everything that feeds it.
    auto after = [&](uint32_t n) {
      float x = -1e30f;
      if (const auto it = o.from.find(n); it != o.from.end())
        for (const uint32_t a : it->second)
          if (const auto r = right.find(a); r != right.end()) x = std::max(x, r->second + gap(a, n));
      return x > -1e29f ? x : start;
    };
    // The highest place at x under the row where nothing is in the way: beside what feeds it if there is room.
    auto below = [&](uint32_t n, float x, uint32_t feeds) {
      const Node& nd = out.nodes[n];
      const float room = 0.5f * kRowGap;
      auto meets = [&](float y, float* under) {
        bool any = false;
        for (const IslandRect& r : placed)
          if (r.x0 < x + nd.w + room && r.x1 > x - room && r.y0 < y + nd.h + kUnder && r.y1 > y - kUnder) {
            any = true;
            if (under != nullptr) *under = std::max(*under, r.y1 + kUnder + 0.5f);
          }
        return any;
      };
      if (feeds != kNone)
        if (const float y = level(feeds, n); !meets(y, nullptr)) return y;
      float y = 0.0f;
      for (size_t guard = 0; guard <= placed.size(); ++guard)
        if (float under = y; !meets(y, &under)) break;
        else y = under;
      return y;
    };
    std::vector<uint32_t> later;  // off the row, their place across known
    std::unordered_map<uint32_t, float> across;
    uint32_t last = b.source;
    for (const uint32_t n : o.sorted) {
      const float x = after(n);
      if (std::find(o.way.begin(), o.way.end(), n) == o.way.end()) {
        across[n] = x, right[n] = x + out.nodes[n].w;
        later.push_back(n);
        continue;
      }
      put(n, x, level(last, n));
      last = n;
      const auto it = stacks.find(n);
      if (it == stacks.end()) continue;
      float under = out.nodes[n].y + out.nodes[n].h, wide = right[n];
      for (const uint32_t d : it->second) {
        put(d, x, under + kUnder);
        const Node& nd = out.nodes[d];
        under = nd.y + nd.h, wide = std::max(wide, nd.x + nd.w);
      }
      right[n] = wide;
    }
    if (b.mixer != kNone) {
      Node& mx = out.nodes[b.mixer];
      float x = last != kNone ? right[last] : 0.0f;
      if (const auto it = o.from.find(b.mixer); it != o.from.end())
        for (const uint32_t a : it->second) x = std::max(x, right[a]);
      mx.x = x + (last != kNone ? kMixerGap : 0.0f), mx.y = level(last, b.mixer);
      b.mixerX0 = mx.x;
      placed.push_back({mx.x, mx.y, mx.x + mx.w, mx.y + mx.h, 0.0f});
      if (b.output != kNone) {  // the master's Out: outside its island
        Node& at = out.nodes[b.output];
        at.x = mx.x + mx.w + outermost(shapeOf(Look::Master)) + 60.0f;
        at.y = level(b.mixer, b.output);
      }
    }
    // What nothing feeds: as near to what it feeds as it goes, or under what it moves.
    std::unordered_map<uint32_t, uint32_t> moves;
    for (const uint32_t k : cablesOn[bi])
      if (const Edge& e = out.edges[k]; across.count(e.from) != 0 && right.count(e.to) != 0 && !signalCable(e)) moves.try_emplace(e.from, e.to);
    for (size_t k = later.size(); k-- > 0;) {
      const uint32_t n = later[k];
      if (o.from.count(n) != 0) continue;
      float x = 1e30f;
      if (const auto it = o.to.find(n); it != o.to.end())
        for (const uint32_t c : it->second) x = std::min(x, (across.count(c) != 0 ? across[c] : out.nodes[c].x) - gap(n, c) - out.nodes[n].w);
      if (x > 1e29f)
        if (const auto it = moves.find(n); it != moves.end()) x = across.count(it->second) != 0 ? across[it->second] : out.nodes[it->second].x;
      if (x < 1e29f) across[n] = std::max(start, x);
    }
    for (const uint32_t n : later) {
      const auto it = o.from.find(n);
      uint32_t feeds = kNone;
      if (it != o.from.end())
        for (const uint32_t a : it->second)
          if (across.count(a) != 0) feeds = a;  // (one off the row itself)
      put(n, across[n], below(n, across[n], feeds));
    }
  }

  // IS.7b: what the user has put somewhere on this island (a block, the mixer) stands so far from where the row begins, whatever is
  // wired to it or happens in the row; its place in the row stays free. The row keeps its line: what has come to lie in the way of
  // something put there sends it off, up, down or to a side, whichever is least, each build anew (so it comes back). Of two put on
  // each other the one further out goes.
  std::unordered_map<uint64_t, Point2> byHand;  // by keyOf
  std::vector<std::pair<uint32_t, Point2>> hands;
  std::vector<IslandRect> stands;
  static uint64_t keyOf(uint32_t id, doc::PlacePart part) noexcept { return uint64_t{id} << 3 | static_cast<uint64_t>(part); }
  void findPlaces() {
    byHand.clear();
    if (!p.circuitPlaces || !opt.layout) return;
    for (const doc::CircuitPlace& at : p.circuitPlaces->of(*opt.layout).places)
      if (at.key.part == doc::PlacePart::Block || at.key.part == doc::PlacePart::Mixer) byHand.emplace(keyOf(at.key.id, at.key.part), Point2{at.x, at.y});
  }
  const Point2* handOf(uint32_t n) const {
    if (byHand.empty()) return nullptr;
    const Node& nd = out.nodes[n];
    const auto it = byHand.find(nd.kind == NodeKind::Mixer ? keyOf(out.bands[nd.band].track.value, doc::PlacePart::Mixer) : keyOf(nd.device.value, doc::PlacePart::Block));
    return it != byHand.end() ? &it->second : nullptr;
  }
  void placeHands(uint32_t bi) {
    if (byHand.empty()) return;
    const Band& b = out.bands[bi];
    if (b.source == kNone) return;
    const auto rect = [&](uint32_t n) { return IslandRect{out.nodes[n].x, out.nodes[n].y, out.nodes[n].x + out.nodes[n].w, out.nodes[n].y + out.nodes[n].h, 0.0f}; };
    hands.clear(), stands.clear();
    const auto sort = [&](uint32_t n) {
      if (const Point2* at = handOf(n)) hands.push_back({n, *at});
      else stands.push_back(rect(n));
    };
    for (const uint32_t n : {b.source, b.tuning, b.groove, b.audioIn})
      if (n != kNone) stands.push_back(rect(n));
    for (const uint32_t d : b.devices) sort(d);
    if (b.mixer != kNone) sort(b.mixer);
    std::stable_sort(hands.begin(), hands.end(), [](const auto& a, const auto& c) { return a.second.x + std::fabs(a.second.y) < c.second.x + std::fabs(c.second.y); });
    const Point2 from{out.nodes[b.source].x, outPin(out.nodes[b.source], 0).y};
    for (const auto& [n, at] : hands) {
      const float x = out.nodes[n].x, y = out.nodes[n].y;
      shift(n, from.x + at.x - x, from.y + at.y - y);
      const IslandRect r = rect(n);
      const Point2 off = wayOff({&r, 1}, stands, kPutGap, kPutGap, !holdsTracks(b));
      if (off.x != 0.0f || off.y != 0.0f) shift(n, off.x, off.y);
      if (n == b.mixer && b.output != kNone) shift(b.output, out.nodes[n].x - x, out.nodes[n].y - y);  // (the master's Out stays level with it)
      stands.push_back(rect(n));
    }
  }
  // Of a group's (the master's) row: put left of it, among what is in the island (IslandLoose).
  bool isLoose(const Band& b, uint32_t n) const { return holdsTracks(b) && b.source != kNone && out.nodes[n].x < out.nodes[b.source].x && handOf(n) != nullptr; }

  // The tuning and the groove block at the track node: closed ones at its left edge, opened ones under it; an audio track's
  // Audio In under its left corner.
  void dock(const Band& b, const Node& s) {
    float left = s.x - kDockGap, right = s.x + s.w, y = s.y + s.h + kDockRow;
    if (b.audioIn != kNone) {
      Node& n = out.nodes[b.audioIn];
      n.x = s.x, n.y = s.y + s.h + kDockGap;
      y = n.y + n.h + kDockRow;
    }
    for (const uint32_t d : {b.tuning, b.groove}) {
      if (d == kNone) continue;
      Node& n = out.nodes[d];
      if (n.expanded) {
        n.x = right - n.w, n.y = y;
        right = n.x - kDockRow;
      } else {
        n.x = left - n.w, n.y = s.y + 0.5f * (s.h - n.h);
        left = n.x - kDockGap;
      }
    }
  }

  // Its own blocks and the opened groups among them, for its outline.
  void addRow(const Band& b, uint32_t bi) {
    for (const uint32_t n : {b.source, b.tuning, b.groove, b.audioIn, b.mixer})
      if (n != kNone) addMember(out.nodes[n]);
    for (const uint32_t d : b.devices)
      if (isIsland(d)) inside.push_back(&islandOf(capsuleOf[d]).outline);
      else addMember(out.nodes[d]);
    addWires(bi);
  }
  Box rowBox(const Band& b) const {
    Box r;
    auto add = [&](uint32_t n) {
      if (n != kNone && !isLoose(b, n)) r.add(out.nodes[n].x, out.nodes[n].y, out.nodes[n].x + out.nodes[n].w, out.nodes[n].y + out.nodes[n].h);
    };
    for (const uint32_t n : {b.source, b.tuning, b.groove, b.audioIn, b.mixer}) add(n);
    for (const uint32_t d : b.devices) add(d);
    return r;
  }

  // ---- all of it -------------------------------------------------------------------------------------------------

  static bool holdsTracks(const Band& b) noexcept { return b.kind == doc::TrackKind::Group || b.kind == doc::TrackKind::Master; }

  uint32_t around(uint32_t bi) const {  // the band whose island band `bi`'s is in
    return bi == out.master ? kNone : out.bands[bi].parent >= 0 ? static_cast<uint32_t>(out.bands[bi].parent) : out.master;
  }
  // A group's or the master's margins, by about how large it comes out (about_): never narrower than those in it. Whether they are
  // others now.
  void growAround(uint32_t bi, Island& is, int pass) {
    float g = 1.0f;
    if (pass > 0) g = growth(is.look, about_[bi].x, about_[bi].y);
    for (uint32_t c = 0; c < out.bands.size(); ++c)
      if (c != bi && around(c) == bi) g = std::max(g, out.islands[c].grow);
    const Box& row = laid[bi];
    const float base = nameSizeOf(is.look), room = std::max({1.5f * (row.empty() ? 0.0f : row.x1 - row.x0), nameWidth(is.name, base), pass > 0 ? 0.16f * about_[bi].x : 0.0f});
    is.nameSize = is.name.empty() ? 0.0f : std::min(g * base, base * room / std::max(1.0f, nameWidth(is.name, base)));
    is.grow = g;
  }
  // What the arranger knows of band `bi`: its row (a track's: the room its island takes) and the name over a group's.
  void boxOf(uint32_t bi, IslandBox& x, Point2& corner) {
    const Band& b = out.bands[bi];
    Island& is = out.islands[bi];
    Box r = rowBox(b);
    if (holdsTracks(b)) {  // its outline goes round what is in it: when that has its place
      const Shape s = grown(shapeOf(is.look), is.grow);
      float least = 1e30f;  // the outer lines of those in it reach that far already
      for (uint32_t c = 0; c < out.bands.size(); ++c)
        if (c != bi && around(c) == bi) {
          const Shape in = grown(shapeOf(out.islands[c].look), out.islands[c].grow);
          least = std::min(least, outermost(in) - in.distance);
        }
      x.pad = least < 1e29f ? std::max(kPad, outermost(s) - least + 4.0f) : kPad;
      x.room = std::sqrt(is.grow);
      const float over = outermost(s) - x.pad;
      float top = r.y0;
      if (is.nameSize > 0.0f) {  // its name over its own row, in the room the row takes
        const float w = nameWidth(is.name, is.nameSize), h = is.nameSize, inset = s.distance - kNameRoom * is.grow;
        is.nameX = std::max(r.x0, 0.5f * (r.x0 + r.x1 - w)), is.nameY = r.y0 - kNameGap * std::sqrt(is.grow) - 0.5f * h;
        top = std::min(top, is.nameY - 0.5f * h + inset);
        r.x1 = std::max(r.x1, is.nameX + w - inset);
      }
      r.x1 += over, r.y0 = top - over, r.y1 += over;
      if (b.lastMember == kNone && b.kind == doc::TrackKind::Group) r.x0 -= over;
    } else {
      const IslandRect& o = is.outline.outerBounds;
      r = {o.x0 + kPad, o.y0 + kPad, o.x1 - kPad, o.y1 - kPad};
    }
    corner = {r.x0, r.y0};
    x.id = b.track.value;
    x.parent = b.parent < 0 ? kNoIsland : static_cast<uint32_t>(b.parent);
    x.kind = b.kind == doc::TrackKind::Master ? IslandKind::Master : b.kind == doc::TrackKind::Group ? IslandKind::Group
             : b.kind == doc::TrackKind::Return ? IslandKind::Return : IslandKind::Track;
    x.w = r.x1 - r.x0, x.h = r.y1 - r.y0;
    x.inY = -r.y0;
    x.over = holdsTracks(b) || byHand.empty() ? 0.0f : laid[bi].x0 - rowBox(b).x0;
    const Point2 from = b.mixer != kNone ? outPin(out.nodes[b.mixer], 0) : Point2{r.x1, 0.0f};
    x.outX = from.x - r.x0, x.outY = from.y - r.y0;
  }

  void arrange() override {
    const auto bands = static_cast<uint32_t>(out.bands.size());
    out.nudged = false;
    for (Node& n : out.nodes) applyScale(n);
    out.islands.resize(bands + capsules.size());
    capsuleOf.assign(out.nodes.size(), kNone);
    for (uint32_t c = 0; c < capsules.size(); ++c) capsuleOf[capsules[c].node] = c;
    for (uint32_t bi = 0; bi < bands; ++bi)
      if (const uint32_t s = out.bands[bi].source; s != kNone && out.nodes[s].kind == NodeKind::Sum) {  // a ring (scene.cpp)
        Node& n = out.nodes[s];
        n.w = n.h = kSumRing;
        for (std::vector<Port>* ports : {&n.inputs, &n.outputs})
          for (Port& q : *ports) q.y = 0.5f * kSumRing;
      }
    sortWires();
    findJoins();
    findPlaces();
    shapeGroups();
    std::vector<IslandBox> boxes(bands);
    std::vector<Point2> corner(bands);  // of its row in the row's own units
    laid.assign(bands, {});
    for (uint32_t bi = 0; bi < bands; ++bi) {
      placeRow(bi);
      laid[bi] = rowBox(out.bands[bi]);
      placeHands(bi);
      nameMembers(out.bands[bi].devices, bi);
      const Band& b = out.bands[bi];
      Island& is = out.islands[bi];
      is.name = b.name;
      is.look = b.kind == doc::TrackKind::Master ? Look::Master : b.kind == doc::TrackKind::Group ? Look::Group : Look::Track;
      if (holdsTracks(b)) continue;
      const Box& r = laid[bi];  // (how far something is dragged off makes no difference to how large its name is)
      is.grow = growth(is.look, r.x1 - r.x0, r.y1 - r.y0);
      is.nameSize = is.name.empty() ? 0.0f : is.grow * nameSizeOf(is.look);
      addRow(b, bi);
      build(is);
      if (is.nameSize > 0.0f) nameTrack(bi, is);
    }
    // The groups' and the master's margins and names go by how large they come out.
    if (opt.layoutCache != nullptr && opt.layoutCache->arranger == nullptr) opt.layoutCache->arranger = std::make_shared<IslandArranger>();
    IslandArranger& arranger = opt.layoutCache != nullptr ? *opt.layoutCache->arranger : here_;
    const IslandArrangeParams params{.aspect = opt.aspect, .pad = kPad, .gap = kGap, .topGap = kTopGap, .gutter = kGutter};
    for (int pass = 0; pass < 2; ++pass) {  // (the first as if all of it were new: the same whatever was kept)
      for (uint32_t bi = bands; bi-- > 0;) {  // (what is in a group before it)
        const Band& b = out.bands[bi];
        Island& is = out.islands[bi];
        if (holdsTracks(b) && bi != out.master) growAround(bi, is, pass);
        boxOf(bi, boxes[bi], corner[bi]);
      }
      if (out.master != kNone) {
        growAround(out.master, out.islands[out.master], pass);
        boxOf(out.master, boxes[out.master], corner[out.master]);
      }
      if (pass == 0) {
        sizeUp(boxes);
        continue;
      }
      takeHomes(boxes);
      shapes(arranger, params, boxes, corner);
    }
    if (opt.layoutCache != nullptr) opt.layoutCache->arranged = arranger.runs();
    tellHomes(shape_->homes);
    // From the outermost in: every island's origin, then its row's blocks.
    std::vector<Point2>& origin = origin_;
    origin.assign(bands, {});
    std::vector<Point2> move(bands);
    if (out.master != kNone) origin[out.master] = {0.0f, 0.0f};
    for (uint32_t bi = 0; bi < bands; ++bi) {
      const IslandPlace& q = shape_->places[bi];
      if (bi != out.master) {
        const uint32_t up = out.bands[bi].parent >= 0 ? static_cast<uint32_t>(out.bands[bi].parent) : out.master;
        const Point2 o = up != kNone ? origin[up] : Point2{0.0f, 0.0f};
        origin[bi] = {o.x + q.x, o.y + q.y};
      }
      move[bi] = {std::round(origin[bi].x + q.rowX - corner[bi].x), std::round(origin[bi].y + q.rowY - corner[bi].y)};
    }
    for (Node& n : out.nodes)
      if (n.band < bands) moveNode(n, move[n.band].x, move[n.band].y);
    auto translate = [](Island& is, Point2 d) {
      is.outline.translate(d.x, d.y);
      is.nameX += d.x, is.nameY += d.y;
      is.nameRoom.x0 += d.x, is.nameRoom.x1 += d.x, is.nameRoom.y0 += d.y, is.nameRoom.y1 += d.y;
    };
    for (uint32_t bi = 0; bi < bands; ++bi) translate(out.islands[bi], move[bi]), out.islands[bi].x = origin[bi].x, out.islands[bi].y = origin[bi].y;
    for (uint32_t c = 0; c < capsules.size(); ++c) translate(islandOf(c), move[out.nodes[capsules[c].node].band]);
    const std::vector<float>& off = shape_->loose;
    for (size_t i = 0; i < loose.size() && i < off.size(); ++i)
      if (off[i] != 0.0f) shift(looseNodes[i], 0.0f, off[i]);
    ways(origin);
    for (uint32_t bi = bands; bi-- > 0;)  // (a group before those in it: the innermost first)
      if (out.bands[bi].kind == doc::TrackKind::Group) shapeAround(bi);
    if (out.master != kNone) shapeAround(out.master), placeOut();
    for (uint32_t bi = 0; bi < bands; ++bi) {
      out.islands[bi].way = wayOut[bi];
      Band& b = out.bands[bi];
      const IslandRect& r = out.islands[bi].outline.bounds;
      b.x0 = r.x0, b.x1 = b.baseX1 = r.x1, b.y = r.y0, b.h = b.baseH = r.y1 - r.y0;
      if (b.mixer != kNone) b.mixerX0 = out.nodes[b.mixer].x;
      if (b.kind == doc::TrackKind::Group) b.cx0 = r.x0, b.cy0 = r.y0, b.cx1 = r.x1, b.cy1 = r.y1;
    }
    placeAreas();
    for (uint32_t c = 0; c < capsules.size(); ++c) {  // IS.8: where their buttons stand
      const Island& is = islandOf(c);
      if (is.nameSize <= 0.0f) continue;
      Node& cn = out.nodes[capsules[c].node];
      cn.labelX0 = is.nameX, cn.labelY = is.nameY, cn.labelK = kLabelButton * is.nameSize / 16.0f;
      cn.labelX = is.nameX + is.nameSize * (nameEms(is.name) + (is.tag.empty() ? 0.0f : 0.45f + 0.55f * nameEms(is.tag)) + 0.45f);
      cn.bypassHover = true;
    }
    placeStrips();  // (the closed ones': an opened group's stands already)
    findBounds();
    for (const Island& is : out.islands)
      if (!is.outline.empty()) {
        const IslandRect& r = is.outline.outerBounds;
        out.x0 = std::min(out.x0, r.x0), out.y0 = std::min(out.y0, r.y0), out.x1 = std::max(out.x1, r.x1), out.y1 = std::max(out.y1, r.y1);
      }
  }

  std::vector<Box> laid;  // by band: its row as the layout has it, nothing in it put elsewhere
  std::vector<IslandLoose> loose;
  std::vector<uint32_t> looseNodes;  // … which block each is
  // Where the islands and the groups' rows stand by now (homes, and where the user has put one), and what of a row stands among the
  // islands.
  void takeHomes(std::vector<IslandBox>& boxes) {
    loose.clear(), looseNodes.clear();
    const auto home = [&](IslandHome& h, uint32_t id, doc::PlacePart part, uint32_t parent) {
      if (opt.view == nullptr || !opt.layout) return;
      const std::optional<doc::CircuitSpot> at = doc::circuitSpot(p, *opt.view, *opt.layout, {id, part}, parent, opt.arrangement());
      if (at) h = {at->x, at->y, parent, at->user ? HomeBy::User : HomeBy::Arranger, at->band};
    };
    for (uint32_t bi = 0; bi < out.bands.size(); ++bi) {
      const Band& b = out.bands[bi];
      if (const uint32_t up = around(bi); up != kNone) home(boxes[bi].home, boxes[bi].id, doc::PlacePart::Island, boxes[up].id);
      if (!holdsTracks(b)) continue;
      home(boxes[bi].row, boxes[bi].id, doc::PlacePart::Row, boxes[bi].id);
      const auto put = [&](uint32_t n) {
        if (n == kNone || !isLoose(b, n)) return;
        const Node& nd = out.nodes[n];
        loose.push_back({bi, nd.x, nd.y, nd.x + nd.w, nd.y + nd.h});
        looseNodes.push_back(n);
      };
      for (const uint32_t d : b.devices) put(d);
      put(b.mixer);
    }
  }
  void tellHomes(std::span<const NewIslandHome> homes) {
    for (const NewIslandHome& h : homes) {
      const uint32_t id = out.bands[h.box].track.value;
      out.homes.push_back({{id, h.row ? doc::PlacePart::Row : doc::PlacePart::Island}, h.home.parent, h.home.x, h.home.y, h.home.band, 0});
    }
  }

  // ---- where they lie (IS.16, island_shapes.h) ------------------------------------------------------------------------

  IslandArranger here_;                       // (without a view's cache)
  const ShapeArrangement* shape_ = nullptr;   // the arranger's
  std::vector<Point2> about_;                 // by band: about how large it comes out
  std::vector<ShapeBox> shapeBoxes_;
  std::vector<ShapeSend> shapeSends_;  // the sends that sound, one per cable
  std::vector<uint32_t> ranks_;

  // About how large each comes out, by what is in it alone: as if that filled four fifths of it, in the window's proportions. (So
  // nothing is another size for standing somewhere else.)
  void sizeUp(const std::vector<IslandBox>& boxes) {
    const auto bands = static_cast<uint32_t>(boxes.size());
    about_.assign(bands, {});
    std::vector<Point2> widest(bands);
    std::vector<float> area(bands, 0.0f);
    const float aspect = std::clamp(opt.aspect, 0.5f, 3.0f);
    const auto close = [&](uint32_t bi) {
      const IslandBox& x = boxes[bi];
      Point2& at = about_[bi];
      const float pad = 2.0f * std::max(kPad, x.pad);
      at = {x.w + pad, x.h + pad};
      if (area[bi] > 0.0f) {
        const float all = 1.25f * (area[bi] + (x.w + 0.5f * kGutter) * (x.h + kGap));
        at.x = std::max({x.w, widest[bi].x, std::sqrt(all * aspect)});
        at.y = std::max({x.h, widest[bi].y, all / at.x});
        at.x += pad, at.y += pad;
      }
      const uint32_t up = around(bi);
      if (up == kNone) return;
      area[up] += (at.x + 0.5f * kGutter) * (at.y + kGap);
      widest[up] = {std::max(widest[up].x, at.x), std::max(widest[up].y, at.y)};
    };
    for (uint32_t bi = bands; bi-- > 0;)  // (what is in a group before it)
      if (bi != out.master) close(bi);
    if (out.master != kNone) close(out.master);
  }

  void shapes(IslandArranger& arranger, const IslandArrangeParams& base, const std::vector<IslandBox>& boxes, std::vector<Point2>& corner) {
    const auto bands = static_cast<uint32_t>(out.bands.size());
    ShapeParams params;
    static_cast<IslandArrangeParams&>(params) = base;
    params.sum = kSumRing;
    params.ranks = opt.islandOrder != IslandOrder::Size;  // (a module more does not send a track elsewhere)
    params.turns = opt.islandOrder == IslandOrder::Track;
    if (p.circuitPlaces && opt.layout) params.shuffle = p.circuitPlaces->of(*opt.layout).shuffles;
    shapeBoxes_.assign(bands, {});
    ranks_.resize(bands);
    for (uint32_t bi = 0; bi < bands; ++bi) {
      shapeBoxes_[bi].box = boxes[bi], ranks_[bi] = bi;
      if (!holdsTracks(out.bands[bi])) continue;
      shapeBox(bi, shapeBoxes_[bi], corner[bi]);
      if (opt.layout) shapeBoxes_[bi].side = doc::rowSide(p, *opt.layout, boxes[bi].id);
      out.islands[bi].corner = bi == out.master ? kMasterCorner : kCorner;
    }
    const auto area = [&](uint32_t bi) { return about_[bi].x * about_[bi].y; };
    std::stable_sort(ranks_.begin(), ranks_.end(), [&](uint32_t a, uint32_t b) {
      switch (opt.islandOrder) {
        case IslandOrder::Name: return nameBefore(out.bands[a].name, out.bands[b].name);
        case IslandOrder::Added: return out.bands[a].track.value < out.bands[b].track.value;  // (doc::IdSource: every new track's is larger)
        case IslandOrder::Size: return area(a) > area(b);
        case IslandOrder::Track: break;
      }
      return a < b;
    });
    for (uint32_t k = 0; k < bands; ++k) shapeBoxes_[ranks_[k]].order = k;
    shapeSends_.clear();
    for (const Edge& e : out.edges) {
      const Node &a = out.nodes[e.from], &b = out.nodes[e.to];
      if (e.kind != EdgeKind::Send || e.silent || a.band >= bands || b.band >= bands || a.kind != NodeKind::Mixer) continue;
      shapeSends_.push_back({a.band, b.band, outPin(a, e.fromPort).y - outPin(a, 0).y});
    }
    shape_ = &arranger.shapes(shapeBoxes_, params, shapeSends_, loose);
  }
  // Of one that holds others: the bare row, and its name by itself.
  void shapeBox(uint32_t bi, ShapeBox& to, Point2& corner) {
    const Band& b = out.bands[bi];
    const Island& is = out.islands[bi];
    const Box r = rowBox(b);
    IslandBox& x = to.box;
    to.reach = outermost(grown(shapeOf(is.look), is.grow));
    to.rim = to.reach - x.pad;
    if (is.nameSize > 0.0f) to.nameW = nameWidth(is.name, is.nameSize), to.nameH = is.nameSize, to.nameGap = kNameGap * std::sqrt(is.grow);
    corner = {r.x0, r.y0};
    x.w = r.x1 - r.x0, x.h = r.y1 - r.y0, x.inY = -r.y0;
    const Point2 from = b.mixer != kNone ? outPin(out.nodes[b.mixer], 0) : Point2{r.x1, 0.0f};
    x.outX = from.x - r.x0, x.outY = from.y - r.y0;
  }
  // Where the names stand, and each band's cable: from its mixer into the Σ of the island around it.
  void ways(const std::vector<Point2>& origin) {
    wayOut.assign(out.bands.size(), {});
    for (uint32_t bi = 0; bi < out.bands.size(); ++bi) {
      const Band& b = out.bands[bi];
      Island& is = out.islands[bi];
      const ShapePlace& q = shape_->places[bi];
      if (holdsTracks(b)) is.nameX = origin[bi].x + q.nameX, is.nameY = origin[bi].y + q.nameY;
      const uint32_t up = bi == out.master ? bi : around(bi);
      if (up == kNone || b.mixer == kNone || q.cableEnd < q.cable + 2) continue;
      corners_.clear();
      for (uint32_t k = q.cable; k < q.cableEnd; ++k) corners_.push_back({origin[up].x + shape_->points[k].x, origin[up].y + shape_->points[k].y});
      corners_.front() = outPin(out.nodes[b.mixer], 0);
      if (corners_.size() > 2 && std::fabs(corners_[1].y - corners_[0].y) < 2.0f) corners_[1].y = corners_[0].y;
      wayOut[bi].push_back(corners_.front());
      bendsTo(wayOut[bi], std::span<const Point2>(corners_).subspan(1), kBend * std::sqrt(out.islands[up].grow));
    }
  }
  // The master's Out: outside its island, where its cable comes out: level with it on the right, else under it or over it.
  void placeOut() {
    const Band& b = out.bands[out.master];
    const IslandRect& r = out.islands[out.master].outline.outerBounds;
    const ShapePlace& q = shape_->places[out.master];
    if (b.output == kNone || b.mixer == kNone || r.x0 >= r.x1 || q.cableEnd < q.cable + 2) return;
    Node& at = out.nodes[b.output];
    const Point2 from = outPin(out.nodes[b.mixer], 0), o = origin_[out.master];
    corners_.clear();
    for (uint32_t k = q.cable + 1; k < q.cableEnd; ++k) corners_.push_back({o.x + shape_->points[k].x, o.y + shape_->points[k].y});
    corners_[0].y = from.y;  // (level from the mixer on)
    const Point2 before = corners_.size() > 1 ? corners_[corners_.size() - 2] : from;
    Point2& end = corners_.back();
    const float room = std::sqrt(out.islands[out.master].grow);
    if (std::fabs(end.y - before.y) < 1.0f) {
      at.x = r.x1 + kToOut, at.y = before.y - (inPin(at, 0).y - at.y);
      end = inPin(at, 0);
    } else {
      at.x = end.x + kOutTurn * room, at.y = end.y > before.y ? r.y1 + kToOut : r.y0 - kToOut - at.h;
      end.y = inPin(at, 0).y;
      corners_.push_back(inPin(at, 0));
    }
    wayOut[out.master].assign(1, from);
    if (corners_.size() == 1) wayOut[out.master].push_back(corners_[0]);
    else bendsTo(wayOut[out.master], corners_, kBend * room);
  }
  // A send's, from the mixer of one band into another's. Not found: false.
  bool sendWay(uint32_t from, uint32_t to, Point2 s, Point2 t, std::vector<Point2>& pts) {
    for (size_t k = 0; k < shapeSends_.size(); ++k) {
      if (shapeSends_[k].from != from || shapeSends_[k].to != to) continue;
      const auto [a, b] = shape_->seen[k];
      if (b < a + 2) return false;
      corners_.assign(shape_->sendPoints.begin() + a, shape_->sendPoints.begin() + b);
      for (Point2& c : corners_) c.x += origin_[out.master].x, c.y += origin_[out.master].y;
      corners_.front() = s;
      if (const Point2 e = corners_.back(); std::hypot(e.x - t.x, e.y - t.y) < 60.0f) corners_.back() = t;  // (else it joins another)
      if (corners_.size() > 2) corners_[1].y = s.y;
      pts.assign(1, s);
      bendsTo(pts, std::span<const Point2>(corners_).subspan(1), kRound * std::sqrt(out.islands[around(to)].grow));
      return true;
    }
    return false;
  }

  // A group track's or the master's outline (IslandParts::addAround).
  void shapeAround(uint32_t bi) {
    for (const uint32_t d : out.bands[bi].devices)
      if (isIsland(d)) inside.push_back(&islandOf(capsuleOf[d]).outline);
    addAround(out, bi, [&](uint32_t r) { return &out.islands[r].outline; }, [](uint32_t) { return Point2{}; }, [&](uint32_t b) -> std::span<const Point2> { return wayOut[b]; },
              [](uint32_t) { return Point2{}; });
    build(out.islands[bi]);
  }

  void fold() override {
    for (Edge& e : out.edges)
      if (out.nodes[e.from].folded || out.nodes[e.to].folded) e.points.clear();
  }

  // ---- names -----------------------------------------------------------------------------------------------------
  // On its island's top edge, on a level stretch near the left end (a track's, a device group's: the ground leaves the line out
  // behind it); over its own row, beside the Σ (a group track's, the master's: boxOf).

  std::vector<IslandRect> taken;  // names in the island whose name is placed
  void nameAt(Island& is, float x, float y, float w) {
    is.nameX = x, is.nameY = y;
    taken.push_back({x, y - 0.5f * is.nameSize, x + w, y + 0.5f * is.nameSize, 0.0f});
  }
  // The islands among `members`, once they and region `r`'s cables are where they stay: off those cables if there is room.
  void nameMembers(const std::vector<uint32_t>& nodes, uint32_t r) {
    for (const uint32_t n : nodes) {
      if (!isIsland(n)) continue;
      Island& is = islandOf(capsuleOf[n]);
      if (is.name.empty()) continue;
      is.nameSize = is.grow * nameSizeOf(is.look);
      taken.clear();
      namesIn(out.nodes[n]);
      nearName.clear();
      const IslandRect& b = is.outline.bounds;
      for (const uint32_t k : cablesIn[r]) {
        const Edge& e = out.edges[k];
        const Point2 s = outPin(out.nodes[e.from], e.fromPort), t = inPin(out.nodes[e.to], e.toPort);
        if (std::max(s.x, t.x) < b.x0 || std::min(s.x, t.x) > b.x1 || std::min(s.y, t.y) > b.y1 || std::max(s.y, t.y) < b.y0 - 2.0f * is.nameSize) continue;
        cablesNear(e, s, t);
      }
      static constexpr std::array<float, 3> kClear{1.0f, 0.85f, 0.7f};
      const bool clear = !nearName.empty() && nameFits(is, kClear);
      nearName.clear();
      if (!clear) nameOnLine(is);
    }
  }
  std::vector<IslandCable> nearName;  // pieces of cables that the name keeps clear of
  // A cable's pieces, nearly as it will hang or run (its lane among others, a round block's port are not settled yet).
  void cablesNear(const Edge& e, Point2 s, Point2 t) {
    const float dx = t.x - s.x, dy = t.y - s.y;
    if (signalCable(e) && !softCable(s, t)) {
      const Node &a = out.nodes[e.from], &b = out.nodes[e.to];
      circuit::OrthoEnds ends;
      ends.a = s, ends.b = t;
      ends.boxA = {a.x, a.y, a.x + a.w, a.y + a.h}, ends.boxB = {b.x, b.y, b.x + b.w, b.y + b.h};
      const circuit::OrthoPath way = circuit::orthoPath(ends, {});
      for (uint32_t i = 0; i + 1 < way.n; ++i) nearName.push_back({way.p[i], way.p[i + 1], 0.0f});
      return;
    }
    const float far = std::hypot(dx, dy), sag = 0.15f * far / std::sqrt(1.0f + (far / circuit::kCableTightChord) * (far / circuit::kCableTightChord));  // (cables.h)
    Point2 from = s;
    for (int i = 1; i <= 8; ++i) {
      const float u = 0.125f * static_cast<float>(i);
      const Point2 to{s.x + u * dx, s.y + u * dy + 4.0f * u * (1.0f - u) * sag};
      nearName.push_back({from, to, 0.0f});
      from = to;
    }
  }
  // A short step up or down on the way right is a soft line, no staircase.
  static bool softCable(Point2 s, Point2 t) noexcept { return t.x > s.x && std::fabs(t.y - s.y) > 0.5f && std::fabs(t.y - s.y) < 3.0f * (t.x - s.x); }
  std::vector<IslandRect> inWay;
  // On the first level stretch from the left with room for it, in the first of `sizes` (times is.nameSize) that fits; false: none
  // does, `room` is then how long the stretch at the left end is, and how long it has to be for kNameLess of it.
  struct Room {
    float has = 0.0f, needs = 0.0f;
  };
  bool nameFits(Island& is, std::span<const float> sizes, Room* room = nullptr, float within = 0.4f) {
    const float w = nameWidth(is.name, is.nameSize), tag = is.tag.empty() ? 0.0f : nameWidth(is.tag, 0.55f * is.nameSize) + 0.6f * is.nameSize;
    const IslandRect& r = is.outline.bounds;
    const float near = r.x0 + within * (r.x1 - r.x0);
    for (const float k : sizes) {
      const float wide = k * (w + tag), high = k * is.nameSize, lead = 0.4f * high;
      const IslandOutline::Flat* at = nullptr;
      float x = 0.0f;
      for (const IslandOutline::Flat& f : is.outline.flats) {
        if (!f.top) continue;
        float from = f.x0 + lead;
        const float over = f.y - 0.6f * high, under = f.y + 0.6f * high;
        inWay = taken;
        for (const IslandCable& c : nearName) {  // the part of it at the height of the name
          if (std::max(c.a.y, c.b.y) < over || std::min(c.a.y, c.b.y) > under) continue;
          const auto xAt = [&](float y) { return c.a.x + (c.b.x - c.a.x) * std::clamp((y - c.a.y) / (c.b.y - c.a.y), 0.0f, 1.0f); };
          const bool level = std::fabs(c.b.y - c.a.y) < 0.01f;
          const float xa = level ? c.a.x : xAt(over), xb = level ? c.b.x : xAt(under);
          inWay.push_back({std::min(xa, xb) - 0.2f * high, over, std::max(xa, xb) + 0.2f * high, under, 0.0f});
        }
        for (size_t again = 0; again <= inWay.size(); ++again) {
          const auto it = std::find_if(inWay.begin(), inWay.end(), [&](const IslandRect& n) {
            return n.x0 < from + wide + lead && n.x1 + lead > from && n.y0 < f.y + 0.5f * high && n.y1 > f.y - 0.5f * high;
          });
          if (it == inWay.end()) break;
          from = it->x1 + lead + 0.01f;
        }
        if (from + wide + lead > f.x1 || from > near || (at != nullptr && from >= x)) continue;
        at = &f, x = from;
      }
      if (at == nullptr) continue;
      is.nameSize = high;
      nameAt(is, x, at->y, wide);
      return true;
    }
    if (room != nullptr) {
      room->needs = kNameLess * (w + tag + 0.8f * is.nameSize) + 1.0f;
      float left = 1e30f;
      for (const IslandOutline::Flat& f : is.outline.flats)
        if (f.top && f.x0 < left) left = f.x0, room->has = f.x1 - f.x0;
    }
    return false;
  }
  void nameOnLine(Island& is) {
    // At the left end while it can be read well, else anywhere on top, also over a cable; only then smaller.
    static constexpr std::array<float, 3> kSizes{1.0f, 0.85f, 0.7f};
    static constexpr std::array<float, 2> kSmall{0.55f, 0.45f};
    if (nameFits(is, kSizes) || nameFits(is, kSizes, nullptr, 1.0f) || nameFits(is, kSmall)) return;
    // Too long for that: on the longest stretch on top, cut to it.
    IslandOutline::Flat on{};
    for (const IslandOutline::Flat& f : is.outline.flats)
      if (f.top && f.x1 - f.x0 > on.x1 - on.x0) on = f;
    if (!(on.x1 > on.x0)) {  // (none is level: over its highest point)
      const auto top = std::min_element(is.outline.line().begin(), is.outline.line().end(), [](const Point2& a, const Point2& b) { return a.y < b.y; });
      on.x0 = top->x - is.nameSize, on.x1 = top->x + is.nameSize, on.y = top->y;
    }
    is.nameSize *= kSmall.back();
    is.tag.clear();
    const float lead = 0.4f * is.nameSize, room = on.x1 - on.x0 - 2.0f * lead;
    if (nameWidth(is.name, is.nameSize) > room) {
      while (!is.name.empty() && nameWidth(is.name, is.nameSize) + 0.62f * is.nameSize > room) {
        while (is.name.size() > 1 && (static_cast<uint8_t>(is.name.back()) & 0xC0) == 0x80) is.name.pop_back();
        is.name.pop_back();
      }
      is.name += "\xE2\x80\xA6";  // …
    }
    nameAt(is, on.x0 + lead, on.y, nameWidth(is.name, is.nameSize));
  }
  // A track's: over its track node (a return's: over its Σ). Too long for the stretch there: the rest of the row moves right to
  // make room, in a few steps where a high block comes next (its slope takes half of it).
  void nameTrack(uint32_t bi, Island& is) {
    static constexpr std::array<float, 3> kSizes{1.0f, kNameLess, 0.7f};
    const Band& b = out.bands[bi];
    // (a Σ is narrower than any name: a return's may stand over what comes next instead)
    const float within = b.source != kNone && out.nodes[b.source].kind == NodeKind::Sum ? 0.55f : 0.4f;
    float made = 0.0f, wide = 0.0f;
    for (int step = 0;; ++step) {
      taken.clear();
      for (uint32_t c = 0; c < capsules.size(); ++c)
        if (const Node& cn = out.nodes[capsules[c].node]; cn.band == bi && islandOf(c).nameSize > 0.0f) {
          const Island& in = islandOf(c);
          const float iw = nameWidth(in.name, in.nameSize) + nameWidth(in.tag, 0.6f * in.nameSize);
          taken.push_back({in.nameX, in.nameY - 0.5f * in.nameSize, in.nameX + iw, in.nameY + 0.5f * in.nameSize, 0.0f});
        }
      Room room;
      if (nameFits(is, kSizes, &room, within)) return;
      const float by = std::ceil(std::min(2.0f * (room.needs - room.has), kNameMakes * is.grow - made));
      if (b.source == kNone || by <= 0.0f || step == 3) break;
      for (const uint32_t d : b.devices)
        if (handOf(d) == nullptr) shift(d, by, 0.0f);
      if (b.mixer != kNone && handOf(b.mixer) == nullptr) out.nodes[b.mixer].x += by;
      placeHands(bi);
      made += by;
      wide = std::max(wide, std::min(room.needs, room.has + by));
      // As if the track node were as wide as the name: the line stays level over the gap (which it rounds off at the ends).
      const Node& s = out.nodes[b.source];
      const float ends = shapeOf(is.look).k * is.grow;
      is.nameRoom = {s.x, s.y, s.x + std::max(s.w, wide + ends), s.y + s.h, 0.0f};
      members.push_back(is.nameRoom);
      addRow(b, bi);
      build(is);
    }
    nameOnLine(is);
  }

  // ---- ways ------------------------------------------------------------------------------------------------------

  void route() override {
    for (size_t k = 0; k < out.edges.size(); ++k) {
      Edge& e = out.edges[k];
      const Node &a = out.nodes[e.from], &b = out.nodes[e.to];
      const Point2 s = outPin(a, e.fromPort), t = inPin(b, e.toPort);
      e.points.clear();
      e.cable = isCable(e.kind, a.kind);
      if (e.cable) {
        e.points.reserve(8);
        e.points.push_back(s);
        cable(k, t);
        if (e.ortho && softCable(s, t) && e.route.automatic()) e.ortho = false;  // (one the user routed by hand stays)
        continue;
      }
      e.net = 1u << 30 | static_cast<uint32_t>(k);  // (each its own way to the Σ: no junctions)
      e.curve = true;
      if (e.kind == EdgeKind::Send && e.silent) continue;  // (of every track to every return: only what sounds is drawn)
      if (e.kind == EdgeKind::Route && a.kind == NodeKind::Mixer && a.band < wayOut.size() && wayOut[a.band].size() > 1 && e.fromPort == 0 &&
          b.kind == NodeKind::Sum && b.band == (out.bands[a.band].parent >= 0 ? static_cast<uint32_t>(out.bands[a.band].parent) : out.master)) {
        e.points = std::move(wayOut[a.band]);
        continue;
      }
      if (b.kind == NodeKind::Output && a.band == out.master && wayOut[a.band].size() > 1) {
        e.points = wayOut[a.band];
        continue;
      }
      if (e.kind == EdgeKind::Send && sendWay(a.band, b.band, s, t, e.points)) continue;
      e.points.clear();
      e.points.push_back(s);
      curveTo(e.points, t);
    }
  }

  std::vector<Point2> origin_;  // of each band's island
  std::vector<Point2> corners_;
};

}  // namespace

std::unique_ptr<Builder> islandsBuilder(const doc::Project& project, const doc::LoweredProject& lowered, const doc::DeviceLibrary* lib,
                                        const LayoutOptions& options) {
  return std::make_unique<IslandsBuilder>(project, lowered, lib, options);
}

}  // namespace pq::views::project_patch
